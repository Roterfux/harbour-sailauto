#include "watchdog.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QThread>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <ucontext.h>
#include <unistd.h>

namespace {

const int kBeatMs = 100;
const int kHangMs = 500;
const int kLookMs = 300;       // from here on: note what is running
const int kLongMs = 5000;      // from here on: into the file, the app may never come back
const int kMaxLines = 20;      // per session; the summary still counts all
const int kFrames = 24;

Watchdog *self = nullptr;
pthread_t mainThread;
int runFd = -1;                // the file of this run, open for the crash handler
off_t runHeader = 0;           // its length without notes on hangs
char altStack[64 * 1024];      // a stack overflow leaves no room on the normal one

std::atomic<const char *> currentTask{nullptr};
std::atomic<qint64> lastBeat{0};
std::atomic<bool> stopWatching{false};
std::atomic<const char *> hangTask{nullptr};
std::atomic<int> hangFrames{0};  // 0: none, else valid entries in hangStack
void *hangStack[kFrames];

// Stands still while the phone sleeps, so sleep is no hang
qint64 nowMs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return qint64(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

// ---- only calls that are allowed in a signal handler (dladdr is the one exception) ----
void put(int fd, const char *s)
{
    size_t n = strlen(s);
    while (n > 0) {
        const ssize_t w = write(fd, s, n);
        if (w <= 0) return;
        s += w;
        n -= size_t(w);
    }
}
void putNumber(int fd, unsigned long v, unsigned base)
{
    char b[24];
    char *p = b + sizeof b;
    *--p = 0;
    do { *--p = "0123456789abcdef"[v % base]; v /= base; } while (v);
    put(fd, p);
}
// "libQt5Core.so.5+0x1234": stays valid although every start loads to another address
void putAddress(int fd, void *a)
{
    Dl_info i;
    if (dladdr(a, &i) && i.dli_fname) {
        const char *slash = strrchr(i.dli_fname, '/');
        put(fd, slash ? slash + 1 : i.dli_fname);
        put(fd, "+0x");
        putNumber(fd, (unsigned long)a - (unsigned long)i.dli_fbase, 16);
    } else {
        put(fd, "?0x");
        putNumber(fd, (unsigned long)a, 16);
    }
    put(fd, "\n");
}

void onCrash(int sig, siginfo_t *, void *context)
{
    const int saved = errno;
    if (runFd >= 0) {
        put(runFd, "Absturz: Signal ");
        putNumber(runFd, unsigned(sig), 10);
        put(runFd, sig == SIGSEGV ? " (Speicherzugriff)" : sig == SIGABRT ? " (abgebrochen)" : sig == SIGBUS ? " (Busfehler)"
                   : sig == SIGFPE ? " (Rechenfehler)" : " (ungültiger Befehl)");
        const char *task = pthread_equal(pthread_self(), mainThread) ? currentTask.load() : "Nebenthread";
        if (task) { put(runFd, " bei: "); put(runFd, task); }
        put(runFd, "\n");
        // the place itself first: a broken stack may end the call chain below
        const ucontext_t *uc = static_cast<const ucontext_t *>(context);
#if defined(__aarch64__)
        putAddress(runFd, reinterpret_cast<void *>(uc->uc_mcontext.pc));
#elif defined(__x86_64__)
        putAddress(runFd, reinterpret_cast<void *>(uc->uc_mcontext.gregs[REG_RIP]));
#else
        Q_UNUSED(uc)
#endif
        void *stack[kFrames];
        const int n = backtrace(stack, kFrames);
        for (int i = 1; i < n; ++i) putAddress(runFd, stack[i]); // 0 is this function
        fsync(runFd);
    }
    errno = saved;
    raise(sig); // back to the default action (SA_RESETHAND): the system sees the crash as before
}

void onLook(int)
{
    const int saved = errno;
    hangFrames.store(backtrace(hangStack, kFrames));
    errno = saved;
}

QString address(void *a)
{
    Dl_info i;
    if (!dladdr(a, &i) || !i.dli_fname) return QStringLiteral("?");
    return QStringLiteral("%1+0x%2").arg(QFileInfo(QString::fromLocal8Bit(i.dli_fname)).fileName())
        .arg(quintptr(a) - quintptr(i.dli_fbase), 0, 16);
}

int memoryMb()
{
    QFile f(QStringLiteral("/proc/self/statm"));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    return int(f.readAll().split(' ').value(1).toLongLong() * sysconf(_SC_PAGESIZE) / (1024 * 1024));
}

class WatchThread : public QThread
{
public:
    using QThread::QThread;
protected:
    void run() override
    {
        qint64 looked = 0, noted = 0; // the beat these were done for
        while (!stopWatching.load()) {
            msleep(kBeatMs);
            const qint64 beat = lastBeat.load();
            const qint64 still = nowMs() - beat;
            if (still > kLookMs + kBeatMs && looked != beat) {
                looked = beat;
                const char *task = currentTask.load();
                hangTask.store(task);
                if (!task) pthread_kill(mainThread, SIGUSR2);
            }
            if (still > kLongMs && noted != beat && runFd >= 0) {
                noted = beat;
                const char *task = hangTask.load();
                put(runFd, "Hing seit über 5 s bei: ");
                put(runFd, task ? task : "unbekannt");
                put(runFd, "\n");
                if (!task)
                    for (int i = 0, n = hangFrames.load(); i < n; ++i) putAddress(runFd, hangStack[i]);
            }
        }
    }
};

} // namespace

Watchdog::Watchdog(const QString &file, QObject *parent) : QObject(parent), m_file(file)
{
    self = this;
    mainThread = pthread_self();
    QFile f(file);
    if (f.open(QIODevice::ReadOnly)) {
        m_lastRun = QString::fromUtf8(f.read(64 * 1024)).split(QLatin1Char('\n'), QString::SkipEmptyParts);
        if (m_lastRun.size() == 1) m_lastRun << QStringLiteral("Ende ohne Absturz-Meldung: vom System beendet, Akku leer oder Neustart");
        f.close();
    }
    QDir().mkpath(QFileInfo(file).path());
    runFd = ::open(QFile::encodeName(file).constData(), O_CREAT | O_TRUNC | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
    if (runFd >= 0) {
        put(runFd, QStringLiteral("SailAuto " APP_VERSION ", gestartet %1\n")
                       .arg(QDateTime::currentDateTime().toString(QStringLiteral("dd.MM. HH:mm:ss"))).toUtf8().constData());
        runHeader = lseek(runFd, 0, SEEK_END);
    }

    void *warmUp[2];
    backtrace(warmUp, 2); // loads libgcc now, not inside a signal handler

    stack_t st;
    memset(&st, 0, sizeof st);
    st.ss_sp = altStack;
    st.ss_size = sizeof altStack;
    sigaltstack(&st, nullptr);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = onCrash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | int(SA_RESETHAND);
    for (const int s : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) sigaction(s, &sa, nullptr);
    struct sigaction look;
    memset(&look, 0, sizeof look);
    sigemptyset(&look.sa_mask);
    look.sa_handler = onLook;
    look.sa_flags = SA_RESTART;
    sigaction(SIGUSR2, &look, nullptr);

    m_beat.setInterval(kBeatMs);
    m_beat.setTimerType(Qt::PreciseTimer);
    connect(&m_beat, &QTimer::timeout, this, &Watchdog::beat);
}

Watchdog::~Watchdog()
{
    stop();
    if (runFd >= 0) {
        ::close(runFd);
        runFd = -1;
        QFile::remove(m_file);
    }
    self = nullptr;
}

Watchdog *Watchdog::instance() { return self; }

QString Watchdog::defaultFile()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/letzter-lauf.txt");
}

void Watchdog::start()
{
    stop();
    m_hangs = 0;
    m_longest = 0;
    m_longestTask.clear();
    m_startMb = memoryMb();
    lastBeat.store(nowMs());
    stopWatching.store(false);
    m_beat.start();
    m_thread = new WatchThread(this);
    m_thread->start();
}

void Watchdog::stop()
{
    if (!m_thread) return;
    beat(); // a hang that led to the end of the session counts too
    m_beat.stop();
    stopWatching.store(true);
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
}

void Watchdog::beat()
{
    const qint64 now = nowMs();
    const qint64 stood = now - lastBeat.load() - (m_beat.isActive() ? kBeatMs : 0);
    if (stood >= kHangMs) {
        QString task;
        if (const char *t = hangTask.load()) task = QString::fromUtf8(t);
        QStringList chain;
        for (int i = 1, n = task.isEmpty() ? hangFrames.load() : 0; i < n; ++i) chain << address(hangStack[i]); // 0 is the handler
        if (task.isEmpty()) task = QStringLiteral("unbekannt");
        ++m_hangs;
        if (stood > m_longest) {
            m_longest = stood;
            m_longestTask = task;
        }
        if (runFd >= 0 && ftruncate(runFd, runHeader) != 0) { /* the note stays, harmless */ }
        if (m_hangs <= kMaxLines) {
            emit log(QStringLiteral("Hänger: %1 ms bei: %2").arg(stood).arg(task));
            if (!chain.isEmpty()) emit log(QStringLiteral("Hänger-Aufrufkette: ") + chain.join(QLatin1Char(' ')));
        }
    }
    hangTask.store(nullptr);
    hangFrames.store(0);
    lastBeat.store(nowMs());
}

QString Watchdog::summary() const
{
    return (m_hangs ? QStringLiteral("Hänger %1, längster %2 ms (%3)").arg(m_hangs).arg(m_longest).arg(m_longestTask)
                    : QStringLiteral("keine Hänger"))
        + QStringLiteral("; Speicher %1 -> %2 MB").arg(m_startMb).arg(memoryMb());
}

Watchdog::Task::Task(const char *name) : m_before(nullptr), m_main(self && pthread_equal(pthread_self(), mainThread))
{
    if (m_main) m_before = currentTask.exchange(name);
}

Watchdog::Task::~Task()
{
    if (m_main) currentTask.store(m_before);
}
