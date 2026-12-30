. "$MODPATH/common.sh"
OLD=/data/adb/modules/xre_better_passthrough
SRC=$STOCK
# When updating, the mounted file is ours: take the untouched copy kept by the installed version.
[ "$(sha $SRC)" = "$STOCK_SHA" ] || SRC=$OLD/stock/libscene_api.so
[ "$(sha $SRC)" = "$STOCK_SHA" ] || abort "! libscene_api.so is not the one of build 13028: nothing installed"
L="$MODPATH/system/vendor/lib64"
mkdir -p "$MODPATH/stock" "$L"
cp "$SRC" "$MODPATH/stock/libscene_api.so"
# The stock library under another name; its soname (one string, same length) changes with it.
cp "$SRC" "$L/libscene_ap0.so"
printf 'libscene_ap0.so' | dd of="$L/libscene_ap0.so" bs=1 seek=285557 conv=notrunc 2>/dev/null
[ "$(grep -a -c libscene_ap0.so "$L/libscene_ap0.so")" = 1 ] || abort "! patch failed"
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm_recursive "$L" 0 0 0755 0644 u:object_r:vendor_file:s0
set_perm "$MODPATH/stock/libscene_api.so" 0 0 0644 u:object_r:vendor_file:s0
for s in ctl.sh post-fs-data.sh service.sh uninstall.sh; do set_perm "$MODPATH/$s" 0 0 0755; done
rm -f "$MODPATH/boot_count" "$MODPATH/state"
if [ -f "$MODPATH/app.apk" ]; then
  cp "$MODPATH/app.apk" /data/local/tmp/xrebp_app.apk && chmod 644 /data/local/tmp/xrebp_app.apk
  pm install -r /data/local/tmp/xrebp_app.apk >/dev/null 2>&1 && ui_print "- App installed" || ui_print "! App not installed: install app.apk by hand"
  rm -f /data/local/tmp/xrebp_app.apk "$MODPATH/app.apk"
fi
ui_print "- Reboot, then choose the mode in the Better Passthrough app"
