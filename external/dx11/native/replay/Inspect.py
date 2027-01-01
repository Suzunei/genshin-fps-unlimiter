"""Build an offline, standalone inspector for two raw D3D11 replay frames."""
from pathlib import Path
from struct import iter_unpack
from base64 import b64encode
from math import isfinite
import csv
import json
import sys

folder = Path(sys.argv[1])
frames = [int(n) for n in sys.argv[2:]]
if len(frames) != 2:
    raise SystemExit('Expected a folder and two frame numbers')
with (folder / 'frames.csv').open(encoding='utf-8-sig',newline='') as source:
    rows = {int(r['frame']):r for r in csv.DictReader(source)}

data = []
for n in frames:
    rec = rows[n]
    w,h = int(rec['width']), int(rec['height'])
    depth = (folder / f'frame-{n}.depth.f32').read_bytes()
    mv = (folder / f'frame-{n}.mv.rg16f').read_bytes()
    if len(depth) != 4*w*h or len(mv)!=len(depth):
        raise ValueError('The plane sizes disagree with the viewport')
    z = [v[0] for v in iter_unpack('<f',depth)]
    velocity = list(iter_unpack('<ee',mv))
    if not all(0 <= v <= 1 for v in z) or not all(isfinite(x) and isfinite(y) for x,y in velocity):
        raise ValueError('Invalid raw samples')
    mx,my = (sum(c)/(w*h) for c in zip(*velocity))
    for key,value in [('depth_min',min(z)),('depth_max',max(z)),('mean_x',mx),('mean_y',my)]:
        if abs(float(rec[key])-value)>1e-6:
            raise ValueError(f'Mismatch for {key} on frame {n}')
    print(f'Frame {n} {w}x{h}, Z {min(z):.6f} .. {max(z):.6f}, mean velocity {mx:+.6f},{my:+.6f}')
    data.append(dict(n=n,w=w,h=h,mx=mx,my=my,z=b64encode(depth).decode(),v=b64encode(mv).decode()))

template = r'''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>DX11 回放 · 深度与运动矢量</title>
<style>
*{box-sizing:border-box}body{max-width:1180px;margin:auto;background:#10151c;color:#f6f7fc;font:15px/1.55 system-ui,sans-serif;padding:4vw 3vw}
header,.row{display:flex;align-items:center;justify-content:space-between;gap:14px;flex-wrap:wrap}
small{font:13px ui-monospace,monospace;letter-spacing:1px;color:#77dfc2}
h1{font-size:clamp(24px,3.1vw,36px);margin:5px 0 8px}p{color:#b1bdcc;margin:6px 0}
button{font:inherit;color:#cdd5df;background:#202a35;border:1px solid #3d4b5b;border-radius:6px;padding:7px 18px;cursor:pointer}
button[aria-pressed=true]{background:#90e8d0;border-color:#90e8d0;color:#10151c}
main{display:grid;grid-template-columns:1fr 1fr;gap:22px;margin:26px 0 14px}
h2{font-size:17px;margin:0}article{min-width:0}canvas{width:100%;display:block;margin:10px 0;cursor:crosshair;aspect-ratio:16/9}
code,output{font:14px/1.6 ui-monospace,Consolas,monospace;color:#bdccdf}
output{display:block;border:1px solid #394553;border-radius:5px;padding:14px;background:#17212c;color:#e5f6ff;margin:12px 0}
footer{margin-top:24px;padding-top:12px;border-top:1px solid #2c3645}b{color:#8ee4c9}
@media(max-width:750px){main{grid-template-columns:1fr}}
</style>
<header><div><small>D3D11 · NVIDIA NGX DLSS SAMPLE · OFFLINE REPLAY</small>
<h1>深度与运动矢量</h1></div><div><button id="first"></button> <button id="second"></button></div></header>
<p id="info"></p>
<main><article><div class="row"><h2>设备深度</h2><code>D24S8</code></div>
<canvas id="z"></canvas><p>近处亮，远处暗。仅显示时放大 0.90 至 1.00 的对比度。</p></article>
<article><div class="row"><h2>水平运动</h2><code>RG16F · MRT 3</code></div>
<canvas id="v"></canvas><p><span style="color:#61bafa">蓝色向左</span>，<span style="color:#ff9559">橙色向右</span>。零位移为暗色，颜色在 ±2 像素处饱和。</p></article></main>
<p>移动指针或点按任一图，查看相同坐标处的原始数值。</p><output id="probe"></output>
<footer><b>数据来源</b><p>原版 DX11 样例的图形调用记录。首帧 Present 初始化回放设备，随后读取同一几何阶段的深度和运动纹理。数值为渲染像素单位，设备深度未经线性化。</p></footer>
<script>
const data=DATA_HERE, el=id=>document.getElementById(id), planes=[el('z'),el('v')];
const decode=s=>Uint8Array.from(atob(s),c=>c.charCodeAt(0)).buffer;
function half(h){const e=h>>10&31,m=h&1023;return (h&32768?-1:1)*(e?(1+m/1024)*2**(e-15):m*2**-24)}
const signed=x=>(x>=0?'+':'')+x.toFixed(6);
let f,depth,mv,ix=.5,iy=.5;
function probe(){
 const x=Math.max(0,Math.min(f.w-1,Math.floor(ix*f.w))),y=Math.max(0,Math.min(f.h-1,Math.floor(iy*f.h))),k=x+y*f.w;
 el('probe').textContent='('+x+', '+y+')   ·   Z = '+depth[k].toFixed(8)+'   ·   MV = ('+signed(half(mv[2*k]))+', '+signed(half(mv[2*k+1]))+') px';
}
function show(i){
 f=data[i];depth=new Float32Array(decode(f.z));mv=new Uint16Array(decode(f.v));
 ['first','second'].forEach((id,j)=>{let b=el(id);b.textContent='帧 '+data[j].n;b.setAttribute('aria-pressed',i===j);b.onclick=()=>show(j)});
 el('info').textContent='有效视口 '+f.w+' × '+f.h+'    ·    平均 MV ('+signed(f.mx)+', '+signed(f.my)+') px';
 planes.forEach((c,j)=>{
  c.width=f.w;c.height=f.h;
  const ctx=c.getContext('2d'),img=ctx.createImageData(f.w,f.h);
  for(let k=0;k<depth.length;k++){
   const x=half(mv[k*2]),t=Math.min(1,Math.abs(x)/2),d=2550*(1-depth[k]);
   const rgb=!j?[d,d,d]:(x<0?[12+t*88,20+t*170,32+t*223]:[12+t*243,20+t*132,32+t*44]);
   img.data.set([...rgb,255],k*4);
  }
  ctx.putImageData(img,0,0);
  c.onpointerdown=c.onpointermove=e=>{let r=c.getBoundingClientRect();ix=(e.clientX-r.left)/r.width;iy=(e.clientY-r.top)/r.height;probe()};
 });
 probe();
}
show(0);
</script></html>'''
(folder/'Inspect.html').write_text(template.replace('DATA_HERE',json.dumps(data,separators=(',',':'))),encoding='utf-8')
