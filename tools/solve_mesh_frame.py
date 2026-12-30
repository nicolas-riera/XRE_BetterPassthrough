"""Rotation between the renderer's mesh frame and the colour camera, from the renderer's own rectification map."""
import sys; sys.path.insert(0,'tools')
from calib_view import *
from scipy.optimize import least_squares
from scipy.spatial.transform import Rotation as Ro
C=load(); rm=np.fromfile('out/rectify.raw',np.float32).reshape(64,64,4)
g=(np.arange(64)+.5)/64; U,V=np.meshgrid(g,g)
dm=np.stack([(U*3800-1900)/976,(V*2600-1300)/976,np.ones_like(U)],-1)
ok=(rm[...,0]>0.02)&(rm[...,0]<.98)&(rm[...,1]>.02)&(rm[...,1]<.98)
print('valid',ok.sum(),rm[32,32],rm[::16,::16,2].round(2).tolist())
def res(p):
    u,v,_=project(C[4],dm[ok]@Ro.from_rotvec(p).as_matrix().T); return np.r_[u-rm[...,0][ok]*2328,v-rm[...,1][ok]*1748].clip(-2000,2000)
r=min((least_squares(res,Ro.from_euler('z',z,degrees=True).as_rotvec()+1e-3,loss='soft_l1') for z in (0,90,180,270)),key=lambda r:r.cost)
Rm=Ro.from_rotvec(r.x).as_matrix(); print(Rm.round(5),'\nrms px',np.sqrt((res(r.x)**2).mean()),'euler xyz deg',Ro.from_matrix(Rm).as_euler('xyz',degrees=True).round(3))
np.save('out/R_rgb_from_mesh.npy',Rm)
o=np.array([0,0,0.0527]); R4,t4=C[4]['R'],C[4]['t']
for i in range(4):
    R,t=C[i]['R'],C[i]['t']; print('cam',i,'pos',(o+Rm.T@R4.T@(t-t4)).round(4),'looks',(R.T@R4@Rm)[2].round(3))
