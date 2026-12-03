#pragma once

#include <Arduino.h>

// Página de manutenção servida em GET / : status, configuração de rede
// (Ethernet ou Wi-Fi, IP, hostname, ID, token) e
// gravação de firmware (OTA). As chamadas à API usam o token informado na
// própria página (header "Authorization: Bearer <token>").
static const char WEB_UI_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="pt-br"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Inter Loki</title>
<style>
body{font-family:system-ui,sans-serif;margin:0;background:#f2f3f5;color:#222}
main{max-width:560px;margin:0 auto;padding:16px}
h1{font-size:1.3em;margin:8px 0 16px}
section{background:#fff;border-radius:8px;padding:16px;margin-bottom:16px;box-shadow:0 1px 3px #0002}
h2{font-size:1.05em;margin:0 0 12px}
label{display:block;margin:8px 0 2px;font-size:.9em}
input[type=text],input[type=password]{width:100%;box-sizing:border-box;padding:7px;border:1px solid #bbb;border-radius:4px}
button{margin-top:12px;padding:8px 14px;border:0;border-radius:4px;background:#1565c0;color:#fff;cursor:pointer}
button.sec{background:#666}button:disabled{opacity:.5}
table{width:100%;border-collapse:collapse;font-size:.92em}td{padding:3px 0}td:first-child{color:#666;width:45%}
.msg{margin-top:10px;font-size:.9em}.ok{color:#2e7d32}.err{color:#c62828}
progress{width:100%;margin-top:10px}
.badge{display:inline-block;padding:1px 8px;border-radius:10px;color:#fff;font-size:.85em}
.auto{background:#c62828}.manual{background:#666}
</style></head><body><main>
<h1>Inter Loki - manutenção</h1>

<section><h2>Acesso</h2>
<label>Token</label><input id="tok" type="password" autocomplete="current-password">
<button onclick="saveTok()">Entrar</button><div id="authMsg" class="msg"></div>
</section>

<section><h2>Status</h2><table id="st"><tr><td>-</td></tr></table>
<button class="sec" onclick="loadStatus()">Atualizar</button></section>

<section><h2>Rede (salva na flash)</h2>
<label>Interface</label>
<label><input id="m_eth" type="radio" name="netmode" onchange="toggleWifi()"> Ethernet (cabo)</label>
<label><input id="m_wifi" type="radio" name="netmode" onchange="toggleWifi()"> Wi-Fi</label>
<div id="wf">
<label>Rede Wi-Fi (SSID)</label><input id="ssid" type="text" list="ssids" autocomplete="off">
<datalist id="ssids"></datalist>
<button class="sec" id="scanBtn" onclick="scan()">Procurar redes</button><div id="scanMsg" class="msg"></div>
<label>Senha do Wi-Fi <span id="pwInfo"></span></label><input id="wpass" type="password" autocomplete="new-password">
</div>
<label>Endereço IP</label>
<label><input id="dhcp" type="radio" name="mode" onchange="toggleIp()"> DHCP</label>
<label><input id="static" type="radio" name="mode" onchange="toggleIp()"> IP fixo</label>
<div id="ipf">
<label>IP</label><input id="ip" type="text">
<label>Gateway</label><input id="gateway" type="text">
<label>Máscara</label><input id="subnet" type="text">
<label>DNS</label><input id="dns" type="text">
</div>
<label>Hostname</label><input id="hostname" type="text">
<label>ID do dispositivo</label><input id="device_id" type="text">
<label>Novo token (vazio = manter)</label><input id="newtok" type="password" autocomplete="new-password">
<button onclick="saveCfg()">Salvar e reiniciar</button><div id="cfgMsg" class="msg"></div>
</section>

<section><h2>Gravar firmware</h2>
<input id="fw" type="file" accept=".bin">
<button id="upBtn" onclick="upload()">Gravar</button>
<progress id="prog" value="0" max="100" hidden></progress><div id="fwMsg" class="msg"></div>
</section>

<section><h2>Sistema</h2><button class="sec" onclick="restart()">Reiniciar</button>
<div id="sysMsg" class="msg"></div></section>
</main><script>
const $=id=>document.getElementById(id);
let token=sessionStorage.getItem('tok')||'';$('tok').value=token;
function msg(id,t,ok){$(id).textContent=t;$(id).className='msg '+(ok?'ok':'err')}
function hdr(){return{'Authorization':'Bearer '+token}}
function saveTok(){token=$('tok').value;sessionStorage.setItem('tok',token);loadStatus();loadCfg()}
async function api(path,opt={}){opt.headers=Object.assign(hdr(),opt.headers||{});
 const r=await fetch(path,opt);const j=await r.json().catch(()=>({}));
 if(r.status==401){msg('authMsg','Token inválido',false);throw new Error('401')}
 if(!r.ok)throw new Error(j.error||('HTTP '+r.status));return j}
async function loadStatus(){try{const s=await api('/status');msg('authMsg','Conectado',true);
 const rows=[['Modo','<span class="badge '+s.mode+'">'+(s.mode=='auto'?'automático':'manual')+'</span>'],
 ['Chave em PULSA',s.switch_pulse?'sim':'não'],['Firmware',s.version],['Placa',s.board||'—'],['ID',s.device_id],['Hostname',s.device],
 ['Interface',s.net_mode=='wifi'?'Wi-Fi '+(s.ssid||'')+(s.link?' ('+s.rssi+' dBm)':' (desconectado)'):s.eth_ok===false?'Ethernet parada (LAN8720 não iniciou)':'Ethernet'+(s.link?' '+s.link_mbps+' Mbps':' (sem link)')],
 ['IP',(s.ip||'—')+(s.static_ip?' (fixo)':' (DHCP)')],['Máscara',s.subnet||'—'],['Gateway',s.gateway||'—'],
 ['DNS',s.dns||'—'],['MAC',s.mac],['Endereço PHY',s.phy_addr],
 ['Clientes WebSocket',s.clients],['Uptime',s.uptime_s+' s'],['Heap livre',s.heap+' B'],
 ['Relés',s.relays.map((v,i)=>(i+1)+':'+(v?'ON':'off')).join('  ')]];
 $('st').innerHTML=rows.map(r=>'<tr><td>'+r[0]+'</td><td>'+r[1]+'</td></tr>').join('')}catch(e){}}
function toggleIp(){$('ipf').hidden=$('dhcp').checked}
function toggleWifi(){$('wf').hidden=!$('m_wifi').checked}
let pwSaved=false;
async function scan(){$('scanBtn').disabled=true;msg('scanMsg','Procurando...',true);
 try{await api('/api/wifi/scan',{method:'POST'});let r;
  for(let i=0;i<20;i++){await new Promise(f=>setTimeout(f,1000));r=await api('/api/wifi/scan');if(!r.running)break}
  const dl=$('ssids');dl.replaceChildren(...r.networks.map(n=>{const o=document.createElement('option');
   o.value=n.ssid;o.label=n.rssi+' dBm'+(n.secure?'':' (aberta)');return o}));
  msg('scanMsg',r.networks.length+' rede(s) - clique no campo SSID para escolher',true)}
 catch(e){msg('scanMsg',e.message,false)}$('scanBtn').disabled=false}
async function loadCfg(){try{const c=await api('/api/config');$(c.static_ip?'static':'dhcp').checked=true;
 $(c.net_mode=='wifi'?'m_wifi':'m_eth').checked=true;$('ssid').value=c.wifi_ssid||'';pwSaved=c.wifi_has_password;
 $('pwInfo').textContent=pwSaved?'(vazio = manter a salva)':'(vazio = rede aberta)';
 for(const k of['ip','gateway','subnet','dns','hostname','device_id'])$(k).value=c[k];toggleIp();toggleWifi()}catch(e){}}
async function saveCfg(){const b={static_ip:$('static').checked,hostname:$('hostname').value,device_id:$('device_id').value,
 net_mode:$('m_wifi').checked?'wifi':'eth',wifi_ssid:$('ssid').value};if($('wpass').value)b.wifi_password=$('wpass').value;
 if(b.net_mode=='wifi'&&!b.wifi_ssid)return msg('cfgMsg','Informe a rede Wi-Fi',false);
 for(const k of['ip','gateway','subnet','dns'])b[k]=$(k).value;if($('newtok').value)b.token=$('newtok').value;
 if(!confirm('Gravar configuração e reiniciar o módulo?'+(b.net_mode=='wifi'?'
Ele vai se conectar ao Wi-Fi "'+b.wifi_ssid+'".':'')))return;
 try{await api('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b)});
 if(b.token){token=b.token;sessionStorage.setItem('tok',token);$('tok').value=token}$('wpass').value='';
 msg('cfgMsg','Salvo. Reiniciando... '+(b.static_ip?'acesse http://'+b.ip+'/':'verifique o IP no DHCP'),true)}
 catch(e){msg('cfgMsg',e.message,false)}}
function upload(){const f=$('fw').files[0];if(!f)return msg('fwMsg','Selecione o arquivo .bin',false);
 if(!confirm('Gravar '+f.name+'? Os relés serão desligados e o módulo reiniciará.'))return;
 const x=new XMLHttpRequest(),fd=new FormData();fd.append('firmware',f,f.name);
 x.open('POST','/api/update');x.setRequestHeader('Authorization','Bearer '+token);
 $('prog').hidden=false;$('upBtn').disabled=true;
 x.upload.onprogress=e=>{if(e.lengthComputable)$('prog').value=e.loaded*100/e.total};
 x.onload=()=>{$('upBtn').disabled=false;let j={};try{j=JSON.parse(x.responseText)}catch(e){}
  if(x.status==200)msg('fwMsg','Firmware gravado. Reiniciando...',true);else msg('fwMsg',j.error||('HTTP '+x.status),false)};
 x.onerror=()=>{$('upBtn').disabled=false;msg('fwMsg','Falha na conexão',false)};x.send(fd)}
async function restart(){if(!confirm('Reiniciar o módulo?'))return;
 try{await api('/api/restart',{method:'POST'});msg('sysMsg','Reiniciando...',true)}catch(e){msg('sysMsg',e.message,false)}}
toggleWifi();if(token){loadStatus();loadCfg()}
</script></body></html>)HTML";
