import struct,zlib,sys,os
def read_rwi(p):
    d=open(p,'rb').read()
    assert d[:10]==b'RW_IMAGE  ',p
    pal,depth,w,h=struct.unpack('<4H',d[10:18])
    assert d[18:21]==b'_PA'
    pb=pal*(2 if depth==16 else 3)
    praw=d[21:21+pb]
    assert d[21+pb:24+pb]==b'_DA'
    px=d[24+pb:24+pb+w*h]
    assert len(px)==w*h,(p,len(px),w*h)
    palette=[struct.unpack('<H',praw[2*i:2*i+2])[0] for i in range(pal)]
    return dict(w=w,h=h,pal=palette,px=bytearray(px),depth=depth,extra=len(d)-(24+pb+w*h))
def rgb(c):
    r=(c>>11)&31; g=(c>>5)&63; b=c&31
    return ((r<<3)|(r>>2),(g<<2)|(g>>4),(b<<3)|(b>>2))
def write_png(path,img,scale=1):
    w,h=img['w'],img['h']; rows=[]
    for y in range(h):
        row=bytearray()
        for x in range(w):
            c=rgb(img['pal'][img['px'][y*w+x]])
            row+=bytes(c)*scale
        for _ in range(scale): rows.append(b'\x00'+bytes(row))
    def chunk(t,c): return struct.pack('>I',len(c))+t+c+struct.pack('>I',zlib.crc32(t+c)&0xffffffff)
    open(path,'wb').write(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w*scale,h*scale,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b''.join(rows),6))+chunk(b'IEND',b''))
if __name__=='__main__':
    src=sys.argv[1]; out=sys.argv[2]
    for f in sorted(os.listdir(src)):
        if f.endswith('.rwi'):
            im=read_rwi(os.path.join(src,f))
            used=sorted(set(im['px']))
            print(f,im['w'],im['h'],'pal',len(im['pal']),'depth',im['depth'],'extra',im['extra'],'used idx',len(used),max(used))
            write_png(os.path.join(out,f[:-4]+'.png'),im,2 if im['w']>200 else 4)
