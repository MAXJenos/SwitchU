import runpy,threading,zlib,io,struct
from pathlib import Path
from PIL import Image
lib=runpy.run_path(str(Path(__file__).resolve().parents[1]/'pc-tool'/'SwitchU-PC-Manager.py'))
fn=lib['optimize_existing']
root='config/SwitchU/'
tid='0123456789ABCDEF'
d=root+'steamgriddb/'+tid+'/'
hero=d+'hero.img'; cache=hero+'.fit320x480.rgba-cache'; logo=hero+'.2x1.rgba-cache'; meta=d+'metadata.json'
img=Image.new('RGBA',(512,256),(17,67,33,81));buf=io.BytesIO();img.save(buf,'PNG',compress_level=0);png=buf.getvalue()
h=struct.pack('<IIIIQQQ',0x43415553,1,2,1,len(png),123,8)
sample={hero:png,cache:h+b'abc\xffdef\xff',logo:h+b'abc\xfedef\xff',meta:b'crop',d+'poster.img':b'\xff\xd8'+bytes(140),root+'customize/lock_land.png':png}
class Fake(lib['Mtp']):
 def __init__(self):self.files=sample.copy();self.writes=0;self.fail=False
 def ls(self,path):
  flat={}
  for p,b in self.files.items():
   if not p.startswith(path+'/'):continue
   n,sep,rest=p[len(path)+1:].partition('/')
   flat[n]=dict(name=n,dir=bool(sep),size=0 if sep else len(b))
  return list(flat.values())
 def read(self,path):return self.files[path]
 def write(self,path,b):
  assert path.endswith('.su-tmp');self.files[path]=b;self.writes+=1
 def _call(self,op,path,leaf='',timeout=0):
  if op=='renameArt':
   if self.fail and path.endswith('.su-tmp'):raise IOError('interrupted')
   dst=path.rpartition('/')[0]+'/'+leaf
   assert dst not in self.files;self.files[dst]=self.files.pop(path)
  else:
   assert op=='removeBackup' and path.endswith('.su-bak');self.files.pop(path)
class FTP(lib['Ftp']):
 def __init__(self):self.files=sample.copy();self.lock=threading.Lock();self.root='';self.f=self;self.writes=0
 def sendcmd(self,c):
  if c=='SUFILE':return '200 SUFILE 1'
  assert c.startswith('SUHEAD /');raw=self.files[c[8:]];return '213 %d %s'%(len(raw),raw[:40].hex())
 def storbinary(self,c,stream,blocksize):
  op,n,crc,m,newcrc,name=c.split();path=name[1:];raw=self.files[path];new=stream.read()
  assert op=='SUPUT' and (len(raw),zlib.crc32(raw),len(new),zlib.crc32(new))==tuple(map(int,(n,crc,m,newcrc)))
  self.files[path]=new;self.writes+=1;return '226 Verified'
 def read(self,path):
  assert not path.endswith('poster.img');return self.files[path]
 def ls_recursive(self,path):return [dict(name=p[len(path)+1:],size=len(b),dir=False) for p,b in self.files.items() if p.startswith(path+'/')]
 ls=Fake.ls
for test in [Fake,FTP]:
 m=test();ticks=[];out=fn(m,lambda *a:ticks.append(a),lambda:True);print(test.__name__,out)
 assert ticks[-1][:2]==(5,5) and m.writes==4
 assert m.files[meta]==b'crop' and Image.open(io.BytesIO(m.files[hero])).tobytes()==img.tobytes()
 assert m.files[cache][40:]==b'abcdef' and m.files[logo][40:]==sample[logo][40:]
 assert struct.unpack_from('<Q',m.files[cache],16)[0]==len(m.files[hero])
 assert m.files[d+'poster.img']==sample[d+'poster.img']
 fn(m,lambda *a:None,lambda:True);assert m.writes==4
 m=test();fn(m,lambda *a:None,lambda:False);assert not m.writes
m=Fake();m.fail=True
try:fn(m,lambda *a:None,lambda:True);assert False
except IOError:assert all(m.files[p]==b for p,b in sample.items())
m=Fake();m.files[hero+'.su-bak']=m.files.pop(hero);fn(m,lambda *a:None,lambda:True);assert hero in m.files
print('FTP, MTP, pixels, metadata, cache, cancellation and rollback OK')

# Even level-9 deflate leaves room when the original uses no row prediction.
from PIL import PngImagePlugin
for mode in ('L','LA','RGB','RGBA'):
    w,h=307,133
    source=Image.frombytes(mode,(w,h),bytes((x*(c+1)+y*(c+3))%256
        for y in range(h) for x in range(w) for c in range(len(mode))))
    buf=io.BytesIO(); info=PngImagePlugin.PngInfo(); info.add_text('source','SwitchU')
    source.save(buf,'PNG',pnginfo=info,icc_profile=b'profile')
    prefix=buf.getvalue()[:buf.getvalue().index(b'IDAT')-4]
    pixels=source.tobytes(); stride=w*len(mode)
    unfiltered=b''.join(b'\x00'+pixels[i:i+stride] for i in range(0,len(pixels),stride))
    old=prefix+lib['_png_idat'](zlib.compress(unfiltered,9))+buf.getvalue()[-12:]
    for thorough in (False,True):
        new=lib['compact_png'](old,thorough=thorough)
        decoded=Image.open(io.BytesIO(new))
        assert new.startswith(prefix) and len(new)<len(old)
        assert decoded.mode==mode and decoded.tobytes()==pixels
        # Manual optimization may improve a quick upload, then must be stable.
        final=lib['compact_png'](new)
        assert len(final)<=len(new) and lib['compact_png'](final)==final
        if thorough: assert final==new
    assert lib['compact_png'](old[:-2])==old[:-2]
print('Lossless row filtering, metadata and repeat optimization OK')
