#include "arrival.h"

#include <QtMath>
#include <cmath>

namespace {

enum Wave { Sine, Square, Saw, Horn, Soft }; // Soft: like a flute or a warm voice

class Synth
{
public:
    explicit Synth(int rate) : m_rate(rate) {}
    QVector<float> out;

    // Tone gliding from f0 to f1 (Hz); trem / vib: how often (Hz) and how much (0..1)
    void tone(double at, double len, double f0, double f1, double amp, Wave w = Sine, double attack = 0.01, double release = 0.05,
              double vibHz = 0, double vib = 0, double tremHz = 0, double trem = 0)
    {
        double ph = 0;
        const int n = int(len * m_rate), first = room(at, len);
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / m_rate, f = f0 * std::pow(f1 / f0, t / len) * (1 + vib * std::sin(2 * M_PI * vibHz * t));
            ph += 2 * M_PI * f / m_rate;
            double v = 0;
            // a few overtones, none above what the channel can carry
            if (w == Sine) v = std::sin(ph);
            else
                for (int k = 1; k <= 9; k += w == Square ? 2 : 1) {
                    // (faded, not cut: in a gliding tone they would click coming and going)
                    const double high = qBound(0.0, (m_rate * 0.42 - k * f) / (m_rate * 0.12), 1.0);
                    if (high <= 0 || (w == Soft && k > 4)) break;
                    v += high * std::sin(k * ph) / (w == Horn ? (k < 4 ? 1.6 : k) : w == Soft ? k * k : k) * 0.6;
                }
            v *= 1 - trem * (0.5 + 0.5 * std::sin(2 * M_PI * tremHz * t));
            out[first + i] += float(v * amp * edge(t, len, attack, release));
        }
    }
    // Struck and ringing out
    void bell(double at, double f, double amp, double decay)
    {
        const double len = decay * 4;
        const int n = int(len * m_rate), first = room(at, len);
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / m_rate;
            const double v = std::sin(2 * M_PI * f * t) + 0.4 * std::sin(2 * M_PI * f * 2.01 * t) * std::exp(-t / decay)
                             + 0.2 * std::sin(2 * M_PI * qMin(f * 3.9, m_rate * 0.4) * t) * std::exp(-3 * t / decay);
            out[first + i] += float(v * amp * std::exp(-t / decay) * edge(t, len, 0.003, 0.05));
        }
    }
    // The same, rounder: no overtones that hurt on small speakers
    void chime(double at, double f, double amp, double decay)
    {
        const double len = decay * 4;
        const int n = int(len * m_rate), first = room(at, len);
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / m_rate;
            const double v = std::sin(2 * M_PI * f * t) + 0.25 * std::sin(2 * M_PI * f * 2 * t) * std::exp(-2 * t / decay);
            out[first + i] += float(v * amp * std::exp(-t / decay) * edge(t, len, 0.012, 0.08));
        }
    }
    // Rushing: noise below the edge frequency gliding from c0 to c1
    void rush(double at, double len, double c0, double c1, double amp, double attack, double release)
    {
        const int n = int(len * m_rate), first = room(at, len);
        double a = 0, b = 0;
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / m_rate;
            const double k = 1 - std::exp(-2 * M_PI * c0 * std::pow(c1 / c0, t / len) / m_rate);
            m_seed = m_seed * 1664525u + 1013904223u;
            a += k * (int(m_seed >> 16) / 32768.0 - 1 - a);
            b += k * (a - b);
            out[first + i] += float(b * 1.8 * amp * edge(t, len, attack, release));
        }
    }

private:
    static double edge(double t, double len, double attack, double release)
    { return qBound(0.0, t / attack, 1.0) * qBound(0.0, (len - t) / release, 1.0); }
    int room(double at, double len)
    {
        const int first = int(at * m_rate), end = first + int(len * m_rate);
        while (out.size() < end) out.append(0.f);
        return first;
    }
    int m_rate;
    quint32 m_seed = 7;
};

} // namespace

QVector<float> arrivalSound(int kind, int rate)
{
    Synth s(rate);
    switch (kind) {
    case 1: // arrow: three soft bells upwards
        s.bell(0, 659, 0.5, 0.35);
        s.bell(0.18, 784, 0.5, 0.35);
        s.bell(0.36, 1047, 0.6, 0.5);
        break;
    case 2: // time machine: charging up, three electric cracks, sparks falling
        s.tone(0, 1.0, 90, 1500, 0.35, Saw, 0.3, 0.03, 0, 0, 28, 0.6);
        for (int i = 0; i < 3; ++i) {
            const double at = 1.0 + i * 0.17;
            s.rush(at, 0.3, 5500, 200, 1.0, 0.002, 0.26);
            s.tone(at, 0.22, 320, 45, 0.7, Saw, 0.002, 0.18);
        }
        for (int i = 0; i < 6; ++i) s.bell(1.55 + i * 0.11, 2600 - i * 260, 0.18, 0.16);
        break;
    case 3: // night racer: dark brass swell, jet dying down
        s.rush(0, 1.1, 2600, 160, 0.8, 0.02, 0.5);
        for (double f : {73.4, 110.0, 146.8, 174.6}) s.tone(0.35, 0.65, f, f, 0.24, Horn, 0.12, 0.1);
        for (double f : {58.3, 116.5, 174.6, 233.1, 293.7}) s.tone(1.0, 1.4, f, f, 0.22, Horn, 0.06, 1.0);
        break;
    case 4: // talking car: the light sweeping to and fro
        for (int i = 0; i < 4; ++i) {
            const bool there = i % 2 == 0;
            s.tone(i * 0.48, 0.44, there ? 170 : 260, there ? 260 : 170, 0.5, Saw, 0.16, 0.2);
            s.rush(i * 0.48, 0.44, there ? 500 : 1500, there ? 1500 : 500, 0.5, 0.18, 0.2);
        }
        s.bell(1.95, 988, 0.4, 0.12);
        s.bell(2.07, 1319, 0.4, 0.25);
        break;
    case 5: // ghost wagon: old siren, wailing twice
        for (int i = 0; i < 2; ++i) {
            s.tone(i * 1.1, 0.55, 420, 940, 0.55, Horn, 0.08, 0.02);
            s.tone(i * 1.1 + 0.53, 0.57, 940, 420, 0.55, Horn, 0.02, 0.1);
        }
        s.tone(2.2, 0.5, 700, 180, 0.3, Horn, 0.02, 0.4);
        break;
    case 6: { // kart: a small fanfare from the games console
        const double tune[][3] = {{0, 0.1, 587}, {0.12, 0.1, 587}, {0.24, 0.1, 740}, {0.36, 0.22, 880}, {0.6, 0.1, 784}, {0.72, 0.1, 880}, {0.84, 0.75, 1175}};
        for (const auto &n : tune) {
            s.tone(n[0], n[1], n[2], n[2], 0.42, Square, 0.004, 0.03);
            s.tone(n[0], n[1], n[2] / 2, n[2] / 2, 0.25, Square, 0.004, 0.03);
        }
        break;
    }
    case 7: // freighter: out of the fast flight, then the engines sigh
        s.rush(0, 0.9, 5000, 120, 1.0, 0.01, 0.4);
        s.tone(0, 0.9, 900, 55, 0.5, Saw, 0.01, 0.3);
        s.tone(0.8, 1.4, 160, 48, 0.55, Saw, 0.1, 0.9, 0, 0, 11, 0.5);
        s.rush(1.6, 0.8, 3000, 700, 0.35, 0.05, 0.6);
        break;
    case 8: { // star fighter: three shots, then the little robot is pleased
        for (int i = 0; i < 3; ++i) s.tone(i * 0.2, 0.18, 2900, 260, 0.6, Saw, 0.002, 0.08);
        const double chirp[][3] = {{0.8, 1100, 2300}, {0.95, 2300, 1500}, {1.1, 1900, 1900}, {1.22, 1300, 2900}, {1.42, 2500, 3100}, {1.55, 3000, 1700}};
        for (const auto &c : chirp) s.tone(c[0], 0.12, c[1], c[2], 0.45, Sine, 0.01, 0.03);
        break;
    }
    case 9: // explorer: the bosun's whistle, then a shimmer
        s.tone(0, 0.25, 1500, 1500, 0.4, Sine, 0.04, 0.03, 30, 0.004);
        s.tone(0.24, 0.12, 1500, 2150, 0.4, Sine, 0.01, 0.01, 30, 0.004);
        s.tone(0.35, 0.65, 2150, 2150, 0.4, Sine, 0.01, 0.05, 30, 0.004);
        s.tone(0.98, 0.3, 2150, 1500, 0.4, Sine, 0.01, 0.15, 30, 0.004);
        for (int i = 0; i < 14; ++i) s.bell(1.3 + i * 0.07, 1300 + (i * 7 % 9) * 210, 0.11, 0.2);
        break;
    case 10: // saucer: singing saw, up, down, landing
        s.tone(0, 0.8, 500, 1150, 0.45, Sine, 0.1, 0.02, 6.5, 0.035);
        s.tone(0.79, 1.3, 1150, 220, 0.45, Sine, 0.02, 0.3, 6.5, 0.035);
        s.tone(0, 2.0, 95, 70, 0.3, Saw, 0.2, 0.5, 0, 0, 9, 0.7);
        break;
    case 11: // desert glider: engines winding down, two horns over the sand
        s.tone(0, 1.2, 420, 80, 0.4, Saw, 0.02, 0.4, 0, 0, 17, 0.4);
        s.rush(0, 1.2, 2200, 200, 0.6, 0.02, 0.5);
        for (double f : {196.0, 294.0}) s.tone(1.0, 0.35, f, f, 0.35, Horn, 0.06, 0.08);
        for (double f : {196.0, 294.0, 392.0}) s.tone(1.4, 1.0, f, f, 0.32, Horn, 0.08, 0.6);
        break;
    // The festive ones: round tones, soft beginnings, nothing near the upper
    // end of the 16 kHz the car's announcement channel has
    case 12: // sleigh: jingling harness, and a deep laugh
        for (int i = 0; i < 12; ++i) s.chime(i * 0.15, i % 2 ? 1319 : 1568, i % 4 ? 0.2 : 0.32, 0.14);
        for (int i = 0; i < 3; ++i) s.tone(1.9 + i * 0.34, 0.28, 220 - i * 14, 165 - i * 10, 0.6, Soft, 0.05, 0.14);
        break;
    case 13: { // Christkind: little bells, running up and hanging in the air
        const double notes[] = {523, 659, 784, 1047, 784, 1047, 1319};
        for (int i = 0; i < 7; ++i) s.chime(i * 0.18, notes[i], 0.4, i == 6 ? 0.55 : 0.3);
        break;
    }
    case 14: // rocket: whistling up, a dull bang, stars raining down
        s.tone(0, 1.1, 500, 1700, 0.35, Sine, 0.1, 0.08);
        s.rush(0, 1.1, 400, 1400, 0.25, 0.15, 0.1);
        s.rush(1.2, 1.0, 900, 90, 0.6, 0.012, 0.9);
        s.tone(1.2, 0.6, 130, 60, 0.5, Soft, 0.012, 0.5);
        for (int i = 0; i < 9; ++i) s.chime(1.55 + i * 0.1, 1760 - (i * 4 % 9) * 110, 0.17, 0.14);
        break;
    case 15: // bunny: four hops, and it has arrived
        for (int i = 0; i < 4; ++i) s.tone(i * 0.3, 0.2, 260 + i * 40, 520 + i * 70, 0.45, Soft, 0.02, 0.13);
        s.chime(1.3, 1047, 0.35, 0.18);
        s.chime(1.46, 1319, 0.4, 0.28);
        break;
    case 16: { // carnival: a flourish of the band, a paper whistle rolling out
        for (int bar = 0; bar < 3; ++bar) {
            const double at = bar * 0.5, up = bar == 1 ? 1.335 : 1;
            for (double f : {262.0, 330.0, 392.0}) {
                s.tone(at, 0.12, f * up, f * up, 0.3, Soft, 0.02, 0.05);
                s.tone(at + 0.14, bar == 2 ? 0.7 : 0.28, f * up, f * up, 0.3, Soft, 0.02, 0.12);
            }
        }
        s.tone(2.0, 0.55, 520, 700, 0.3, Soft, 0.05, 0.15, 0, 0, 13, 0.35);
        break;
    }
    default: // own car: two friendly toots
        for (double at : {0.0, 0.26}) {
            const double len = at > 0 ? 0.42 : 0.16;
            for (double f : {415.0, 523.0}) s.tone(at, len, f, f, 0.4, Horn, 0.012, 0.05);
        }
        break;
    }
    // at the end silence, all equally loud: as loud as the warning beeps feel
    double sum = 0;
    int n = 0;
    float peak = 0;
    for (float v : s.out) {
        peak = qMax(peak, qAbs(v));
        if (qAbs(v) > 0.02f) { sum += v * v; ++n; }
    }
    if (n > 0) {
        const float g = float(qMin(0.16 / std::sqrt(sum / n), (kind >= 12 ? 0.5 : 0.7) / peak));
        for (float &v : s.out) v *= g;
    }
    return s.out;
}
