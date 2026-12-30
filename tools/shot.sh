#!/bin/sh
# usage: tools/shot.sh <mode> <out.png> : switches the mode and saves what the renderer draws for both eyes
export MSYS_NO_PATHCONV=1
D=/data/user_de/0/com.htc.vr.device.ser/files/xrebp
adb shell su -c "\"rm -f $D/shot.raw; setprop persist.passthrough.xrebp.mode $1; sleep 1.2; setprop debug.passthrough.xrebp.shot \$(date +%s); for i in 1 2 3 4 5 6 7 8 9 10; do [ -s $D/shot.raw ] && break; sleep 0.2; done; sleep 0.2\""
adb exec-out "su -c 'cat $D/shot.raw'" > "$2.raw"
python -c "
import sys,struct; from PIL import Image
b=open(sys.argv[1]+'.raw','rb').read(); w,h=struct.unpack('<2i',b[:8]); Image.frombytes('RGBA',(w,h),b[8:8+w*h*4]).transpose(Image.FLIP_TOP_BOTTOM).convert('RGB').save(sys.argv[1]); print(sys.argv[1],w,h)" "$2"; rm "$2.raw"
