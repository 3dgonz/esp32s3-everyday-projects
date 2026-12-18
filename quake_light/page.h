#pragma once
const char PAGE[] = R"HTML(<!doctype html><html lang="en-NZ"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Quake light</title><style>
body{font:17px/1.5 system-ui,sans-serif;margin:0;background:#f6f5f1;color:#1c2a21}main{max-width:34rem;margin:auto;padding:1.2rem}
h1{font-size:1.5rem;margin:.2rem 0}.card{background:#fff;border-radius:14px;padding:1rem 1.1rem;margin:1rem 0}
table{width:100%;border-collapse:collapse}td,th{text-align:left;padding:.45rem .2rem;border-top:1px solid #e6e3da}th{border:0;font-size:.85rem;color:#5b665f}
button{font:inherit;padding:.6rem 1rem;border:0;border-radius:10px;background:#1c2a21;color:#fff}button:disabled{opacity:.5}small{color:#5b665f}
</style><main><h1 id="head">Connecting&hellip;</h1><small id="sub"></small>
<div class="card"><table><thead><tr><th>When<th>Strength (MMI)<th>Peak</thead><tbody id="list"></tbody></table></div>
<button id="test">Replay a real earthquake</button>
<p><small>This is not an early warning. It reports shaking after it has started. If it's shaking: drop, cover, hold. Strength is estimated from this one sensor; see geonet.org.nz for the official report.</small></p></main><script>
const $=i=>document.getElementById(i),word=m=>m<3.5?'weak':m<4.5?'light':m<5.5?'moderate':m<6.5?'strong':'severe or worse';
async function go(){try{const d=await(await fetch('/api')).json(),n=d.events.find(e=>!e.test);
$('head').textContent=d.testing?'Replaying a recording\u2026':!d.sensor?'No sensor found':'All quiet, listening';
$('sub').textContent=(d.sensor||'Check the four wires')+' \u00b7 trigger ratio '+d.ratio.toFixed(1)+' of 3.0 \u00b7 '+d.bumps+' bumps ignored'+(d.errors?' \u00b7 '+d.errors+' read errors':'');
$('test').disabled=d.testing;
$('list').innerHTML=d.events.map(e=>'<tr><td>'+(e.test?'Test':e.when?new Date(e.when*1000).toLocaleString('en-NZ',{dateStyle:'medium',timeStyle:'short'}):'Clock not set')+'<td>'+e.mmi.toFixed(1)+' '+word(e.mmi)+'<td>'+(e.gal/9.80665).toFixed(1)+'% g').join('')||'<tr><td colspan=3>No earthquakes yet'}catch(e){$('head').textContent='Lost contact with the board'}setTimeout(go,2000)}
$('test').onclick=()=>fetch('/test',{method:'POST'});go()</script></html>)HTML";
