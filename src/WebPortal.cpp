#include "WebPortal.h"
#include "config.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <esp_mac.h>
#include <Preferences.h>
#include <WebServer.h>
#include "HomeSpan.h"

// The dashboard password set from the setup page is kept in NVS.
// Until one is set, DASHBOARD_PASSWORD from secrets.h is used.
// (Serial command 'E' erases NVS and restores the default.)
#define PREFS_NAMESPACE "webportal"
#define PREFS_DASH_PW "dashpw"
static String dashPassword = DASHBOARD_PASSWORD;

// Same rules HomeSpan enforces: exactly 8 digits, not a trivial pattern.
static bool allowedSetupCode(const String &c)
{
	if (c.length() != 8)
		return false;
	bool allSame = true;
	for (char ch : c)
	{
		if (!isdigit((unsigned char)ch))
			return false;
		if (ch != c[0])
			allSame = false;
	}
	return !allSame && c != "12345678" && c != "87654321";
}

////////////////////////////////////////////////////////////////////////
// Shared helpers
////////////////////////////////////////////////////////////////////////

static String htmlEscape(const String &s)
{
	String out;
	out.reserve(s.length() + 8);
	for (char c : s)
	{
		switch (c)
		{
		case '&': out += F("&amp;"); break;
		case '<': out += F("&lt;"); break;
		case '>': out += F("&gt;"); break;
		case '"': out += F("&quot;"); break;
		case '\'': out += F("&#39;"); break;
		default: out += c;
		}
	}
	return out;
}

static String jsonEscape(const String &s)
{
	String out;
	out.reserve(s.length() + 8);
	for (char c : s)
	{
		if (c == '"' || c == '\\')
		{
			out += '\\';
			out += c;
		}
		else if ((uint8_t)c < 0x20)
			out += ' ';
		else
			out += c;
	}
	return out;
}

// Common CSS: light/dark tokens, phone-friendly layout.
static const char PAGE_CSS[] PROGMEM = R"CSS(
:root{--bg:#f4f5f7;--card:#fff;--text:#1c1e21;--muted:#65676b;--border:#dadde1;--accent:#0a66c2;--accent-text:#fff;--ok:#1a7f37;--warn:#b35900;--bad:#c62828}
@media (prefers-color-scheme:dark){:root{--bg:#121417;--card:#1e2126;--text:#e4e6eb;--muted:#a0a4ab;--border:#33373d;--accent:#4c9aff;--accent-text:#0b0d10;--ok:#3fb950;--warn:#e3a008;--bad:#ff6b6b}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font:16px/1.4 -apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif}
main{max-width:520px;margin:0 auto;padding:16px}
h1{font-size:1.3rem;margin:4px 0 16px}
h2{font-size:.8rem;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:0 0 10px}
.card{background:var(--card);border:1px solid var(--border);border-radius:12px;padding:16px;margin-bottom:14px}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:12px}
.stat .v{font-size:1.6rem;font-weight:600;font-variant-numeric:tabular-nums}
.stat .l{font-size:.8rem;color:var(--muted)}
.row{display:flex;justify-content:space-between;padding:6px 0;border-top:1px solid var(--border);font-size:.92rem}
.row:first-of-type{border-top:0}
.row span:last-child{color:var(--muted);text-align:right;word-break:break-all;padding-left:12px}
.pill{display:inline-block;padding:2px 10px;border-radius:999px;font-size:.8rem;font-weight:600;border:1px solid currentColor}
.bar{height:10px;background:var(--border);border-radius:5px;overflow:hidden;margin:4px 0 12px}
.bar>div{height:100%;width:0;background:var(--accent);transition:width .4s}
.bar.low>div{background:var(--warn)}
.btns{display:flex;gap:8px}
button.bad{color:var(--bad)}
.ok{color:var(--ok)}.warn{color:var(--warn)}.bad{color:var(--bad)}.muted{color:var(--muted)}
label{display:block;font-size:.85rem;color:var(--muted);margin:10px 0 4px}
input{width:100%;padding:10px;border:1px solid var(--border);border-radius:8px;background:var(--bg);color:var(--text);font-size:1rem}
button{width:100%;padding:12px;border:0;border-radius:8px;background:var(--accent);color:var(--accent-text);font-size:1rem;font-weight:600;margin-top:12px;cursor:pointer}
button.secondary{background:transparent;color:var(--accent);border:1px solid var(--border)}
button:disabled{opacity:.5;cursor:default}
.msg{font-size:.88rem;margin-top:10px;min-height:1.2em}
)CSS";

static String pageHead(const char *title)
{
	String h = F("<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
				 "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>");
	h += title;
	h += F("</title><style>");
	h += FPSTR(PAGE_CSS);
	h += F("</style></head><body><main>");
	return h;
}

////////////////////////////////////////////////////////////////////////
// Captive portal (runs instead of HomeSpan's built-in access point)
////////////////////////////////////////////////////////////////////////

// HomeSpan only reads serial from homeSpan.poll(), which doesn't run while the
// portal blocks, so the portal loop reads lines itself and hands them over.
// Blocked: 'A' (would start the portal again from inside itself) and the
// door commands (the door's control loop isn't running to release the relay).
static void pollSerialInPortal(String &line)
{
	while (Serial.available())
	{
		char c = Serial.read();
		if (c != '\n' && c != '\r')
		{
			if (line.length() < 128)
				line += c;
			continue;
		}
		line.trim();
		if (line.isEmpty())
			continue;
		if (line[0] == 'A' || line.startsWith("@o") || line.startsWith("@c"))
			LOG0("*** '%s' is not available while the setup portal is running\n", line.c_str());
		else
			homeSpan.processSerialCommand(line.c_str());
		line = "";
	}
}

// True if HomeSpan has a Wi-Fi network stored (its own NVS entry, SSID first).
static bool wifiSaved()
{
	Preferences prefs;
	if (!prefs.begin("WIFI", true))
		return false;
	uint8_t data[256] = {0};
	size_t len = prefs.getBytesLength("WIFIDATA");
	if (len && len <= sizeof(data))
		prefs.getBytes("WIFIDATA", data, sizeof(data));
	prefs.end();
	return data[0] != 0;
}

// HomeSpan calls this (blocking) when the 'A' command runs: on first boot with
// the control button (command mode 3), from the dashboard, or from serial.
// It also starts at boot when no Wi-Fi is saved. It never returns: it reboots when done.
static void runCaptivePortal()
{
	// With no Wi-Fi saved, a restart would only bring the portal straight back,
	// so it stays up until it is used.
	const bool canTimeOut = wifiSaved();

	// The door's control loop (sensors, relay timing) is stalled while
	// the portal is up, so make sure the relay is released.
	deviceSafeStop();

	LOG0("\n*** Starting Wi-Fi setup portal: join \"%s\" (password \"%s\")\n", AP_SSID, AP_PASSWORD);

	// Scan first, in STA mode, so scanning doesn't disrupt the AP later.
	WiFi.mode(WIFI_STA);
	WiFi.disconnect();
	delay(100);
	int found = WiFi.scanNetworks();
	String options;
	for (int i = 0; i < found; i++)
	{
		String ssid = WiFi.SSID(i);
		if (ssid.isEmpty())
			continue;
		bool dup = false;
		for (int j = 0; j < i; j++)
			if (WiFi.SSID(j) == ssid)
			{
				dup = true;
				break;
			}
		if (dup)
			continue;
		options += "<option value=\"" + htmlEscape(ssid) + "\">" + String(WiFi.RSSI(i)) + " dBm</option>";
	}
	WiFi.scanDelete();

	WiFi.mode(WIFI_AP);
	if (!WiFi.softAP(AP_SSID, AP_PASSWORD))
	{
		LOG0("*** Couldn't start the setup network. Restarting...\n\n");
		delay(200);
		ESP.restart();
	}
	delay(200);
	IPAddress apIP = WiFi.softAPIP();
	String portalURL = "http://" + apIP.toString() + "/";

	DNSServer dns;
	dns.setErrorReplyCode(DNSReplyCode::NoError);
	dns.start(53, "*", apIP); // answer every lookup with our own IP

	WebServer server(80);
	bool saved = false;
	String newSsid, newPwd, newDashPw, newCode;

	// Renders the setup form. Passwords are never echoed back; on a validation
	// error the SSID and setup code the user typed are kept.
	auto renderForm = [&](const String &err, const String &ssidVal, const String &codeVal)
	{
		String p = pageHead("Garage Door Setup");
		p += F("<h1>Garage Door Setup</h1>");
		if (err.length())
		{
			p += F("<div class=\"card bad\">");
			p += htmlEscape(err);
			p += F("</div>");
		}
		p += F("<form method=\"POST\" action=\"/save\"><div class=\"card\"><h2>Wi-Fi network</h2>"
			   "<label for=\"s\">Network name (SSID)</label>"
			   "<input id=\"s\" name=\"ssid\" list=\"nets\" required maxlength=\"32\" autocomplete=\"off\" autocapitalize=\"none\" value=\"");
		p += htmlEscape(ssidVal);
		p += F("\"><datalist id=\"nets\">");
		p += options;
		p += F("</datalist>"
			   "<label for=\"p\">Wi-Fi password</label>"
			   "<input id=\"p\" name=\"pwd\" type=\"password\" maxlength=\"64\">"
			   "<p class=\"msg muted\">Pick a network from the list or type a hidden one.</p></div>"

			   "<div class=\"card\"><h2>Dashboard login</h2>"
			   "<label for=\"d1\">New admin password</label>"
			   "<input id=\"d1\" name=\"dashpw\" type=\"password\" minlength=\"8\" maxlength=\"64\" autocomplete=\"new-password\">"
			   "<label for=\"d2\">Confirm admin password</label>"
			   "<input id=\"d2\" name=\"dashpw2\" type=\"password\" maxlength=\"64\" autocomplete=\"new-password\">"
			   "<p class=\"msg muted\">User name <b>" DASHBOARD_USER "</b>. At least 8 characters. Leave blank to keep the current password.</p></div>"

			   "<div class=\"card\"><h2>HomeKit</h2>"
			   "<label for=\"c\">Setup code</label>"
			   "<input id=\"c\" name=\"code\" inputmode=\"numeric\" maxlength=\"10\" placeholder=\"123-45-678\" autocomplete=\"off\" value=\"");
		p += htmlEscape(codeVal);
		p += F("\"><p class=\"msg muted\">8 digits, used when adding the garage door in the Home app. "
			   "Leave blank to keep the current code. Changing it doesn't affect an existing pairing.</p></div>"

			   "<button type=\"submit\">Save and restart</button></form>"
			   "<p class=\"msg muted\">The device restarts and joins your network. The dashboard is then at "
			   "<b>http://&lt;device-ip&gt;:");
		p += String(DASHBOARD_PORT);
		p += F("/</b>.</p></main></body></html>");
		return p;
	};

	server.on("/", HTTP_GET, [&]()
			  { server.send(200, "text/html", renderForm("", "", "")); });

	server.on("/save", HTTP_POST, [&]()
			  {
		String ssid = server.arg("ssid");
		String pwd = server.arg("pwd");
		String dashPw = server.arg("dashpw");
		String dashPw2 = server.arg("dashpw2");
		String code = server.arg("code");
		ssid.trim();
		code.replace("-", "");
		code.replace(" ", "");

		String err;
		if (ssid.isEmpty() || ssid.length() > 32)
			err = "Enter a Wi-Fi network name (up to 32 characters).";
		else if (pwd.length() > 64)
			err = "The Wi-Fi password can be at most 64 characters.";
		else if (dashPw.length() && (dashPw.length() < 8 || dashPw.length() > 64))
			err = "The admin password must be 8 to 64 characters.";
		else if (dashPw != dashPw2)
			err = "The admin passwords don't match.";
		else if (code.length() && !allowedSetupCode(code))
			err = "The setup code must be exactly 8 digits, and not a simple pattern like 12345678 or 11111111.";

		if (err.length()) {
			server.send(400, "text/html", renderForm(err, ssid, server.arg("code")));
			return;
		}

		newSsid = ssid;
		newPwd = pwd;
		newDashPw = dashPw;
		newCode = code;

		String p = pageHead("Saved");
		p += F("<h1>Saved</h1><div class=\"card\"><p>Joining <b>");
		p += htmlEscape(newSsid);
		p += F("</b>.</p>");
		if (newDashPw.length())
			p += F("<p>Admin password updated.</p>");
		if (newCode.length())
			p += "<p>HomeKit setup code set to <b>" + newCode.substring(0, 3) + "-" + newCode.substring(3, 5) + "-" + newCode.substring(5) + "</b>.</p>";
		p += F("<p>You can close this page and rejoin your normal network.</p>"
			   "<p class=\"muted\">If it can't connect, start setup again from the control button (command mode 3).</p></div></main></body></html>");
		server.send(200, "text/html", p);
		saved = true; });

	// Any other URL (including OS captive-portal probes such as
	// /generate_204 and /hotspot-detect.html) redirects to the form, which
	// makes the phone pop up the setup page.
	server.onNotFound([&]()
					  {
		server.sendHeader("Location", portalURL);
		server.send(302, "text/plain", ""); });

	server.begin();
	deviceShowPortalReady();
	LOG0("*** Setup portal at %s\n", portalURL.c_str());

	LOG0("*** Serial commands still work here ('?' for help; 'A', '@o' and '@c' are disabled)\n");

	uint32_t start = millis();
	String serialLine;
	while (!saved && !(canTimeOut && millis() - start >= AP_TIMEOUT_MS))
	{
		dns.processNextRequest();
		server.handleClient();
		pollSerialInPortal(serialLine);
		delay(2);
	}

	if (saved)
	{
		uint32_t t = millis(); // let the "Saved" page finish sending
		while (millis() - t < 1000)
		{
			server.handleClient();
			delay(2);
		}
		homeSpan.setWifiCredentials(newSsid.c_str(), newPwd.c_str());
		LOG0("*** Wi-Fi credentials saved for \"%s\"\n", newSsid.c_str());
		if (newDashPw.length())
		{
			Preferences prefs;
			prefs.begin(PREFS_NAMESPACE, false);
			prefs.putString(PREFS_DASH_PW, newDashPw);
			prefs.end();
			LOG0("*** Dashboard password updated\n");
		}
		if (newCode.length())
			homeSpan.setPairingCode(newCode.c_str(), false); // stores new SRP verifier in NVS
		LOG0("*** Restarting...\n\n");
	}
	else
	{
		LOG0("*** Setup portal timed out. Restarting...\n\n");
	}

	server.stop();
	dns.stop();
	WiFi.softAPdisconnect(true);
	delay(200);
	ESP.restart();
}

////////////////////////////////////////////////////////////////////////
// Dashboard (runs on the home network alongside HomeKit)
////////////////////////////////////////////////////////////////////////

static const char DASHBOARD_HTML[] PROGMEM = R"HTML(
<h1>Garage Door</h1>
<div class="card">
  <h2>Door <span id="conn" class="pill muted" style="float:right">…</span></h2>
  <div class="stat"><div class="v" id="state">–</div><div class="l" id="sub">&nbsp;</div></div>
  <div class="btns"><button id="openBtn">Open</button><button id="closeBtn">Close</button></div>
  <div class="msg" id="doorMsg"></div>
  <div class="row"><span>Closed sensor</span><span id="closedSw">–</span></div>
  <div class="row"><span>Open sensor</span><span id="openSw">–</span></div>
  <div class="row"><span>Last event</span><span id="event">–</span></div>
  <div class="row"><span>Relay presses since boot</span><span id="presses">–</span></div>
</div>
<div class="card">
  <h2>Door timing</h2>
  <div class="btns">
    <div style="flex:1"><label for="inTravel">Travel time (s)</label><input type="number" id="inTravel" min="3" max="120" step="1" inputmode="numeric"></div>
    <div style="flex:1"><label for="inPulse">Relay press (ms)</label><input type="number" id="inPulse" min="100" max="3000" step="50" inputmode="numeric"></div>
  </div>
  <button class="secondary" id="setSave">Save timing</button>
  <div class="msg" id="setMsg"></div>
  <p class="msg muted">Travel time is how long the door takes to open or close fully. With no open sensor, the door counts as open this long after it leaves the closed sensor. A move that takes more than 1.5 times this long is reported as an obstruction.</p>
</div>
<div class="card">
  <h2>Device</h2>
  <div class="row"><span>Wi-Fi</span><span id="ssid">–</span></div>
  <div class="row"><span>Signal</span><span id="rssi">–</span></div>
  <div class="row"><span>IP address</span><span id="ip">–</span></div>
  <div class="row"><span>Uptime</span><span id="up">–</span></div>
  <div class="row"><span>Free memory</span><span id="heap">–</span></div>
  <div class="row"><span>Firmware</span><span id="fw">–</span></div>
  <button class="secondary" id="wifiBtn">Change Wi-Fi network…</button>
  <div class="msg" id="wifiMsg"></div>
</div>
<div class="card">
  <h2>HomeKit</h2>
  <div class="row"><span>Pairing</span><span id="paired">–</span></div>
  <button class="secondary" id="unpairBtn">Reset HomeKit pairing…</button>
  <div class="msg" id="unpairMsg"></div>
</div>
<div class="card">
  <h2>Factory reset</h2>
  <p class="msg muted">Erases Wi-Fi, HomeKit pairing and setup code and the admin password, then restarts into the "%AP_SSID%" setup network. The door timing is kept.</p>
  <button class="secondary bad" id="resetBtn">Factory reset…</button>
  <div class="msg" id="resetMsg"></div>
</div>
<p class="msg muted" id="updated"></p>
<script>
const $=id=>document.getElementById(id);
const STATES=['Open','Closed','Opening','Closing','Stopped'];
function dur(s){const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);return(d?d+'d ':'')+(d||h?h+'h ':'')+m+'m';}
function ago(s){return s<60?s+'s ago':dur(s)+' ago';}
function pill(el,text,cls){el.textContent=text;el.className='pill '+cls;}
function sw(v){return v===null?'Not fitted':v?'Active':'Inactive';}
let setDirty=false;
async function refresh(){
  try{
    const r=await fetch('/api/status',{cache:'no-store'});
    if(!r.ok)throw 0;
    const s=await r.json();
    if(!s.ready)pill($('conn'),'Starting','muted');
    else if(s.obstruction)pill($('conn'),'Obstruction','bad');
    else if(s.moving)pill($('conn'),'Moving','warn');
    else pill($('conn'),STATES[s.current],s.current===1?'ok':'warn');
    if(s.ready){
      $('state').textContent=STATES[s.current]||'?';
      let sub=s.moving?'For '+s.moveSec+'s of about '+s.travelSec+'s':'Target: '+(s.target===0?'open':'closed');
      if(s.pending)sub+=' · next: '+(s.target===0?'open':'close');
      $('sub').textContent=sub;
      $('closedSw').textContent=sw(s.closedSw);
      $('openSw').textContent=sw(s.openSw);
      $('event').textContent=s.event+' ('+ago(s.eventAgo)+')';
      $('presses').textContent=s.presses;
      if(!setDirty){$('inTravel').value=s.travelSec;$('inPulse').value=s.pulseMs;}
    }
    $('ssid').textContent=s.ssid;
    $('rssi').textContent=s.rssi+' dBm';
    $('ip').textContent=s.ip;
    $('up').textContent=dur(s.uptime);
    $('heap').textContent=Math.round(s.heap/1024)+' KB';
    $('fw').textContent=s.fw;
    $('paired').textContent=s.paired===null?'Unknown':s.paired?'Paired':'Not paired';
    $('updated').textContent='Updated '+new Date().toLocaleTimeString();
  }catch(e){pill($('conn'),'Offline','bad');$('updated').textContent='Can\'t reach the device';}
}
['inTravel','inPulse'].forEach(id=>$(id).addEventListener('input',()=>setDirty=true));
async function post(url){const r=await fetch(url,{method:'POST'});return{ok:r.ok,text:await r.text()};}
async function door(t){
  if(t==='close'&&!confirm('Close the garage door?\n\nMake sure nothing is in the way.'))return;
  const m=$('doorMsg');m.textContent='Sending…';m.className='msg muted';
  try{const r=await post('/api/door?target='+t);m.textContent=r.text;m.className='msg '+(r.ok?'ok':'bad');}
  catch(e){m.textContent='Request failed';m.className='msg bad';}
  refresh();
}
$('openBtn').onclick=()=>door('open');
$('closeBtn').onclick=()=>door('close');
$('setSave').onclick=async()=>{
  const t=$('inTravel').value.trim(),p=$('inPulse').value.trim(),m=$('setMsg');
  if(!/^\d+$/.test(t)||!/^\d+$/.test(p)){m.textContent='Enter whole numbers';m.className='msg bad';return;}
  m.textContent='Saving…';m.className='msg muted';
  try{const r=await post('/api/settings?travel='+t+'&pulse='+p);m.textContent=r.text;m.className='msg '+(r.ok?'ok':'bad');if(r.ok)setDirty=false;}
  catch(e){m.textContent='Request failed';m.className='msg bad';}
  refresh();
};
$('unpairBtn').onclick=async()=>{
  if(!confirm('Remove all HomeKit pairings? The garage door stops responding in the Home app until you delete it there and add it again.'))return;
  const m=$('unpairMsg');m.textContent='Resetting…';m.className='msg muted';
  try{const r=await post('/api/homekit-unpair');m.textContent=r.text;m.className='msg '+(r.ok?'warn':'bad');}
  catch(e){m.textContent='Request failed';m.className='msg bad';}
  refresh();
};
$('resetBtn').onclick=async()=>{
  if(!confirm('Factory reset? This erases Wi-Fi, HomeKit pairing and setup code and the admin password (the door timing is kept). The device restarts and opens the setup network.'))return;
  try{await post('/api/factory-reset');}catch(e){}
  $('resetMsg').textContent='Resetting. Join "%AP_SSID%" from your phone to set it up again, and delete the garage door from the Home app.';
  $('resetMsg').className='msg warn';
};
$('wifiBtn').onclick=async()=>{
  if(!confirm('The device will leave this network and start the "%AP_SSID%" setup network. HomeKit will be offline and the door can\'t be controlled until you finish. Continue?'))return;
  try{await post('/api/wifi-setup');}catch(e){}
  $('wifiMsg').textContent='Setup network starting. Join "%AP_SSID%" from your phone.';$('wifiMsg').className='msg warn';
};
// Poll after each response (never overlapping); pause while the tab is hidden.
async function tick(){if(!document.hidden)await refresh();setTimeout(tick,%POLL_MS%);}
document.addEventListener('visibilitychange',()=>{if(!document.hidden)refresh();});
tick();
</script>
</main></body></html>
)HTML";

static WebServer *dash = nullptr;
static volatile bool wifiUp = false;
static uint32_t wifiSetupAt = 0;    // when set, launch the portal at this millis()
static uint32_t factoryResetAt = 0; // when set, factory reset at this millis()
// HomeKit pairing: -1 unknown, 0 not paired, 1 paired. Updated by HomeSpan's
// status callback, which fires on every Wi-Fi connect and pairing change.
static volatile int8_t homekitPaired = -1;

static bool checkAuth()
{
	if (dash->authenticate(DASHBOARD_USER, dashPassword.c_str()))
		return true;
	dash->requestAuthentication(BASIC_AUTH, "Garage Door");
	return false;
}

static void handleRoot()
{
	if (!checkAuth())
		return;
	String p = pageHead("Garage Door");
	String body = FPSTR(DASHBOARD_HTML);
	body.replace("%AP_SSID%", AP_SSID);
	body.replace("%POLL_MS%", String(DASHBOARD_POLL_MS));
	p += body;
	dash->send(200, "text/html", p);
}

static void handleStatus()
{
	if (!checkAuth())
		return;
	char buf[256];
	snprintf(buf, sizeof(buf),
			 ",\"ssid\":\"%s\",\"rssi\":%d,\"ip\":\"%s\",\"uptime\":%lu,\"heap\":%u,\"fw\":\"%s\",\"paired\":%s}",
			 jsonEscape(WiFi.SSID()).c_str(), WiFi.RSSI(), WiFi.localIP().toString().c_str(),
			 (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), FW_VERSION,
			 homekitPaired > 0 ? "true" : homekitPaired == 0 ? "false" : "null");
	String json = "{" + deviceStatusJson() + buf;
	dash->sendHeader("Cache-Control", "no-store");
	dash->send(200, "application/json", json);
}

// Reads a whole-number query argument (up to 5 digits). Returns -1 if invalid.
static long digitsArg(const char *name)
{
	String v = dash->arg(name);
	if (v.isEmpty() || v.length() > 5)
		return -1;
	for (size_t i = 0; i < v.length(); i++)
		if (!isDigit(v[i]))
			return -1;
	return v.toInt();
}

static void handleDoor()
{
	if (!checkAuth())
		return;
	String target = dash->arg("target");
	if (target != "open" && target != "close")
	{
		dash->send(400, "text/plain", "target must be open or close");
		return;
	}
	String msg;
	bool ok = deviceCommand(target == "open", msg);
	LOG0("Web: %s\n", msg.c_str());
	dash->send(ok ? 200 : 503, "text/plain", msg);
}

static void handleSettings()
{
	if (!checkAuth())
		return;
	long travel = digitsArg("travel"), pulse = digitsArg("pulse");
	if (travel < 0 || pulse < 0)
	{
		dash->send(400, "text/plain", "travel and pulse must both be whole numbers");
		return;
	}
	String msg;
	bool ok = deviceSetSettings(travel, pulse, msg);
	LOG0("Web: %s\n", msg.c_str());
	dash->send(ok ? 200 : 422, "text/plain", msg);
}

static void handleUnpair()
{
	if (!checkAuth())
		return;
	// HomeSpan's 'U' command: deletes all controller pairings and drops
	// HomeKit connections, but keeps the Accessory ID.
	homeSpan.processSerialCommand("U");
	WEBLOG("HomeKit pairing reset from dashboard");
	dash->send(200, "text/plain", "Pairing removed. Delete the garage door in the Home app, then add it again with the setup code.");
}

static void handleFactoryReset()
{
	if (!checkAuth())
		return;
	dash->send(200, "text/plain", "Factory reset");
	factoryResetAt = millis() + 1000; // give the response time to go out
	if (factoryResetAt == 0)
		factoryResetAt = 1;
}

static void handleWifiSetup()
{
	if (!checkAuth())
		return;
	dash->send(200, "text/plain", "Starting Wi-Fi setup");
	wifiSetupAt = millis() + 1000; // give the response time to go out
	if (wifiSetupAt == 0)
		wifiSetupAt = 1;
}

static void startDashboard()
{
	dash = new WebServer(DASHBOARD_PORT);
	dash->on("/", HTTP_GET, handleRoot);
	dash->on("/api/status", HTTP_GET, handleStatus);
	dash->on("/api/door", HTTP_POST, handleDoor);
	dash->on("/api/settings", HTTP_POST, handleSettings);
	dash->on("/api/wifi-setup", HTTP_POST, handleWifiSetup);
	dash->on("/api/homekit-unpair", HTTP_POST, handleUnpair);
	dash->on("/api/factory-reset", HTTP_POST, handleFactoryReset);
	dash->onNotFound([]()
					 { dash->send(404, "text/plain", "Not found"); });
	dash->begin();

	// HomeSpan has already started mDNS as HOSTNAME_BASE-<mac>.local (see main.cpp);
	// also advertise the dashboard so it shows up in Bonjour/mDNS browsers.
	uint8_t mac[6];
	esp_read_mac(mac, ESP_MAC_WIFI_STA);
	char host[40];
	snprintf(host, sizeof(host), "%s-%02x%02x%02x%02x%02x%02x", HOSTNAME_BASE,
			 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	if (MDNS.addService("_http", "_tcp", DASHBOARD_PORT))
		mdns_service_instance_name_set("_http", "_tcp", host);
	LOG0("*** Dashboard at http://%s.local:%d/ (http://%s:%d/)\n", host, DASHBOARD_PORT,
		 WiFi.localIP().toString().c_str(), DASHBOARD_PORT);
}

////////////////////////////////////////////////////////////////////////
// Public API
////////////////////////////////////////////////////////////////////////

void webPortalInit()
{
	Preferences prefs;
	if (prefs.begin(PREFS_NAMESPACE, true)) // read-only; fails harmlessly if never written
	{
		String stored = prefs.getString(PREFS_DASH_PW, "");
		if (stored.length())
			dashPassword = stored;
		prefs.end();
	}

	homeSpan.setApFunction(runCaptivePortal);
	homeSpan.enableAutoStartAP(); // run it at boot when no Wi-Fi is saved
	// Called from the network event task: only set a flag here.
	homeSpan.setConnectionCallback([](int)
								   { wifiUp = true; });
	homeSpan.setStatusCallback([](HS_STATUS status)
							   {
		if (status == HS_PAIRED)
			homekitPaired = 1;
		else if (status == HS_PAIRING_NEEDED)
			homekitPaired = 0; });
}

void webPortalLoop()
{
	if (wifiUp && !dash)
		startDashboard();

	if (dash)
		dash->handleClient();

	// Dashboard asked for Wi-Fi setup: hand off to HomeSpan's 'A' command,
	// which stops HomeKit/mDNS/Wi-Fi and calls runCaptivePortal().
	if (wifiSetupAt && (int32_t)(millis() - wifiSetupAt) >= 0)
	{
		wifiSetupAt = 0;
		if (dash)
			dash->stop();
		homeSpan.processSerialCommand("A");
	}

	// Factory reset: erases all of NVS (Wi-Fi, pairing, setup code,
	// characteristic values, dashboard password) except the door settings,
	// then reboots. See deviceFactoryReset() in main.cpp.
	if (factoryResetAt && (int32_t)(millis() - factoryResetAt) >= 0)
	{
		factoryResetAt = 0;
		if (dash)
			dash->stop();
		deviceFactoryReset();
	}
}
