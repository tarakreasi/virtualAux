#include "web_setup.h"

#include <iomanip>
#include <sstream>

namespace virtualaux {

namespace {

std::string escHtml(const std::string& s) {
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

std::string escJsonStr(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (c >= 0x20) out.push_back(c);
    }
    return out;
}

std::string stripQuery(const std::string& path) {
    size_t q = path.find('?');
    return (q == std::string::npos) ? path : path.substr(0, q);
}

bool extractPinStr(const std::string& json, const std::string& key, std::string& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] != '"') return false;
    std::string val;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) val.push_back(json[++i]);
        else if (json[i] == '"') { out = val; return true; }
        else val.push_back(json[i]);
    }
    return false;
}

std::string buildSenderPortalHtml(const SenderConfig& cfg, const SenderStatus& st) {
    std::ostringstream os;
    os << "<!doctype html><html><head><meta charset='utf-8'>"
       << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
       << "<title>Virtual AUX Sender</title>"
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
       << ".tgrid{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-bottom:12px}"
       << ".hgrid{display:grid;grid-template-columns:repeat(4,1fr);gap:6px;margin-top:14px}"
       << ".cell{background:#16181d;border:1px solid #2e333d;border-radius:3px;padding:8px 10px}"
       << ".ck{font-family:ui-monospace,Consolas,monospace;font-size:10px;color:#9aa1ad;letter-spacing:.4px}.cv{font-family:ui-monospace,Consolas,monospace;font-size:12px;font-weight:700;color:#f1f5f9;margin-top:3px;font-variant-numeric:tabular-nums;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
       << ".errbox{display:none;background:#5b1111;border:1px solid #ef4444;color:#fee2e2;border-radius:3px;padding:8px 10px;font-family:ui-monospace,Consolas,monospace;font-size:11px;margin-bottom:12px}"
       << ".grp{border:1px solid #2e333d;background:#16181d;border-radius:3px;padding:10px 12px;margin-bottom:10px}"
       << ".grpt{font-family:ui-monospace,Consolas,monospace;font-size:10px;color:#93c5fd;font-weight:700;letter-spacing:.6px;margin-bottom:6px}"
       << "label.lbl{display:block;margin-top:8px;font-family:ui-monospace,Consolas,monospace;font-size:11px;color:#c2c7d1;text-transform:uppercase}"
       << "input[type=number],input[type=text],input[type=password],select{width:100%;padding:8px 10px;margin-top:4px;border-radius:3px;border:1px solid #3f4450;border-top-color:#0b0c0e;background:#131519;color:#f1f5f9;font-size:13px}"
       << ".chk{display:flex;align-items:center;gap:8px;margin-top:10px;font-size:12px;color:#e2e8f0;cursor:pointer}.chk.dis{opacity:.45;cursor:not-allowed}"
       << ".chk input{width:auto;margin:0;accent-color:#3b82f6}"
       << ".row2{display:grid;grid-template-columns:1fr 1fr;gap:10px}"
       << ".btnrow{display:flex;gap:8px;margin-top:12px}"
       << "button.act{flex:1;display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:10px 14px;background:linear-gradient(180deg,#3b66d4,#1e3a8a);color:#fff;border:1px solid #4f79e8;border-radius:3px;cursor:pointer;font-weight:700;font-size:13px}"
       << "button.go{background:linear-gradient(180deg,#15803d,#064e3b);border-color:#10b981;color:#fff}button.stp{background:linear-gradient(180deg,#991b1b,#5c1111);border-color:#dc2626;color:#fee2e2}"
       << "button.busy{opacity:.75;pointer-events:none}button.ok{background:linear-gradient(180deg,#15803d,#064e3b);border-color:#10b981;color:#fff}button.err{background:linear-gradient(180deg,#991b1b,#5c1111);border-color:#ef4444;color:#fee2e2}"
       << ".sp{width:13px;height:13px;border:2px solid rgba(255,255,255,.3);border-top-color:#fff;border-radius:50%;animation:spin .7s linear infinite}@keyframes spin{to{transform:rotate(360deg)}}"
       << ".toast{margin-top:10px;padding:8px 10px;border-radius:3px;font-size:12px;font-family:ui-monospace,Consolas,monospace;opacity:0;transform:translateY(-3px);transition:opacity .2s,transform .2s;border:1px solid transparent}"
       << ".toast.show{opacity:1;transform:translateY(0)}.toast.ok{background:#064e3b;border-color:#10b981;color:#bbf7d0}.toast.err{background:#7f1d1d;border-color:#ef4444;color:#fecaca}</style></head><body>"
       << "<div class='rack'>"
       << "<div class='hdr'><div><div class='brand'>Virtual AUX " << escHtml(cfg.device_name) << "</div>"
       << "<div class='sub'>Sender PCM1808</div></div>"
       << "<div id='pill' class='badge" << (st.streaming ? " live" : "") << "'><span class='led'></span><span id='pillTxt'>" << (st.streaming ? "LIVE" : "STANDBY") << "</span></div></div>"
       << "<div class='tabs'><button type='button' class='tab on' onclick='setTab(0)'>KONSOL</button><button type='button' class='tab' onclick='setTab(1)'>ATUR</button></div>"
       << "<div id='p0' class='pane on'>"
       << "<div class='well'><div class='mhdr'><span>LEVEL INPUT dBFS</span><span class='db' id='dbVal'>-inf dB</span></div>"
       << "<div class='mbar' id='mbar'></div>"
       << "<div class='vsc'><span>-60</span><span>-48</span><span>-24</span><span>-12</span><span>-6</span><span>0</span></div></div>"
       << "<div class='tgrid'>"
       << "<div class='cell'><div class='ck'>TARGET</div><div class='cv' id='cTgt'>" << (st.target_ip.empty() ? "-" : escHtml(st.target_ip)) << "</div></div>"
       << "<div class='cell'><div class='ck'>RECEIVER</div><div class='cv' id='cNam'>" << (st.target_name.empty() ? "-" : escHtml(st.target_name)) << "</div></div>"
       << "<div class='cell'><div class='ck'>PAKET TX</div><div class='cv' id='cPkt'>0</div></div></div>"
       << "<div id='errBox' class='errbox'></div>"
       << "<label class='lbl'>Admin PIN" << (cfg.admin_pin.empty() ? "" : " · Aktif") << "</label><input id='pin' type='password' placeholder='PIN'>"
       << "<div class='btnrow'><button type='button' class='act go' onclick='toggle(true,this)'>MULAI</button>"
       << "<button type='button' class='act stp' onclick='toggle(false,this)'>STOP</button></div>"
       << "</div>"
       << "<div id='p1' class='pane'>"
       << "<div class='grp'><div class='grpt'>JARINGAN</div>"
       << "<div class='row2'><div><label class='lbl'>Nama Unit</label><input id='dn' type='text' value='" << escHtml(cfg.device_name) << "'></div>"
       << "<div><label class='lbl'>IP Receiver</label><input id='th' type='text' value='" << escHtml(cfg.target_host) << "' placeholder='Otomatis'></div></div>"
       << "<label class='lbl'>Kunci Receiver</label><input id='pr' type='text' value='" << escHtml(cfg.paired_receiver_name) << "' placeholder='Opsional'>"
       << "<label class='lbl'>Mode IP</label><select id='ipm' onchange='syncIp()'>"
       << "<option value='dhcp'" << (cfg.eth_dhcp ? " selected" : "") << ">Otomatis</option>"
       << "<option value='static'" << (!cfg.eth_dhcp ? " selected" : "") << ">Manual</option></select>"
       << "<div id='ipBox' style='display:" << (cfg.eth_dhcp ? "none" : "block") << "'>"
       << "<div class='row2'><div><label class='lbl'>IP</label><input id='eip' type='text' value='" << escHtml(cfg.eth_ip) << "'></div>"
       << "<div><label class='lbl'>Gateway</label><input id='egw' type='text' value='" << escHtml(cfg.eth_gw) << "'></div></div>"
       << "<div class='row2'><div><label class='lbl'>Subnet</label><input id='emsk' type='text' value='" << escHtml(cfg.eth_mask) << "'></div>"
       << "<div><label class='lbl'>DNS</label><input id='edns' type='text' placeholder='Opsional (Gateway)' value='" << escHtml(cfg.eth_dns) << "'></div></div>"
       << "</div>"
       << "<label class='chk'><input id='ft' type='checkbox'" << (cfg.force_takeover ? " checked" : "") << "> Ambil alih sesi saat sibuk</label></div>"
       << "<div class='grp'><div class='grpt'>AUDIO</div>"
       << "<div class='row2'><div><label class='lbl'>Codec</label><select id='cdc' onchange='syncUll()'>"
       << "<option value='opus'" << (cfg.codec == AudioCodec::OPUS ? " selected" : "") << ">Opus</option>"
       << "<option value='pcm24'" << (cfg.codec == AudioCodec::PCM24 ? " selected" : "") << ">PCM 24-bit</option>"
       << "<option value='pcm16'" << (cfg.codec == AudioCodec::PCM16 ? " selected" : "") << ">PCM 16-bit</option></select></div>"
       << "<div><label class='lbl'>Kanal</label><select id='cm'>"
       << "<option value='stereo'" << (cfg.channel_mode == ChannelMode::STEREO ? " selected" : "") << ">Stereo</option>"
       << "<option value='mono'" << (cfg.channel_mode == ChannelMode::MONO ? " selected" : "") << ">Mono</option></select></div></div>"
       << "<div class='row2'><div><label class='lbl'>Bitrate kbps</label><input id='br' type='number' min='32' max='160' value='" << cfg.bitrate_kbps << "'></div>"
       << "<div><label class='lbl'>Gain dB</label><input id='gn' type='number' min='-12' max='18' value='" << cfg.input_gain_db << "'></div></div>"
       << "<label class='lbl'>Kompleksitas Opus</label><input id='cpx' type='number' min='0' max='1' value='" << cfg.opus_complexity << "'>"
       << "<label id='ullLbl' class='chk'><input id='ull' type='checkbox'" << ((cfg.codec != AudioCodec::OPUS && cfg.ultra_low_latency) ? " checked" : "") << "> Ultra-Low Latency</label></div>"
       << "<div class='btnrow'><button type='button' id='btnSave' class='act' onclick='saveCfg(this)'>Simpan</button></div>"
       << "<div class='hgrid'>"
       << "<div class='cell'><div class='ck'>UPTIME</div><div class='cv' id='hUp'>0s</div></div>"
       << "<div class='cell'><div class='ck'>HEAP</div><div class='cv' id='hHp'>0K</div></div>"
       << "<div class='cell'><div class='ck'>STACK</div><div class='cv' id='hSt'>0B</div></div>"
       << "<div class='cell'><div class='ck'>RESET</div><div class='cv' id='hRs'>-</div></div></div>"
       << "</div><div id='toast' class='toast' style='margin:0 16px 14px'></div></div>"
       << "<script>let toastTm=null,polling=false,pkSeg=-1,pkTm=0;const vus=[];"
       << "(function(){const m=document.getElementById('mbar');for(let i=0;i<24;i++){const e=document.createElement('i');e.className='vs'+(i>=21?' r':(i>=17?' y':''));m.appendChild(e);vus.push(e);}})();"
       << "function drawVu(db){document.getElementById('dbVal').innerText=(db<=-65?'-inf dB':db.toFixed(1)+' dB');const seg=(db<=-60)?-1:Math.max(0,Math.min(23,Math.round(((db+60)/60)*23)));const now=Date.now();if(seg>=pkSeg){pkSeg=seg;pkTm=now;}else if(now-pkTm>700){if(pkSeg>seg)pkSeg--;pkTm=now-500;}for(let i=0;i<24;i++){vus[i].className=(i>=21?'vs r':(i>=17?'vs y':'vs'))+(i<=seg?' on':'')+(pkSeg>=0&&i===pkSeg&&i>seg?' pk':'');}}"
       << "function setTab(i){document.querySelectorAll('.tab').forEach((b,k)=>b.classList.toggle('on',k===i));document.querySelectorAll('.pane').forEach((p,k)=>p.classList.toggle('on',k===i));}"
       << "function syncUll(){const isOp=(cdc.value==='opus');ull.disabled=isOp;ullLbl.className='chk'+(isOp?' dis':'');}"
       << "function syncIp(){document.getElementById('ipBox').style.display=(ipm.value==='static'?'block':'none');}"
       << "function okIp(v){const p=v.trim().split('.');return p.length===4&&p.every(x=>/^\\d{1,3}$/.test(x)&&+x>=0&&+x<=255);}"
       << "function showToast(msg,ok){const t=document.getElementById('toast');t.innerText=msg;t.className='toast show '+(ok?'ok':'err');clearTimeout(toastTm);toastTm=setTimeout(()=>t.className='toast',2200);}"
       << "async function poll(){if(polling)return;polling=true;try{let r=await fetch('/api/status');if(!r.ok)return;let j=await r.json();"
       << "document.getElementById('pill').className='badge'+(j.streaming?' live':'');"
       << "document.getElementById('pillTxt').innerText=j.streaming?'LIVE':'STANDBY';"
       << "drawVu(+j.input_level_db);"
       << "document.getElementById('cTgt').innerText=j.target_ip||'-';document.getElementById('cNam').innerText=j.target_name||'-';document.getElementById('cPkt').innerText=j.tx_packets;"
       << "const eb=document.getElementById('errBox');if(j.last_error){eb.style.display='block';eb.innerText='ERR: '+j.last_error;}else{eb.style.display='none';}"
       << "document.getElementById('hUp').innerText=j.uptime_sec+'s';document.getElementById('hHp').innerText=Math.round(j.free_heap/1024)+'/'+Math.round(j.min_free_heap/1024)+'K';"
       << "document.getElementById('hSt').innerText=j.stack_hwm+'B';document.getElementById('hRs').innerText=j.reset_reason||'-';}catch(e){}finally{polling=false;}}"
       << "async function saveCfg(btn){const isDhcp=(ipm.value==='dhcp');if(!isDhcp&&(!okIp(eip.value)||!okIp(egw.value)||!okIp(emsk.value)||(edns.value.trim()&&!okIp(edns.value)))){showToast('Format IP salah',false);return;}const orig=btn.innerText;btn.classList.add('busy');btn.innerHTML=\"<span class='sp'></span>Menyimpan...\";"
       << "try{let r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},"
       << "body:JSON.stringify({device_name:dn.value,target_host:th.value,paired_receiver_name:pr.value,force_takeover:ft.checked,eth_dhcp:isDhcp,eth_ip:eip.value.trim(),eth_gw:egw.value.trim(),eth_mask:emsk.value.trim(),eth_dns:edns.value.trim(),admin_pin:pin.value,codec:cdc.value,ultra_low_latency:(cdc.value!=='opus'&&ull.checked),channel_mode:cm.value,bitrate_kbps:+br.value,opus_complexity:+cpx.value,input_gain_db:+gn.value})});"
       << "if(!r.ok){btn.classList.remove('busy');btn.classList.add('err');btn.innerText='Gagal';showToast('PIN salah',false);setTimeout(()=>{btn.classList.remove('err');btn.innerText=orig;},1400);return;}"
       << "btn.classList.remove('busy');btn.classList.add('ok');btn.innerText='Tersimpan!';document.querySelector('.brand').innerText='Virtual AUX '+dn.value;showToast(isDhcp?'Tersimpan':'Tersimpan · IP '+eip.value.trim(),true);"
       << "setTimeout(()=>{btn.classList.remove('ok');btn.innerText=orig;},1400);poll();}catch(e){btn.classList.remove('busy');btn.innerText=orig;showToast('Koneksi terputus',false);}}"
       << "async function toggle(s,btn){const orig=btn.innerText;btn.classList.add('busy');"
       << "try{let r=await fetch(s?'/api/start':'/api/stop',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({admin_pin:pin.value})});"
       << "btn.classList.remove('busy');if(!r.ok){showToast('PIN salah',false);return;}showToast(s?'Streaming dimulai':'Streaming dihentikan',true);poll();}"
       << "catch(e){btn.classList.remove('busy');btn.innerText=orig;showToast('Koneksi terputus',false);}}"
       << "syncIp();syncUll();setInterval(poll,350);poll();</script></body></html>";
    return os.str();
}

} // namespace

SenderWebSetup::SenderWebSetup(SenderConfig cfg) : cfg_(std::move(cfg)) {}

void SenderWebSetup::setConfig(const SenderConfig& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = cfg;
}

void SenderWebSetup::setCallbacks(ConfigChangedCb on_cfg, StreamToggleCb on_toggle) {
    std::lock_guard<std::mutex> lk(mu_);
    on_cfg_    = std::move(on_cfg);
    on_toggle_ = std::move(on_toggle);
}

void SenderWebSetup::updateStatus(const SenderStatus& st) {
    std::lock_guard<std::mutex> lk(mu_);
    status_ = st;
}

SenderConfig SenderWebSetup::config() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_;
}

SenderStatus SenderWebSetup::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

WebReply SenderWebSetup::handleRequest(const std::string& method,
                                       const std::string& raw_path,
                                       const std::string& body) {
    std::string path = stripQuery(raw_path);
    if (method == "GET" && (path == "/" || path == "/index.html")) {
        std::lock_guard<std::mutex> lk(mu_);
        return {200, "text/html; charset=utf-8", buildSenderPortalHtml(cfg_, status_)};
    }
    if (method == "GET" && path == "/api/config") {
        std::lock_guard<std::mutex> lk(mu_);
        return {200, "application/json", SenderConfig::toJson(cfg_)};
    }
    if (method == "POST" && path == "/api/config") {
        SenderConfig updated;
        ConfigChangedCb cb;
        std::string req_pin;
        extractPinStr(body, "admin_pin", req_pin);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!cfg_.admin_pin.empty() && req_pin != cfg_.admin_pin) {
                return {403, "application/json", "{\"ok\":false,\"error\":\"invalid admin_pin\"}"};
            }
            cfg_ = SenderConfig::fromJsonPatch(body, cfg_);
            updated = cfg_;
            cb = on_cfg_;
        }
        // Perform NVS flash save outside mutex to avoid stalling status polling
        SenderConfigStore::save(updated);
        if (cb) cb(updated);
        return {200, "application/json", SenderConfig::toJson(updated)};
    }
    if (method == "GET" && path == "/api/status") {
        std::lock_guard<std::mutex> lk(mu_);
        std::ostringstream os;
        os << std::fixed << std::setprecision(1)
           << "{"
           << "\"streaming\":" << (status_.streaming ? "true" : "false") << ","
           << "\"target_ip\":\"" << escJsonStr(status_.target_ip) << "\","
           << "\"target_name\":\"" << escJsonStr(status_.target_name) << "\","
           << "\"input_level_db\":" << status_.input_level_db << ","
           << "\"tx_packets\":" << status_.tx_packets << ","
           << "\"last_error\":\"" << escJsonStr(status_.last_error) << "\","
           << "\"uptime_sec\":" << status_.uptime_sec << ","
           << "\"free_heap\":" << status_.free_heap << ","
           << "\"min_free_heap\":" << status_.min_free_heap << ","
           << "\"stack_hwm\":" << status_.stack_hwm << ","
           << "\"reset_reason\":\"" << escJsonStr(status_.reset_reason) << "\""
           << "}";
        return {200, "application/json", os.str()};
    }
    if (method == "POST" && path == "/api/start") {
        StreamToggleCb cb;
        std::string req_pin;
        extractPinStr(body, "admin_pin", req_pin);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!cfg_.admin_pin.empty() && req_pin != cfg_.admin_pin) {
                return {403, "application/json", "{\"ok\":false,\"error\":\"invalid admin_pin\"}"};
            }
            cb = on_toggle_;
        }
        if (cb) cb(true);
        return {200, "application/json", "{\"ok\":true}"};
    }
    if (method == "POST" && path == "/api/stop") {
        StreamToggleCb cb;
        std::string req_pin;
        extractPinStr(body, "admin_pin", req_pin);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!cfg_.admin_pin.empty() && req_pin != cfg_.admin_pin) {
                return {403, "application/json", "{\"ok\":false,\"error\":\"invalid admin_pin\"}"};
            }
            cb = on_toggle_;
        }
        if (cb) cb(false);
        return {200, "application/json", "{\"ok\":true}"};
    }
    return {404, "application/json", "{\"error\":\"not found\"}"};
}

} // namespace virtualaux
