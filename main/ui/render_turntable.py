from pathlib import Path
import numpy as np
from PIL import Image,ImageDraw,ImageFont,ImageFilter
S=3
n=460*S
y,x=np.indices((n,n),dtype=np.float32)/S-230
r=np.hypot(x,y)
a=np.arctan2(y,x)
noise=np.random.default_rng(7).normal(0,1,r.shape)
metal=200-.084*x-.067*y+noise*7-73*np.exp(-((r-195)/8)**2)
rim=np.interp(r,[173,177,179,185,190,195,198],[18,53,101,178,123,105,142])+24*np.cos(a*2+.7)
light=np.cos(a-.33)**24
disc=8+3*np.sin(r*3)+noise*1.6+(72+17*np.sin(r*.31)+noise*5)*light
disc+=np.interp(r,[0,115,116,117,134,135,136,149,150,151,172,176],[20,20,0,0,0,-9,0,0,-9,0,0,-7])
v=np.where(r<176,disc,np.where(r<198,rim,metal))
pic=Image.fromarray(np.clip(np.stack([v-2,v,v+4],2),0,255).astype('uint8'))
d=ImageDraw.Draw(pic)
def box(b):return tuple(round(k*S) for k in b)
def rect(b,c,t=2):d.rounded_rectangle(box(b),radius=t*S,fill=c)
def dot(x,y,r,c):d.ellipse(box((x-r,y-r,x+r,y+r)),fill=c)
def text(x,y,t,size,c='#43474c'):
 d.text(box((x,y)),t,font=ImageFont.truetype('C:/Windows/Fonts/arialbd.ttf',size*S),anchor='mm',fill=c)
def bevel(x,y,r):
 for i in range(r*S,0,-1):
  v=int(167+60*np.cos(i/r*2))
  dot(x,y,i/S,(v,v,v+3))
dot(230,230,106,'#973729')
dot(230,230,101,'#cf5439')
dot(230,230,95,'#b03622')
text(230,180,'Z E R O',19,'#ffe8b7')
text(230,277,'S T E R E O',10,'#ffe8b7')
dot(230,230,9,'#282126')
bevel(230,230,6)
# engraved monogram
for i in (16,10):d.arc(box((42-i,43-i,42+i,43+i)),42,359,fill='#60646a',width=2*S)
d.line(box((42,43,57,56,57,43)),fill='#60646a',width=2*S)
# physical controls
for cx in (43,417):
 rect((cx-14,368,cx+14,428),'#75797f',7)
 rect((cx-12,370,cx+12,426),'#151619',6)
 for j in range(51):
  k=int(46+45*np.exp(-j/8)+20*np.exp((j-50)/6))
  rect((cx-10,373+j,cx+10,374+j),(k,k,k+2),0)
for yy,sign in [(385,-1),(411,1)]:
 d.polygon(box((417+sign*5,yy,417-sign*4,yy-5,417-sign*4,yy+5)),fill='white')
 d.line(box((417+sign*6,yy-5,417+sign*6,yy+5)),fill='white',width=S)
rect((407,397,427,399),'#161719',0)
d.polygon(box((36,392,36,403,44,397.5)),fill='white')
for j in (45,49):rect((j,392,j+1,403),'white',0)
text(43,439,'START',9)
text(417,439,'TRACK',9)
# bent aluminum tonearm with a soft cast shadow
path=[(421,8),(370,286)]+[(292+79*np.cos(t),272+79*np.sin(t)) for t in np.linspace(.18,.73,40)]+[(303,378)]
def rod(dx,dy,w,c):
 d.line([(int((u+dx)*S),int((v+dy)*S)) for u,v in path],fill=c,width=int(w*S),joint='curve')
base=pic
pic=Image.new('RGBA',base.size)
d=ImageDraw.Draw(pic)
rod(6,7,14,(0,0,0,180))
dot(415,76,37,(0,0,0,170))
shadow=pic.filter(ImageFilter.GaussianBlur(5*S))
pic=shadow
d=ImageDraw.Draw(pic)
dot(410,69,36,'#626366')
dot(410,69,34,'#222326')
dot(410,69,29,'#141518')
for off,w,c in [(0,11,19),(0,9,86),(-1,6,155),(-2,3,226),(-2,1,253)]:rod(off,0,w,(c,c,min(c+4,255)))
bevel(410,69,20)
dot(410,69,16,'#494a4d')
for i in range(360):
 v=int(88+37*np.cos(i*.035+1))
 d.pieslice(box((395,54,425,84)),i,i+1,(v,v,v+3))
def part(cx,cy,w,h,t):
 def plate(x,y,u,v,c):
  pts=[]
  for p,q in [(x,y),(u,y),(u,v),(x,v)]:
   pts.append(box((cx+p*np.cos(t)-q*np.sin(t),cy+p*np.sin(t)+q*np.cos(t))))
  d.polygon(pts,fill=c)
 plate(-w,-h,w,h,'#212123')
 for j in range(-w+2,w-1):
  k=int(134+84*np.cos(3*j/w+.7))
  plate(j,-h+3,j+1,h-3,(k,k,k+3))
 if h>14:
  plate(-5,-5,5,4,'#25272a')
  plate(9,7,28,9,'#29292b')
part(418,25,21,12,.18)
part(305,376,12,20,.73)
pic=pic.resize((460,460),Image.Resampling.LANCZOS)
base=base.resize((460,460),Image.Resampling.LANCZOS)
arm=pic.crop((276,0,460,412))
pixels=np.array(arm,dtype=np.uint16)
packed=((pixels[:,:,0]>>3)<<11)|((pixels[:,:,1]>>2)<<5)|(pixels[:,:,2]>>3)
np.stack((packed,packed>>8,pixels[:,:,3]),axis=2).astype('uint8').tofile(Path(__file__).with_name('tonearm.bin'))
for degrees,name in [(0,'turntable'),(8,'parked')]:
 preview=base.copy()
 layer=pic.rotate(degrees,Image.Resampling.BICUBIC,center=(410,69))
 preview.paste(layer,mask=layer.getchannel('A'))
 preview.save(name+'.png')
a=np.array(base,dtype=np.uint16)
(((a[:,:,0]>>3)<<11)|((a[:,:,1]>>2)<<5)|(a[:,:,2]>>3)).astype('<u2').tofile(Path(__file__).with_name('turntable.rgb565'))
