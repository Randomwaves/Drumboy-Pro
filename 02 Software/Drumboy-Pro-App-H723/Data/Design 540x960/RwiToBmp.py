# RWI -> 8-bit indexed BMP (palette = the RWI's RGB565 palette expanded to 8 bit, 64 entries), with the
# requested edits: Menu_A "MFP" -> "MFS" (Font_07x09 'S'), layer strips: measure markers at the
# firmware's lcd_drawMeasureBar positions (default 4 x 4).
import sys,os,struct,math
sys.path.insert(0,os.path.dirname(__file__))
from rwi import read_rwi, rgb, write_png
SRC=sys.argv[2] if len(sys.argv)>2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../Sd Card/System/Image')  # the .rwi sources
OUT=sys.argv[1]
S_GLYPH=['0111110','1000001','1000000','1000000','0111110','0000001','0000001','1000001','0111110']
P_GLYPH=['1111110','1000001','1000001','1000001','1111110','1000000','1000000','1000000','1000000']

def write_bmp(path, im):
    w,h,pal=im['w'],im['h'],im['pal']
    stride=(w+3)&~3
    palette=b''.join(bytes((b,g,r,0)) for (r,g,b) in (rgb(c) for c in pal))
    off=14+40+len(palette)
    size=off+stride*h
    hdr=b'BM'+struct.pack('<IHHI',size,0,0,off)
    info=struct.pack('<IiiHHIIiiII',40,w,h,1,8,0,stride*h,2835,2835,len(pal),len(pal))
    rows=b''.join(bytes(im['px'][y*w:(y+1)*w])+b'\x00'*(stride-w) for y in range(h-1,-1,-1))
    open(path,'wb').write(hdr+info+palette+rows)

def read_bmp(path):
    d=open(path,'rb').read()
    off=struct.unpack('<I',d[10:14])[0]; w,h=struct.unpack('<ii',d[18:26]); n=struct.unpack('<I',d[46:50])[0]
    stride=(w+3)&~3
    pal=[]
    for i in range(n):
        b,g,r,_=d[54+4*i:58+4*i]; pal.append(((r>>3)<<11)|((g>>2)<<5)|(b>>3))
    px=bytearray(w*h)
    for fy in range(h):
        y=h-1-fy; px[y*w:(y+1)*w]=d[off+fy*stride:off+fy*stride+w]
    return dict(w=w,h=h,pal=pal,px=px)

def index_of(im,color):
    return im['pal'].index(color)

for name in ('Image_Logo','Image_Menu_A','Image_Menu_B','Image_Layer_A','Image_Layer_B','Icon_Select','Icon_Play'):
    im=read_rwi(os.path.join(SRC,name+'.rwi'))
    w=im['w']
    if name=='Image_Menu_A':
        # "P" at image x 242, y 81 (screen x 262, y 110) -> "S"
        x0,y0=242,81
        white=im['px'][y0*w+x0]
        black=index_of(im,0)
        for r in range(9):
            for c in range(7):
                assert (im['px'][(y0+r)*w+x0+c]==white)==(P_GLYPH[r][c]=='1'), 'P glyph not where expected'
        for r in range(9):
            for c in range(7):
                im['px'][(y0+r)*w+x0+c]= white if S_GLYPH[r][c]=='1' else black
        # top-right "::" squares -> the static CPU / MEM status box, exactly as lcd_drawStatusBox()
        # (box x 831-939, y 29-98; labels Font_05x07 GRAY_50 at x 857, y 38 / 63; bars GRAY_25 56 x 3, 14 px lower)
        def color_index(c):
            if c in im['pal']: return im['pal'].index(c)
            used=set(im['px']); free=[i for i in range(len(im['pal'])) if i not in used and im['pal'][i]==0 and i!=black]
            im['pal'][free[0]]=c; return free[0]
        g50=color_index(0x8410); g25=color_index(0x4208)
        AX,AY=20,29
        for y in range(29,99):
            for x in range(831,940): im['px'][(y-AY)*w+(x-AX)]=black
        F5={'C':['01110','10001','10000','10000','10000','10001','01110'],'P':['11110','10001','10001','11110','10000','10000','10000'],
            'U':['10001','10001','10001','10001','10001','10001','01110'],'M':['10001','11011','10101','10101','10001','10001','10001'],
            'E':['11111','10000','10000','11110','10000','10000','11111']}
        for text,ly in (('CPU',38),('MEM',63)):
            for i,ch in enumerate(text):
                for r in range(7):
                    for c in range(5):
                        if F5[ch][r][c]=='1': im['px'][(ly+r-AY)*w+(857+7*i+c-AX)]=g50
            for y in range(ly+14,ly+17):
                for x in range(857,857+56): im['px'][(y-AY)*w+(x-AX)]=g25
    if name in ('Image_Layer_A','Image_Layer_B'):
        # measure markers: firmware lcd_drawMeasureBar, default MEASURE 4 x BAR 4, GRAY_60, rows 24-26
        black=index_of(im,0); gray=index_of(im,0x9CD3)
        X0=20
        for y in (24,25,26):
            for x in range(280-X0,940-X0):
                if im['px'][y*w+x]==gray: im['px'][y*w+x]=black
        # third box (x 259 on screen) is SOLO now, off by default: outline only, like the mute box
        for y in range(10,18):
            for x in range(240,248): im['px'][y*w+x]=black
        mx=623/16.0
        for j in range(17):
            pos=304+int(j*mx)
            xs=range(pos-1,pos+2) if j%4==0 else (pos,)
            for x in xs:
                for y in (24,25,26): im['px'][y*w+x-X0]=gray
    bmp=os.path.join(OUT,name+'.bmp')
    write_bmp(bmp,im)
    back=read_bmp(bmp)
    assert back['px']==im['px'] and back['pal']==im['pal'] and back['w']==im['w'] and back['h']==im['h'], name
    write_png(os.path.join(OUT,name+'.png'),im,2 if w>200 else 4)
    print(name,'ok',os.path.getsize(bmp),'bytes')
