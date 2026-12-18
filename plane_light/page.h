// The phone page: draws /api on a canvas. The board sends positions; the phone does the drawing.
#pragma once
const char PAGE[] = R"HTML(<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>Plane light</title><style>
body{font-family:system-ui;margin:0;background:#0d1b22;color:#e8f1ee;text-align:center}
main{max-width:34em;margin:auto;padding:1em}h1{font-size:1.35em;min-height:2.6em;margin:.3em 0}
canvas{width:100%;display:block}a{color:#8fd6c0}small{color:#9fb5b3}
table{width:100%;border-collapse:collapse;text-align:left;margin:1em 0}td,th{padding:.35em .3em;border-top:1px solid #24404a}
</style><main><h1 id=h>Loading</h1><canvas id=c width=900 height=900></canvas>
<table><thead><tr><th>Flight<th>Type<th>Height<th>Away<th>Look</thead><tbody id=t></tbody></table>
<small>Inside the dashed area a plane at that height is high enough to count.<br>Flight data: <a href="https://adsb.fi/">adsb.fi</a></small></main><script>
const c=document.getElementById('c'),g=c.getContext('2d'),R=450,KM=30,tint={green:'#57e389',amber:'#ffb84d'};
function draw(d){g.clearRect(0,0,900,900);g.font='24px system-ui';g.textAlign='center';g.lineWidth=2;
for(const k of [10,20,30]){g.strokeStyle='#2b4a54';g.beginPath();g.arc(R,R,k/KM*430,0,7);g.stroke();g.fillStyle='#7f9a9c';g.fillText(k+' km',R,R-k/KM*430+28)}
g.fillStyle='#e8f1ee';g.beginPath();g.arc(R,R,7,0,7);g.fill();
for(const p of d.planes){if(Math.hypot(p.x,p.y)>KM)continue;const x=R+p.x/KM*430,y=R-p.y/KM*430,a=p.track*Math.PI/180,col=tint[p.light]||'#a9c3c8';
if(p.light){g.setLineDash([8,8]);g.strokeStyle=col;g.beginPath();g.arc(R,R,p.reach/KM*430,0,7);g.stroke();g.setLineDash([])}
g.save();g.translate(x,y);g.rotate(a);g.fillStyle=col;g.beginPath();g.moveTo(0,-17);g.lineTo(11,13);g.lineTo(0,6);g.lineTo(-11,13);g.fill();g.restore();
g.fillText(p.call||p.hex,x,y+38)}}
async function go(){try{const d=await(await fetch('api')).json();document.getElementById('h').textContent=d.headline;draw(d);
document.getElementById('t').replaceChildren(...d.planes.filter(p=>p.dist<=KM).sort((a,b)=>a.dist-b.dist).slice(0,8).map(p=>{const r=document.createElement('tr');
for(const v of [p.call||p.hex,p.type||'-',p.ft.toLocaleString()+' ft',p.dist.toFixed(1)+' km',p.look+', '+p.elev+'° up']){const e=document.createElement('td');e.textContent=v;r.append(e)}return r}))}
catch(e){document.getElementById('h').textContent='No answer from the board'}setTimeout(go,2000)}go()
</script></html>)HTML";
