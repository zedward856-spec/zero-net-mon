#!/usr/bin/env python3
# Zero Net Mon mark: Z N M in 5x7 dots (yellow, red, blue) with a blue/red split,
# inside a chamfered frame with lock-on brackets. Original artwork for this app.
import os, sys
from PIL import Image, ImageDraw
BG=(5,6,10); PANEL=(13,14,22); RED=(255,45,85); BLUE=(34,211,255); YEL=(248,231,28); GRID=(22,26,40)
Z=["11111","00001","00010","00100","01000","10000","11111"]
N=["10001","11001","11001","10101","10011","10011","10001"]
M=["10001","11011","10101","10101","10001","10001","10001"]
def mark(size, wordmark=False):
    W=size*(2 if wordmark else 1); H=size
    im=Image.new("RGB",(W,H),BG); d=ImageDraw.Draw(im)
    s=size/256
    for x in range(0,W,int(16*s) or 1): d.line([(x,0),(x,H)],fill=GRID,width=max(1,int(s)))
    for y in range(0,H,int(16*s) or 1): d.line([(0,y),(W,y)],fill=GRID,width=max(1,int(s)))
    m=int(14*s); c=int(34*s); fw=size-2*m
    poly=[(m+c,m),(m+fw,m),(m+fw,m+fw-c),(m+fw-c,m+fw),(m,m+fw),(m,m+c)]
    d.polygon(poly,fill=PANEL); d.line(poly+[poly[0]],fill=YEL,width=max(2,int(4*s)))
    # corner cuts get a red tick
    d.line([(m,m+c),(m+c,m)],fill=RED,width=max(3,int(7*s)))
    d.line([(m+fw,m+fw-c),(m+fw-c,m+fw)],fill=BLUE,width=max(3,int(7*s)))
    p=int(10*s); gap=2*p; lw=5*p; tw=3*lw+2*gap; th=7*p
    x0=(size-tw)//2; y0=(size-th)//2-int(10*s)
    def dots(g,x,y,col):
        for r in range(7):
            for k in range(5):
                if g[r][k]=="1": d.rectangle([x+k*p,y+r*p,x+k*p+p-max(1,p//6)-1,y+r*p+p-max(1,p//6)-1],fill=col)
    sp=max(1,int(3*s))
    for i,g in enumerate((Z,N,M)):
        x=x0+i*(lw+gap)
        dots(g,x-sp,y0,BLUE); dots(g,x+sp,y0,RED)
    for i,(g,col) in enumerate(((Z,YEL),(N,RED),(M,BLUE))): dots(g,x0+i*(lw+gap),y0,col)
    # a glitch slice through the middle row
    gy=y0+3*p; d.rectangle([x0-int(6*s),gy,x0+tw+int(6*s),gy+max(1,int(2*s))],fill=BG)
    # segmented bar under the letters
    by=y0+th+int(18*s); seg=int(12*s); g2=int(4*s); n=(tw+g2)//(seg+g2)
    for i in range(n):
        sx=x0+i*(seg+g2); col=RED if i<n*0.7 else (60,20,30)
        if i==int(n*0.7): col=(230,238,246)
        d.polygon([(sx+int(4*s),by),(sx+seg+int(4*s),by),(sx+seg,by+int(8*s)),(sx,by+int(8*s))],fill=col)
    # brackets
    b=int(22*s); bw=max(2,int(4*s)); bx0=x0-int(16*s); by0=y0-int(14*s); bx1=x0+tw+int(16*s); by1=by+int(20*s)
    for (cx,cy,dx,dy) in ((bx0,by0,1,1),(bx1,by0,-1,1),(bx0,by1,1,-1),(bx1,by1,-1,-1)):
        d.line([(cx,cy),(cx+dx*b,cy)],fill=YEL,width=bw); d.line([(cx,cy),(cx,cy+dy*b)],fill=YEL,width=bw)
    if wordmark:
        from PIL import ImageFont
        try: f=ImageFont.truetype(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "fonts", "TerminusTTF-Bold.ttf"),int(56*s))
        except Exception: f=ImageFont.load_default()
        d.text((size+int(10*s),int(70*s)),"ZERO",font=f,fill=YEL)
        d.text((size+int(10*s),int(124*s)),"NET MON",font=f,fill=RED)
        d.text((size+int(12*s),int(186*s)),"// HARDWARE RECON",font=ImageFont.truetype(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "fonts", "TerminusTTF-Bold.ttf"),int(18*s)) if f else f,fill=BLUE)
    return im
out=sys.argv[1] if len(sys.argv)>1 else "."
mark(1024).save(f"{out}/zero-net-mon-logo-1024.png")
mark(512,True).save(f"{out}/zero-net-mon-wordmark.png")
mark(256).save(f"{out}/icon-256.png")
mark(256).resize((100,100),Image.LANCZOS).save(f"{out}/icon-100.png")
