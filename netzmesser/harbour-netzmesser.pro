TARGET = harbour-netzmesser
QT += dbus network
# The phone has Qt 5.6: keep the old API, no deprecation noise on newer Qt
QMAKE_CXXFLAGS += -Wno-deprecated-declarations
CONFIG += c++14

HEADERS += src/signalwerte.h src/verbindung.h src/tempo.h src/meter.h
SOURCES += src/signalwerte.cpp src/verbindung.cpp src/tempo.cpp src/meter.cpp

selftest {
    # Desktop test against a fake oFono: qmake CONFIG+=selftest && make && dbus-run-session ./netzmesser-selftest
    TARGET = netzmesser-selftest
    QT -= gui
    CONFIG += console
    SOURCES += tests/selftest.cpp
    INCLUDEPATH += src
} else {
    QT += quick qml
    CONFIG += sailfishapp
    SOURCES += src/main.cpp

    desktopfile.files = harbour-netzmesser.desktop
    desktopfile.path = /usr/share/applications
    INSTALLS += desktopfile

    for(size, $$list(86x86 108x108 128x128 172x172)) {
        icon$${size}.files = icons/$${size}/harbour-netzmesser.png
        icon$${size}.path = /usr/share/icons/hicolor/$${size}/apps
        INSTALLS += icon$${size}
    }
}
