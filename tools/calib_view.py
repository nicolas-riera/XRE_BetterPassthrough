import struct, numpy as np
from scipy.ndimage import map_coordinates
N=129; KM=1.5
def load(p='out/calib.bin'):
    b=open(p,'rb').read(); o=12; cams=[]
    for i in range(5):
        w,h=struct.unpack('<2i',b[o:o+8]); o+=8
        R=np.frombuffer(b[o:o+72]).reshape(3,3); o+=72
        t=np.frombuffer(b[o:o+24]); o+=24
        uv=np.frombuffer(b[o:o+N*N*8],np.float32).reshape(N,N,2); o+=N*N*8
        cams.append(dict(w=w,h=h,R=R,t=t,uv=uv))
    return cams
def project(c,d):
    d=np.asarray(d,float); r=np.hypot(d[...,0],d[...,1]); th=np.arctan2(r,d[...,2])
    k=np.where(r>1e-9,th/np.maximum(r,1e-9),0)/KM
    gx=(d[...,0]*k+1)*.5*(N-1); gy=(d[...,1]*k+1)*.5*(N-1)
    f=lambda ch: map_coordinates(np.nan_to_num(c['uv'][...,ch],nan=-1e5),[gy,gx],order=1,cval=-1e5)
    return f(0),f(1),th
