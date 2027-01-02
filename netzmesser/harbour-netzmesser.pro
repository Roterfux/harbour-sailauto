TARGET = harbour-netzmesser
QT += dbus network
# The phone has Qt 5.6: keep the old API, no deprecation noise on newer Qt
QMAKE_CXXFLAGS += -Wno-deprecated-declarations
CONFIG += c++14

HEADERS += src/signalwerte.h src/verbindung.h src/tempo.h src/meter.h src/dbusfragen.h src/protokoll.h src/waechter.h src/modemreset.h src/ausfaelle.h
SOURCES += src/signalwerte.cpp src/verbindung.cpp src/tempo.cpp src/meter.cpp src/dbusfragen.cpp src/protokoll.cpp src/waechter.cpp src/ausfaelle.cpp
!isEmpty(VERSION): DEFINES += APP_VERSION=\\\"$$VERSION\\\"

selftest {
    # Desktop test against a fake oFono: qmake CONFIG+=selftest && make && dbus-run-session ./netzmesser-selftest
    TARGET = netzmesser-selftest
    QT -= gui
    CONFIG += console
    SOURCES += tests/selftest.cpp src/modemreset.cpp
    INCLUDEPATH += src
} else {
    QT += quick qml
    CONFIG += sailfishapp
    PKGCONFIG += keepalive # sailfishapp switches pkg-config on
    SOURCES += src/main.cpp

    service.files = harbour-netzmesser-protokoll.service
    service.path = /usr/lib/systemd/user
    INSTALLS += service

    desktopfile.files = harbour-netzmesser.desktop
    desktopfile.path = /usr/share/applications
    INSTALLS += desktopfile

    for(size, $$list(86x86 108x108 128x128 172x172)) {
        icon$${size}.files = icons/$${size}/harbour-netzmesser.png
        icon$${size}.path = /usr/share/icons/hicolor/$${size}/apps
        INSTALLS += icon$${size}
    }
}
