import numpy as np, sys
from PIL import Image
import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
stock=np.fromfile(sys.argv[1],np.float32).reshape(108,108); ours=np.fromfile('out/r_depth.raw',np.float32).reshape(108,108)
W,H=256,112; L=np.fromfile('out/r_left.raw',np.uint8).reshape(H,W); R=np.fromfile('out/r_right.raw',np.uint8).reshape(H,W); D=np.fromfile('out/r_disp.raw',np.uint16).reshape(H,W)/16
f,a=plt.subplots(2,3,figsize=(15,9))
a[0,0].imshow(L,cmap='gray',aspect=2); a[0,0].set_title('left rectified'); a[0,1].imshow(R,cmap='gray',aspect=2); a[0,1].set_title('right rectified')
a[0,2].imshow(np.where(D>0,D,np.nan),cmap='turbo',aspect=2); a[0,2].set_title('disparity')
for ax,v,t in ((a[1,0],stock,'stock depth on mesh (1/m)'),(a[1,1],ours,'ours on mesh (1/m)')):
    im=ax.imshow(np.fliplr(np.flipud(1/v)) if False else (1/v),cmap='turbo',vmin=0,vmax=4); ax.set_title(t); plt.colorbar(im,ax=ax)
g=np.fromfile('out/r_grid.raw',np.float32).reshape(72,96); im=a[1,2].imshow(g,cmap='turbo',vmin=0,vmax=4); a[1,2].set_title('grid (1/m)')
plt.tight_layout(); plt.savefig('out/show.png',dpi=65)
