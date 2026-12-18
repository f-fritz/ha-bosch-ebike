#pragma once

// Ride dashboard page. Deliberately plain ES5 + canvas, no libraries and no
// external resources, so it works offline on the phone hotspot and on old
// browsers (iPad Air 1 / iOS 12 Safari). The C++ handler replaces the
// /*CONFIG*/ marker with `var CFG={...};` (entity names + history length).

namespace esphome {
namespace ebike_dashboard {

static const char DASHBOARD_HTML[] = R"EBD(<!DOCTYPE html>
<html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-status-bar-style" content="black">
<meta name="apple-mobile-web-app-title" content="eBike">
<title>eBike Live</title>
<style>
:root{--bg:#000;--card:#121417;--fg:#f2f4f7;--mute:#8a919c;--line:#262a30}
html.light{--bg:#e9ecef;--card:#fff;--fg:#0b0d10;--mute:#5b6370;--line:#d5d9de}
*{box-sizing:border-box;margin:0;padding:0}
html,body{height:100%;background:var(--bg);color:var(--fg);overflow:hidden;
 font-family:-apple-system,"Helvetica Neue",Helvetica,Arial,sans-serif;-webkit-user-select:none;user-select:none}
body{display:-webkit-flex;display:flex;-webkit-flex-direction:column;flex-direction:column;padding:1.2vmin}
#bar{display:-webkit-flex;display:flex;-webkit-align-items:center;align-items:center;font-size:2.8vmin;
 color:var(--mute);padding:0.4vmin 0.8vmin 1.2vmin}
#dot{width:2vmin;height:2vmin;border-radius:50%;background:#d0453a;margin-right:1vmin}
#st{-webkit-flex:1;flex:1}
#age,#sys{margin-right:2vmin}
#sys{font-variant-numeric:tabular-nums}
#clock{color:var(--fg);font-weight:600}
.row{display:-webkit-flex;display:flex;min-height:0}
.main{-webkit-flex:1;flex:1}
.col{display:-webkit-flex;display:flex;-webkit-flex-direction:column;flex-direction:column;-webkit-flex:1;flex:1;min-width:0}
.card{background:var(--card);border-radius:1.6vmin;margin:0.6vmin;padding:1.4vmin 2vmin;
 display:-webkit-flex;display:flex;-webkit-flex-direction:column;flex-direction:column;min-width:0;min-height:0;-webkit-flex:1;flex:1}
.big{-webkit-flex:1.7;flex:1.7}
.lbl{font-size:2.6vmin;color:var(--mute);text-transform:uppercase;letter-spacing:0.08em;
 display:-webkit-flex;display:flex}
.lbl span{-webkit-flex:1;flex:1}
.val{font-weight:700;line-height:1;font-variant-numeric:tabular-nums;white-space:nowrap;font-size:10vmin;margin:0.6vmin 0}
.val small{font-size:0.32em;font-weight:500;color:var(--mute);margin-left:0.25em}
.big .val{font-size:22vmin}
.three .val{font-size:8vmin}
.hide{display:none}
.g{position:relative;-webkit-flex:1;flex:1;min-height:6vmin}
.g canvas{position:absolute;left:0;top:0;width:100%;height:100%}
.foot{-webkit-flex:none;flex:none;height:21vmin}
.foot .val{font-size:9vmin}
#bat-o{height:2.4vmin;border-radius:1.2vmin;background:var(--line);overflow:hidden;margin-top:auto}
#bat-i{height:100%;width:0;background:#3bb54a;-webkit-transition:width .4s;transition:width .4s}
.sub{font-size:2.6vmin;color:var(--mute);margin-top:auto}
.stale .val{opacity:0.35}
@media (orientation:portrait){.main{-webkit-flex-direction:column;flex-direction:column}
 .main .col{-webkit-flex-direction:row;flex-direction:row}}
</style></head><body>
<div id="bar"><div id="dot"></div><div id="st">Connecting&hellip;</div><div id="age"></div><div id="sys"></div><div id="clock"></div></div>
<div class="row main">
 <div class="card big" id="c-speed"><div class="lbl"><span>Speed</span><span id="m-speed" style="text-align:right"></span></div>
  <div class="val"><span id="v-speed">&ndash;</span><small>km/h</small></div><div class="g"><canvas id="g-speed"></canvas></div></div>
 <div class="col" id="col">
  <div class="card" id="c-cadence"><div class="lbl"><span>Cadence</span><span id="m-cadence" style="text-align:right"></span></div>
   <div class="val"><span id="v-cadence">&ndash;</span><small>rpm</small></div><div class="g"><canvas id="g-cadence"></canvas></div></div>
  <div class="card" id="c-power"><div class="lbl"><span>Power</span><span id="m-power" style="text-align:right"></span></div>
   <div class="val"><span id="v-power">&ndash;</span><small>W</small></div><div class="g"><canvas id="g-power"></canvas></div></div>
  <div class="card hide" id="c-torque"><div class="lbl"><span>Torque</span><span id="m-torque" style="text-align:right"></span></div>
   <div class="val"><span id="v-torque">&ndash;</span><small>Nm</small></div><div class="g"><canvas id="g-torque"></canvas></div></div>
 </div>
</div>
<div class="row foot">
 <div class="card" id="c-battery"><div class="lbl"><span>Battery</span></div>
  <div class="val"><span id="v-battery">&ndash;</span><small>%</small></div><div id="bat-o"><div id="bat-i"></div></div></div>
 <div class="card" id="c-odometer"><div class="lbl"><span>Odometer</span></div>
  <div class="val"><span id="v-odometer">&ndash;</span><small>km</small></div><div class="sub" id="trip"></div></div>
</div>
<script>
/*CONFIG*/
(function(){
function $(id){return document.getElementById(id);}
function now(){return new Date().getTime();}
var KEYS=['speed','cadence','power','torque','battery','odometer'];
var DEC={speed:1,cadence:0,power:0,torque:0,battery:0,odometer:1};
// Graph colour and the minimum y-axis top, so idle noise is not blown up.
var GR={speed:{c:'#3fa9f5',top:30},cadence:{c:'#f5a623',top:100},power:{c:'#e8505b',top:250},torque:{c:'#9b6cf0',top:40}};
var N=CFG.history>0?CFG.history:300;
var val={},idmap={},hist={speed:[],cadence:[],power:[]};
// The torque card only exists when a torque sensor is configured; the
// right column then holds three cards with slightly smaller numbers.
if(CFG.torque){hist.torque=[];$('c-torque').className='card';$('col').className+=' three';}
var bike=null,live=false,lastMsg=0,lastData=0,es=null,retry=null,odo0=null;


// Entity ids differ between ESPHome versions ("sensor-x" vs "sensor/Name"),
// so map them by the name that comes with each entity's first event.
function learn(d){
 if(!d.name||!d.id||idmap[d.id])return;
 if(d.id.indexOf('binary_sensor')===0){if(CFG.connected===d.name)idmap[d.id]='connected';return;}
 if(d.id.indexOf('sensor')!==0)return;
 for(var i=0;i<KEYS.length;i++)if(CFG[KEYS[i]]===d.name){idmap[d.id]=KEYS[i];return;}
}

function show(k){
 var v=val[k];
 $('v-'+k).textContent=v==null?'–':v.toFixed(DEC[k]);
 if(k==='battery'){
  var p=v==null?0:Math.max(0,Math.min(100,v));
  $('bat-i').style.width=p+'%';
  $('bat-i').style.background=p<=15?'#d0453a':(p<=30?'#e3a21a':'#3bb54a');
 }else if(k==='odometer'&&v!=null){
  if(odo0==null||v<odo0)odo0=v;
  $('trip').textContent='+'+(v-odo0).toFixed(1)+' km since page opened';
 }
}

function onState(e){
 lastMsg=now();
 var d;try{d=JSON.parse(e.data);}catch(x){return;}
 learn(d);
 var k=idmap[d.id];if(!k)return;
 lastData=lastMsg;
 if(k==='connected'){bike=(d.value===true||d.state==='ON');status();return;}
 val[k]=(typeof d.value==='number'&&isFinite(d.value))?d.value:null;
 show(k);
}
function alive(){lastMsg=now();}

function connect(){
 if(retry){clearTimeout(retry);retry=null;}
 if(es){es.close();es=null;}
 lastMsg=now();
 es=new EventSource('/events');
 es.onopen=function(){live=true;status();};
 // ESPHome asks for a 30 s reconnect delay; reconnect ourselves much sooner.
 es.onerror=function(){
  live=false;status();
  if(es){es.close();es=null;}
  if(!retry)retry=setTimeout(connect,2000);
 };
 es.addEventListener('state',onState);
 es.addEventListener('ping',alive);
 es.addEventListener('log',alive);
}

function status(){
 var t,c;
 if(!live){t='Bridge offline – reconnecting';c='#d0453a';}
 else if(bike===false){t='Bike not connected';c='#e3a21a';}
 else{t='Live';c='#3bb54a';}
 $('st').textContent=t;$('dot').style.background=c;
 var stale=!live||bike===false;
 for(var i=0;i<KEYS.length;i++)$('c-'+KEYS[i]).className=$('c-'+KEYS[i]).className.replace(/ stale/g,'')+(stale?' stale':'');
}

function draw(k){
 var cv=$('g-'+k),r=window.devicePixelRatio||1;
 var W=Math.round(cv.clientWidth*r),H=Math.round(cv.clientHeight*r);
 if(!W||!H)return;
 if(cv.width!==W||cv.height!==H){cv.width=W;cv.height=H;}
 var ctx=cv.getContext('2d'),h=hist[k],top=GR[k].top,mx=null,i,v;
 ctx.clearRect(0,0,W,H);
 for(i=0;i<h.length;i++)if(h[i]!=null&&(mx==null||h[i]>mx))mx=h[i];
 if(mx!=null&&mx*1.1>top)top=mx*1.1;
 $('m-'+k).textContent=mx==null?'':'max '+mx.toFixed(DEC[k]);
 var css=getComputedStyle(document.documentElement);
 ctx.strokeStyle=(css.getPropertyValue('--line')||'#262a30').trim();ctx.lineWidth=r;
 ctx.beginPath();ctx.moveTo(0,H-0.5*r);ctx.lineTo(W,H-0.5*r);ctx.stroke();
 var off=N-h.length,pad=2*r,seg=[];
 function X(j){return (j+off)/(N-1)*W;}
 function Y(y){return H-pad-(y/top)*(H-2*pad);}
 function flush(){
  if(seg.length>1){
   ctx.beginPath();ctx.moveTo(X(seg[0]),H);
   for(var s=0;s<seg.length;s++)ctx.lineTo(X(seg[s]),Y(h[seg[s]]));
   ctx.lineTo(X(seg[seg.length-1]),H);ctx.closePath();
   ctx.globalAlpha=0.18;ctx.fillStyle=GR[k].c;ctx.fill();ctx.globalAlpha=1;
   ctx.beginPath();
   for(s=0;s<seg.length;s++){if(s)ctx.lineTo(X(seg[s]),Y(h[seg[s]]));else ctx.moveTo(X(seg[s]),Y(h[seg[s]]));}
   ctx.strokeStyle=GR[k].c;ctx.lineWidth=2.5*r;ctx.lineJoin='round';ctx.stroke();
  }
  seg=[];
 }
 for(i=0;i<h.length;i++){v=h[i];if(v==null)flush();else seg.push(i);}
 flush();
}

function tick(){
 var t=now(),k;
 if(live&&t-lastMsg>25000){live=false;status();connect();}
 var stale=!live||bike===false;
 for(k in hist){
  hist[k].push(stale||val[k]==null?null:val[k]);
  if(hist[k].length>N)hist[k].splice(0,hist[k].length-N);
  draw(k);
 }
 var a=lastData?Math.round((t-lastData)/1000):-1;
 $('age').textContent=a>=5?'last update '+a+' s ago':'';
 var d=new Date(),m=d.getMinutes();
 $('clock').textContent=d.getHours()+':'+(m<10?'0':'')+m;
}

// Bridge CPU / memory load from the component's own JSON endpoint (never
// published via MQTT). Plain XHR polling; failures just leave it blank.
function pollSys(){
 var x=new XMLHttpRequest();
 x.open('GET',CFG.sys,true);x.timeout=4000;
 x.onload=function(){
  var d;try{d=JSON.parse(x.responseText);}catch(e){return;}
  var t=[];
  if(d.cpu&&d.cpu.length)t.push('CPU '+d.cpu.join(' / ')+' %');
  if(d.heap_total){
   t.push('RAM '+Math.round(100-d.heap_free/d.heap_total*100)+' %');
   t.push('free '+Math.round(d.heap_free/1024)+' kB (min '+Math.round(d.heap_min/1024)+')');
  }
  $('sys').textContent=t.join(' \u00b7 ');
 };
 x.onerror=x.ontimeout=function(){$('sys').textContent='';};
 x.send();
}

// Tap the top bar to switch between dark and light (better in sunlight).
$('bar').onclick=function(){
 var de=document.documentElement;de.className=de.className==='light'?'':'light';
 try{localStorage.setItem('ebd-theme',de.className);}catch(x){}
 for(var k in hist)draw(k);
};
try{if(localStorage.getItem('ebd-theme')==='light')document.documentElement.className='light';}catch(x){}
window.onresize=function(){for(var k in hist)draw(k);};

if(!window.EventSource){$('st').textContent='This browser has no EventSource support';return;}
connect();tick();setInterval(tick,1000);
if(CFG.sys){pollSys();setInterval(pollSys,2000);}
})();
</script></body></html>
)EBD";

}  // namespace ebike_dashboard
}  // namespace esphome
