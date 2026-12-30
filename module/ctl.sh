#!/system/bin/sh
# Settings of XRE Better Passthrough, as key=value lines. Used by the app; can be run by hand as root.
#   ctl.sh status | mode <0|1|2> | night <0|1> | gain <20..400> | reset
# mode: 0 stock, 1 infrared, 2 colour with infrared depth. Changes apply within half a second, without a restart.
MODDIR=${0%/*}
. "$MODDIR/common.sh"
P=persist.passthrough.xrebp
num() { case "$1" in ''|*[!0-9]*) echo "bad argument" >&2; exit 2;; esac; [ "$1" -ge "$2" ] && [ "$1" -le "$3" ] || { echo "out of range" >&2; exit 2; }; }
get() { v=$(getprop "$1"); echo "${v:-$2}"; }
case "$1" in
  mode) num "$2" 0 2; setprop $P.mode "$2" ;;
  night) num "$2" 0 1; setprop $P.night "$2"
    setprop persist.horusd.enableHandIR 0 ;; # v0.1 to v0.3 used that setting of HTC's; back to its default
  gain) num "$2" 20 400; setprop $P.gain "$2" ;;
  reset) setprop $P.mode 0; setprop $P.night 0; setprop $P.gain 100; setprop persist.horusd.enableHandIR 0 ;;
  status|'') ;;
  *) echo "usage: ctl.sh status | mode <0-2> | night <0-1> | gain <20-400> | reset" >&2; exit 2 ;;
esac
state=$(cat "$MODDIR/state" 2>/dev/null)
[ "$state" = active ] && [ ! -e /vendor/lib64/libscene_ap0.so ] && state=not_mounted
[ "$(getprop debug.passthrough.xrebp.status)" = safety ] && state=safety
echo "state=${state:-reboot_needed}"
echo "mode=$(get $P.mode 0)"
echo "night=$(get $P.night 0)"
echo "gain=$(get $P.gain 100)"
echo "laser_cuts=$(awk '/htc_slg_int/ {n=0; for (i=2;i<=9;i++) n+=$i; print n}' /proc/interrupts)" # by the protection chip, since the boot
echo "live=$(getprop debug.passthrough.xrebp.status)"
