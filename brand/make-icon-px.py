#!/usr/bin/env python3
# Pixel-exact launcher icons: drawn at the target size with whole-pixel dots, never resampled.
import sys
from PIL import Image, ImageDraw
BG=(5,6,10); PANEL=(13,14,22); RED=(255,45,85); BLUE=(34,211,255); YEL=(248,231,28); DIMRED=(74,15,30); WHITE=(230,238,246)
Z=["11111","00001","00010","00100","01000","10000","11111"]
N=["10001","11001","11001","10101","10011","10011","10001"]
M=["10001","11011","10101","10101","10001","10001","10001"]
def icon(S, p, gap, split, frame_w, cut):
    im=Image.new("RGB",(S,S),BG); d=ImageDraw.Draw(im)
    m=frame_w; c=cut
    poly=[(m+c,m),(S-1-m,m),(S-1-m,S-1-m-c),(S-1-m-c,S-1-m),(m,S-1-m),(m,m+c)]
    d.polygon(poly,fill=PANEL)
    for k in range(frame_w):   # a crisp frame, k pixels in
        q=[(m+c-k,m-k),(S-1-m+k,m-k),(S-1-m+k,S-1-m-c+k),(S-1-m-c+k,S-1-m+k),(m-k,S-1-m+k),(m-k,m+c-k)]
        d.line(q+[q[0]],fill=YEL)
    d.line([(m-frame_w+1,m+c),(m+c,m-frame_w+1)],fill=RED,width=frame_w+1)
    d.line([(S-1-m+frame_w-1,S-1-m-c),(S-1-m-c,S-1-m+frame_w-1)],fill=BLUE,width=frame_w+1)
    lw=5*p; tw=3*lw+2*gap; th=7*p
    x0=(S-tw)//2; y0=(S-th)//2-p
    def dots(g,x,y,col):
        for r in range(7):
            for k in range(5):
                if g[r][k]=="1":
                    inset=1 if p>=4 else 0
                    d.rectangle([x+k*p,y+r*p,x+k*p+p-1-inset,y+r*p+p-1-inset],fill=col)
    for i,g in enumerate((Z,N,M)):
        x=x0+i*(lw+gap)
        if split: dots(g,x-split,y0,BLUE); dots(g,x+split,y0,RED)
    for i,(g,col) in enumerate(((Z,YEL),(N,RED),(M,BLUE))): dots(g,x0+i*(lw+gap),y0,col)
    # segmented bar
    by=y0+th+p*2; seg=max(3,p+1); g2=max(1,p//2); n=(tw+g2)//(seg+g2); bh=max(2,p)
    for i in range(n):
        sx=x0+i*(seg+g2); col=RED if i<int(n*0.7) else (WHITE if i==int(n*0.7) else DIMRED)
        d.rectangle([sx,by,sx+seg-1,by+bh-1],fill=col)
    return im
out=sys.argv[1] if len(sys.argv)>1 else "."
icon(100,5,5,1,2,12).save(f"{out}/icon-100.png")
icon(256,10,20,3,5,30).save(f"{out}/icon-256.png")
icon(512,20,40,6,10,60).save(f"{out}/icon-512.png")
