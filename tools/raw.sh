#!/bin/sh
# usage: tools/raw.sh <out.png> : six consecutive infrared sets (rows), cameras 0..3 (columns), whatever their exposure group
export MSYS_NO_PATHCONV=1
D=/data/user_de/0/com.htc.vr.device.ser/files/xrebp
adb shell su -c "\"rm -f $D/raw_*; setprop debug.passthrough.xrebp.raw \$(date +%s); sleep 1.5\""
rm -rf out/raw; mkdir -p out/raw; adb exec-out "su -c 'cd $D && tar cf - raw_*'" | tar xf - -C out/raw 2>/dev/null
python - "$1" <<'P'
import glob,sys,numpy as np; from PIL import Image
rows=[]
for f in sorted(glob.glob('out/raw/raw_*')):
    b=open(f,'rb').read(); e=np.frombuffer(b[8:24],np.float32); im=np.frombuffer(b[24:],np.uint8).reshape(4,480,640)
    print(f[-13:-4],'exposure',e.astype(int),'mean',im.mean((1,2)).round(1)); rows.append(np.hstack(im))
Image.fromarray(np.vstack(rows)).resize((1600,300*len(rows))).save(sys.argv[1])
P
