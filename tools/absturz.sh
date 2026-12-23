#!/bin/sh
# Turns the addresses of a crash or hang from the log into function names and source lines.
#   tools/absturz.sh harbour-sailauto-<version>.aarch64.debug.xz < log
# The .debug.xz lies next to the RPM of the same release; another build gives wrong names.
# Needs a binutils that knows aarch64 (binutils-aarch64-linux-gnu or llvm).
set -e
[ -f "$1" ] || { echo "usage: $0 <debug.xz|binary> < log" >&2; exit 1; }
for t in "$ADDR2LINE" aarch64-linux-gnu-addr2line llvm-addr2line addr2line; do
    [ -n "$t" ] && command -v "$t" >/dev/null && break
done
bin=$1
case $1 in *.xz) bin=$(mktemp); trap 'rm -f "$bin"' EXIT; xz -dc "$1" > "$bin" ;; esac
tr ' ' '\n' | grep '+0x' | while IFS= read -r a; do
    case $a in
    harbour-sailauto+0x*|sailauto-selftest+0x*)
        printf '%s  %s\n' "$a" "$("$t" -Cfpe "$bin" "${a##*+}")" ;;
    *) printf '%s\n' "$a" ;;
    esac
done
