for p in mode night gain; do resetprop -p --delete persist.passthrough.xrebp.$p; done
setprop persist.horusd.enableHandIR 0
rm -rf /data/user_de/0/com.htc.vr.device.ser/files/xrebp /data/adb/xrebp_dev
