TEMPLATE = app
TARGET = harbour-netzmesser-modemneustart
QT = core dbus
CONFIG += c++14
HEADERS += ../src/modemreset.h ../src/dbusfragen.h
SOURCES += main.cpp ../src/modemreset.cpp ../src/dbusfragen.cpp
target.path = /usr/libexec
INSTALLS += target
