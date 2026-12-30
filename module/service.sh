MODDIR=${0%/*}
. "$MODDIR/common.sh"
[ "$(cat "$MODDIR/state")" = active ] || exit 0
until [ "$(getprop sys.boot_completed)" = 1 ]; do sleep 2; done
last=; restarts=0; i=0
while [ $i -lt 60 ]; do
  pid=$(pidof $SERVICE)
  if [ -n "$pid" ] && [ "$pid" != "$last" ]; then [ -n "$last" ] && restarts=$((restarts + 1)); last=$pid; fi
  if [ $restarts -ge 4 ]; then
    # HTC's own library back in place for this session, and at the next boot
    nsenter -t 1 -m -- mount --bind "$MODDIR/stock/libscene_api.so" $STOCK
    echo safety > "$MODDIR/state"; echo 9 > "$MODDIR/boot_count"
    kill $pid; exit 0
  fi
  i=$((i + 1)); sleep 3
done
echo 0 > "$MODDIR/boot_count"
