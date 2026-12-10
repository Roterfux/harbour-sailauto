TARGET = harbour-gcal
CONFIG += sailfishapp_qml

DISTFILES += \
    qml/harbour-gcal.qml \
    qml/js/Google.js \
    qml/js/Store.js \
    qml/pages/*.qml \
    qml/cover/CoverPage.qml \
    rpm/harbour-gcal.spec \
    harbour-gcal.desktop

desktop.files = harbour-gcal.desktop
desktop.path = /usr/share/applications
INSTALLS += desktop

icons86.files = icons/86x86/harbour-gcal.png
icons86.path = /usr/share/icons/hicolor/86x86/apps
icons108.files = icons/108x108/harbour-gcal.png
icons108.path = /usr/share/icons/hicolor/108x108/apps
icons128.files = icons/128x128/harbour-gcal.png
icons128.path = /usr/share/icons/hicolor/128x128/apps
icons172.files = icons/172x172/harbour-gcal.png
icons172.path = /usr/share/icons/hicolor/172x172/apps
INSTALLS += icons86 icons108 icons128 icons172
