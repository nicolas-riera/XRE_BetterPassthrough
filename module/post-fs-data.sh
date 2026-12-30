MODDIR=${0%/*}
. "$MODDIR/common.sh"
rm -rf /data/adb/xrebp_dev # libraries tried by tools/dev_push.sh
rm -f "$MODDIR/skip_mount"
n=$(cat "$MODDIR/boot_count" 2>/dev/null || echo 0)
n=$((n + 1)); echo $n > "$MODDIR/boot_count"
if [ $n -gt 3 ]; then
  echo safety > "$MODDIR/state"; touch "$MODDIR/skip_mount"      # three boots in a row were never confirmed
elif [ "$(sha $STOCK)" != "$STOCK_SHA" ]; then
  echo incompatible > "$MODDIR/state"; touch "$MODDIR/skip_mount" # the system was updated
else
  echo active > "$MODDIR/state"
fi
