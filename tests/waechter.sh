#!/bin/sh
# Test of the USB/Bluetooth watcher (tools/aoa-gadget.sh) off the phone:
#   sh tests/waechter.sh [shell]      (default shell: sh; SCRIPT=other script)
# Everything the script calls is faked, nothing on this computer is touched.
# "sleep" is shortened, so the 60 s "car gone" countdown takes about a second.
SH=${1:-sh}
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d); bad=0
trap 'for p in $(cat "$T/groups" 2>/dev/null); do kill -- "-$p" 2>/dev/null; done; rm -rf "$T"' EXIT
# A made-up Bluetooth adapter instead of this computer's
mkdir -p "$T/bluetooth/hci0"
tr -d '\r' < "${SCRIPT:-$SRC/tools/aoa-gadget.sh}" | sed "s|/sys/class/bluetooth|$T/bluetooth|" > "$T/aoa.sh"
mkdir "$T/bin"
REAL_SLEEP=$(command -v sleep); export REAL_SLEEP T
fake() { { echo "#!/bin/sh"; cat; } > "$T/bin/$1"; chmod 755 "$T/bin/$1"; }
# Like the real one: without the filter the shell gets every kernel event.
fake udevadm <<'E'
echo "udevadm $*" >> "$RUNDIR/udevadm.args"
ev() { printf 'KERNEL[1.0] change   %s (%s)\nACTION=change\nDEVPATH=%s\nSUBSYSTEM=%s\n' "$1" "$2" "$1" "$2"; [ -n "$3" ] && echo "$3"; echo; }
case " $* " in
*" --subsystem-match=misc "*) ;;
*) i=0; while [ $i -lt 200 ]; do ev /devices/system/cpu/cpu$((i % 8)) cpu; i=$((i + 1)); done; echo flood >> "$RUNDIR/flood" ;;
esac
while :; do
    if [ -e "$RUNDIR/start" ]; then rm "$RUNDIR/start"; ev /devices/virtual/misc/usb_accessory misc ACCESSORY=START; fi
    "$REAL_SLEEP" 0.05
done
E
fake dbus-monitor <<'E'
while :; do
    if [ -e "$RUNDIR/btstart" ]; then
        rm "$RUNDIR/btstart"
        echo "signal time=1 sender=:1.5 -> destination=(null destination) serial=9 path=/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF; interface=org.freedesktop.DBus.Properties; member=PropertiesChanged"
        echo '         string "Connected"'
    fi
    "$REAL_SLEEP" 0.05
done
E
fake dbus-send <<'E'
[ -e "$RUNDIR/btcar" ] && echo "   variant       boolean true" || echo "   variant       boolean false"
E
fake sleep <<'E'
exec "$REAL_SLEEP" 0.05
E
# The autostart service counts as running only in the autowatch tests.
fake systemctl <<'E'
echo "systemctl $*" >> "$RUNDIR/calls"
case "$*" in "is-active"*autostart*) [ -e "$RUNDIR/isauto" ]; exit ;; esac
E
for c in runuser su pkill systemd-run; do echo "echo \"$c \$*\" >> \"\$RUNDIR/calls\"" | fake $c; done

setup() { # $1 = name
    R=$T/$1; RUNDIR=$R; export RUNDIR
    mkdir -p "$R/g/configs/c.1" "$R/g/functions/accessory.gs2" "$R/g/functions/mtp.0" "$R/udc/usb.0"
    echo 0x0fce > "$R/g/idVendor"; echo 0x0a07 > "$R/g/idProduct"; echo usb.0 > "$R/g/UDC"
    echo configured > "$R/udc/usb.0/state"
    ln -s "$R/g/functions/mtp.0" "$R/g/configs/c.1/f1"
    id -un > "$R/user"; echo AA:BB:CC:DD:EE:FF > "$R/cars"; : > "$R/calls"
}
script() {
    env PATH="$T/bin:$PATH" SAILAUTO_GADGET="$R/g" SAILAUTO_RUN="$R/run" SAILAUTO_SELF="$T/aoa.sh" \
        SAILAUTO_UDCDIR="$R/udc" SAILAUTO_USERFILE="$R/user" SAILAUTO_CARS="$R/cars" "$@"
}
# Its own process group, noted by itself ($! is only the subshell around it), so that nothing stays behind.
run() { script setsid sh -c 'echo $$ >> "$0"; exec "$@"' "$T/groups" "$SH" "$T/aoa.sh" "$1" > "$R/out" 2>&1 & }
wait_for() { # $1 = text, $2 = file: up to 10 s
    i=0; while [ $i -lt 100 ]; do grep -q -- "$1" "$2" 2>/dev/null && return 0; i=$((i + 1)); "$REAL_SLEEP" 0.1; done; return 1
}
ok() { if [ "$1" = 0 ]; then echo "OK      $2"; else echo "FEHLER  $2"; bad=1; fi; }
check() { d=$1; shift; "$@"; ok $? "$d"; }
no_flood() { [ -s "$R/udevadm.args" ] && [ ! -e "$R/flood" ]; }

# 1. Watcher started by the app (accessory mode on)
setup wl; run watchloop
wait_for "udevadm" "$R/udevadm.args"; touch "$R/start"
check "watchloop: START kommt an" wait_for "Kernel: ACCESSORY=START" "$R/run/watch.log"
check "watchloop: USB neu verbunden" wait_for "neu verbinden" "$R/run/watch.log"
check "watchloop: keine fremden Meldungen" no_flood

# 2. Autostart: the car asks over USB, later it is gone
setup usb; touch "$R/isauto"; run autowatch
wait_for "udevadm" "$R/udevadm.args"; "$REAL_SLEEP" 0.3
check "autowatch: ohne Auto kein 5-s-Takt" sh -c '! grep -q "alle 5 s" "$RUNDIR/run/autostart.log"'
touch "$R/start"
check "autowatch: START kommt an" wait_for "Auto erkannt (USB)" "$R/run/autostart.log"
check "autowatch: App gestartet" wait_for "App gestartet" "$R/run/autostart.log"
check "autowatch: Zubehör-Modus an" grep -q 0x2d00 "$R/g/idProduct"
check "autowatch: Takt läuft im Auto-Modus" wait_for "alle 5 s" "$R/run/autostart.log"
echo "not attached" > "$R/udc/usb.0/state"
check "autowatch: Auto weg, Takt aus" wait_for "wartet nur noch" "$R/run/autostart.log"
check "autowatch: USB wie vorher" grep -q 0x0a07 "$R/g/idProduct"
check "autowatch: keine fremden Meldungen" no_flood

# 3. Autostart: the car connects over Bluetooth
setup bt; touch "$R/isauto"; run autowatch
wait_for "läuft" "$R/run/autostart.log"; touch "$R/btcar" "$R/btstart"
check "autowatch: Bluetooth-Auto erkannt" wait_for "Auto erkannt (Bluetooth)" "$R/run/autostart.log"
check "autowatch: App gestartet (Bluetooth)" wait_for "App gestartet" "$R/run/autostart.log"

# 4. "off" still finds the watcher by its command line
setup stop; script "$SH" "$T/aoa.sh" off > /dev/null 2>&1
pat=$(sed -n 's/^pkill -f //p' "$R/calls" | head -1)
check "stop_watch: pkill-Muster passt auf udevadm" sh -c '[ -n "$1" ] && grep -q -- "$1" "$2"' - "$pat" "$T/wl/udevadm.args"

[ $bad = 0 ] && echo "Wächter ($SH): alles OK" || { echo "Wächter ($SH): FEHLER"; tail -n 20 "$T"/*/run/*.log; }
exit $bad
