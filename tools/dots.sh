#!/bin/sh
# Does the projector light the scene? 40 pictures of its exposure, averaged by their place in its pattern of four. Keep the headset still.
# usage: tools/dots.sh <out.png>
export MSYS_NO_PATHCONV=1
D=/data/user_de/0/com.htc.vr.device.ser/files/xrebp
adb shell su -c "\"rm -f $D/raw_*; setprop debug.passthrough.xrebp.raw \$((\$(date +%s)/10*10+7)); sleep 3.5\""
rm -rf out/raw; mkdir -p out/raw; adb exec-out "su -c 'cd $D && tar cf - raw_*; rm raw_*'" | tar xf - -C out/raw 2>/dev/null
python - "$1" <<'P'
import glob,sys,numpy as np; from PIL import Image
F=sorted(glob.glob('out/raw/raw_*')); n=np.array([int(f[-13:-7]) for f in F])
A=np.stack([np.frombuffer(open(f,'rb').read()[24:],np.uint8).reshape(4,480,640) for f in F]).astype(np.float32); ph=(n//3)%4
M=np.stack([A[ph==k].mean(0) for k in range(4)]); med=np.median(M,0); still=A.std(0)<12
print(len(F),'pictures, exposure',F[0][-5])
for c in range(4): print(' cam',c,'mean',[round(float(m[c].mean()),2) for m in M],'99.9% over the median',[round(float(np.percentile((m[c]-med[c])[still[c]],99.9)),1) for m in M])
s=int(np.argmax([(np.clip(m[:2]-med[:2],0,None)**2)[still[:2]].mean() for m in M])); print(' brightest place in the pattern:',s)
Image.fromarray(np.hstack([np.clip(60+10*(M[s][c]-med[c]),0,255) for c in (0,1)]).astype(np.uint8)).save(sys.argv[1])
P
