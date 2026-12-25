#include "control_http.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <random>
#include <sstream>

#ifdef ARDUINO
#include <esp_system.h>
#endif

namespace virtualaux {

namespace {

std::string jsonEscapeStr(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c >= 0x20) {
            out.push_back(c);
        }
    }
    return out;
}

std::string htmlEscapeStr(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\'') out += "&#39;";
        else if (c >= 0x20) out.push_back(c);
    }
    return out;
}

std::string stripQuery(const std::string& path) {
    size_t q = path.find('?');
    return (q == std::string::npos) ? path : path.substr(0, q);
}

bool getJsonStr(const std::string& json, const std::string& key, std::string& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] != '"') return false;
    std::string val;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            val.push_back(json[++i]);
        } else if (json[i] == '"') {
            out = val;
            return true;
        } else {
            val.push_back(json[i]);
        }
    }
    return false;
}

bool getJsonInt(const std::string& json, const std::string& key, int& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size()) return false;
    char* endptr = nullptr;
    long v = std::strtol(json.c_str() + pos, &endptr, 10);
    if (endptr == json.c_str() + pos) return false;
    out = static_cast<int>(v);
    return true;
}

bool getJsonUint32(const std::string& json, const std::string& key, uint32_t& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] == '-') return false;
    char* endptr = nullptr;
    unsigned long v = std::strtoul(json.c_str() + pos, &endptr, 10);
    if (endptr == json.c_str() + pos) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool getJsonBool(const std::string& json, const std::string& key, bool& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (json.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

std::string buildWebUiHtml(const ReceiverConfig& cfg, const std::string& state, const std::string& sender_ip) {
    bool isPlaying = (state == "PLAYING");
    std::ostringstream os;
    os << "<!doctype html><html><head><meta charset='utf-8'>"
       << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
       << "<title>Virtual AUX Receiver</title>"
       << "<style>*{box-sizing:border-box}"
       << "body{font-family:system-ui,-apple-system,sans-serif;background:#121316;color:#f1f3f5;margin:0;padding:16px}"
       << ".rack{max-width:600px;margin:0 auto;background:#1f2228;border:1px solid #343842;border-radius:4px;overflow:hidden}"
       << ".hdr{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:12px 16px;background:linear-gradient(180deg,#2d313a,#23262e);border-bottom:1px solid #3b404c}"
       << ".brand{font-size:15px;font-weight:700;letter-spacing:.3px;color:#fff}.sub{font-family:ui-monospace,Consolas,monospace;font-size:11px;color:#9aa1ad;margin-top:2px}"
       << ".badge{display:inline-flex;align-items:center;gap:7px;padding:4px 10px;border-radius:3px;border:1px solid #3c4250;background:#14161b;font-family:ui-monospace,Consolas,monospace;font-size:11px;font-weight:700;color:#cbd5e1}"
       << ".led{width:8px;height:8px;border-radius:50%;background:#525866}.badge.live{background:#14532d;border-color:#22c55e;color:#bbf7d0}.badge.live .led{background:#10b981}"
       << ".tabs{display:flex;background:#181a1f;border-bottom:1px solid #0b0c0e}"
       << ".tab{flex:1;padding:10px;border:0;background:transparent;color:#9aa1ad;font-family:ui-monospace,Consolas,monospace;font-size:11px;font-weight:700;letter-spacing:.6px;cursor:pointer;border-bottom:2px solid transparent}"
       << ".tab.on{color:#fff;border-bottom-color:#60a5fa;background:linear-gradient(180deg,#2a2d35,#1f2228)}"
       << ".pane{display:none;padding:16px}.pane.on{display:block}"
       << ".well{background:#0e1013;border:1px solid #3c414d;border-radius:3px;padding:10px 12px;margin-bottom:12px}"
       << ".mhdr{display:flex;justify-content:space-between;align-items:baseline;font-family:ui-monospace,Consolas,monospace;font-size:11px;color:#9aa1ad;margin-bottom:6px}"
       << ".db{font-size:15px;font-weight:700;color:#fff;font-variant-numeric:tabular-nums}"
       << ".mbar{display:grid;grid-template-columns:repeat(24,minmax(0,1fr));gap:3px;height:18px;padding:3px;background:#0b0d10;border:1px solid #2b303a;border-radius:2px}"
       << ".vs{border-radius:1px;background:#162720}.vs.y{background:#2d2414}.vs.r{background:#2e181b}"
       << ".vs.on{background:#10b981;box-shadow:0 0 4px rgba(16,185,129,.45)}.vs.y.on{background:#f59e0b;box-shadow:0 0 4px rgba(245,158,11,.45)}.vs.r.on{background:#ef4444;box-shadow:0 0 5px rgba(239,68,68,.6)}"
       << ".vs.pk{outline:1px solid #f8fafc;background:#e2e8f0!important}"
       << ".vsc{display:flex;justify-content:space-between;font-family:ui-monospace,Consolas,monospace;font-size:10px;color:#8a92a0;margin-top:4px;padding:0 2px}"
       << ".tgrid{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-bottom:14px}"
       << ".cell{background:#16181d;border:1px solid #2e333d;border-radius:3px;padding:8px 10px}"
       << ".ck{font-family:ui-monospace,Consolas,monospace;font-size:10px;color:#9aa1ad;letter-spacing:.4px}.cv{font-family:ui-monospace,Consolas,monospace;font-size:13px;font-weight:700;color:#f1f5f9;margin-top:3px;font-variant-numeric:tabular-nums;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
       << ".cv.warn{color:#f59e0b}.cv.err{color:#ef4444}"
       << ".fader{background:#16181d;border:1px solid #2e333d;border-radius:3px;padding:12px}"
       << ".fhdr{display:flex;justify-content:space-between;align-items:center;margin-bottom:8px}"
       << ".vpct{font-family:ui-monospace,Consolas,monospace;font-size:18px;font-weight:700;color:#93c5fd;font-variant-numeric:tabular-nums}"
       << ".volrow{display:flex;align-items:center;gap:8px}"
       << "input[type=range]{flex:1;min-width:80px;margin:0;accent-color:#3b82f6;cursor:pointer}"
       << "input[type=number],input[type=text],input[type=password],select{width:100%;padding:8px 10px;margin-top:4px;border-radius:3px;border:1px solid #3f4450;border-top-color:#0b0c0e;background:#131519;color:#f1f5f9;font-size:13px}"
       << ".volrow input[type=number]{width:62px;margin:0;text-align:center;font-family:ui-monospace,Consolas,monospace}"
       << "label.lbl{display:block;margin-top:10px;font-family:ui-monospace,Consolas,monospace;font-size:11px;color:#c2c7d1;text-transform:uppercase;letter-spacing:.4px}"
       << ".btnrow{display:flex;gap:8px;margin-top:14px}"
       << "button.act{flex:1;display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:10px 14px;background:linear-gradient(180deg,#3b66d4,#1e3a8a);color:#fff;border:1px solid #4f79e8;border-radius:3px;cursor:pointer;font-weight:700;font-size:13px;transition:opacity .15s,filter .15s}"
       << "button.sec,button.step{background:linear-gradient(180deg,#373c47,#23262e);color:#e5e7eb;border:1px solid #4b5160;border-radius:3px;cursor:pointer;font-weight:700}"
       << "button.step{padding:7px 10px;font-family:ui-monospace,Consolas,monospace;font-size:13px}"
       << "button.mutebtn{flex:0 0 auto;min-width:86px;padding:8px 10px;background:linear-gradient(180deg,#373c47,#23262e);color:#e5e7eb;border:1px solid #4b5160;border-radius:3px;font-family:ui-monospace,Consolas,monospace;font-size:11px;font-weight:700;cursor:pointer}"
       << "button.mutebtn.on{background:linear-gradient(180deg,#991b1b,#5c1111);border-color:#dc2626;color:#fee2e2}"
       << "button.busy{opacity:.75;pointer-events:none}button.ok{background:linear-gradient(180deg,#15803d,#064e3b);border-color:#10b981;color:#fff}button.err{background:linear-gradient(180deg,#991b1b,#5c1111);border-color:#ef4444;color:#fee2e2}"
       << ".sp{width:13px;height:13px;border:2px solid rgba(255,255,255,.3);border-top-color:#fff;border-radius:50%;animation:spin .7s linear infinite}@keyframes spin{to{transform:rotate(360deg)}}"
       << ".dirty{font-family:ui-monospace,Consolas,monospace;font-size:11px;color:#f59e0b;margin-top:8px;min-height:15px}"
       << ".toast{margin-top:10px;padding:8px 10px;border-radius:3px;font-size:12px;font-family:ui-monospace,Consolas,monospace;opacity:0;transform:translateY(-3px);transition:opacity .2s,transform .2s;border:1px solid transparent}"
       << ".toast.show{opacity:1;transform:translateY(0)}.toast.ok{background:#064e3b;border-color:#10b981;color:#bbf7d0}.toast.err{background:#7f1d1d;border-color:#ef4444;color:#fecaca}</style></head><body>"
       << "<div class='rack'>"
       << "<div class='hdr'><div><div class='brand'>Virtual AUX " << htmlEscapeStr(cfg.device_name) << "</div>"
       << "<div class='sub' id='hdrSub'>Receiver 48 kHz</div></div>"
       << "<div id='pill' class='badge" << (isPlaying ? " live" : "") << "'><span class='led'></span><span id='pillTxt'>" << state << "</span></div></div>"
       << "<div class='tabs'><button type='button' class='tab on' onclick='setTab(0,this)'>KONSOL</button><button type='button' class='tab' onclick='setTab(1,this)'>ATUR</button></div>"
       << "<div id='p0' class='pane on'>"
       << "<div class='well'><div class='mhdr'><span>LEVEL dBFS</span><span class='db' id='dbVal'>-inf dB</span></div>"
       << "<div class='mbar' id='mbar'></div>"
       << "<div class='vsc'><span>-60</span><span>-48</span><span>-24</span><span>-12</span><span>-6</span><span>0</span></div></div>"
       << "<div class='tgrid'>"
       << "<div class='cell'><div class='ck'>PENGIRIM</div><div class='cv' id='cSnd'>" << (sender_ip.empty() ? "-" : htmlEscapeStr(sender_ip)) << "</div></div>"
       << "<div class='cell'><div class='ck'>PAKET RX</div><div class='cv' id='cRx'>0</div></div>"
       << "<div class='cell'><div class='ck'>UNDERRUN</div><div class='cv' id='cUnd'>0</div></div></div>"
       << "<div class='fader'><div class='fhdr'><span class='ck'>VOLUME</span><span class='vpct' id='vpct'>" << cfg.volume << "%</span></div>"
       << "<div class='volrow'>"
       << "<button type='button' class='step' onclick='stepVol(-5)'>-</button>"
       << "<input id='volRange' type='range' min='0' max='100' value='" << cfg.volume << "' oninput='syncVol(this.value)'>"
       << "<button type='button' class='step' onclick='stepVol(5)'>+</button>"
       << "<input id='vol' type='number' min='0' max='100' value='" << cfg.volume << "' oninput='syncVol(this.value)'>"
       << "<button type='button' id='mtBtn' class='mutebtn" << (cfg.muted ? " on" : "") << "' onclick='toggleMute()'>" << (cfg.muted ? "MUTE AKTIF" : "MUTE") << "</button>"
       << "<input id='mt' type='checkbox' style='display:none'" << (cfg.muted ? " checked" : "") << ">"
       << "</div><div id='dirtyNote' class='dirty'></div></div>"
       << "<label class='lbl'>Admin PIN" << (cfg.admin_pin.empty() ? "" : " · Aktif") << "</label><input id='pin' type='password' placeholder='PIN'>"
       << "<div class='btnrow'><button type='button' id='btnVol' class='act' onclick='applyAudio(this)'>Terapkan</button></div>"
       << "</div>"
       << "<div id='p1' class='pane'>"
       << "<label class='lbl'>Nama Unit</label><input id='dn' type='text' value='" << htmlEscapeStr(cfg.device_name) << "'>"
       << "<label class='lbl'>Kanal</label><select id='cm'>"
       << "<option value='stereo'" << (cfg.channel_mode == ChannelMode::STEREO ? " selected" : "") << ">Stereo</option>"
       << "<option value='mono'" << (cfg.channel_mode == ChannelMode::MONO ? " selected" : "") << ">Mono</option></select>"
       << "<label class='lbl'>Jitter ms</label><input id='jit' type='number' min='20' max='200' value='" << cfg.jitter_ms << "'>"
       << "<label class='lbl'>Mode IP</label><select id='ipm' onchange='syncIp()'>"
       << "<option value='dhcp'" << (cfg.eth_dhcp ? " selected" : "") << ">Otomatis</option>"
       << "<option value='static'" << (!cfg.eth_dhcp ? " selected" : "") << ">Manual</option></select>"
       << "<div id='ipBox' style='display:" << (cfg.eth_dhcp ? "none" : "block") << "'>"
       << "<label class='lbl'>IP</label><input id='eip' type='text' value='" << htmlEscapeStr(cfg.eth_ip) << "'>"
       << "<label class='lbl'>Gateway</label><input id='egw' type='text' value='" << htmlEscapeStr(cfg.eth_gw) << "'>"
       << "<label class='lbl'>Subnet</label><input id='emsk' type='text' value='" << htmlEscapeStr(cfg.eth_mask) << "'>"
       << "</div>"
       << "<div class='btnrow'><button type='button' id='btnSave' class='act' onclick='saveCfg(this)'>Simpan</button></div>"
       << "</div><div id='toast' class='toast' style='margin:0 16px 14px'></div></div>"
       << "<script>let dirtyAudio=false,toastTm=null,polling=false,pkSeg=-1,pkTm=0;const vus=[];"
       << "(function(){const m=document.getElementById('mbar');for(let i=0;i<24;i++){const e=document.createElement('i');e.className='vs'+(i>=21?' r':(i>=17?' y':''));m.appendChild(e);vus.push(e);}})();"
       << "function drawVu(db){document.getElementById('dbVal').innerText=(db<=-65?'-inf dB':db.toFixed(1)+' dB');const seg=(db<=-60)?-1:Math.max(0,Math.min(23,Math.round(((db+60)/60)*23)));const now=Date.now();if(seg>=pkSeg){pkSeg=seg;pkTm=now;}else if(now-pkTm>700){if(pkSeg>seg)pkSeg--;pkTm=now-500;}for(let i=0;i<24;i++){vus[i].className=(i>=21?'vs r':(i>=17?'vs y':'vs'))+(i<=seg?' on':'')+(pkSeg>=0&&i===pkSeg&&i>seg?' pk':'');}}"
       << "function setTab(idx,btn){document.querySelectorAll('.tab').forEach((b,i)=>b.classList.toggle('on',i===idx));document.querySelectorAll('.pane').forEach((p,i)=>p.classList.toggle('on',i===idx));}"
       << "function syncIp(){document.getElementById('ipBox').style.display=(ipm.value==='static'?'block':'none');}"
       << "function okIp(v){const p=v.trim().split('.');return p.length===4&&p.every(x=>/^\\d{1,3}$/.test(x)&&+x>=0&&+x<=255);}"
       << "function showToast(msg,ok){const t=document.getElementById('toast');t.innerText=msg;t.className='toast show '+(ok?'ok':'err');clearTimeout(toastTm);toastTm=setTimeout(()=>t.className='toast',2200);}"
       << "function renderMute(){const b=document.getElementById('mtBtn');b.className='mutebtn'+(mt.checked?' on':'');b.innerText=mt.checked?'MUTE AKTIF':'MUTE';}"
       << "function toggleMute(){mt.checked=!mt.checked;dirtyAudio=true;renderMute();document.getElementById('dirtyNote').innerText='Belum diterapkan';}"
       << "function syncVol(v){let n=Math.max(0,Math.min(100,parseInt(v||0,10)));volRange.value=n;vol.value=n;vpct.innerText=n+'%';dirtyAudio=true;document.getElementById('dirtyNote').innerText='Belum diterapkan';}"
       << "function stepVol(d){syncVol((+vol.value||0)+d);}"
       << "async function poll(){if(polling)return;polling=true;try{let r=await fetch('/api/v1/status');let j=await r.json();"
       << "const live=(j.state==='PLAYING');document.getElementById('pill').className='badge'+(live?' live':'');"
       << "document.getElementById('pillTxt').innerText=j.state;"
       << "document.getElementById('hdrSub').innerText=String(j.codec||'opus').toUpperCase()+' '+(j.channels||2)+'ch · '+Number(j.jitter_ms||0).toFixed(1)+' ms';"
       << "drawVu(+j.level_db);"
       << "document.getElementById('cSnd').innerText=j.active_sender_ip||'-';"
       << "document.getElementById('cRx').innerText=j.rx_packets;"
       << "const cu=document.getElementById('cUnd');cu.innerText=j.underruns;cu.className='cv'+(j.underruns>0?' err':'');"
       << "if(!dirtyAudio){volRange.value=j.volume;vol.value=j.volume;vpct.innerText=j.volume+'%';mt.checked=!!j.muted;renderMute();document.getElementById('dirtyNote').innerText='';}}catch(e){}finally{polling=false;}}"
       << "async function postCfg(btn,payload,okMsg){const orig=btn.innerText;btn.classList.add('busy');btn.innerHTML=\"<span class='sp'></span>Menyimpan...\";"
       << "try{let r=await fetch('/api/v1/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)});"
       << "if(!r.ok){btn.classList.remove('busy');btn.classList.add('err');btn.innerText='Gagal';showToast('PIN salah',false);"
       << "setTimeout(()=>{btn.classList.remove('err');btn.innerText=orig;},1400);return;}"
       << "dirtyAudio=false;document.getElementById('dirtyNote').innerText='';btn.classList.remove('busy');btn.classList.add('ok');btn.innerText='Tersimpan!';document.querySelector('.brand').innerText='Virtual AUX '+dn.value;showToast(okMsg,true);"
       << "setTimeout(()=>{btn.classList.remove('ok');btn.innerText=orig;},1400);poll();}catch(e){btn.classList.remove('busy');btn.innerText=orig;showToast('Koneksi terputus',false);}}"
       << "function applyAudio(btn){let v=Math.max(0,Math.min(100,+vol.value||0));postCfg(btn,{volume:v,muted:mt.checked,admin_pin:pin.value},'Volume diterapkan');}"
       << "function saveCfg(btn){const isDhcp=(ipm.value==='dhcp');if(!isDhcp&&(!okIp(eip.value)||!okIp(egw.value)||!okIp(emsk.value))){showToast('Format IP salah',false);return;}let v=Math.max(0,Math.min(100,+vol.value||0));postCfg(btn,{device_name:dn.value,channel_mode:cm.value,volume:v,muted:mt.checked,jitter_ms:+jit.value,eth_dhcp:isDhcp,eth_ip:eip.value.trim(),eth_gw:egw.value.trim(),eth_mask:emsk.value.trim(),admin_pin:pin.value},isDhcp?'Tersimpan':'Tersimpan · IP '+eip.value.trim());}"
       << "syncIp();setInterval(poll,350);poll();</script></body></html>";
    return os.str();
}

} // namespace

ControlState::ControlState(ReceiverConfig cfg)
    : cfg_(std::move(cfg)),
      active_channels_(static_cast<int>(cfg_.channel_mode)) {}

void ControlState::setConfig(const ReceiverConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = cfg;
    active_channels_ = static_cast<int>(cfg_.channel_mode);
}

void ControlState::setCallbacks(StartCallback on_start,
                                StopCallback on_stop,
                                VolumeCallback on_volume,
                                StatsCallback on_stats,
                                ConfigCallback on_config,
                                HealthCallback on_health) {
    std::lock_guard<std::mutex> lk(mu_);
    on_start_  = std::move(on_start);
    on_stop_   = std::move(on_stop);
    on_volume_ = std::move(on_volume);
    on_stats_  = std::move(on_stats);
    on_config_ = std::move(on_config);
    on_health_ = std::move(on_health);
}

std::string ControlState::generateToken(int64_t now_ms) {
    uint64_t rnd = 0;
#ifdef ARDUINO
    rnd = (static_cast<uint64_t>(esp_random()) << 32) | static_cast<uint64_t>(esp_random());
#else
    std::random_device rd;
    rnd = (static_cast<uint64_t>(rd()) << 32) | static_cast<uint64_t>(rd());
#endif
    rnd ^= (static_cast<uint64_t>(now_ms) << 16) ^ (token_seq_++);
    std::ostringstream os;
    os << std::hex << std::setw(16) << std::setfill('0') << rnd;
    return os.str();
}

HttpResponse ControlState::handleHttpRequest(const std::string& method,
                                             const std::string& raw_path,
                                             const std::string& body,
                                             const std::string& remote_ip,
                                             int64_t now_ms) {
    std::string path = stripQuery(raw_path);
    if (method == "GET" && (path == "/" || path == "/index.html")) {
        std::lock_guard<std::mutex> lk(mu_);
        return {200, "text/html; charset=utf-8", buildWebUiHtml(cfg_, state_, active_sender_ip_)};
    }

    if (method == "GET" && path == "/api/v1/status") {
        return {200, "application/json", statusJson(now_ms)};
    }

    if (method == "GET" && path == "/api/v1/config") {
        std::lock_guard<std::mutex> lk(mu_);
        return {200, "application/json", ReceiverConfig::toJson(cfg_)};
    }

    if (method == "POST" && path == "/api/v1/config") {
        ReceiverConfig updated;
        ConfigCallback cb;
        VolumeCallback vol_cb;
        std::string req_pin;
        getJsonStr(body, "admin_pin", req_pin);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!cfg_.admin_pin.empty() && req_pin != cfg_.admin_pin) {
                return {403, "application/json", "{\"ok\":false,\"error\":\"invalid admin_pin\"}"};
            }
            cfg_ = ReceiverConfig::fromJsonPatch(body, cfg_);
            updated = cfg_;
            cb = on_config_;
            vol_cb = on_volume_;
        }
        // Perform NVS flash save outside mutex to avoid stalling real-time status/audio queries
        ConfigStore::save(updated);
        if (vol_cb) vol_cb(updated.volume, updated.muted);
        if (cb) cb(updated);
        return {200, "application/json", ReceiverConfig::toJson(updated)};
    }

    if (method == "POST" && path == "/api/v1/session/start") {
        std::string codec_str = "opus";
        std::string sender_name;
        int sample_rate = DEFAULT_SAMPLE_RATE;
        int default_ch = 2;
        {
            std::lock_guard<std::mutex> lk(mu_);
            default_ch = static_cast<int>(cfg_.channel_mode);
        }
        int ch = default_ch;
        bool force = false;
        bool ull = false;
        uint32_t expected_ssrc = 0;
        std::string req_pin;

        getJsonStr(body, "codec", codec_str);
        getJsonStr(body, "sender_name", sender_name);
        getJsonInt(body, "sample_rate", sample_rate);
        getJsonInt(body, "channels", ch);
        getJsonBool(body, "force_takeover", force);
        getJsonBool(body, "ultra_low_latency", ull);
        getJsonUint32(body, "ssrc", expected_ssrc);
        getJsonStr(body, "admin_pin", req_pin);

        if (codec_str != "opus" && codec_str != "pcm16" && codec_str != "pcm24") {
            return {400, "application/json", "{\"ok\":false,\"error\":\"unsupported codec\"}"};
        }
        AudioCodec req_codec = parseAudioCodecStr(codec_str, AudioCodec::OPUS);
        // Ultra-low-latency is exclusively for wired PCM modes; Opus always stays standard
        if (req_codec == AudioCodec::OPUS) {
            ull = false;
        }
        if (sample_rate != static_cast<int>(DEFAULT_SAMPLE_RATE)) {
            return {400, "application/json", "{\"ok\":false,\"error\":\"sample_rate must be 48000\"}"};
        }
        if (ch != 1 && ch != 2) ch = default_ch;

        StartCallback start_cb;
        StopCallback stop_cb;
        std::string new_tok;
        uint16_t rtp_port = DEFAULT_RTP_PORT;
        bool had_prev = false;

        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ == "PLAYING") {
                bool still_alive = (now_ms - last_keepalive_ms_) < static_cast<int64_t>(SESSION_TIMEOUT_MS);
                if (still_alive && !force) {
                    std::ostringstream err;
                    err << "{\"ok\":false,\"error\":\"busy by " << jsonEscapeStr(active_sender_ip_) << "\"}";
                    return {409, "application/json", err.str()};
                }
                if (still_alive && force && !cfg_.admin_pin.empty() && req_pin != cfg_.admin_pin) {
                    return {403, "application/json", "{\"ok\":false,\"error\":\"takeover requires valid admin_pin\"}"};
                }
            }
            had_prev = (state_ == "PLAYING");
            stop_cb = on_stop_;
            start_cb = on_start_;
            rtp_port = cfg_.rtp_port;
            new_tok = generateToken(now_ms);
        }

        if (had_prev && stop_cb) {
            stop_cb();
        }
        if (start_cb && !start_cb(ch, static_cast<uint32_t>(sample_rate), req_codec, ull, remote_ip, expected_ssrc)) {
            // Prevent phantom PLAYING state if previous session was stopped but new decoder init failed
            std::lock_guard<std::mutex> lk(mu_);
            state_ = "IDLE";
            token_.clear();
            active_sender_ip_.clear();
            sender_name_.clear();
            active_ull_ = false;
            return {500, "application/json", "{\"ok\":false,\"error\":\"audio decoder init failed\"}"};
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            state_ = "PLAYING";
            token_ = new_tok;
            active_sender_ip_ = remote_ip;
            sender_name_ = sender_name;
            active_codec_ = req_codec;
            active_ull_ = ull;
            active_channels_ = ch;
            last_keepalive_ms_ = now_ms;
            session_started_ms_ = now_ms;
        }

        std::ostringstream ok;
        ok << "{\"ok\":true,\"session_token\":\"" << new_tok << "\","
           << "\"rtp_port\":" << rtp_port << ",\"keepalive_sec\":3}";
        return {200, "application/json", ok.str()};
    }

    if (method == "POST" && path == "/api/v1/session/keepalive") {
        std::string tok;
        getJsonStr(body, "session_token", tok);
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ != "PLAYING" || tok.empty() || tok != token_) {
            return {409, "application/json", "{\"ok\":false,\"error\":\"invalid or expired session\"}"};
        }
        last_keepalive_ms_ = now_ms;
        return {200, "application/json", "{\"ok\":true}"};
    }

    if (method == "POST" && path == "/api/v1/session/stop") {
        std::string tok;
        std::string req_pin;
        getJsonStr(body, "session_token", tok);
        getJsonStr(body, "admin_pin", req_pin);
        StopCallback stop_cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ != "PLAYING") {
                return {200, "application/json", "{\"ok\":false}"};
            }
            bool pin_ok = !cfg_.admin_pin.empty() && (req_pin == cfg_.admin_pin);
            bool tok_ok = !tok.empty() && (tok == token_);
            if (!tok_ok && !pin_ok) {
                return {403, "application/json", "{\"ok\":false,\"error\":\"session_token required to stop active session\"}"};
            }
            state_ = "IDLE";
            token_.clear();
            active_sender_ip_.clear();
            sender_name_.clear();
            active_ull_ = false;
            stop_cb = on_stop_;
        }
        if (stop_cb) stop_cb();
        return {200, "application/json", "{\"ok\":true}"};
    }

    if (method == "POST" && path == "/api/v1/volume") {
        std::string tok;
        std::string req_pin;
        int vol = 80;
        bool muted = false;
        getJsonStr(body, "session_token", tok);
        getJsonStr(body, "admin_pin", req_pin);
        {
            std::lock_guard<std::mutex> lk(mu_);
            vol = cfg_.volume;
            muted = cfg_.muted;
        }
        getJsonInt(body, "volume", vol);
        getJsonBool(body, "muted", muted);
        vol = std::clamp(vol, 0, 100);

        VolumeCallback vol_cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            bool pin_ok = !cfg_.admin_pin.empty() && (req_pin == cfg_.admin_pin);
            if (state_ == "PLAYING") {
                bool tok_ok = !tok.empty() && (tok == token_);
                if (!tok_ok && !pin_ok) {
                    return {403, "application/json", "{\"ok\":false,\"error\":\"session locked: valid session_token required\"}"};
                }
            } else if (!cfg_.admin_pin.empty() && !pin_ok) {
                return {403, "application/json", "{\"ok\":false,\"error\":\"admin_pin required\"}"};
            }
            cfg_.volume = vol;
            cfg_.muted = muted;
            vol_cb = on_volume_;
        }
        if (vol_cb) vol_cb(vol, muted);
        return {200, "application/json", "{\"ok\":true}"};
    }

    return {404, "application/json", "{\"error\":\"not found\"}"};
}

bool ControlState::tickWatchdogs(int64_t now_ms) {
    StopCallback stop_cb;
    StatsCallback stats_cb;
    bool expire = false;
    int64_t session_timeout_ms = static_cast<int64_t>(SESSION_TIMEOUT_MS);
    int64_t silence_wd_ms = static_cast<int64_t>(SILENCE_WATCHDOG_MS);

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ != "PLAYING") return false;
        // Relax timeouts automatically when configured for high-jitter routed WAN/L3 paths (>100ms)
        if (cfg_.jitter_ms > 100) {
            session_timeout_ms = 10000;
            silence_wd_ms = 4000;
        }
        if ((now_ms - last_keepalive_ms_) >= session_timeout_ms) {
            expire = true;
        }
        stats_cb = on_stats_;
    }

    if (!expire && stats_cb) {
        ReceiverStatsSnapshot st = stats_cb();
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ == "PLAYING") {
            int64_t ref = std::max(st.last_rtp_ms, session_started_ms_);
            if ((now_ms - ref) >= silence_wd_ms) {
                expire = true;
            }
        }
    }

    if (expire) {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ == "PLAYING") {
            state_ = "IDLE";
            token_.clear();
            active_sender_ip_.clear();
            sender_name_.clear();
            active_ull_ = false;
            stop_cb = on_stop_;
        } else {
            expire = false;
        }
    }

    if (expire && stop_cb) {
        stop_cb();
    }
    return expire;
}

bool ControlState::isBusy() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_ == "PLAYING";
}

ReceiverConfig ControlState::config() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_;
}

int ControlState::activeChannels() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_channels_;
}

int ControlState::volume() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_.volume;
}

bool ControlState::muted() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_.muted;
}

std::string ControlState::statusJson(int64_t /*now_ms*/) const {
    ReceiverConfig cfg;
    std::string state, sip, sname;
    AudioCodec codec = AudioCodec::OPUS;
    bool ull = false;
    int ch = 2;
    StatsCallback stats_cb;
    HealthCallback health_cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg = cfg_;
        state = state_;
        sip = active_sender_ip_;
        sname = sender_name_;
        codec = active_codec_;
        ull = active_ull_;
        ch = active_channels_;
        stats_cb = on_stats_;
        health_cb = on_health_;
    }

    ReceiverStatsSnapshot st;
    if (stats_cb) st = stats_cb();
    SystemHealthSnapshot hl;
    if (health_cb) hl = health_cb();

    std::ostringstream os;
    os << std::fixed << std::setprecision(1)
       << "{"
       << "\"version\":1,"
       << "\"name\":\"" << jsonEscapeStr(cfg.device_name) << "\","
       << "\"state\":\"" << state << "\","
       << "\"active_sender_ip\":\"" << jsonEscapeStr(sip) << "\","
       << "\"sender_name\":\"" << jsonEscapeStr(sname) << "\","
       << "\"volume\":" << cfg.volume << ","
       << "\"muted\":" << (cfg.muted ? "true" : "false") << ","
       << "\"level_db\":" << st.level_db << ","
       << "\"codec\":\"" << audioCodecToStr(codec) << "\","
       << "\"ultra_low_latency\":" << (ull ? "true" : "false") << ","
       << "\"sample_rate\":" << DEFAULT_SAMPLE_RATE << ","
       << "\"channels\":" << ch << ","
       << "\"jitter_ms\":" << st.jitter_ms << ","
       << "\"underruns\":" << st.underruns << ","
       << "\"rx_packets\":" << st.rx_packets << ","
       << "\"uptime_sec\":" << hl.uptime_sec << ","
       << "\"free_heap\":" << hl.free_heap << ","
       << "\"min_free_heap\":" << hl.min_free_heap << ","
       << "\"stack_hwm\":" << hl.stack_hwm << ","
       << "\"reset_reason\":\"" << jsonEscapeStr(hl.reset_reason) << "\""
       << "}";
    return os.str();
}

} // namespace virtualaux
