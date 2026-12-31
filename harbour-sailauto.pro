TARGET = harbour-sailauto
QT += network quick qml dbus svg sql positioning concurrent
CONFIG += c++14 link_pkgconfig

include(third_party/openh264/openh264.pri)

# App version comes from the RPM spec, so there is one place to change it.
APP_VERSION = $$system(sed -n \'s/^Version:[[:space:]]*//p\' $$PWD/rpm/harbour-sailauto.spec)
isEmpty(APP_VERSION): APP_VERSION = dev
DEFINES += APP_VERSION=\\\"$$APP_VERSION\\\"
LIBS += -ldl
PKGCONFIG += openssl gstreamer-1.0 gstreamer-app-1.0 gstreamer-pbutils-1.0 libpulse dbus-1 zlib
# Caller name/photo from the address book (Sailfish: qtcontacts-sqlite)
packagesExist(Qt5Contacts) {
    QT += contacts
    DEFINES += HAVE_QTCONTACTS
}

desktop {
    # Headless test build:  qmake CONFIG+=desktop && make
    QT -= quick qml
    DEFINES += SAILAUTO_DESKTOP
    # The phone has Qt 5.6: keep the old API, no deprecation noise on newer Qt
    QMAKE_CXXFLAGS += -Wno-deprecated-declarations
} else {
    CONFIG += sailfishapp
    HEADERS += src/ui/mdiprovider.h
    desktopfile.files = harbour-sailauto.desktop
    desktopfile.path = /usr/share/applications
    INSTALLS += desktopfile

    icon86.files = icons/86x86/harbour-sailauto.png
    icon86.path = /usr/share/icons/hicolor/86x86/apps
    icon108.files = icons/108x108/harbour-sailauto.png
    icon108.path = /usr/share/icons/hicolor/108x108/apps
    icon128.files = icons/128x128/harbour-sailauto.png
    icon128.path = /usr/share/icons/hicolor/128x128/apps
    icon172.files = icons/172x172/harbour-sailauto.png
    icon172.path = /usr/share/icons/hicolor/172x172/apps
    INSTALLS += icon86 icon108 icon128 icon172

    # Root helper for USB (Android Open Accessory). The app triggers it
    # through a systemd path unit; manual use: devel-su sh aoa-gadget.sh on
    aoascript.files = tools/aoa-gadget.sh tools/aoa-request.sh
    aoascript.path = /usr/share/harbour-sailauto
    aoaunits.files = system/harbour-sailauto-aoa.path system/harbour-sailauto-aoa.service \
        system/harbour-sailauto-autostart.service
    aoaunits.path = /usr/lib/systemd/system
    # Started by the autostart watcher inside the user's session.
    userunit.files = system/user/harbour-sailauto-auto.service
    userunit.path = /usr/lib/systemd/user
    aoatmp.files = system/harbour-sailauto.tmpfiles
    aoatmp.path = /usr/lib/tmpfiles.d
    INSTALLS += aoascript aoaunits aoatmp userunit
}

HEADERS += \
    src/diag/watchdog.h \
    src/media/radioart.h \
    src/media/radionow.h \
    src/games/minigames.h \
    src/trips/triplog.h \
    src/car/exlap.h \
    src/car/obd.h \
    src/video/themes.h \
    src/nav/fuelprices.h \
    src/nav/speedcams.h \
    src/car/carwatch.h \
    src/trips/fuellog.h \
    src/phone/speaker.h \
    src/phone/smssender.h \
    src/media/piped.h \
    src/media/videoplayer.h \
    src/media/ytdlp.h \
    src/ui/mdi.h \
    src/video/droidmediaenc.h \
    src/net/services.h \
    src/net/dbusasync.h \
    src/net/selftest.h \
    src/nav/speedlimit.h \
    src/nav/traffic.h \
    src/media/tunebridge.h \
    src/nav/vectortile.h \
    src/nav/vectormap.h \
    src/aap/protobuf.h \
    src/aap/protocol.h \
    src/aap/cryptor.h \
    src/aap/session.h \
    src/aap/usbaccessory.h \
    src/aap/trace.h \
    src/video/carscreen.h \
    src/video/carscreen_p.h \
    src/video/h264encoder.h \
    src/video/pcmh264.h \
    src/video/openh264enc.h \
    src/audio/arrival.h \
    src/audio/audiotest.h \
    src/audio/audiorouter.h \
    src/media/mprisclient.h \
    src/media/ownplayer.h \
    src/media/appsources.h \
    src/phone/phonestatus.h \
    src/phone/notificationwatcher.h \
    src/phone/callmonitor.h \
    src/phone/phonebook.h \
    src/apps/appcatalog.h \
    src/nav/puremaps.h \
    src/nav/mapview.h \
    src/nav/festive.h \
    src/nav/vehicles.h \
    src/nav/geosearch.h \
    src/nav/navigator.h \
    src/weather/weather.h \
    src/controller.h

SOURCES += \
    src/diag/watchdog.cpp \
    src/media/radioart.cpp \
    src/media/radionow.cpp \
    src/games/minigames.cpp \
    src/trips/triplog.cpp \
    src/car/exlap.cpp \
    src/car/obd.cpp \
    src/video/themes.cpp \
    src/nav/fuelprices.cpp \
    src/nav/speedcams.cpp \
    src/car/carwatch.cpp \
    src/trips/fuellog.cpp \
    src/phone/speaker.cpp \
    src/phone/smssender.cpp \
    src/media/piped.cpp \
    src/media/videoplayer.cpp \
    src/media/ytdlp.cpp \
    src/ui/mdi.cpp \
    src/video/droidmediaenc.cpp \
    src/net/services.cpp \
    src/net/selftest.cpp \
    src/nav/speedlimit.cpp \
    src/nav/traffic.cpp \
    src/media/tunebridge.cpp \
    src/nav/vectortile.cpp \
    src/nav/vectormap.cpp \
    src/main.cpp \
    src/aap/cryptor.cpp \
    src/aap/session.cpp \
    src/aap/usbaccessory.cpp \
    src/aap/trace.cpp \
    src/video/carscreen.cpp \
    src/video/carscreen_music.cpp \
    src/video/carscreen_radio.cpp \
    src/video/carscreen_weather.cpp \
    src/video/carscreen_phone.cpp \
    src/video/carscreen_nav.cpp \
    src/video/carscreen_notes.cpp \
    src/video/carscreen_video.cpp \
    src/video/h264encoder.cpp \
    src/video/pcmh264.cpp \
    src/video/openh264enc.cpp \
    src/audio/arrival.cpp \
    src/audio/audiotest.cpp \
    src/audio/audiorouter.cpp \
    src/media/mprisclient.cpp \
    src/media/ownplayer.cpp \
    src/media/appsources.cpp \
    src/phone/phonestatus.cpp \
    src/phone/notificationwatcher.cpp \
    src/phone/callmonitor.cpp \
    src/phone/phonebook.cpp \
    src/apps/appcatalog.cpp \
    src/nav/puremaps.cpp \
    src/nav/mapview.cpp \
    src/nav/mapview_places.cpp \
    src/nav/festive.cpp \
    src/nav/vehicles.cpp \
    src/nav/geosearch.cpp \
    src/nav/navigator.cpp \
    src/weather/weather.cpp \
    src/controller.cpp \
    src/controller_music.cpp \
    src/controller_radio.cpp \
    src/controller_video.cpp \
    src/controller_nav.cpp \
    src/controller_phone.cpp \
    src/controller_usb.cpp

DISTFILES += \
    harbour-sailauto.desktop \
    qml/harbour-sailauto.qml \
    qml/pages/MainPage.qml \
    qml/pages/LogPage.qml \
    qml/pages/AppsPage.qml \
    qml/pages/DestinationsPage.qml \
    qml/cover/CoverPage.qml \
    qml/pages/TripsPage.qml \
    qml/pages/ServicesPage.qml \
    qml/pages/StatsPage.qml \
    qml/components/MiniChart.qml \
    qml/pages/LogHistoryPage.qml \
    qml/pages/LogFilePage.qml \
    qml/components/IconSwitch.qml \
    qml/components/IconSection.qml \
    qml/components/IconHeader.qml \
    rpm/harbour-sailauto.spec \
    tools/hu_sim.py \
    tools/aoa-gadget.sh \
    tools/aap_trace.py

# Memory and undefined-behaviour checks:  qmake CONFIG+=desktop CONFIG+=asan
# (shift-base: openh264 shifts negative numbers all over, harmless on every compiler we use)
asan {
    QMAKE_CXXFLAGS += -fsanitize=address,undefined -fno-sanitize=shift-base -fno-omit-frame-pointer -g1
    QMAKE_CFLAGS += -fsanitize=address,undefined -fno-sanitize=shift-base -fno-omit-frame-pointer -g1
    QMAKE_LFLAGS += -fsanitize=address,undefined
}

# Self-test of the network services (CI runs it before the RPM build):
#   qmake CONFIG+=desktop CONFIG+=selftest && make && ./sailauto-selftest
selftest {
    TARGET = sailauto-selftest
    SOURCES -= src/main.cpp
    SOURCES += tests/selftest.cpp tests/fakecodec.cpp
    PKGCONFIG += gstreamer-video-1.0
    DEFINES += SAILAUTO_TESTS=\\\"$$PWD/tests\\\"
    INCLUDEPATH += $$PWD/src
}
