#!/bin/sh
# Optic OS: enable (or just probe) nexmon monitor mode on the CardputerZero's built-in Wi-Fi, so
# Zero Net Mon's air scan can listen on 2.4 GHz with the onboard radio while a USB dongle takes
# 5 GHz. It is verify-first: it writes the marker that turns the feature on (/etc/optic/nexmon-monitor)
# ONLY after it has actually captured frames in monitor mode. Run it ON the CardputerZero.
#
#   optic-nexmon-setup.sh probe     report the chip, kernel and whether monitor mode works now
#   optic-nexmon-setup.sh enable    verify monitor capture, then write the marker (needs a wired link)
#   optic-nexmon-setup.sh disable   remove the marker (Zero Net Mon goes back to dongle-only)
set -eu
MARK=/etc/optic/nexmon-monitor
cmd=${1:-probe}

chip() {
    for f in /sys/class/net/wlan0/device/device /proc/device-tree/soc/*wifi*/compatible; do
        [ -e "$f" ] && printf '%s: %s\n' "$f" "$(tr -d '\0' < "$f" 2>/dev/null)"
    done
    dmesg 2>/dev/null | grep -i -E 'brcmfmac.*(43|cyw)|Firmware.*version' | tail -3 || true
    ls /lib/firmware/brcm/ 2>/dev/null | grep -i -E '43436|43438|43430|cyw' || true
}

monitor_works() {   # add a monitor vif, hop two channels, count frames; 0 = frames seen
    iw dev optmon0 del 2>/dev/null || true
    iw phy "$(cat /sys/class/net/wlan0/phy80211/name)" interface add optmon0 type monitor 2>/dev/null || return 1
    ip link set optmon0 up 2>/dev/null || { iw dev optmon0 del 2>/dev/null; return 1; }
    n=0
    for ch in 1 6 11; do
        iw dev optmon0 set channel "$ch" 2>/dev/null || true
        c=$(timeout 3 tcpdump -i optmon0 -c 5 -nn 2>/dev/null | wc -l || echo 0)
        n=$((n + c))
    done
    iw dev optmon0 del 2>/dev/null || true
    [ "$n" -gt 0 ]
}

case "$cmd" in
  probe)
    echo "== chip / firmware"; chip
    echo "== monitor test"
    if command -v iw >/dev/null && command -v tcpdump >/dev/null; then
        if monitor_works; then echo "monitor mode WORKS (frames captured)"; else echo "monitor mode did NOT capture (nexmon firmware likely needed)"; fi
    else echo "need: iw, tcpdump"; fi
    echo "== marker"; [ -e "$MARK" ] && echo "present: onboard 2.4 GHz source ON" || echo "absent: dongle-only"
    ;;
  enable)
    [ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
    # losing Wi-Fi during a scan must not cut the device off
    up=0; for n in /sys/class/net/*; do b=$(basename "$n"); [ "$b" = lo ] && continue; [ -e "$n/phy80211" ] && continue; [ -e "$n/device" ] || continue; [ "$(cat "$n/carrier" 2>/dev/null)" = 1 ] && up=1; done
    [ "$up" = 1 ] || { echo "refusing: no wired link up. Monitor mode drops the built-in Wi-Fi, so connect Ethernet first."; exit 2; }
    monitor_works || { echo "refusing: monitor mode captured nothing. Flash nexmon firmware for this chip first; not enabling."; exit 3; }
    mkdir -p "$(dirname "$MARK")"; : > "$MARK"
    echo "enabled: Zero Net Mon will use the built-in radio on 2.4 GHz (dongle on 5 GHz)."
    ;;
  disable)
    [ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
    rm -f "$MARK"; echo "disabled: Zero Net Mon back to dongle-only."
    ;;
  *) echo "usage: $0 probe|enable|disable"; exit 2 ;;
esac
