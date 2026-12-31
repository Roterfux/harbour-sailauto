#!/bin/sh
# Normally started by the app through harbour-sailauto-aoa.path/.service.
# Switch the phone's USB port to Android Open Accessory (AOA) mode, so a car
# (or OpenAuto over USB) talks Android Auto to SailAuto through
# /dev/usb_accessory. Needs root:  devel-su sh aoa-gadget.sh on|off|replug|status
#
# "on" stops usb-moded (it would undo the change on the next cable event),
# remembers the current gadget setup and presents the phone as
# 18d1:2d00 (Google accessory) with only the accessory function.
# "off" restores the old setup and starts usb-moded again.
# If anything goes wrong: "off", unplug/replug, or reboot.

set -e
G=${SAILAUTO_GADGET:-$(ls -d /sys/kernel/config/usb_gadget/*/ 2>/dev/null | head -1)}
G=${G%/}
# Root-only folder (no symlink games in /tmp). SAILAUTO_RUN/SAILAUTO_SELF only
# for tests off the phone.
RUN=${SAILAUTO_RUN:-/run/harbour-sailauto}
SELF=${SAILAUTO_SELF:-/usr/share/harbour-sailauto/aoa-gadget.sh}
UDCDIR=${SAILAUTO_UDCDIR:-/sys/class/udc}
mkdir -p "$RUN"
SAVE=$RUN/aoa.saved
find_gadget() { G=${SAILAUTO_GADGET:-$(ls -d /sys/kernel/config/usb_gadget/*/ 2>/dev/null | head -1)}; G=${G%/}; }
if [ -z "$G" ] && [ "$1" = autowatch ]; then
    # Early in boot the gadget may not exist yet: wait for it instead of
    # exiting (systemd would restart us every few seconds).
    echo "$(date +%T) warte auf USB-Gadget" >> "$RUN/autostart.log"
    while [ -z "$G" ]; do sleep 10; find_gadget; done
fi
[ -n "$G" ] || { echo "Kein configfs-USB-Gadget gefunden"; exit 1; }
CFG=$(ls -d "$G"/configs/*/ | head -1)
CFG=${CFG%/}
ACC=$(ls -d "$G"/functions/accessory.* 2>/dev/null | head -1)
UDC=$(ls "$UDCDIR" 2>/dev/null | head -1)
# The controller name, read when needed (it may be missing early in boot).
cur_udc() { ls "$UDCDIR" 2>/dev/null | head -1; }
# Re-attach the gadget like a cable re-plug; nothing if no controller is known
# (an empty write would leave USB detached).
reattach() {
    u=$(cur_udc)
    [ -n "$u" ] || return 1
    UDC=$u
    echo "" > "$G/UDC" 2>/dev/null || true
    sleep 0.5
    echo "$UDC" > "$G/UDC" 2>/dev/null || true
    chmod 666 /dev/usb_accessory 2>/dev/null || true
}

WATCHPID=$RUN/watch.pid
WATCHLOG=$RUN/watch.log

# Kernel events of the accessory device only (a "misc" device). Without the
# filter every CPU core going off and on around a suspend try (hundreds of
# events a minute with the screen off) wakes the shell loops below.
# stop_watch finds this process by the start of its command line.
kernel_events() { udevadm monitor --kernel --property --subsystem-match=misc 2>/dev/null; }

# Android reacts to the host's AOA "START" (kernel uevent ACCESSORY=START) by
# re-enumerating in accessory mode. Sailfish has nobody doing that, so a car
# that does the AOA handshake would wait forever. This loop does it.
watch_loop() {
    last=0
    echo "$(date +%T) Wächter läuft" >> "$WATCHLOG"
    kernel_events | while IFS= read -r line; do
        case "$line" in
        ACCESSORY=*)
            echo "$(date +%T) Kernel: $line" >> "$WATCHLOG"
            if [ "$line" = "ACCESSORY=START" ]; then
                now=$(date +%s)
                # At most once every 5 s, else a host could make us loop.
                if [ $((now - last)) -ge 5 ]; then
                    last=$now
                    echo "$(date +%T) START -> USB neu verbinden als 18d1:2d00" >> "$WATCHLOG"
                    sleep 0.3
                    reattach || echo "$(date +%T) kein USB-Controller gefunden" >> "$WATCHLOG"
                fi
            fi
            ;;
        esac
    done
}

start_watch() {
    stop_watch
    # The autostart watcher (if enabled) already handles START.
    systemctl is-active -q harbour-sailauto-autostart 2>/dev/null && return
    command -v udevadm > /dev/null || { echo "udevadm fehlt, kein Wächter" >> "$WATCHLOG"; return; }
    if command -v systemd-run > /dev/null; then
        # Own unit, so it survives the oneshot service that called us.
        systemd-run --unit=harbour-sailauto-aoa-watch --collect \
            /bin/sh /usr/share/harbour-sailauto/aoa-gadget.sh watchloop > /dev/null 2>&1 \
            || systemd-run --unit=harbour-sailauto-aoa-watch \
                /bin/sh /usr/share/harbour-sailauto/aoa-gadget.sh watchloop > /dev/null 2>&1 || true
    else
        (watch_loop) > /dev/null 2>&1 &
        echo $! > "$WATCHPID"
    fi
}

stop_watch() {
    systemctl stop harbour-sailauto-aoa-watch 2>/dev/null || true
    if [ -f "$WATCHPID" ]; then
        pkill -P "$(cat "$WATCHPID")" 2>/dev/null || true
        kill "$(cat "$WATCHPID")" 2>/dev/null || true
        rm -f "$WATCHPID"
    fi
    # Fallback for the non-systemd-run watcher; never hit the autostart one.
    systemctl is-active -q harbour-sailauto-autostart 2>/dev/null \
        || pkill -f "udevadm monitor --kernel --property" 2>/dev/null || true
}

is_on() {
    [ -f "$SAVE" ] && [ "$(cat "$G/idProduct" 2>/dev/null)" = "0x2d00" ] && [ -n "$(cat "$G/UDC" 2>/dev/null)" ]
}

# --- Autostart -------------------------------------------------------------
# Runs as root service harbour-sailauto-autostart (switched on in the app).
# Triggers: (1) the car asks for Android Auto over USB (kernel uevent
# ACCESSORY=START, also in normal USB mode), (2) the phone connects to a known
# car over Bluetooth (addresses the app saved in .../harbour-sailauto/cars).
# Then: accessory mode on, start SailAuto for the user. When the car is gone
# (USB not configured for 60 s and no car Bluetooth): back to normal USB.
#
# Event driven, so it costs nothing while no car is there: kernel uevents
# (udevadm monitor, accessory device only) and bluez "Connected" changes
# (dbus-monitor) are the only inputs. A 5 s tick runs only while accessory mode is on (60 s "car gone"
# countdown). The car list is read once and again when the cars file changes.
AUTOLOG=$RUN/autostart.log
AUTOUSER=${SAILAUTO_USERFILE:-/var/lib/harbour-sailauto/user}
EVFIFO=$RUN/events
USERSTAMP=$RUN/user.stamp
CARSTAMP=$RUN/cars.stamp
BTMATCH="type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.bluez.Device1'"

alog() { echo "$(date +%T) $*" >> "$AUTOLOG"; }

auto_user() { [ -f "$AUTOUSER" ] && head -c 64 "$AUTOUSER" | tr -cd 'a-zA-Z0-9_.-'; }

# True if file $1 changed (mtime or existence) since remember_file $1 $2.
# Shell builtins only: no process per check.
file_changed() {
    if [ -e "$1" ]; then
        [ -e "$2" ] || return 0
        [ "$1" -nt "$2" ] || [ "$1" -ot "$2" ]
    else
        [ -e "$2" ]
    fi
}
remember_file() { if [ -e "$1" ]; then touch -r "$1" "$2"; else rm -f "$2"; fi; }

# Car list: car_macs "AA:BB:.. ..", car_devs "dev_AA_BB_.. .." (bluez names).
cars_file=/nonexistent; cars_loaded=0; car_macs=""; car_devs=""
reload_cars() {
    if [ "$cars_loaded" = 0 ] || file_changed "$AUTOUSER" "$USERSTAMP"; then
        remember_file "$AUTOUSER" "$USERSTAMP"
        u=$(auto_user)
        if [ -n "$u" ]; then
            cars_file=${SAILAUTO_CARS:-"$(eval echo "~$u")/.local/share/org.roterfux/harbour-sailauto/cars"}
        else
            cars_file=/nonexistent
        fi
        cars_loaded=0
    fi
    [ "$cars_loaded" = 1 ] && ! file_changed "$cars_file" "$CARSTAMP" && return 0
    remember_file "$cars_file" "$CARSTAMP"
    cars_loaded=1
    car_macs=""; car_devs=""; n=0
    if [ -f "$cars_file" ]; then
        while IFS= read -r m || [ -n "$m" ]; do
            case "$m" in
            [0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]) ;;
            *) continue ;;
            esac
            [ "$n" -lt 8 ] || break
            n=$((n + 1))
            car_macs="${car_macs:+$car_macs }$m"
            o=$IFS; IFS=:; set -- $m; IFS=$o
            car_devs="${car_devs:+$car_devs }dev_${1}_${2}_${3}_${4}_${5}_${6}"
        done < "$cars_file"
    fi
    alog "Autos: ${car_macs:-keine}"
}

car_bt_connected() {
    for dev in $car_devs; do
        for hci in hci0 hci1; do
            [ -e "/sys/class/bluetooth/$hci" ] || continue
            case "$(dbus-send --system --print-reply --dest=org.bluez "/org/bluez/$hci/$dev" \
                org.freedesktop.DBus.Properties.Get string:org.bluez.Device1 string:Connected 2>/dev/null)" in
            *"boolean true"*) return 0 ;;
            esac
        done
    done
    return 1
}

launch_app() {
    u=$(auto_user)
    [ -n "$u" ] || { alog "kein Benutzer bekannt, App nicht gestartet"; return; }
    uid=$(id -u "$u" 2>/dev/null) || { alog "Benutzer $u unbekannt"; return; }
    date +%s > "$RUN/car"     # a running app reacts to this
    env="XDG_RUNTIME_DIR=/run/user/$uid DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/dbus/user_bus_socket"
    if command -v runuser > /dev/null; then
        runuser -u "$u" -- env $env systemctl --user start harbour-sailauto-auto.service >> "$AUTOLOG" 2>&1 3>&-
    else
        su "$u" -s /bin/sh -c "env $env systemctl --user start harbour-sailauto-auto.service" >> "$AUTOLOG" 2>&1 3>&-
    fi && alog "App gestartet (Benutzer $u)" || alog "App-Start fehlgeschlagen"
}

car_found() {
    now=$(date +%s)
    [ $((now - ${last_car:-0})) -ge 20 ] || return 0
    last_car=$now
    alog "Auto erkannt ($1)"
    if ! is_on; then
        sh "$SELF" on > "$RUN/last.log" 2>&1 3>&- \
            && echo on > "$RUN/state" || echo error > "$RUN/state"
        auto_on=1
        absent=0
    fi
    launch_app
}

bt_check() {
    if car_bt_connected; then
        [ "$bt" = 1 ] || { bt=1; car_found "Bluetooth"; }
    else
        [ "$bt" = 1 ] && alog "Auto-Bluetooth getrennt"
        bt=0
    fi
}

# Only while accessory mode is on: 60 s countdown once the car is gone.
auto_tick() {
    reload_cars
    bt_check          # also catches a car saved while it was already connected
    if [ "$auto_on" = 1 ]; then
        if ! is_on; then auto_on=0; return; fi       # switched off by the app
        st=$(cat "$UDCDIR/$(cur_udc)/state" 2>/dev/null)
        if [ "$st" = configured ] || [ "$bt" = 1 ]; then absent=0; else absent=$((absent + 5)); fi
        if [ "$absent" -ge 60 ]; then
            alog "Auto weg (USB \"$st\", kein Bluetooth) -> USB normal"
            sh "$SELF" off > "$RUN/last.log" 2>&1 3>&-
            echo off > "$RUN/state"
            auto_on=0
        fi
    fi
}

# The 5 s tick runs only while auto_on=1; otherwise nothing wakes us.
tickpid=""
tick_sync() {
    if [ "$auto_on" = 1 ]; then
        [ -n "$tickpid" ] && return 0
        ( while sleep 5; do echo TICK; done ) >&3 &
        tickpid=$!
        alog "Auto-Modus: Prüfung alle 5 s"
    elif [ -n "$tickpid" ]; then
        kill "$tickpid" 2>/dev/null
        tickpid=""
        alog "Auto-Modus aus: wartet nur noch auf Ereignisse"
    fi
}

auto_watch() {
    set +e   # long-running loop: a failed probe must not end it
    mkdir -p "$RUN"
    # One FIFO collects all events; held open read-write on fd 3 (never EOF),
    # then unlinked so nobody else can write to it.
    rm -f "$EVFIFO"
    mkfifo -m 600 "$EVFIFO" || { alog "mkfifo fehlgeschlagen"; exit 1; }
    exec 3<> "$EVFIFO"
    rm -f "$EVFIFO" "$USERSTAMP" "$CARSTAMP"
    reload_cars
    alog "Autostart-Wächter läuft (ereignisgesteuert)"
    # Producers restart themselves if they die (e.g. dbus or udev restart),
    # waiting longer each time so a tool that keeps failing cannot poll us.
    ( d=5; while :; do kernel_events; sleep $d
        [ $d -lt 600 ] && d=$((d * 2)); done ) >&3 &
    if command -v dbus-monitor > /dev/null; then
        ( d=5; while :; do dbus-monitor --system "$BTMATCH" 2>/dev/null; sleep $d
            [ $d -lt 600 ] && d=$((d * 2)); done ) >&3 &
    else
        alog "dbus-monitor fehlt: Bluetooth nur im Auto-Modus geprüft"
    fi
    is_on && auto_on=1 || auto_on=0
    absent=0; bt=0; last=0; last_car=0; sigdev=""
    bt_check          # a car may already be connected
    tick_sync
    while IFS= read -r line; do
        case "$line" in
        TICK) auto_tick ;;
        signal*member=PropertiesChanged*)
            # dbus-monitor header: ... path=/org/bluez/hci0/dev_AA_..; interface=...
            sigdev=${line#*path=}; sigdev=${sigdev%%;*}; sigdev=${sigdev##*/} ;;
        *'string "Connected"'*)
            reload_cars
            case " $car_devs " in
            *" $sigdev "*) bt_check ;;
            esac
            ;;
        ACCESSORY=START)
            alog "Kernel: ACCESSORY=START"
            if is_on; then
                now=$(date +%s)
                if [ $((now - last)) -ge 5 ]; then
                    last=$now
                    alog "START -> USB neu verbinden als 18d1:2d00"
                    sleep 0.3
                    reattach || alog "kein USB-Controller gefunden"
                fi
                [ "$auto_on" = 1 ] || launch_app
            else
                car_found "USB"
            fi
            ;;
        ACCESSORY=*) alog "Kernel: $line" ;;
        *) continue ;;
        esac
        tick_sync
    done <&3
}

# Put back the setup saved by "on" and start usb-moded again.
restore_saved() {
    set +e
    u=$(cur_udc)
    echo "" > "$G/UDC" 2>/dev/null
    for f in "$CFG"/*; do [ -L "$f" ] && rm -f "$f"; done
    if [ -f "$SAVE" ]; then
        while IFS= read -r line; do
            case "$line" in
            VID=*) echo "${line#VID=}" > "$G/idVendor" ;;
            PID=*) echo "${line#PID=}" > "$G/idProduct" ;;
            LINK=*) l=${line#LINK=}; ln -s "${l#*:}" "$CFG/${l%%:*}" ;;
            esac
        done < "$SAVE"
        rm -f "$SAVE"
    fi
    [ -n "$u" ] && echo "$u" > "$G/UDC" 2>/dev/null
    systemctl start usb-moded 2>/dev/null
    return 0
}

# "on" failed half way: do not leave USB detached with usb-moded stopped.
on_failed() {
    echo "AOA-Umschaltung fehlgeschlagen, stelle USB wieder her"
    restore_saved
}

status() {
    echo "gadget:  $G"
    echo "config:  $CFG"
    echo "udc:     $(cat "$G/UDC" 2>/dev/null) (verfügbar: $UDC)"
    echo "ids:     $(cat "$G/idVendor"):$(cat "$G/idProduct")"
    echo "aktiv:   $(ls "$CFG" | grep -v -e MaxPower -e bmAttributes -e strings | tr '\n' ' ')"
    for f in "$CFG"/*; do [ -L "$f" ] && echo "  $(basename "$f") -> $(basename "$(readlink "$f")")"; done
    echo "device:  $(ls -l /dev/usb_accessory 2>&1)"
    echo "usb-moded: $(systemctl is-active usb-moded 2>/dev/null)"
    echo "wächter: $(systemctl is-active harbour-sailauto-aoa-watch 2>/dev/null)"
    echo "autostart: $(systemctl is-active harbour-sailauto-autostart 2>/dev/null) (Benutzer: $(auto_user))"
    [ -f "$AUTOLOG" ] && tail -5 "$AUTOLOG"
    [ -f "$WATCHLOG" ] && tail -5 "$WATCHLOG"
}

case "$1" in
on)
    [ -n "$ACC" ] || { echo "Keine accessory-Funktion im Gadget"; exit 1; }
    if is_on; then
        # Already accessory mode (e.g. switched by the autostart watcher):
        # do not re-enumerate, the car may be talking to us right now.
        chmod 666 /dev/usb_accessory 2>/dev/null || true
        echo "AOA ist schon an."
        exit 0
    fi
    UDC=$(cur_udc)
    [ -n "$UDC" ] || { echo "Kein USB-Controller gefunden"; exit 1; }
    if [ ! -f "$SAVE" ]; then
        {
            echo "VID=$(cat "$G/idVendor")"
            echo "PID=$(cat "$G/idProduct")"
            for f in "$CFG"/*; do [ -L "$f" ] && echo "LINK=$(basename "$f"):$(readlink "$f")"; done
        } > "$SAVE"
    fi
    trap on_failed EXIT
    systemctl stop usb-moded 2>/dev/null || true
    echo "" > "$G/UDC" 2>/dev/null || true
    for f in "$CFG"/*; do [ -L "$f" ] && rm "$f"; done
    echo 0x18d1 > "$G/idVendor"
    echo 0x2d00 > "$G/idProduct"
    ln -s "$ACC" "$CFG/f1"
    echo "$UDC" > "$G/UDC"
    trap - EXIT
    # Let the (sandboxed, non-root) app open the accessory device.
    for i in 1 2 3 4 5; do [ -e /dev/usb_accessory ] && break; sleep 1; done
    chmod 666 /dev/usb_accessory 2>/dev/null || true
    : > "$WATCHLOG"
    start_watch
    echo "AOA an. Jetzt in SailAuto den USB-Schalter einschalten."
    status
    ;;
off)
    stop_watch
    if [ ! -f "$SAVE" ]; then
        # Nothing to restore: AOA was not switched on by us. Leave USB alone.
        systemctl start usb-moded 2>/dev/null || true
        echo "AOA war nicht an."
        status
        exit 0
    fi
    restore_saved
    set -e
    echo "AOA aus, USB wie vorher."
    status
    ;;
replug)
    # Like pulling and re-inserting the cable: the car sees a fresh device and
    # starts Android Auto again (it stays silent on a reused connection).
    [ -f "$SAVE" ] || { echo "AOA ist nicht an"; exit 1; }
    UDC=$(cur_udc)
    [ -n "$UDC" ] || { echo "Kein USB-Controller gefunden"; exit 1; }
    echo "" > "$G/UDC" 2>/dev/null || true
    sleep 1
    echo "$UDC" > "$G/UDC"
    for i in 1 2 3 4 5; do [ -e /dev/usb_accessory ] && break; sleep 1; done
    chmod 666 /dev/usb_accessory 2>/dev/null || true
    echo "$(date +%T) App: USB neu verbunden" >> "$WATCHLOG"
    echo "USB neu verbunden."
    ;;
status|"")
    status
    ;;
watchloop)
    watch_loop
    ;;
autowatch)
    auto_watch
    ;;
*)
    echo "Aufruf: $0 on|off|replug|status"
    exit 1
    ;;
esac
