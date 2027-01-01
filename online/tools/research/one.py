import sys,glob
from PIL import Image
out,cols=sys.argv[1],int(sys.argv[2]); fs=sys.argv[3:]
im=[Image.open(f) for f in fs]; w,h=im[0].size; s=.62; w=int(w*s);h=int(h*s); rows=-(-len(im)//cols); o=Image.new('RGB',(w*cols,h*rows))
for i,x in enumerate(im): o.paste(x.resize((w,h)),(i%cols*w,i//cols*h))
o.save(out,quality=88)
