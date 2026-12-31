/* WiFi configuration page of the sound only version for ESP32-C3 (engine, horn, volume)

   - Own access point. The page opens automatically (or open 4.3.2.1 in the browser). Network name, password and address see "0_generalSettings.h"
   - The web server is running in its own task, so a slow WiFi connection is never blocking the engine simulation.
   - The page is sending the same commands as the serial test menu. They are executed in loop().
   - WiFi is switched off, if the page is not in use, because it is on the same 2.4GHz band as the RC system.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>

// Phones and browsers are opening additional connections in advance. WebServer handles one connection after the other and would wait up to 5s for each
// of them, before the page is loaded. So a connection without request is closed, if another one is waiting.
class ConfigServer : public WebServer
{
public:
  using WebServer::WebServer;
  void handleClient() override
  {
    if (_currentStatus == HC_WAIT_READ && !_currentClient.available() && millis() - _statusChange > 300 && _server.hasClient())
    {
      _currentClient.stop();
      _currentStatus = HC_NONE;
    }
    WebServer::handleClient();
  }
};

static ConfigServer configServer(80);
static DNSServer configDns; // Answers every name with our own address, see redirectToConfigPage()
static volatile bool wifiConfigStopRequest = false;
static unsigned long lastRequestMillis;

static const char configPage[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>RC sound</title>
<style>
:root{--bg:#f3f1ec;--card:#fff;--text:#1f1d1a;--dim:#6b665e;--line:#ddd8ce;--accent:#a84a00;--on:#fff}
@media(prefers-color-scheme:dark){:root{--bg:#171614;--card:#23211e;--text:#efebe4;--dim:#a49d92;--line:#3a3732;--accent:#ff9d4d;--on:#1b1206}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font:16px/1.45 system-ui,sans-serif}
main{max-width:480px;margin:0 auto;padding:16px 16px 96px}
h1{font-size:22px;margin:4px 0 2px}
h2{font-size:17px;margin:0 0 12px}
#status{color:var(--dim);font-size:14px;min-height:42px;margin:0 0 12px}
section{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:16px;margin-bottom:14px}
label.row{display:flex;justify-content:space-between;gap:12px}
output{font-variant-numeric:tabular-nums;font-weight:600}
input[type=range]{width:100%;height:36px;margin:2px 0 10px;accent-color:var(--accent)}
input[type=file]{font:inherit;width:100%;min-height:44px;margin-bottom:8px}
input[type=checkbox]{width:22px;height:22px;accent-color:var(--accent);flex:none}
.hint{color:var(--dim);font-size:14px;margin:8px 0 0}
button{font:inherit;color:var(--text);background:transparent;border:1px solid var(--line);border-radius:8px;min-height:44px;padding:8px 12px;cursor:pointer}
button:focus-visible,input:focus-visible,select:focus-visible{outline:3px solid var(--accent);outline-offset:2px}
button:disabled{opacity:.45;cursor:default}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:8px}
select{font:inherit;color:var(--text);background:var(--bg);border:1px solid var(--line);border-radius:8px;width:100%;min-height:48px;padding:8px 12px;margin-bottom:8px}
.trio{display:grid;grid-template-columns:1fr 1fr 1fr;gap:8px}
#save{background:var(--accent);border-color:var(--accent);color:var(--on);font-weight:600}
.extra{display:grid;grid-template-columns:1fr 1fr;align-items:center;gap:12px;margin-top:8px}
.extra select{margin:0}
.check{display:flex;align-items:center;gap:12px;margin-top:14px}
#bar{position:fixed;left:0;right:0;bottom:0;background:var(--card);border-top:1px solid var(--line);padding:10px 16px}
#bar div{max-width:448px;margin:0 auto;display:flex;align-items:center;justify-content:space-between;gap:12px}
#saved{color:var(--dim);font-size:14px}
</style>
</head>
<body>
<main>
<h1 id="title">RC sound</h1>
<p id="status" role="status">Connecting...</p>
<section id="classes" hidden>
<h2><label for="k">Vehicle class</label></h2>
<select id="k"></select>
<p class="hint">Changes the list of engines and horns. New sounds need a few seconds to load.</p>
</section>
<section>
<h2><label for="e">Engine</label></h2>
<select id="e"></select>
<div class="trio"><button id="ep">Previous</button><button id="es">Start</button><button id="en">Next</button></div>
<p class="hint">Without throttle, the engine stops after a few seconds.</p>
</section>
<section>
<h2><label for="h">Horn</label></h2>
<select id="h"></select>
<div class="trio"><button id="hp">Previous</button><button id="hs">Play</button><button id="hn">Next</button></div>
<p class="hint">Horn button on the horn pin: a quick press plays the horn.</p>
<label class="check"><input type="checkbox" id="q">Also with throttle: forward, reverse, forward, reverse</label>
<label class="check"><input type="checkbox" id="c">Winch sound while the horn button is held</label>
</section>
<section id="voices" hidden>
<h2><label for="a">Voice comments</label></h2>
<select id="a"><option value="0">Off</option><option value="1">Sometimes</option><option value="2">Often</option></select>
<button id="say">Say something</button>
<p class="hint">The truck comments on what you do: full throttle, hard braking, reversing, climbing, getting stuck, waiting and more.</p>
</section>
<section>
<h2><label for="file">Song</label></h2>
<input type="file" id="file" accept="audio/*,.mp3,.m4a,.wav" multiple>
<div class="grid"><button id="play">Play</button><button id="end">Stop</button></div>
<p class="hint" id="song" role="status">Plays songs saved on your phone. Keep this page open and the screen on.</p>
<p class="hint">Can't choose a file? Open http://4.3.2.1 in Chrome or Safari instead of the pop-up page.</p>
</section>
<section>
<h2>Extra sounds</h2>
<p class="hint">Original: only if the selected engine has this sound. Always on: every engine gets it.</p>
<div id="extras"></div>
</section>
<section>
<h2><label for="p">Speaker</label></h2>
<select id="p"><option value="1">Small, up to 2 W</option><option value="2">Bigger, 3 to 5 W</option><option value="0">Original sound</option></select>
<p class="hint">Small: deep bass is removed, because a small speaker can't play it. Everything else gets louder.</p>
</section>
<section>
<h2>Volume</h2>
<label class="row" for="ve">Engine<output id="veo"></output></label>
<input type="range" id="ve" min="0" max="400" step="10">
<label class="row" for="vh">Horn<output id="vho"></output></label>
<input type="range" id="vh" min="0" max="400" step="10">
<div id="voiceVolume" hidden>
<label class="row" for="vv">Voice<output id="vvo"></output></label>
<input type="range" id="vv" min="0" max="400" step="10">
</div>
<label class="row" for="vs">Song<output id="vso"></output></label>
<input type="range" id="vs" min="0" max="400" step="10">
<p class="hint">Loud peaks are limited to protect a 4 ohm 2 W speaker. If the sound breaks up when it is loud, the 3.3 V supply is too weak.</p>
</section>
<section>
<h2>Test</h2>
<div class="grid">
<button id="demo">Engine demo</button>
<button id="tone">Test tone</button>
<button id="stop">Stop</button>
<button id="wifi">Turn WiFi off</button>
</div>
<p class="hint" id="demoHint">The engine demo only works without a receiver signal. Turn WiFi off before you drive.</p>
</section>
</main>
<div id="bar"><div><span id="saved"></span><button id="save">Save</button></div></div>
<script>
const $=id=>document.getElementById(id);
let off=false,loading=null,loaded=-1,held={},extras=[];
async function send(c){
  try{
    const r=await fetch('/command',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'c='+encodeURIComponent(c)});
    if(!r.ok)throw 0;
  }catch(e){$('status').textContent='Command not sent. Check the WiFi connection.'}
}
function slider(id){
  const s=$(id);let timer=0;
  s.oninput=()=>{
    held[id]=Date.now();
    $(id+'o').textContent=s.value+' %';
    if(!timer)timer=setTimeout(()=>{timer=0;send(id+s.value)},200);
  };
}
slider('ve');slider('vh');slider('vv');slider('vs');
for(const id of ['q','c'])$(id).onchange=()=>{held[id]=Date.now();send(id+($(id).checked?1:0))};
for(const id of ['a','p','k'])$(id).onchange=()=>{held[id]=Date.now();send(id+$(id).value).then(update)};
$('demo').onclick=()=>send('d');
$('say').onclick=()=>send('a');
$('tone').onclick=()=>send('t');
$('stop').onclick=()=>send('x');
$('save').onclick=()=>send('s').then(update);
$('wifi').onclick=async()=>{
  await send('w');off=true;
  $('status').textContent='WiFi is off. Restart the sound module to turn it on again.';
  document.querySelectorAll('button,input,select').forEach(e=>e.disabled=true);
};
function picker(id,list){
  const s=$(id),groups={};
  s.replaceChildren();
  list.forEach(([group,name],i)=>{
    if(!groups[group]){groups[group]=document.createElement('optgroup');groups[group].label=group;s.append(groups[group])}
    groups[group].append(new Option(name,i+1));
  });
  const pick=()=>{held[id]=Date.now();send(id+s.value).then(update)};
  const move=d=>{s.selectedIndex=(s.selectedIndex+d+list.length)%list.length;pick()};
  s.onchange=pick;
  $(id+'s').onclick=()=>send(id+s.value);
  $(id+'p').onclick=()=>move(-1);
  $(id+'n').onclick=()=>move(1);
}
let songRun=0;
const songRate=24000,part=8192;
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
const songText=t=>$('song').textContent=t;
const time=n=>{const s=Math.floor(n/songRate);return Math.floor(s/60)+':'+String(s%60).padStart(2,'0')};
async function readSong(file){
  const Context=window.OfflineAudioContext||window.webkitOfflineAudioContext;
  let context,step=1;
  try{context=new Context(1,1,songRate)}catch(e){step=2;context=new Context(1,1,songRate*2)}
  const audio=await context.decodeAudioData(await file.arrayBuffer());
  const channels=[];
  for(let c=0;c<audio.numberOfChannels;c++)channels.push(audio.getChannelData(c));
  const mono=new Float32Array(Math.floor(audio.length/step));
  let peak=0.05;
  for(let i=0;i<mono.length;i++){
    let sum=0;
    for(const c of channels)sum+=step>1?(c[2*i]+c[2*i+1])/2:c[i];
    mono[i]=sum;
    peak=Math.max(peak,Math.abs(sum));
  }
  const data=new Uint8Array(mono.length);
  for(let i=0;i<mono.length;i++){
    const value=Math.min(32635,Math.round(Math.abs(mono[i])/peak*32635))+132,exponent=24-Math.clz32(value);
    data[i]=~((mono[i]<0?128:0)|exponent<<4|(value>>(exponent+3)&15));
  }
  return data;
}
async function sendSong(id,position,length,data){
  const body=new Uint8Array(12+data.length),view=new DataView(body.buffer);
  view.setUint32(0,id,true);view.setUint32(4,position,true);view.setUint32(8,length,true);
  body.set(data,12);
  const answer=await fetch('/song',{method:'POST',body});
  return answer.ok?answer.json():null;
}
async function playSongs(){
  const run=++songRun,files=[...$('file').files];
  if(!files.length)return songText('Choose a song first.');
  for(const file of files){
    songText('Preparing '+file.name+'...');
    let data=[];
    try{data=await readSong(file)}catch(e){}
    if(run!==songRun)return;
    if(!data.length){songText("Can't play "+file.name);await sleep(2000);continue}
    const id=1+Math.floor(Math.random()*4e9);
    let position=0,fails=0;
    for(;;){
      let s=null;
      try{s=await sendSong(id,position,data.length,data.subarray(position,position+part))}catch(e){}
      if(run!==songRun)return;
      if(!s){
        if(++fails>20)return songText('Song stopped, no connection.');
        await sleep(500);
        continue;
      }
      fails=0;
      if(!s.on){
        if(s.played<data.length)return songText('Song stopped.');
        break;
      }
      position=s.next;
      songText(file.name+': '+time(s.played)+' / '+time(data.length));
      if(position>=data.length||s.free<part)await sleep(250);
    }
  }
  songText('Finished.');
}
$('play').onclick=playSongs;
$('end').onclick=()=>{songRun++;sendSong(0,0,0,[]).catch(()=>0);songText('Song stopped.')};
const modes=['a','y','n'];
function extra([number,name]){
  const id='o'+number,row=document.createElement('label'),s=document.createElement('select');
  row.className='extra';
  s.id=id;
  s.append(new Option('Original',0),new Option('Always on',1),new Option('Always off',2));
  s.onchange=()=>{held[id]=Date.now();send(id+modes[s.value]).then(update)};
  row.append(name,s);
  $('extras').append(row);
  extras.push(number);
}
function showExtras(s){
  for(const n of extras){
    const e=$('o'+n),text='Original: '+(s.own[n-1]==='1'?'on':'off');
    if(e.options[0].text!==text)e.options[0].text=text;
    if(!(Date.now()-held['o'+n]<1500))e.value=s.o[n-1];
  }
}
async function loadSounds(){
  const sounds=await (await fetch('/sounds')).json();
  if(loaded<0){
    sounds.extras.forEach(extra);
    sounds.classes.forEach((name,i)=>$('k').append(new Option(name,i)));
    $('classes').hidden=sounds.classes.length<2;
  }
  loaded=sounds.k;
  $('title').textContent='RC sound: '+sounds.classes[loaded];
  picker('e',sounds.engines);picker('h',sounds.horns);
}
async function update(){
  if(off)return;
  try{
    const s=await (await fetch('/state')).json();
    if(off)return;
    if(s.k!==loaded){
      if(!loading)loading=loadSounds().finally(()=>loading=null);
      await loading;
      if(s.k!==loaded)return;
    }
    for(const id of ['ve','vh','vv','vs'])if(!(Date.now()-held[id]<1500)){$(id).value=s[id];$(id+'o').textContent=s[id]+' %'}
    for(const id of ['q','c'])if(!(Date.now()-held[id]<1500))$(id).checked=!!s[id];
    $('voices').hidden=$('voiceVolume').hidden=s.a<0;
    showExtras(s);
    for(const id of ['a','e','h','k','p'])if(!(Date.now()-held[id]<1500))$(id).value=s[id];
    const src={receiver:'Receiver signal '+s.us+' µs',test:'Engine demo running',none:'No receiver signal'}[s.sig];
    $('status').textContent=s.load?'Loading sounds...':src+(s.pin?', horn pin '+s.pin+' µs':'')+'. Engine '+s.eng+', '+Math.round(s.rpm/5)+' % rpm.'+(s.gaps?' Sound gaps: '+s.gaps+'.':'');
    $('demo').disabled=s.sig==='receiver';
    $('saved').textContent=s.changed?'Not saved yet':'All settings saved';
  }catch(e){$('status').textContent='No connection to the sound module. WiFi turns off 30 seconds after your phone disconnects.'}
}
async function poll(){await update();if(!off)setTimeout(poll,1000)}
poll();
</script>
</body>
</html>
)rawliteral";

// Phones and computers are checking the internet access, if they are connecting to a WiFi network. They are opening the page automatically,
// if the answer is a redirection ("captive portal"). These requests don't count as activity, because they are coming without the page as well.
static bool redirectToConfigPage()
{
  String address = WiFi.softAPIP().toString();
  String host = configServer.hostHeader();
  if (host.length() == 0 || host == address)
    return false;

  String url = "http://" + address + "/";
  configServer.sendHeader("Location", url);
  configServer.sendHeader("Cache-Control", "no-store");
  configServer.send(302, "text/html", "<a href=\"" + url + "\">RC sound</a>");
  return true;
}

static void handleUnknownPage()
{
  if (!redirectToConfigPage())
    configServer.send(404, "text/plain", "not found");
}

static void handleConfigPage()
{
  if (redirectToConfigPage())
    return;
  lastRequestMillis = millis();
  configServer.send_P(200, "text/html", configPage);
}

template <typename T>
static void addSoundNames(String &json, const T *sounds, const uint8_t *numbers, uint8_t count)
{
  for (uint8_t i = 0; i < count; i++)
  {
    const T &sound = sounds[numbers ? numbers[i] - 1 : i];
    json += i ? ",[\"" : "[\"";
    json += sound.group;
    json += "\",\"";
    json += sound.name;
    json += "\"]";
  }
}

static void handleConfigSounds()
{
  lastRequestMillis = millis();
  const uint8_t number = selectedClass;
  const C3Class &selected = c3Classes[number];
  String json;
  json.reserve(6500);
  json += "{\"k\":";
  json += (int)number;
  json += ",\"classes\":[";
  for (uint8_t i = 0; i < C3_CLASS_COUNT; i++)
  {
    json += i ? ",\"" : "\"";
    json += c3Classes[i].name;
    json += "\"";
  }
  json += "],\"engines\":[";
  addSoundNames(json, c3Engines, selected.engines, selected.engineCount);
  json += "],\"horns\":[";
  addSoundNames(json, c3Horns, selected.horns, selected.hornCount);
  json += "],\"extras\":[";
  bool first = true;
  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
  {
    if (!extraSoundAvailable(i))
      continue;
    json += first ? "[" : ",[";
    json += (int)(i + 1); // Number in the test menu
    json += ",\"";
    json += extraSounds[i].name;
    json += "\"]";
    first = false;
  }
  json += "]}";
  configServer.send(200, "application/json", json);
}

static void handleConfigState()
{
  static const char *const states[] = {"off", "starting", "running", "stopping", "off"};
  char json[368];
#if VEHICLE_CLASS == CLASS_ALL
  const int voice = C3_VOICE_COUNT > 0 ? voiceMode : -1, voiceVolume = soundVoiceVolume; // -1 = no comments included
#else
  const int voice = -1, voiceVolume = 0;
#endif
  char modes[EXTRA_SOUND_COUNT + 1] = {0};    // 0 = original, 1 = always on, 2 = always off
  char original[EXTRA_SOUND_COUNT + 1] = {0}; // 1 = the selected engine has this sound

  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
  {
    modes[i] = '0' + extraSoundMode[i];
    original[i] = c3Engines[engineRow - 1].*extraSounds[i].sound ? '1' : '0';
  }

  lastRequestMillis = millis();
  snprintf(json, sizeof(json), "{\"k\":%i,\"p\":%i,\"load\":%i,\"a\":%i,\"vv\":%i,\"vs\":%i,\"ve\":%i,\"vh\":%i,\"h\":%i,\"e\":%i,\"pin\":%i,\"q\":%i,\"c\":%i,\"o\":\"%s\",\"own\":\"%s\",\"changed\":%i,\"sig\":\"%s\",\"us\":%i,\"rpm\":%i,\"eng\":\"%s\",\"gaps\":%i}",
           (int)selectedClass, (int)speakerType, soundLoading ? 1 : 0, voice, voiceVolume, (int)soundSongVolume, (int)soundEngineVolume, (int)soundHornVolume, (int)selectedHorn, (int)selectedEngine, (int)hornPulseWidth, hornSequenceEnabled ? 1 : 0, winchSoundEnabled ? 1 : 0, modes, original,
           settingsChanged ? 1 : 0, failSafe ? "none" : (serialTestActive ? "test" : "receiver"), (int)pulseWidthRaw[3], (int)currentRpm,
           engineState < 5 ? states[engineState] : "off", (int)audioGaps);
  configServer.send(200, "application/json", json);
}

static void handleConfigCommand()
{
  lastRequestMillis = millis();
  String argument = configServer.arg("c");
  char command[COMMAND_LENGTH] = {0};

  bool valid = argument.length() > 0 && argument.length() < COMMAND_LENGTH;
  for (uint8_t i = 0; valid && i < argument.length(); i++)
  {
    command[i] = argument[i];
    valid = isalnum((unsigned char)command[i]);
  }

  if (!valid)
    configServer.send(400, "text/plain", "invalid command");
  else if (xQueueSend(wifiCommands, command, pdMS_TO_TICKS(100)) != pdTRUE)
    configServer.send(503, "text/plain", "busy");
  else
    configServer.send(200, "text/plain", "ok");
}

// Part of a song. The first 12 bytes: number of the song, position and length (samples). Length 0 = stop
static uint32_t songHeader[3];
static bool songAccepted = false;
static bool songBusy = false;

static void handleSongData()
{
  HTTPRaw &raw = configServer.raw();
  if (raw.status == RAW_START)
  {
    songAccepted = songBusy = false;
    memset(songHeader, 0, sizeof(songHeader));
    return;
  }
  if (raw.status != RAW_WRITE)
    return;

  size_t position = raw.totalSize - raw.currentSize;
  for (size_t i = 0; i < raw.currentSize; i++, position++)
  {
    if (position < sizeof(songHeader))
    {
      ((uint8_t *)songHeader)[position] = raw.buf[i];
      if (position + 1 < sizeof(songHeader))
        continue;
      if (songHeader[2] == 0)
        songStopRequest = true;
      else if (songHeader[0] != songId && songHeader[1] == 0)
        songBusy = !startSong(songHeader[0], songHeader[2]);
      // A repeated part is ignored
      songAccepted = !songBusy && songHeader[0] == songId && songState != SONG_IDLE && songHeader[1] == songReceived;
      if (songHeader[0] == songId)
        songDataMillis = millis();
    }
    else if (songAccepted)
    {
      songAccepted = addSongData(raw.buf[i]); // The browser is sending the rest again later, if the buffer is full
    }
  }
}

static void handleSong()
{
  char json[100];
  lastRequestMillis = millis();
  bool active = songHeader[0] == songId && songState != SONG_IDLE && !songStopRequest;
  snprintf(json, sizeof(json), "{\"on\":%i,\"next\":%lu,\"free\":%lu,\"played\":%lu}", active ? 1 : 0, (unsigned long)songReceived, (unsigned long)songSpace(),
           songHeader[0] == songId ? (unsigned long)songPlayed : 0UL);
  configServer.send(songBusy ? 503 : 200, "application/json", json);
}

static void wifiConfigTask(void *parameters)
{
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  const IPAddress ip(WIFI_CONFIG_IP);
  WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0));
  if (WiFi.softAP(default_ssid.c_str(), default_password.c_str()))
  {
    WiFi.setTxPower(WIFI_CONFIG_POWER);
    configServer.begin();
    configDns.start();
    Serial.printf("WiFi configuration page: connect to \"%s\", password \"%s\". The page opens automatically, or open http://%s\n", default_ssid.c_str(), default_password.c_str(),
                  WiFi.softAPIP().toString().c_str());

    lastRequestMillis = millis();
    unsigned long connectedMillis = 0; // Last time with a connected phone, 0 = not connected yet
    unsigned long checkMillis = millis();
    while (!wifiConfigStopRequest && millis() - lastRequestMillis < wifiConfigTimeout)
    {
      if (millis() - checkMillis > 500)
      {
        checkMillis = millis();
        if (WiFi.softAPgetStationNum() > 0)
          connectedMillis = checkMillis;
        else if (connectedMillis != 0 && checkMillis - connectedMillis > wifiDisconnectTimeout)
          break;
      }
      configServer.handleClient();
      releaseSong();
      vTaskDelay(pdMS_TO_TICKS(5));
    }
    configDns.stop();
    configServer.stop();
  }
  else
  {
    Serial.printf("WiFi access point failed! The password needs at least 8 characters\n");
  }

  songStopRequest = true;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.printf("WiFi is off. Type w to switch it on\n");
  wifiConfigActive = false;
  vTaskDelete(NULL);
}

void startWifiConfig()
{
  if (wifiCommands == NULL)
  { // Only once
    wifiCommands = xQueueCreate(8, COMMAND_LENGTH);
    configServer.on("/", HTTP_GET, handleConfigPage);
    configServer.on("/sounds", HTTP_GET, handleConfigSounds);
    configServer.on("/state", HTTP_GET, handleConfigState);
    configServer.on("/command", HTTP_POST, handleConfigCommand);
    configServer.on("/song", HTTP_POST, handleSong, handleSongData);
    configServer.onNotFound(handleUnknownPage);
  }

  wifiConfigStopRequest = false;
  wifiConfigActive = true;
  // Same priority as loop(), lower than engine simulation and sound
  if (xTaskCreate(wifiConfigTask, "wifiConfig", 8192, NULL, 1, NULL) != pdPASS)
    wifiConfigActive = false;
}

static void stopWifiConfig()
{
  wifiConfigStopRequest = true;
}
