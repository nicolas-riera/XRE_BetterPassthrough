STOCK_SHA=d5937c4c97c82cb144c7966d19c724c1c6c27a7ee936199de4f7da995c0b7cd7
STOCK=/vendor/lib64/libscene_api.so
SERVICE=com.htc.vr.device.ser
PROP=persist.passthrough.xrebp.mode
sha() { sha256sum "$1" 2>/dev/null | cut -d' ' -f1; }
