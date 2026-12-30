#!/bin/sh
# Development: puts a freshly built library in place until the next reboot, and restarts the tracking service.
# usage: tools/dev_push.sh native/out/probe.so   (the module must be installed and mounted)
export MSYS_NO_PATHCONV=1
adb push "$1" /data/local/tmp/xrebp_dev.so >/dev/null
adb logcat -c
adb shell su -c '"
d=/data/adb/xrebp_dev; mkdir -p \$d; t=/vendor/lib64/libscene_api.so
for i in 1 2 3 4 5 6 7 8; do grep -q \"xrebp_dev.* \$t \" /proc/1/mountinfo && nsenter -t 1 -m -- umount -l \$t; done
f=\$d/\$(date +%s).so; cp /data/local/tmp/xrebp_dev.so \$f; chmod 644 \$f; chcon u:object_r:vendor_file:s0 \$f
nsenter -t 1 -m -- mount --bind \$f \$t || exit 1
cmp \$f \$t && echo mounted; kill \$(pidof com.htc.vr.device.ser)
for o in \$d/*.so; do [ \$o = \$f ] || rm -f \$o; done
"'
