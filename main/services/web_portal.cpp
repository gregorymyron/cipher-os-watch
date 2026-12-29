#include "services/web_portal.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "hal/board_hal.hpp"
#include "services/ai_agent.hpp"
#include "services/ble_radar.hpp"
#include "services/config_store.hpp"
#include "services/data_sync.hpp"
#include "services/wifi_recon.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "WEB_PORTAL";
httpd_handle_t s_server = nullptr;

static const char INDEX_HTML[] = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CIPHER//OS v2.0 Command Deck</title>
<style>
:root{--bg:#06090f;--card:#0e1520;--bdr:#1e2d40;--cyn:#00f0ff;--grn:#00ff88;--amb:#ffb000;--red:#ff2a55;--pur:#b86bff;--txt:#e6f1ff;--mut:#7c90a8}
*{box-sizing:border-box;font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}
body{margin:0;background:var(--bg);color:var(--txt);padding:14px;max-width:820px;margin:auto}
h1{font-size:20px;letter-spacing:2px;color:var(--cyn);margin:4px 0 12px;display:flex;justify-content:space-between;align-items:center}
.badge{font-size:11px;padding:3px 8px;border:1px solid var(--grn);color:var(--grn);border-radius:4px}
.toast{position:sticky;top:8px;z-index:99;display:none;background:#092418;border:1px solid var(--grn);color:var(--grn);padding:10px 14px;border-radius:8px;margin-bottom:10px;font-size:13px;font-weight:700}
.toast.err{background:#2d0d16;border-color:var(--red);color:var(--red)}
.tabs{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:12px}
.tab{background:var(--card);border:1px solid var(--bdr);color:var(--mut);padding:8px 11px;border-radius:6px;cursor:pointer;font-size:12px}
.tab.active{border-color:var(--cyn);color:var(--cyn)}
.panel{display:none;background:var(--card);border:1px solid var(--bdr);border-radius:10px;padding:14px;margin-bottom:14px}
.panel.active{display:block}
label{display:block;font-size:11px;color:var(--mut);margin:10px 0 4px;text-transform:uppercase}
input,textarea,select{width:100%;background:#070b12;border:1px solid var(--bdr);color:var(--txt);padding:9px;border-radius:6px;font-size:13px}
textarea{min-height:88px;resize:vertical}
.row{display:grid;grid-template-columns:1fr 1fr;gap:10px}
@media(max-width:520px){.row{grid-template-columns:1fr}}
button{background:linear-gradient(135deg,#00c4d4,#0080ff);color:#000;font-weight:700;border:0;padding:10px 14px;border-radius:6px;cursor:pointer;margin-top:12px;font-size:13px}
button.sec{background:#152233;color:var(--cyn);border:1px solid var(--bdr)}
button.grn{background:#0b2b1c;color:var(--grn);border:1px solid var(--grn)}
button.warn{background:#2d121a;color:var(--red);border:1px solid var(--red)}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:8px}
.stat{background:#080d15;border:1px solid var(--bdr);padding:10px;border-radius:8px}
.stat .k{font-size:10px;color:var(--mut)}.stat .v{font-size:15px;color:var(--grn);margin-top:3px}
.presets{display:flex;gap:6px;flex-wrap:wrap;margin-top:6px}
.presets button{margin:0;padding:5px 9px;font-size:11px}
pre{background:#05080d;border:1px solid var(--bdr);padding:10px;border-radius:6px;overflow:auto;font-size:12px;color:var(--grn);white-space:pre-wrap}
table{width:100%;border-collapse:collapse;font-size:12px;margin-top:8px}
th,td{text-align:left;padding:6px;border-bottom:1px solid #162233}
th{color:var(--cyn);font-size:11px}
.flist a{color:var(--cyn);text-decoration:none;display:block;padding:6px 0;border-bottom:1px solid #131e2c;font-size:13px}
.msg{margin-top:8px;font-size:12px;color:var(--amb)}
.tag{display:inline-block;padding:2px 6px;border-radius:4px;font-size:10px;border:1px solid var(--bdr)}
.tag.up{color:var(--grn);border-color:var(--grn)}
.tag.loc{color:var(--amb);border-color:var(--amb)}
</style></head><body>
<h1><span>CIPHER//OS v2.4.0</span><span class="badge" id="hdr">ONLINE</span></h1>
<div id="toast" class="toast"></div>
<div class="tabs">
  <div class="tab active" onclick="showTab('tele',this)">TELEMETRY</div>
  <div class="tab" onclick="showTab('intel',this)">INTEL &amp; SYNC</div>
  <div class="tab" onclick="showTab('ai',this)">GHOST AI</div>
  <div class="tab" onclick="showTab('net',this)">WI-FI &amp; OS</div>
  <div class="tab" onclick="showTab('vault',this)">2FA &amp; MACROS</div>
  <div class="tab" onclick="showTab('files',this)">FILES</div>
  <div class="tab" onclick="showTab('ota',this)">OTA FLASH</div>
</div>

<div id="tele" class="panel active">
  <div class="grid" id="stats"></div>
  <div style="margin-top:10px">
    <button class="sec" onclick="loadTele()">Refresh</button>
    <button class="sec" onclick="refreshWeather()">Sync Weather</button>
    <button class="warn" onclick="fetch('/api/reboot',{method:'POST'});toast('Rebooting watch...')">Reboot Watch</button>
  </div>
</div>

<div id="intel" class="panel">
  <div class="msg" style="margin-top:0;color:var(--cyn)">Auto-logs Wi-Fi Scans, BLE Trackers/Flippers &amp; Deauth IDS alerts to watch storage AND auto-uploads when online.</div>
  <label>Auto-Upload Webhook URL (ntfy.sh, Discord Webhook, or Custom JSON POST)</label>
  <input id="webhook_url" placeholder="https://ntfy.sh/my-cipher-watch  or  https://discord.com/api/webhooks/...">
  <div class="presets">
    <button class="sec" onclick="wPreset('ntfy')">ntfy.sh Phone Push (Free)</button>
    <button class="sec" onclick="wPreset('discord')">Discord Webhook</button>
    <button class="sec" onclick="wPreset('clear')">Disable URL</button>
  </div>
  <label><input type="checkbox" id="auto_upload_intel" style="width:auto"> Auto-Upload Collected Intel &amp; Alerts Over Wi-Fi</label>
  <div>
    <button onclick="saveCfg()">Save Webhook</button>
    <button class="grn" onclick="testWebhook()">Send Test Push</button>
    <button class="sec" onclick="loadIntel()">Refresh Intel</button>
  </div>
  <div style="margin-top:10px">
    <a href="/api/export/wigle.csv" download="cipher_wigle.csv"><button class="grn" type="button">★ Export WiGLE-1.4 (Wardrive Go)</button></a>
    <a href="/api/export/wifi.csv" download="cipher_wifi.csv"><button class="sec" type="button">Export Wi-Fi CSV</button></a>
    <a href="/api/export/ble.csv" download="cipher_ble.csv"><button class="sec" type="button">Export BLE CSV</button></a>
  </div>
  <div class="msg" id="intel_stat"></div>
  <label>Recent Intel Feed</label>
  <div id="intel_feed"></div>
  <label>Collected Wi-Fi Access Points</label>
  <div id="wifi_tbl"></div>
  <label>Collected BLE Radar Devices</label>
  <div id="ble_tbl"></div>
</div>

<div id="ai" class="panel">
  <div class="presets">
    <button class="grn" onclick="preset('free')">★ Free AI (No Key!)</button>
    <button class="sec" onclick="preset('ollama')">Ollama (LAN)</button>
    <button class="sec" onclick="preset('openrouter')">OpenRouter</button>
    <button class="sec" onclick="preset('groq')">Groq</button>
    <button class="sec" onclick="preset('openai')">OpenAI</button>
  </div>
  <label>LLM Chat Completions URL</label><input id="llm_url">
  <div class="row">
    <div><label>Model</label><input id="llm_model"></div>
    <div><label>API Key (leave blank for Free/Ollama)</label><input id="llm_api_key" type="password"></div>
  </div>
  <label>Custom System Prompt (Zero Hardcoded Guardrails)</label><textarea id="system_prompt"></textarea>
  <div class="row">
    <div><label>Temperature</label><input id="temperature" type="number" step="0.1"></div>
    <div><label>Max Tokens</label><input id="max_tokens" type="number"></div>
  </div>
  <label><input type="checkbox" id="inject_telemetry" style="width:auto"> Inject Live Watch Telemetry, Weather &amp; BTC</label>
  <label>Whisper STT URL (Voice Input)</label><input id="stt_url">
  <div class="row">
    <div><label>STT Model</label><input id="stt_model"></div>
    <div><label>STT API Key (blank = reuse LLM key)</label><input id="stt_api_key" type="password"></div>
  </div>
  <label>TTS URL (Voice Output)</label><input id="tts_url">
  <div class="row">
    <div><label>TTS Model</label><input id="tts_model"></div>
    <div><label>TTS Voice</label><input id="tts_voice"></div>
  </div>
  <label><input type="checkbox" id="tts_enabled" style="width:auto"> Speak Replies on Watch Speaker</label>
  <button onclick="saveCfg()">Save AI Config</button>
  <hr style="border-color:var(--bdr);margin:16px 0">
  <label>Test GHOST AI From Browser</label>
  <input id="ai_q" placeholder="Ask GHOST anything...">
  <button class="sec" onclick="askAi()">Send Prompt</button>
  <pre id="ai_out">Ready.</pre>
</div>

<div id="net" class="panel">
  <div class="row">
    <div><label>Home Wi-Fi SSID (for Internet / AI / Weather / BTC)</label><input id="wifi_ssid"></div>
    <div><label>Home Wi-Fi Password</label><input id="wifi_pass" type="password"></div>
  </div>
  <div class="row">
    <div><label>Watch AP SSID</label><input id="ap_ssid"></div>
    <div><label>Watch AP Password (8+ chars)</label><input id="ap_pass"></div>
  </div>
  <label><input type="checkbox" id="ap_always_on" style="width:auto"> Keep Watch AP Always On</label>
  <div class="row">
    <div><label>Watchface</label>
      <select id="watchface_idx">
        <option value="0">0 - Cyber HUD + Weather + BTC</option>
        <option value="1">1 - Neon Analog Chronograph</option>
        <option value="2">2 - Matrix Digital Rain</option>
        <option value="3">3 - Astronomical Moon Orrery</option>
        <option value="4">4 - GHOSTGOTCHI Cyber-Pet</option>
      </select>
    </div>
    <div><label>Neon Color Theme</label>
      <select id="theme_idx">
        <option value="0">Cyber Cyan</option>
        <option value="1">Matrix Emerald</option>
        <option value="2">Crimson Ghost</option>
        <option value="3">Ultraviolet</option>
      </select>
    </div>
  </div>
  <div class="row">
    <div><label>Wake-on-LAN PC Name</label><input id="wol_name" placeholder="Home PC"></div>
    <div><label>Wake-on-LAN PC MAC</label><input id="wol_mac" placeholder="AA:BB:CC:DD:EE:FF"></div>
  </div>
  <div class="row">
    <div><label>Smart Home Button 1 Label</label><input id="smart1_name"></div>
    <div><label>Smart Home 1 URL (HA / Webhook)</label><input id="smart1_url"></div>
  </div>
  <div class="row">
    <div><label>Smart 1 Bearer Token (optional)</label><input id="smart1_token" type="password"></div>
    <div><label>Smart 1 JSON Body (blank = GET)</label><input id="smart1_body" placeholder='{"entity_id":"light.desk"}'></div>
  </div>
  <div class="row">
    <div><label>Smart Home Button 2 Label</label><input id="smart2_name"></div>
    <div><label>Smart Home 2 URL</label><input id="smart2_url"></div>
  </div>
  <div class="row">
    <div><label>Smart 2 Bearer Token (optional)</label><input id="smart2_token" type="password"></div>
    <div><label>Smart 2 JSON Body (blank = GET)</label><input id="smart2_body"></div>
  </div>
  <div class="row">
    <div><label>POSIX Timezone</label><input id="timezone"></div>
    <div><label>Brightness (5-100)</label><input id="brightness" type="number"></div>
  </div>
  <div class="row">
    <div><label>Screen Sleep (sec, 0=never)</label><input id="sleep_timeout_sec" type="number"></div>
    <div><label>Speaker Volume (0-100)</label><input id="speaker_volume" type="number"></div>
  </div>
  <label><input type="checkbox" id="wrist_wake" style="width:auto"> Wrist-Raise Wake (IMU)</label>
  <label><input type="checkbox" id="shake_to_ai" style="width:auto"> Double-Shake Wrist to Open GHOST AI</label>
  <label><input type="checkbox" id="deauth_ids_alert" style="width:auto"> Deauth Flood Haptic IDS Alert</label>
  <label><input type="checkbox" id="weather_fahrenheit" style="width:auto"> Show Weather in Fahrenheit (&deg;F)</label>
  <button onclick="saveCfg()">Save &amp; Apply Wi-Fi / OS</button>
</div>

<div id="vault" class="panel">
  <label>TOTP 2FA Accounts (JSON Array: label, issuer, secret_b32)</label>
  <textarea id="totp_json"></textarea>
  <label>BLE HID Macros (JSON Array: name, type="combo"|"text", payload)</label>
  <textarea id="macros_json"></textarea>
  <button onclick="saveVault()">Save Vault &amp; Macros</button>
</div>

<div id="files" class="panel">
  <button class="sec" onclick="loadFiles()">Refresh Watch Files</button>
  <div class="flist" id="flist" style="margin-top:10px"></div>
</div>

<div id="ota" class="panel">
  <label>Select Compiled cipher-os-ota.bin Firmware</label>
  <input type="file" id="ota_file" accept=".bin">
  <button onclick="uploadOta()">Flash Over Wi-Fi (OTA)</button>
  <div class="msg" id="ota_msg"></div>
</div>

<script>
const $=id=>document.getElementById(id);
let toastTmr=null;
function toast(msg,isErr=false){
  const el=$('toast');el.textContent=msg;el.className='toast'+(isErr?' err':'');el.style.display='block';
  clearTimeout(toastTmr);toastTmr=setTimeout(()=>el.style.display='none',3600);
}
function showTab(id,el){
  document.querySelectorAll('.panel').forEach(p=>p.classList.remove('active'));
  document.querySelectorAll('.tab').forEach(t=>t.classList.remove('active'));
  $(id).classList.add('active');el.classList.add('active');
  if(id==='files')loadFiles();
  if(id==='intel')loadIntel();
}
function preset(p){
  if(p==='free'){$('llm_url').value='https://text.pollinations.ai/openai';$('llm_model').value='openai';$('llm_api_key').value='';}
  if(p==='ollama'){$('llm_url').value='http://192.168.0.100:11434/v1/chat/completions';$('llm_model').value='llama3.1';$('llm_api_key').value='';}
  if(p==='openrouter'){$('llm_url').value='https://openrouter.ai/api/v1/chat/completions';$('llm_model').value='mistralai/mistral-small-24b-instruct-2501';}
  if(p==='groq'){$('llm_url').value='https://api.groq.com/openai/v1/chat/completions';$('llm_model').value='llama-3.3-70b-versatile';$('stt_url').value='https://api.groq.com/openai/v1/audio/transcriptions';$('stt_model').value='whisper-large-v3-turbo';}
  if(p==='openai'){$('llm_url').value='https://api.openai.com/v1/chat/completions';$('llm_model').value='gpt-4o-mini';$('stt_url').value='https://api.openai.com/v1/audio/transcriptions';$('stt_model').value='whisper-1';}
  saveCfg();
}
function wPreset(p){
  if(p==='ntfy')$('webhook_url').value='https://ntfy.sh/cipher-watch-'+Math.random().toString(36).slice(2,8);
  if(p==='discord')$('webhook_url').value='https://discord.com/api/webhooks/YOUR_ID/YOUR_TOKEN';
  if(p==='clear')$('webhook_url').value='';
}
async function loadCfg(){
  const c=await (await fetch('/api/config')).json();
  ['wifi_ssid','wifi_pass','ap_ssid','ap_pass','llm_url','llm_api_key','llm_model','system_prompt','temperature','max_tokens','stt_url','stt_api_key','stt_model','tts_url','tts_api_key','tts_model','tts_voice','webhook_url','wol_name','wol_mac','smart1_name','smart1_url','smart1_token','smart1_body','smart2_name','smart2_url','smart2_token','smart2_body','timezone','brightness','sleep_timeout_sec','speaker_volume','watchface_idx','theme_idx'].forEach(k=>{if($(k))$(k).value=c[k]??'';});
  ['ap_always_on','inject_telemetry','tts_enabled','wrist_wake','shake_to_ai','deauth_ids_alert','auto_upload_intel','weather_fahrenheit'].forEach(k=>{if($(k))$(k).checked=!!c[k];});
  $('totp_json').value=JSON.stringify(c.totp_accounts||[],null,2);
  $('macros_json').value=JSON.stringify(c.ble_macros||[],null,2);
}
async function saveCfg(){
  const body={};
  ['wifi_ssid','wifi_pass','ap_ssid','ap_pass','llm_url','llm_api_key','llm_model','system_prompt','stt_url','stt_api_key','stt_model','tts_url','tts_api_key','tts_model','tts_voice','webhook_url','wol_name','wol_mac','smart1_name','smart1_url','smart1_token','smart1_body','smart2_name','smart2_url','smart2_token','smart2_body','timezone'].forEach(k=>{if($(k))body[k]=$(k).value;});
  ['max_tokens','brightness','sleep_timeout_sec','speaker_volume','watchface_idx','theme_idx'].forEach(k=>{if($(k))body[k]=parseInt($(k).value)||0;});
  body.temperature=parseFloat($('temperature').value)||0.7;
  ['ap_always_on','inject_telemetry','tts_enabled','wrist_wake','shake_to_ai','deauth_ids_alert','auto_upload_intel','weather_fahrenheit'].forEach(k=>{if($(k))body[k]=$(k).checked;});
  try{
    const r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
    const j=await r.json();
    toast(r.ok?(j.wifi_reconnecting?'Saved! Connecting Wi-Fi in background...':'Saved cleanly (no reboot)!'):'Save failed',!r.ok);
  }catch(e){toast('Network error: '+e,true);}
}
async function saveVault(){
  try{
    const body={totp_accounts:JSON.parse($('totp_json').value),ble_macros:JSON.parse($('macros_json').value)};
    const r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
    toast(r.ok?'2FA Vault & Macros saved!':'Error saving',!r.ok);
  }catch(e){toast('JSON syntax error: '+e,true);}
}
async function testWebhook(){
  toast('Sending test push...');
  const r=await (await fetch('/api/webhook_test',{method:'POST'})).json();
  toast(r.status,!r.ok);
  loadIntel();
}
async function refreshWeather(){
  await fetch('/api/weather_refresh',{method:'POST'});
  toast('Weather refresh triggered!');
  setTimeout(loadTele,2500);
}
async function loadTele(){
  try{
    const t=await (await fetch('/api/telemetry')).json();
    $('hdr').textContent=t.batt_pct+'% | '+(t.sta_ip||t.ap_ip);
    const items=[
      ['BATTERY',t.batt_pct+'% ('+t.batt_mv+'mV)'],
      ['CHARGE',t.charge_state],
      ['WEATHER',t.weather||'OFFLINE'],
      ['WI-FI STA',t.sta_ip||'NOT JOINED'],
      ['AP IP',t.ap_ip||'OFF'],
      ['BLE RADAR',t.ble_count+' ('+t.ble_trackers+' trk)'],
      ['INTEL SYNC',t.intel_logged+' log / '+t.intel_up+' up'],
      ['STEPS',t.steps],
      ['PSRAM FREE',t.psram_kb+' KB'],
      ['INT RAM',t.int_kb+' KB'],
      ['SD CARD',t.sd_ok?(t.sd_free_mb+' MB free'):'SPIFFS'],
      ['UPTIME',t.uptime_s+' s']
    ];
    $('stats').innerHTML=items.map(i=>`<div class="stat"><div class="k">${i[0]}</div><div class="v">${i[1]}</div></div>`).join('');
  }catch(e){}
}
async function loadIntel(){
  const d=await (await fetch('/api/intel')).json();
  $('intel_stat').textContent=`Logged: ${d.total_logged} | Uploaded: ${d.total_uploaded} | Failures: ${d.upload_failures} | Last: ${d.last_status}`;
  $('intel_feed').innerHTML=d.events.length?d.events.map(e=>`<div style="padding:6px 0;border-bottom:1px solid #131e2c;font-size:12px"><span class="tag ${e.uploaded?'up':'loc'}">${e.uploaded?'UPLOADED':'LOCAL'}</span> <b>${e.title}</b> — ${e.summary}</div>`).join(''):'<div class="msg">No intel collected yet. Run Wi-Fi Scan or BLE Radar on the watch!</div>';
  $('wifi_tbl').innerHTML=d.wifi_aps.length?('<table><tr><th>SSID</th><th>CH</th><th>RSSI</th><th>SEC</th><th>BSSID</th></tr>'+d.wifi_aps.map(a=>`<tr><td>${a.ssid}</td><td>${a.ch}</td><td>${a.rssi}</td><td>${a.auth}</td><td>${a.bssid}</td></tr>`).join('')+'</table>'):'<div class="msg">No Wi-Fi scan cached yet.</div>';
  $('ble_tbl').innerHTML=d.ble_devs.length?('<table><tr><th>NAME</th><th>TAG</th><th>RSSI</th><th>MAC</th></tr>'+d.ble_devs.map(b=>`<tr><td>${b.name}</td><td>${b.tracker?'[!] ':''}${b.tag}</td><td>${b.rssi}</td><td>${b.mac}</td></tr>`).join('')+'</table>'):'<div class="msg">No BLE devices cached yet.</div>';
}
async function askAi(){
  $('ai_out').textContent='[GHOST] Saving config & thinking...';
  await saveCfg();
  const r=await (await fetch('/api/ai',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({prompt:$('ai_q').value})})).json();
  $('ai_out').textContent=r.reply||('Error: '+r.error);
}
async function loadFiles(){
  const f=await (await fetch('/api/files')).json();
  $('flist').innerHTML=f.length?f.map(x=>`<a href="/api/download?path=${encodeURIComponent(x.path)}" target="_blank">${x.path} (${x.size} B)</a>`).join(''):'<div class="msg">No files found in vault.</div>';
}
async function uploadOta(){
  const f=$('ota_file').files[0];if(!f)return;
  $('ota_msg').textContent='Uploading '+f.size+' bytes... DO NOT UNPLUG';
  const r=await fetch('/api/ota',{method:'POST',body:f});
  $('ota_msg').textContent=await r.text();
}
loadCfg();loadTele();setInterval(loadTele,5000);
</script></body></html>)HTML";

std::string readReqBody(httpd_req_t *req, size_t max_len = 32768)
{
    size_t len = std::min<size_t>(req->content_len, max_len);
    std::string out(len, '\0');
    size_t got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, out.data() + got, len - got);
        if (r <= 0) break;
        got += static_cast<size_t>(r);
    }
    out.resize(got);
    return out;
}

esp_err_t handleRoot(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

esp_err_t handleGetConfig(httpd_req_t *req)
{
    std::string j = ConfigStore::instance().toJson(true);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, j.c_str(), j.size());
}

esp_err_t handlePostConfig(httpd_req_t *req)
{
    std::string body = readReqBody(req, 32768);
    std::string before_sig = ConfigStore::instance().getWifiSignature();
    if (!ConfigStore::instance().applyJson(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }
    std::string after_sig = ConfigStore::instance().getWifiSignature();

    // Non-blocking internal-RAM NVS persist (never panics!)
    ConfigStore::instance().save();

    bool wifi_changed = (before_sig != after_sig);

    // Send HTTP 200 BEFORE reconnecting Wi-Fi asynchronously!
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, wifi_changed
        ? "{\"ok\":true,\"wifi_reconnecting\":true}"
        : "{\"ok\":true,\"wifi_reconnecting\":false}");

    if (wifi_changed) {
        WifiRecon::instance().applyConfigAsync();
    }
    return res;
}

esp_err_t handleTelemetry(httpd_req_t *req)
{
    auto p = BoardHal::instance().getPower();
    auto im = BoardHal::instance().getImu();
    auto st = BoardHal::instance().getStorage();
    auto ws = WifiRecon::instance().getStatus();
    auto devs = BleRadar::instance().getDevices();
    auto ds = DataSync::instance().getStats();
    auto w = DataSync::instance().getWeather();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "batt_pct", p.battery_percent);
    cJSON_AddNumberToObject(root, "batt_mv", p.battery_mv);
    cJSON_AddStringToObject(root, "charge_state", p.charge_state);
    cJSON_AddNumberToObject(root, "die_temp", static_cast<int>(p.die_temp_c * 10) / 10.0);
    cJSON_AddStringToObject(root, "sta_ip", ws.sta_ip.c_str());
    cJSON_AddStringToObject(root, "ap_ip", ws.ap_ip.c_str());
    cJSON_AddNumberToObject(root, "ble_count", static_cast<int>(devs.size()));
    cJSON_AddNumberToObject(root, "ble_trackers", BleRadar::instance().getTrackerCount());
    cJSON_AddNumberToObject(root, "intel_logged", static_cast<double>(ds.total_logged));
    cJSON_AddNumberToObject(root, "intel_up", static_cast<double>(ds.total_uploaded));
    cJSON_AddNumberToObject(root, "steps", static_cast<double>(im.steps));
    cJSON_AddNumberToObject(root, "psram_kb", static_cast<double>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    cJSON_AddNumberToObject(root, "int_kb", static_cast<double>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    cJSON_AddBoolToObject(root, "sd_ok", st.sd_mounted);
    cJSON_AddNumberToObject(root, "sd_free_mb", static_cast<double>(st.sd_free_bytes / (1024 * 1024)));
    cJSON_AddNumberToObject(root, "uptime_s", static_cast<double>(esp_timer_get_time() / 1000000LL));

    if (w.valid) {
        char wbuf[64];
        std::snprintf(wbuf, sizeof(wbuf), "%.0fF / %.0fC %s", w.temp_f, w.temp_c, w.condition);
        cJSON_AddStringToObject(root, "weather", wbuf);
    } else {
        cJSON_AddStringToObject(root, "weather", ws.sta_connected ? "SYNCING" : "OFFLINE");
    }

    char *s = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, s ? s : "{}");
    if (s) cJSON_free(s);
    cJSON_Delete(root);
    return err;
}

esp_err_t handleIntel(httpd_req_t *req)
{
    std::string j = DataSync::instance().buildIntelJson();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, j.c_str(), j.size());
}

esp_err_t handleExportWifiCsv(httpd_req_t *req)
{
    std::string csv = DataSync::instance().buildWifiCsv();
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"cipher_wifi.csv\"");
    return httpd_resp_send(req, csv.c_str(), csv.size());
}

esp_err_t handleExportBleCsv(httpd_req_t *req)
{
    std::string csv = DataSync::instance().buildBleCsv();
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"cipher_ble.csv\"");
    return httpd_resp_send(req, csv.c_str(), csv.size());
}

esp_err_t handleExportWigleCsv(httpd_req_t *req)
{
    std::string csv = DataSync::instance().buildWigleCsv();
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"cipher_wigle.csv\"");
    return httpd_resp_send(req, csv.c_str(), csv.size());
}

esp_err_t handleWebhookTest(httpd_req_t *req)
{
    std::string status;
    bool ok = DataSync::instance().testWebhook(status);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "ok", ok);
    cJSON_AddStringToObject(out, "status", status.c_str());
    char *s = cJSON_PrintUnformatted(out);
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, s ? s : "{}");
    if (s) cJSON_free(s);
    cJSON_Delete(out);
    return err;
}

esp_err_t handleWeatherRefresh(httpd_req_t *req)
{
    DataSync::instance().requestWeatherRefresh();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

esp_err_t handleAiQuery(httpd_req_t *req)
{
    std::string body = readReqBody(req, 4096);
    cJSON *j = cJSON_Parse(body.c_str());
    std::string prompt;
    if (j) {
        cJSON *p = cJSON_GetObjectItemCaseSensitive(j, "prompt");
        if (cJSON_IsString(p) && p->valuestring) prompt = p->valuestring;
        cJSON_Delete(j);
    }
    std::string err_s;
    std::string reply = AiAgent::instance().querySync(prompt, &err_s);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "reply", reply.c_str());
    cJSON_AddStringToObject(out, "error", err_s.c_str());
    char *s = cJSON_PrintUnformatted(out);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, s ? s : "{}");
    if (s) cJSON_free(s);
    cJSON_Delete(out);
    return res;
}

void collectDirFiles(const std::string &dir_path, cJSON *arr)
{
    DIR *d = opendir(dir_path.c_str());
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string full = dir_path + "/" + ent->d_name;
        struct stat st = {};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "path", full.c_str());
            cJSON_AddNumberToObject(o, "size", static_cast<double>(st.st_size));
            cJSON_AddItemToArray(arr, o);
        }
    }
    closedir(d);
}

esp_err_t handleListFiles(httpd_req_t *req)
{
    cJSON *arr = cJSON_CreateArray();
    std::string root = BoardHal::instance().getDataRoot();
    collectDirFiles(root, arr);
    collectDirFiles(root + "/captures", arr);
    collectDirFiles(root + "/recordings", arr);
    char *s = cJSON_PrintUnformatted(arr);
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, s ? s : "[]");
    if (s) cJSON_free(s);
    cJSON_Delete(arr);
    return err;
}

std::string urlDecode(const std::string &in)
{
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            char hex[3] = {in[i + 1], in[i + 2], 0};
            out.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
            i += 2;
        } else if (in[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

esp_err_t handleDownload(httpd_req_t *req)
{
    char qbuf[256] = {};
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing path");
        return ESP_FAIL;
    }
    char raw_path[200] = {};
    if (httpd_query_key_value(qbuf, "path", raw_path, sizeof(raw_path)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing path");
        return ESP_FAIL;
    }
    std::string path = urlDecode(raw_path);
    if ((path.rfind("/sdcard/", 0) != 0 && path.rfind("/spiffs/", 0) != 0) ||
        path.find("..") != std::string::npos) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid path");
        return ESP_FAIL;
    }

    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/octet-stream");
    std::vector<char> chunk(2048);
    size_t n = 0;
    while ((n = std::fread(chunk.data(), 1, chunk.size(), f)) > 0) {
        if (httpd_resp_send_chunk(req, chunk.data(), static_cast<ssize_t>(n)) != ESP_OK) {
            break;
        }
    }
    std::fclose(f);
    return httpd_resp_send_chunk(req, nullptr, 0);
}

esp_err_t handleOtaUpload(httpd_req_t *req)
{
    const esp_partition_t *update_part = esp_ota_get_next_update_partition(nullptr);
    if (!update_part) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition");
        return ESP_FAIL;
    }

    esp_ota_handle_t ota_h = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_h);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA begin failed");
        return ESP_FAIL;
    }

    std::vector<char> buf(4096);
    int remaining = req->content_len;
    while (remaining > 0) {
        int r = httpd_req_recv(req, buf.data(), std::min<int>(remaining, static_cast<int>(buf.size())));
        if (r <= 0) {
            esp_ota_abort(ota_h);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload interrupted");
            return ESP_FAIL;
        }
        if (esp_ota_write(ota_h, buf.data(), r) != ESP_OK) {
            esp_ota_abort(ota_h);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA write failed");
            return ESP_FAIL;
        }
        remaining -= r;
    }

    if (esp_ota_end(ota_h) != ESP_OK || esp_ota_set_boot_partition(update_part) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA verify failed");
        return ESP_FAIL;
    }

    BoardHal::instance().haptic(HapticPattern::Success);
    httpd_resp_sendstr(req, "OTA FLASH COMPLETE! Rebooting...");
    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

esp_err_t handleReboot(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "Rebooting...");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return ESP_OK;
}

} // namespace

WebPortal &WebPortal::instance()
{
    static WebPortal inst;
    return inst;
}

esp_err_t WebPortal::start()
{
    if (s_server) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    cfg.max_uri_handlers = 20;
    cfg.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start(6K int) failed: %s — retrying 4608B int", esp_err_to_name(err));
        cfg.stack_size = 4608;
        err = httpd_start(&s_server, &cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start(4.5K int) failed: %s — retrying 8K PSRAM", esp_err_to_name(err));
        cfg.stack_size = 8192;
        cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        err = httpd_start(&s_server, &cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s (free int=%u KB)",
                 esp_err_to_name(err),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        return err;
    }

    auto reg = [](const char *uri, httpd_method_t method, esp_err_t (*fn)(httpd_req_t *)) {
        httpd_uri_t u = {.uri = uri, .method = method, .handler = fn, .user_ctx = nullptr};
        httpd_register_uri_handler(s_server, &u);
    };

    reg("/",                     HTTP_GET,  handleRoot);
    reg("/api/config",           HTTP_GET,  handleGetConfig);
    reg("/api/config",           HTTP_POST, handlePostConfig);
    reg("/api/telemetry",        HTTP_GET,  handleTelemetry);
    reg("/api/intel",            HTTP_GET,  handleIntel);
    reg("/api/export/wifi.csv",  HTTP_GET,  handleExportWifiCsv);
    reg("/api/export/ble.csv",   HTTP_GET,  handleExportBleCsv);
    reg("/api/export/wigle.csv", HTTP_GET,  handleExportWigleCsv);
    reg("/api/webhook_test",     HTTP_POST, handleWebhookTest);
    reg("/api/weather_refresh",  HTTP_POST, handleWeatherRefresh);
    reg("/api/ai",               HTTP_POST, handleAiQuery);
    reg("/api/files",            HTTP_GET,  handleListFiles);
    reg("/api/download",         HTTP_GET,  handleDownload);
    reg("/api/ota",              HTTP_POST, handleOtaUpload);
    reg("/api/reboot",           HTTP_POST, handleReboot);

    ESP_LOGI(TAG, "Cyberdeck Web Command Deck v2.4.0 running on port 80");
    return ESP_OK;
}

void WebPortal::stop()
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = nullptr;
    }
}

bool WebPortal::isRunning() const { return s_server != nullptr; }

} // namespace cipher
