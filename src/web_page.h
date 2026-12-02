#pragma once

// Configuration page served by the WiFi portal (single file, no external
// resources: the access point has no internet).
static const char kIndexHtml[] = R"HTML(<!doctype html>
<html lang="it">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>USB-CAN Adapter</title>
<style>
:root{--bg:#f4f6f8;--card:#fff;--fg:#1c2430;--mut:#667085;--line:#d9dee5;--acc:#1a5edb;--ok:#18884a;--warn:#c27c00;--err:#c62828}
@media (prefers-color-scheme:dark){:root{--bg:#11151b;--card:#1b222c;--fg:#e6eaf0;--mut:#98a2b3;--line:#2c3644;--acc:#5b8def;--ok:#3fbf73;--warn:#e0a020;--err:#ef5350}}
*{box-sizing:border-box}
body{margin:0;font:15px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:var(--bg);color:var(--fg)}
header{background:var(--acc);color:#fff;padding:14px 16px}
header h1{margin:0;font-size:18px}
header p{margin:2px 0 0;font-size:13px;opacity:.85}
main{max-width:760px;margin:0 auto;padding:12px 16px 90px}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px 16px;margin:12px 0}
h2{font-size:16px;margin:0 0 10px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:8px}
.kv{border:1px solid var(--line);border-radius:8px;padding:8px 10px}
.kv b{display:block;font-size:12px;color:var(--mut);font-weight:500}
.kv span{font-size:16px;font-variant-numeric:tabular-nums}
label{display:block;margin:10px 0 4px;font-size:13px;color:var(--mut)}
input[type=text],input[type=password],input[type=number],select,textarea{width:100%;padding:8px 10px;border:1px solid var(--line);border-radius:8px;background:var(--bg);color:var(--fg);font:inherit}
textarea{min-height:60px;font-family:ui-monospace,Consolas,monospace}
.row{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.chk{display:flex;align-items:center;gap:8px;margin:10px 0;color:var(--fg);font-size:14px}
.chk input{width:18px;height:18px}
.hint{font-size:12px;color:var(--mut);margin:4px 0 0}
.bar{position:fixed;left:0;right:0;bottom:0;background:var(--card);border-top:1px solid var(--line);padding:10px 16px;display:flex;gap:8px;justify-content:center;flex-wrap:wrap}
button{font:inherit;padding:9px 16px;border-radius:8px;border:1px solid var(--line);background:var(--bg);color:var(--fg);cursor:pointer}
button.pri{background:var(--acc);border-color:var(--acc);color:#fff}
#msg{min-height:20px;text-align:center;font-size:14px;margin-top:6px}
.ok{color:var(--ok)}.warn{color:var(--warn)}.err{color:var(--err)}
@media (max-width:480px){.row{grid-template-columns:1fr}}
.lctl{display:flex;flex-wrap:wrap;gap:8px;margin-bottom:8px;align-items:center}
.lctl select{width:auto}
.lctl input[type=text]{flex:1;min-width:150px;width:auto}
#lgBox{height:340px;overflow:auto;border:1px solid var(--line);border-radius:8px;background:var(--bg)}
#lg{margin:0;padding:6px 8px;font:12px/1.4 ui-monospace,Consolas,Menlo,monospace;white-space:pre}
.lfoot{display:flex;justify-content:space-between;align-items:center;gap:8px;margin-top:6px;font-size:12px;color:var(--mut)}
.lfoot button{padding:4px 10px;font-size:13px}
.tk{margin-top:10px;font-size:13px}
.tk summary{cursor:pointer;color:var(--mut)}
.tk pre{margin:6px 0 0;font:12px/1.5 ui-monospace,Consolas,Menlo,monospace;white-space:pre-wrap}
</style>
</head>
<body>
<header><h1>USB-CAN Adapter</h1><p>M5Stack CoreS3 SE &middot; configurazione</p></header>
<main>
<section>
<h2>Stato</h2>
<div class="grid">
<div class="kv"><b>Protocollo</b><span id="sProto">-</span></div>
<div class="kv"><b>Canale</b><span id="sOpen">-</span></div>
<div class="kv"><b>Bitrate</b><span id="sBitrate">-</span></div>
<div class="kv"><b>Modalit&agrave;</b><span id="sMode">-</span></div>
<div class="kv"><b>Stato bus</b><span id="sState">-</span></div>
<div class="kv"><b>TEC / REC</b><span id="sErrCnt">-</span></div>
<div class="kv"><b>RX dal bus</b><span id="sRx">-</span></div>
<div class="kv"><b>TX sul bus</b><span id="sTx">-</span></div>
<div class="kv"><b>Errori / arbitraggi persi</b><span id="sErr">-</span></div>
<div class="kv"><b>RX persi: hw / driver / coda / PC</b><span id="sLost">-</span></div>
<div class="kv"><b>TX persi: rifiutati / bus</b><span id="sTxLost">-</span></div>
<div class="kv"><b>Coda verso PC (picco)</b><span id="sQueue">-</span></div>
<div class="kv"><b>PC</b><span id="sPc">-</span></div>
<div class="kv"><b>Acceso da</b><span id="sUp">-</span></div>
<div class="kv"><b>Core CAN</b><span id="sCore">-</span></div>
</div>
<details class="tk"><summary>Task per core</summary><pre id="sTasks">-</pre>
<p class="hint">Il core del CAN deve contenere solo <code>can</code>, <code>ipc</code> e <code>IDLE</code> (task del sistema operativo). Tra parentesi la priorit&agrave;.</p></details>
</section>

<section>
<h2>Frame in tempo reale</h2>
<div class="lctl">
<button id="lgRun">Pausa</button>
<button id="lgClear">Pulisci</button>
<button id="lgSave">Salva .txt</button>
<select id="lgDir"><option value="0">RX e TX</option><option value="1">Solo RX</option><option value="2">Solo TX</option></select>
<input type="text" id="lgIds" placeholder="Filtro ID (es. 7E8, 18DAF110)" spellcheck="false" autocomplete="off">
</div>
<div id="lgBox"><pre id="lg"></pre></div>
<div class="lfoot"><span id="lgInfo">-</span><button id="lgEnd" hidden>Vai agli ultimi</button></div>
<p class="hint">Tempo in secondi dall'accensione. Scorrendo verso l'alto la lista si ferma; torna in fondo (o premi &quot;Vai agli ultimi&quot;) per seguire di nuovo i frame. La pagina tiene gli ultimi 5000 frame.</p>
</section>

<section>
<h2>CAN</h2>
<div class="row">
<div><label>Velocit&agrave;</label><select data-k="speed" id="speed">
<option value="1">1 Mbit/s</option><option value="2">800 kbit/s</option><option value="3">500 kbit/s</option>
<option value="4">400 kbit/s</option><option value="5">250 kbit/s</option><option value="6">200 kbit/s</option>
<option value="7">125 kbit/s</option><option value="8">100 kbit/s</option><option value="9">50 kbit/s</option>
<option value="10">20 kbit/s</option><option value="11">10 kbit/s</option><option value="12">5 kbit/s</option>
</select></div>
<div><label>Modalit&agrave;</label><select data-k="mode">
<option value="0">Normal</option><option value="1">Loopback (riceve i propri frame)</option>
<option value="2">Silent (solo ascolto)</option><option value="3">Loopback + silent (bus non toccato)</option>
</select></div>
</div>
<div class="chk"><input type="checkbox" data-k="retransmit" id="retransmit"><label for="retransmit" style="margin:0">Ritrasmissione automatica (disattivata = &quot;Send once&quot;)</label></div>
<div class="row">
<div><label>Tipo frame del filtro</label><select data-k="frameType"><option value="1">Standard (11 bit)</option><option value="2">Esteso (29 bit)</option></select></div>
<div><label>Formato dati verso il PC</label><select data-k="fixed"><option value="0">Variabile (come python-can)</option><option value="1">Fisso 20 byte</option></select></div>
</div>
<div class="row">
<div><label>Filter ID (esadecimale)</label><input type="text" data-k="filterId" spellcheck="false"></div>
<div><label>Mask ID (esadecimale, 0 = tutto)</label><input type="text" data-k="maskId" spellcheck="false"></div>
</div>
<p class="hint">Un frame passa se (ID &amp; mask) = (filter &amp; mask) ed &egrave; del tipo indicato.</p>
<div class="row">
<div><label>Lista ID</label><select data-k="idMode"><option value="0">Disattivata</option><option value="16">Ricevi solo questi ID</option><option value="17">Blocca questi ID</option></select></div>
<div><label>ID (esadecimali, separati da virgola, max 100)</label><textarea data-k="ids" spellcheck="false"></textarea></div>
</div>
<div class="chk"><input type="checkbox" data-k="forwardAtBoot" id="fab"><label for="fab" style="margin:0">Invia i frame al PC subito all'accensione, senza aspettare un comando dal software</label></div>
<label>Protocollo all'accensione</label>
<select data-k="protocol"><option value="seeed">Seeed USB-CAN Analyzer (binario)</option><option value="slcan">SLCAN / Lawicel (ASCII)</option></select>
<p class="hint">Il protocollo viene comunque riconosciuto automaticamente da quello che invia il PC.</p>
</section>

<section>
<h2>SLCAN</h2>
<div class="row">
<div><label>Bitrate per &quot;O&quot; senza &quot;S&quot;</label><select data-k="slcanBitrate" id="slcanBitrate">
<option value="0">S0 - 10 kbit/s</option><option value="1">S1 - 20 kbit/s</option><option value="2">S2 - 50 kbit/s</option>
<option value="3">S3 - 100 kbit/s</option><option value="4">S4 - 125 kbit/s</option><option value="5">S5 - 250 kbit/s</option>
<option value="6">S6 - 500 kbit/s</option><option value="7">S7 - 800 kbit/s</option><option value="8">S8 - 1 Mbit/s</option>
<option value="9">S9 - 83.3 kbit/s</option></select></div>
<div>
<div class="chk"><input type="checkbox" data-k="slcanTs" id="slts"><label for="slts" style="margin:0">Timestamp (Z1)</label></div>
<div class="chk"><input type="checkbox" data-k="slcanAckZ" id="slz"><label for="slz" style="margin:0">Risposta z/Z dopo un invio (X1)</label></div>
</div>
</div>
</section>

<section>
<h2>Display</h2>
<div class="row">
<div><label>Luminosit&agrave; (<span id="brv"></span>)</label><input type="range" min="10" max="255" data-k="brightness" id="brightness" style="width:100%"></div>
<div><label>Spegni lo schermo dopo (minuti, 0 = mai)</label><input type="number" min="0" max="1440" data-k="backlightOff"></div>
</div>
<div class="chk"><input type="checkbox" data-k="flipped" id="flip"><label for="flip" style="margin:0">Schermo capovolto (180&deg;)</label></div>
<label>Righe da mostrare</label>
<div class="chk"><input type="checkbox" data-k="showBus" id="shb"><label for="shb" style="margin:0">Stato del bus e TEC/REC</label></div>
<div class="chk"><input type="checkbox" data-k="showCounters" id="shc"><label for="shc" style="margin:0">Contatori RX/TX e frame al secondo</label></div>
<div class="chk"><input type="checkbox" data-k="showErrors" id="she"><label for="she" style="margin:0">Errori e frame persi</label></div>
<div class="chk"><input type="checkbox" data-k="showHost" id="shh"><label for="shh" style="margin:0">Collegamento PC e formato</label></div>
<div class="row">
<div><label>Area frame</label><select data-k="frameView"><option value="1">Ultimi frame</option><option value="2">Tabella per ID (ultimo valore e periodo)</option><option value="0">Nascosta</option></select></div>
<div><label>Frame da mostrare</label><select data-k="frameDir"><option value="0">Ricevuti e inviati</option><option value="1">Solo ricevuti dal bus</option><option value="2">Solo inviati dal PC</option></select></div>
</div>
</section>

<section>
<h2>WiFi</h2>
<div class="row">
<div><label>Nome rete (SSID)</label><input type="text" data-k="ssid" maxlength="32" spellcheck="false" autocomplete="off"></div>
<div><label>Password (8-63 caratteri)</label><input type="password" data-k="password" id="pw" maxlength="63" spellcheck="false" autocomplete="new-password"></div>
</div>
<div class="chk"><input type="checkbox" id="showpw"><label for="showpw" style="margin:0">Mostra password</label></div>
<div class="row">
<div><label>Canale</label><input type="number" min="1" max="13" data-k="channel"></div>
<div><div class="chk" style="margin-top:32px"><input type="checkbox" data-k="wifiBoot" id="wb"><label for="wb" style="margin:0">Attiva il WiFi all'accensione</label></div></div>
</div>
<p class="hint">Cambiando nome, password o canale la rete riparte: ricollegati con i nuovi dati.</p>
</section>
<div id="msg"></div>
</main>
<div class="bar">
<button class="pri" id="save">Salva</button>
<button id="reset">Azzera contatori</button>
<button id="defaults">Ripristina impostazioni</button>
<button id="reboot">Riavvia</button>
</div>
<script>
const $=id=>document.getElementById(id);
const fields=()=>document.querySelectorAll('[data-k]');
const MODES=['Normal','Silent (solo ascolto)','Loopback','Loopback + silent'];   // CanMode order
let rev=0;
const STATES={active:['OK (error active)','ok'],warning:['Error warning','warn'],passive:['Error passive','warn'],busoff:['Bus off','err'],recovering:['Recupero bus-off','err'],closed:['Chiuso','']};
let prev=null;
function msg(t,c){const m=$('msg');m.textContent=t;m.className=c||'';}
function fmtRate(b){if(!b)return '-';if(b%1000000==0)return b/1000000+' Mbit/s';if(b%1000==0)return b/1000+' kbit/s';return (b/1000).toFixed(1)+' kbit/s';}
function fill(c){
  if(c.speed==0&&!$('speed').querySelector('option[value="0"]')){const o=document.createElement('option');o.value='0';o.textContent='Manuale (impostata dal PC)';$('speed').prepend(o);}
  if(c.slcanBitrate==255&&!$('slcanBitrate').querySelector('option[value="255"]')){const o=document.createElement('option');o.value='255';o.textContent='Personalizzato (sxxyy dal PC)';$('slcanBitrate').prepend(o);}
  fields().forEach(e=>{const v=c[e.dataset.k];if(v===undefined)return;
    if(e.type==='checkbox')e.checked=!!v;else if(typeof v==='boolean')e.value=v?'1':'0';else e.value=v;});
  $('brv').textContent=$('brightness').value;
}
function collect(){const p=new URLSearchParams();fields().forEach(e=>p.set(e.dataset.k,e.type==='checkbox'?(e.checked?'1':'0'):e.value));p.set('rev',rev);return p;}
async function load(){try{const c=await (await fetch('/api/config')).json();rev=c.rev;fill(c);}catch(e){msg('Impossibile leggere la configurazione','err');}}
async function post(url,body){const r=await fetch(url,{method:'POST',body:body});const j=await r.json().catch(()=>({ok:false,error:'Risposta non valida'}));if(!r.ok||!j.ok)throw new Error(j.error||('Errore '+r.status));return j;}
$('save').onclick=async()=>{try{const j=await post('/api/config',collect());
  if(j.canSkipped){msg('Le impostazioni CAN sono state cambiate dal PC mentre la pagina era aperta: non le ho toccate. Ricarico i valori attuali, controlla e salva di nuovo. Display e WiFi sono stati salvati.','warn');}
  else msg(j.wifiRestart?'Salvato. La rete WiFi riparte: ricollegati con i nuovi dati.':'Impostazioni salvate.','ok');
  setTimeout(load,700);}catch(e){msg(e.message,'err');}};
$('reset').onclick=async()=>{try{await post('/api/action',new URLSearchParams({do:'reset'}));prev=null;msg('Contatori azzerati.','ok');}catch(e){msg(e.message,'err');}};
$('defaults').onclick=async()=>{if(!confirm('Riportare CAN e display alle impostazioni di fabbrica? Le credenziali WiFi restano.'))return;try{await post('/api/action',new URLSearchParams({do:'defaults'}));msg('Impostazioni ripristinate.','ok');setTimeout(load,1500);}catch(e){msg(e.message,'err');}};
$('reboot').onclick=async()=>{if(!confirm('Riavviare l\'adattatore? Il WiFi si riattiva solo se impostato all\'accensione.'))return;try{await post('/api/action',new URLSearchParams({do:'reboot'}));msg('Riavvio in corso...','warn');}catch(e){msg(e.message,'err');}};
$('brightness').oninput=()=>{$('brv').textContent=$('brightness').value;};
$('showpw').onchange=()=>{$('pw').type=$('showpw').checked?'text':'password';};
async function poll(){
  try{const s=await (await fetch('/api/status')).json();const now=Date.now();
    let rxr='',txr='';if(prev&&s.rx>=prev.rx&&s.tx>=prev.tx){const dt=(now-prev.t)/1000;rxr=' ('+Math.round((s.rx-prev.rx)/dt)+'/s)';txr=' ('+Math.round((s.tx-prev.tx)/dt)+'/s)';}
    prev={rx:s.rx,tx:s.tx,t:now};
    $('sProto').textContent=s.protocol=='slcan'?'SLCAN':'Seeed';
    const o=$('sOpen');o.textContent=s.open?'Aperto':(s.openFailed?'Errore':'Chiuso');o.className=s.open?'ok':(s.openFailed?'err':'');
    $('sBitrate').textContent=fmtRate(s.bitrate);$('sMode').textContent=MODES[s.mode]||'-';
    const st=STATES[s.state]||['-',''];const e=$('sState');e.textContent=st[0];e.className=st[1];
    $('sErrCnt').textContent=s.tec+' / '+s.rec;$('sRx').textContent=s.rx+rxr;$('sTx').textContent=s.tx+txr;
    $('sErr').textContent=s.busErrors+' / '+s.arbLost;$('sLost').textContent=s.lostHw+' / '+s.lostDrv+' / '+s.lostBuf+' / '+s.lostPc;$('sTxLost').textContent=s.txRejected+' / '+s.txBus;$('sQueue').textContent=s.rxPeak+' / '+s.rxCap;
    const pc=$('sPc');pc.textContent={active:'Attivo',idle:'Inattivo',notreading:'Non legge'}[s.pc];pc.className=s.pc=='notreading'?'warn':(s.pc=='active'?'ok':'');
    const u=s.uptime;$('sUp').textContent=Math.floor(u/3600)+'h '+Math.floor(u%3600/60)+'m '+(u%60)+'s';
    if(s.canCore!==undefined){let ct='core '+s.canCore+(s.coreOk?' riservato':' NON riservato');
      const sep=' '+String.fromCharCode(183)+' ';
      if(!s.canTaskOk)ct+=sep+'task CAN fuori posto';
      if(s.canIrq<0)ct+=sep+'interrupt CAN non installato';else if(s.canIrq!=s.canCore)ct+=sep+'interrupt CAN su core '+s.canIrq;
      if(s.coreForeign)ct+=sep+'presenti: '+s.coreForeign;
      const co=$('sCore');co.textContent=ct;co.className=s.coreOk?'ok':'err';
      const g={};(s.tasks||'').split(';').filter(x=>x).forEach(t=>{const p=t.split(',');(g[p[1]]=g[p[1]]||[]).push(p[0]+' ('+p[2]+')');});
      $('sTasks').textContent=Object.keys(g).sort().map(c=>(c<0?'core libero':'core '+c)+(c==s.canCore?' (CAN)':'')+': '+g[c].join(', ')).join('\n');}
  }catch(e){}
  setTimeout(poll,1000);
}
// Live frame log: polls /api/frames, keeps the last LG_MAX frames, follows the
// newest while the list is scrolled to the bottom.
const LG_MAX=5000;
let lgSince=null,lgRunning=true,lgEnts=[],lgFollow=true,lgNew=0,lgIdSet=null;
const hx=(n,w)=>n.toString(16).toUpperCase().padStart(w,'0');
function lgLine(e){
  if(e.gap)return e.gap;
  const d=e.r?'RTR':e.d.replace(/(..)(?=.)/g,'$1 ');
  return (e.t/1000).toFixed(3).padStart(10)+'  '+(e.tx?'TX':'RX')+'  '+(e.x?hx(e.id,8):hx(e.id,3).padEnd(8))+'  ['+e.l+']  '+d;
}
function lgWanted(e){
  if(e.gap)return true;
  const dir=$('lgDir').value;
  if((dir=='1'&&e.tx)||(dir=='2'&&!e.tx))return false;
  return !lgIdSet||lgIdSet.has(e.id);
}
function lgAtBottom(){const b=$('lgBox');return b.scrollTop+b.clientHeight>=b.scrollHeight-8;}
function lgInfo(){
  $('lgInfo').textContent=lgEnts.filter(e=>!e.gap).length+' frame'+(lgRunning?'':' (in pausa)');
  const b=$('lgEnd');b.hidden=lgFollow;if(!lgFollow)b.textContent=lgNew?'Vai agli ultimi ('+lgNew+' nuovi)':'Vai agli ultimi';
}
function lgRender(){
  $('lg').textContent=lgEnts.filter(lgWanted).map(lgLine).join('\n');
  lgNew=0;
  if(lgFollow){const b=$('lgBox');b.scrollTop=b.scrollHeight;}
  lgInfo();
}
$('lgBox').onscroll=()=>{const f=lgAtBottom();if(f===lgFollow)return;lgFollow=f;if(f)lgRender();else lgInfo();};
$('lgEnd').onclick=()=>{lgFollow=true;lgRender();};
$('lgRun').onclick=()=>{lgRunning=!lgRunning;$('lgRun').textContent=lgRunning?'Pausa':'Riprendi';lgInfo();};
$('lgClear').onclick=()=>{lgEnts=[];lgRender();};
$('lgDir').onchange=lgRender;
$('lgIds').oninput=()=>{const v=$('lgIds').value.split(/[\s,;]+/).filter(s=>s).map(s=>parseInt(s,16)).filter(n=>!isNaN(n));lgIdSet=v.length?new Set(v):null;lgRender();};
$('lgSave').onclick=()=>{const a=document.createElement('a');
  a.href=URL.createObjectURL(new Blob([lgEnts.filter(lgWanted).map(lgLine).join('\r\n')+'\r\n'],{type:'text/plain'}));
  a.download='can-frames.txt';document.body.appendChild(a);a.click();setTimeout(()=>{URL.revokeObjectURL(a.href);a.remove();},1000);};
async function lgPoll(){
  let more=false;
  if(lgRunning&&!document.hidden){
    try{
      const r=await fetch('/api/frames?max=500'+(lgSince===null?'':'&since='+lgSince),{cache:'no-store'});
      const lines=r.ok?(await r.text()).split('\n'):[''];
      if(lines[0][0]==='#'){
        const h=lines[0].slice(1).split(',').map(Number);   // next, skipped, restart
        if(h[2])lgEnts.push({gap:'----- adattatore riavviato -----'});
        else if(h[1])lgEnts.push({gap:'----- '+h[1]+' frame non mostrati -----'});
        let n=0;
        for(let i=1;i<lines.length;i++){const p=lines[i].split(',');if(p.length<5)continue;const f=+p[1];
          lgEnts.push({t:+p[0],tx:f&1,x:f&2,r:f&4,id:parseInt(p[2],16),l:+p[3],d:p[4]});n++;}
        if(lgEnts.length>LG_MAX)lgEnts.splice(0,lgEnts.length-LG_MAX);
        lgSince=h[0];more=n>=500;
        if(n||h[1]||h[2]){if(lgFollow)lgRender();else{lgNew+=n;lgInfo();}}
      }
    }catch(e){}
  }
  setTimeout(lgPoll,more?40:250);
}
load();poll();lgPoll();
</script>
</body>
</html>
)HTML";
