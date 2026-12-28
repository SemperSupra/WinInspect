// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

// Lightweight HTTP server for REST API access to the daemon.
//
// Usage: wininspectd --http-port 8080 [--http-token secret]
//
// Endpoints:
//   GET    /api/v1/health       → daemon.health
//   GET    /api/v1/identity     → daemon.identity
//   GET    /api/v1/capabilities → daemon.capabilities
//   POST   /api/v1/capture      → screen.capture
//   GET    /api/v1/windows      → window.listTop
//   POST   /api/v1/click        → input.mouseClick
//   POST   /api/v1/type         → input.text
//   POST   /api/v1/hotkey       → input.hotkey
//   GET    /api/v1/processes    → process.list
//   POST   /api/v1/exec         → process.execute

#include "wininspect/core.hpp"
#include "wininspect/logger.hpp"
#include "wininspect/types.hpp"
#include "server_state.hpp"
#include "http_request_reader.hpp"
#include "http_admission.hpp"
#include "http_response.hpp"
#include "legacy_snapshot_poll.hpp"
#include "web_workers.hpp"
#include <mutex>
#include "wininspect/tinyjson.hpp"
#include "wininspect/websocket.hpp"
#include "wininspect/compress.hpp"
#include "wininspect/tls.hpp"
#include <fstream>
#include <chrono>
#include <climits>

// Embedded WebUI dashboard (served at /dashboard)
// Keep individual literals below MSVC's size limit. Concatenation preserves the response bytes.
static const char* DASHBOARD_HTML =
    R"raw(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>WinInspect — Inspection</title>
<style>
:root{color-scheme:light dark;font-family:system-ui,sans-serif;line-height:1.5}
*{box-sizing:border-box}
body{overflow-wrap:anywhere;margin:0;padding:clamp(1rem,3vw,2rem);background:Canvas;color:CanvasText}
main{max-width:72rem;margin:auto}header{margin-bottom:1.25rem}h1,h2{line-height:1.25}
p,li,dd{overflow-wrap:anywhere}section{min-width:0;border:1px solid GrayText;border-radius:.5rem;padding:1rem;margin-bottom:1rem}
button,select{font:inherit;padding:.6rem 1rem;min-height:44px;max-width:100%}button,summary{cursor:pointer}
:focus-visible{outline:3px solid Highlight;outline-offset:3px}
button[aria-disabled="true"]{cursor:progress}summary{padding:.6rem 0;min-height:44px}
pre{white-space:pre-wrap;overflow-wrap:anywhere;max-height:24rem;overflow:auto;padding:.5rem;border:1px solid GrayText}
code{overflow-wrap:anywhere}ul{padding-inline-start:1.5rem}dt{font-weight:600}dd{margin:0 0 .5rem}.controls{display:flex;flex-wrap:wrap;gap:.5rem}
.grid{display:grid;gap:1rem;grid-template-columns:repeat(auto-fit,minmax(min(100%,24rem),1fr))}
.language{display:flex;flex-wrap:wrap;align-items:center;gap:.5rem}.skip{display:inline-block;min-height:44px;padding:.6rem 0}
[hidden]{display:none!important}@media(forced-colors:active){button,select{border:1px solid ButtonText}}
</style>
</head>
<body><main>
<header><h1>WinInspect</h1><p data-i18n="intro">Desktop inspection — browser observation only</p>
<div class="language"><label for="language" data-i18n="language">Language</label><select id="language">
<option value="en" lang="en">English</option><option value="de" lang="de">Deutsch</option><option value="th" lang="th">ไทย</option>
</select></div><a class="skip" href="#windowsHeading" data-i18n="skip">Skip to windows</a>
<noscript>This page needs JavaScript to request observations. No connection has been checked.</noscript></header>
<div class="grid">
<section aria-labelledby="statusHeading"><h2 id="statusHeading" data-i18n="connection">Connection</h2>
<p id="status" role="status" aria-live="polite" aria-atomic="true">Connection not yet checked.</p>
<p id="connectionHelp" data-i18n="connectionHelp">Checks the daemon serving this page. Results are a point-in-time observation, not a continuous connection or permission to act.</p>
<div class="controls"><button type="button" id="refresh" aria-describedby="connectionHelp" aria-controls="identity" data-i18n="check">Check connection</button>
<button type="button" id="cancelConnection" hidden data-i18n="cancelConnection">Cancel connection check</button></div>
<dl id="connectionSummary"></dl>
<details><summary data-i18n="connectionDetails">Connection details</summary><pre id="identity" tabindex="0" role="region" aria-label="Connection details" data-i18n-label="connectionDetails" aria-busy="false">No current observation.</pre></details>
</section>
<section aria-labelledby="windowsHeading"><h2 id="windowsHeading" tabindex="-1" data-i18n="windows">Windows</h2>
<p id="windowStatus" role="status" aria-live="polite" aria-atomic="true">Windows not yet checked.</p>
<p id="windowHelp" data-i18n="windowHelp">This endpoint returns window handles only. Handles can be reused; this list does not verify a target's identity or grant permission to act.</p>
<div class="controls"><button type="button" id="list" aria-describedby="windowHelp" aria-controls="windowResults" data-i18n="inspect">Inspect windows</button>
<button type="button" id="cancelWindows" hidden data-i18n="cancelWindows">Cancel window inspection</button></div>
<div id="windowResults" aria-busy="false"><ul id="windowList" aria-label="Observed window handles" data-i18n-label="handles"></ul>
<details><summary data-i18n="windowDetails">Window response details</summary><pre id="windows" tabindex="0" role="region" aria-label="Window response details" data-i18n-label="windowDetails">No current observation.</pre></details></div>
</section>
</div>
<section aria-labelledby="actionsHeading"><h2 id="actionsHeading" data-i18n="actions">Actions</h2>
<p data-i18n="actionHelp">Browser control is unavailable pending authenticated, verified action support. This page does not take control, send input, or capture the desktop.</p>
</section>
)raw"
    R"raw(</main><script>
"use strict";
const el=id=>document.getElementById(id);
const messages={
  en:{title:"WinInspect — Inspection",intro:"Desktop inspection — browser observation only",language:"Language",skip:"Skip to windows",connection:"Connection",connectionHelp:"Checks the daemon serving this page. Results are a point-in-time observation, not a continuous connection or permission to act.",check:"Check connection",cancelConnection:"Cancel connection check",connectionDetails:"Connection details",windows:"Windows",windowHelp:"This endpoint returns window handles only. Handles can be reused; this list does not verify a target's identity or grant permission to act.",inspect:"Inspect windows",cancelWindows:"Cancel window inspection",handles:"Observed window handles",windowDetails:"Window response details",actions:"Actions",actionHelp:"Browser control is unavailable pending authenticated, verified action support. This page does not take control, send input, or capture the desktop.",none:"No current observation.",connectionUnchecked:"Connection not yet checked.",windowsUnchecked:"Windows not yet checked.",checkingConnection:"Checking connection…",checkingWindows:"Inspecting windows…",connectionSuccess:"Connection check completed. Observation received at {time}.",windowsSuccess:"Window inspection completed: {count} handles. Observation received at {time}.",empty:"No top-level windows were returned.",cancelled:"Observation cancelled. No current observation; you can try again.",timeout:"Observation timed out. Check the daemon and try again.",denied:"Access denied. Use an authorized connection; this page cannot grant access.",http:"The daemon returned HTTP {code}. Check its status and try again.",rejected:"Observation rejected by the daemon. Check its status before trying again.",invalid:"Invalid observation response. Check daemon compatibility; no result is displayed.",network:"Observation unavailable. Check the connection and daemon, then try again.",windowHandle:"Window handle",daemonName:"Daemon name",hostname:"Host",version:"Version",uuid:"Instance ID",unreported:"Not reported",tooLarge:"Observation exceeds this page's display limit (1 MiB or 2,000 handles). No partial result is shown. Use another inspection client."},
  de:{title:"WinInspect — Inspektion",intro:"Desktop-Inspektion — im Browser nur Beobachtung",language:"Sprache",skip:"Zu den Fenstern",connection:"Verbindung",connectionHelp:"Prüft den Dienst, der diese Seite bereitstellt. Ergebnisse sind Momentaufnahmen, keine dauerhafte Verbindung oder Berechtigung für Aktionen.",check:"Verbindung prüfen",cancelConnection:"Verbindungsprüfung abbrechen",connectionDetails:"Verbindungsdetails",windows:"Fenster",windowHelp:"Dieser Endpunkt liefert nur Fensterhandles. Handles können wiederverwendet werden; diese Liste bestätigt weder die Identität eines Ziels noch eine Aktionsberechtigung.",inspect:"Fenster untersuchen",cancelWindows:"Fensterprüfung abbrechen",handles:"Beobachtete Fensterhandles",windowDetails:"Details der Fensterantwort",actions:"Aktionen",actionHelp:"Die Browsersteuerung ist bis zur Unterstützung authentifizierter, verifizierter Aktionen nicht verfügbar. Diese Seite übernimmt keine Kontrolle, sendet keine Eingaben und erfasst den Desktop nicht.",none:"Keine aktuelle Beobachtung.",connectionUnchecked:"Verbindung noch nicht geprüft.",windowsUnchecked:"Fenster noch nicht geprüft.",checkingConnection:"Verbindung wird geprüft…",checkingWindows:"Fenster werden untersucht…",connectionSuccess:"Verbindungsprüfung abgeschlossen. Beobachtung empfangen um {time}.",windowsSuccess:"Fensterprüfung abgeschlossen: {count} Handles. Beobachtung empfangen um {time}.",empty:"Keine Fenster der obersten Ebene zurückgegeben.",cancelled:"Beobachtung abgebrochen. Keine aktuelle Beobachtung; Sie können es erneut versuchen.",timeout:"Zeitüberschreitung. Prüfen Sie den Dienst und versuchen Sie es erneut.",denied:"Zugriff verweigert. Verwenden Sie eine autorisierte Verbindung; diese Seite kann keinen Zugriff gewähren.",http:"Der Dienst meldet HTTP {code}. Prüfen Sie seinen Status und versuchen Sie es erneut.",rejected:"Beobachtung vom Dienst abgelehnt. Prüfen Sie seinen Status vor einem erneuten Versuch.",invalid:"Ungültige Beobachtungsantwort. Prüfen Sie die Kompatibilität des Dienstes; es wird kein Ergebnis angezeigt.",network:"Beobachtung nicht verfügbar. Prüfen Sie Verbindung und Dienst und versuchen Sie es erneut.",windowHandle:"Fensterhandle",daemonName:"Dienstname",hostname:"Host",version:"Version",uuid:"Instanz-ID",unreported:"Nicht gemeldet",tooLarge:"Die Beobachtung überschreitet das Anzeigelimit dieser Seite (1 MiB oder 2.000 Handles). Es wird kein Teilergebnis angezeigt. Verwenden Sie einen anderen Inspektionsclient."},
  th:{title:"WinInspect — ตรวจสอบ",intro:"ตรวจสอบเดสก์ท็อป — เบราว์เซอร์ใช้สังเกตการณ์เท่านั้น",language:"ภาษา",skip:"ไปที่หน้าต่าง",connection:"การเชื่อมต่อ",connectionHelp:"ตรวจสอบบริการที่ให้บริการหน้านี้ ผลลัพธ์เป็นข้อมูล ณ เวลาที่ตรวจสอบ ไม่ใช่การเชื่อมต่อต่อเนื่องหรือสิทธิ์ในการดำเนินการ",check:"ตรวจสอบการเชื่อมต่อ",cancelConnection:"ยกเลิกการตรวจสอบการเชื่อมต่อ",connectionDetails:"รายละเอียดการเชื่อมต่อ",windows:"หน้าต่าง",windowHelp:"ปลายทางนี้ส่งคืนเฉพาะหมายเลขอ้างอิงหน้าต่าง ซึ่งอาจถูกนำกลับมาใช้ใหม่ รายการนี้ไม่ได้ยืนยันตัวตนของเป้าหมายหรือให้สิทธิ์ในการดำเนินการ",inspect:"ตรวจสอบหน้าต่าง",cancelWindows:"ยกเลิกการตรวจสอบหน้าต่าง",handles:"หมายเลขอ้างอิงหน้าต่างที่พบ",windowDetails:"รายละเอียดผลตอบกลับของหน้าต่าง",actions:"การดำเนินการ",actionHelp:"ยังไม่สามารถควบคุมผ่านเบราว์เซอร์ได้จนกว่าจะรองรับการดำเนินการที่ยืนยันตัวตนและตรวจสอบแล้ว หน้านี้ไม่เข้าควบคุม ไม่ส่งข้อมูลป้อนเข้า และไม่บันทึกภาพเดสก์ท็อป",none:"ไม่มีข้อมูลการสังเกตการณ์ปัจจุบัน",connectionUnchecked:"ยังไม่ได้ตรวจสอบการเชื่อมต่อ",windowsUnchecked:"ยังไม่ได้ตรวจสอบหน้าต่าง",checkingConnection:"กำลังตรวจสอบการเชื่อมต่อ…",checkingWindows:"กำลังตรวจสอบหน้าต่าง…",connectionSuccess:"ตรวจสอบการเชื่อมต่อแล้ว ได้รับข้อมูลเมื่อ {time}",windowsSuccess:"ตรวจสอบหน้าต่างแล้ว: พบ {count} หมายเลขอ้างอิง ได้รับข้อมูลเมื่อ {time}",empty:"ไม่พบหน้าต่างระดับบนสุด",cancelled:"ยกเลิกการสังเกตการณ์แล้ว ไม่มีข้อมูลปัจจุบัน คุณสามารถลองใหม่ได้",timeout:"หมดเวลารอข้อมูล ตรวจสอบบริการแล้วลองใหม่",denied:"การเข้าถึงถูกปฏิเสธ โปรดใช้การเชื่อมต่อที่ได้รับอนุญาต หน้านี้ไม่สามารถให้สิทธิ์เข้าถึงได้",http:"บริการส่งคืน HTTP {code} ตรวจสอบสถานะแล้วลองใหม่",rejected:"บริการปฏิเสธการสังเกตการณ์ ตรวจสอบสถานะก่อนลองใหม่",invalid:"ผลตอบกลับไม่ถูกต้อง ตรวจสอบความเข้ากันได้ของบริการ จะไม่แสดงผลลัพธ์",network:"ไม่สามารถรับข้อมูลได้ ตรวจสอบการเชื่อมต่อและบริการแล้วลองใหม่",windowHandle:"หมายเลขอ้างอิงหน้าต่าง",daemonName:"ชื่อบริการ",hostname:"โฮสต์",version:"เวอร์ชัน",uuid:"รหัสอินสแตนซ์",unreported:"ไม่มีข้อมูล",tooLarge:"ข้อมูลเกินขีดจำกัดการแสดงผลของหน้านี้ (1 MiB หรือ 2,000 หมายเลขอ้างอิง) จะไม่แสดงผลลัพธ์บางส่วน โปรดใช้ไคลเอนต์ตรวจสอบอื่น"}
};
let language="en";
const text=(key,args={})=>messages[language][key].replace(/\{(\w+)\}/g,(_,name)=>(args[name] instanceof Date?args[name].toLocaleString(language):String(args[name]??"")));
const states={connection:{key:"connectionUnchecked"},windows:{key:"windowsUnchecked"}};
const pending=new Map();
let windowObservation=null,connectionObservation=null;
function renderIdentity(){
  const summary=el("connectionSummary");summary.replaceChildren();
  if(connectionObservation===null)return;
  for(const [key,label] of [["name","daemonName"],["hostname","hostname"],["version","version"],["uuid","uuid"]]){
    const term=document.createElement("dt");term.textContent=text(label);
    const description=document.createElement("dd"),value=document.createElement("bdi");value.dir="auto";
    const field=connectionObservation[key];value.textContent=typeof field==="string"&&field?field:text("unreported");
    description.append(value);summary.append(term,description);
  }
}
function status(kind,key,args={}){states[kind]={key,args};el(kind==="connection"?"status":"windowStatus").textContent=text(key,args)}
function renderWindows(){
  const list=el("windowList");list.replaceChildren();
  if(windowObservation===null)return;
  if(windowObservation.length===0){const item=document.createElement("li");item.textContent=text("empty");list.append(item);return}
  for(const row of windowObservation){const item=document.createElement("li");const label=document.createElement("span");label.textContent=text("windowHandle")+": ";const handle=document.createElement("code");handle.dir="ltr";handle.textContent=row.hwnd;item.append(label,handle);list.append(item)}
}
function translate(){
  language=Object.hasOwn(messages,el("language").value)?el("language").value:"en";
  document.documentElement.lang=language;document.title=text("title");
  for(const item of document.querySelectorAll("[data-i18n]"))item.textContent=text(item.dataset.i18n);
  for(const item of document.querySelectorAll("[data-i18n-label]"))item.setAttribute("aria-label",text(item.dataset.i18nLabel));
  for(const kind of ["connection","windows"]){const s=states[kind];status(kind,s.key,s.args)}
  for(const id of ["identity","windows"])if(el(id).dataset.empty!=="false")el(id).textContent=text("none");
  renderWindows();renderIdentity();
}
)raw"
    R"raw(const fail=(key,args={})=>Object.assign(new Error(key),{uiKey:key,uiArgs:args});
const object=value=>value!==null&&typeof value==="object"&&!Array.isArray(value);
// Bound decoded bytes and DOM growth separately. Refuse, never silently truncate.
const maxResponseBytes=1024*1024,maxWindowHandles=2000;
async function readObservation(response,signal){
  if(!response.body||typeof response.body.getReader!=="function")throw fail("invalid");
  const reader=response.body.getReader(),decoder=new TextDecoder("utf-8",{fatal:true});
  let bytes=0,raw="",complete=false;
  const stop=()=>{void reader.cancel().catch(()=>{})};
  signal.addEventListener("abort",stop,{once:true});
  try{
    if(signal.aborted)throw fail("invalid");
    while(true){
      const part=await reader.read();
      if(signal.aborted)throw fail("invalid");
      if(part.done){complete=true;break}
      bytes+=part.value.byteLength;
      if(bytes>maxResponseBytes)throw fail("tooLarge");
      try{raw+=decoder.decode(part.value,{stream:true})}catch(_){throw fail("invalid")}
    }
    try{raw+=decoder.decode();return JSON.parse(raw)}catch(_){throw fail("invalid")}
  }catch(error){if(signal.aborted||error.uiKey)throw error;throw fail("network")}
  finally{signal.removeEventListener("abort",stop);if(!complete)stop();reader.releaseLock()}
}
async function observe(path,signal){
  let response;
  try{response=await fetch(path,{method:"GET",cache:"no-store",redirect:"error",signal})}
  catch(error){if(signal.aborted)throw error;throw fail("network")}
  if(response.status===401||response.status===403)throw fail("denied");
  if(!response.ok)throw fail("http",{code:response.status});
  const body=await readObservation(response,signal);
  if(!object(body)||body.id!=="http-1"||typeof body.ok!=="boolean")throw fail("invalid");
  if(body.ok!==true)throw fail("rejected");
  if(!Object.hasOwn(body,"result"))throw fail("invalid");
  return body.result;
}
async function task(kind){
  if(pending.has(kind))return;
  const connection=kind==="connection";
  const button=el(connection?"refresh":"list"),cancel=el(connection?"cancelConnection":"cancelWindows");
  const output=el(connection?"identity":"windows"),region=el(connection?"identity":"windowResults");
  const job={controller:new AbortController(),cancelled:false};pending.set(kind,job);
  const timeout=setTimeout(()=>job.controller.abort(),5000);
  button.setAttribute("aria-disabled","true");cancel.hidden=false;region.setAttribute("aria-busy","true");
  status(kind,connection?"checkingConnection":"checkingWindows");output.dataset.empty="true";output.textContent=text("none");
  if(connection){connectionObservation=null;renderIdentity()}else{windowObservation=null;renderWindows()}
  try{
    let result;
    if(connection){
      const health=await observe("/api/v1/health",job.controller.signal);
      if(!object(health))throw fail("invalid");
      const identity=await observe("/api/v1/identity",job.controller.signal);
      if(!object(identity)||typeof identity.uuid!=="string"||!identity.uuid||typeof identity.version!=="string"||!identity.version)throw fail("invalid");
      result={health,identity};
    }else{
      result=await observe("/api/v1/windows",job.controller.signal);
      if(!Array.isArray(result))throw fail("invalid");
      if(result.length>maxWindowHandles)throw fail("tooLarge");
      const seen=new Set();
      for(const row of result){
        if(!object(row)||typeof row.hwnd!=="string"||!/^0x[0-9a-fA-F]{1,16}$/.test(row.hwnd))throw fail("invalid");
        const handle=BigInt(row.hwnd).toString(16);
        if(handle==="0"||seen.has(handle))throw fail("invalid");
        seen.add(handle);
      }
    }
    if(job.controller.signal.aborted)throw fail(job.cancelled?"cancelled":"timeout");
    output.textContent=JSON.stringify(result,null,2);output.dataset.empty="false";
    if(connection){connectionObservation=result.identity;renderIdentity()}else{windowObservation=result;renderWindows()}
    status(kind,connection?"connectionSuccess":"windowsSuccess",{count:connection?0:result.length,time:new Date()});
  }catch(error){status(kind,job.controller.signal.aborted?(job.cancelled?"cancelled":"timeout"):(error.uiKey||"network"),error.uiArgs)}
  finally{clearTimeout(timeout);job.controller.abort();pending.delete(kind);region.setAttribute("aria-busy","false");button.setAttribute("aria-disabled","false");if(document.activeElement===cancel)button.focus();cancel.hidden=true}
}
function cancel(kind){const job=pending.get(kind);if(job){job.cancelled=true;job.controller.abort()}}
el("refresh").addEventListener("click",()=>task("connection"));
el("list").addEventListener("click",()=>task("windows"));
el("cancelConnection").addEventListener("click",()=>cancel("connection"));
el("cancelWindows").addEventListener("click",()=>cancel("windows"));
el("language").addEventListener("change",translate);
if(typeof navigator!=="undefined"){
  const preferred=(navigator.languages||[navigator.language]).map(value=>String(value).split("-")[0].toLowerCase());
  el("language").value=preferred.find(value=>Object.hasOwn(messages,value))||"en";
}
translate();
</script></body></html>)raw";

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

#include <string>
#include <map>
#include <functional>
#include <sstream>
#include <atomic>
#include <thread>
#include <cstring>

using namespace wininspect;

namespace wininspectd {

  // ── HTTP Types ──────────────────────────────────────────────────────────────

  struct HttpResp
  {
    int code = 200;
    std::string status = "OK", body;
    std::string content_type = "application/json; charset=utf-8";
  };

  static std::string build_response(const HttpResp& r)
  {
    std::ostringstream ss;
    ss << "HTTP/1.1 " << r.code << " " << r.status << "\r\n"
       << "Content-Type: " << r.content_type << "\r\n"
       << "Content-Length: " << r.body.size() << "\r\n"
       << "Connection: close\r\n"
       << "Cache-Control: no-store\r\n"
       << "X-Content-Type-Options: nosniff\r\n"
       << "\r\n"
       << r.body;
    return ss.str();
  }

  using HttpClock = IoClock;

  // Network sessions may overlap, but the existing per-listener CoreEngines
  // and daemon-shared backend must not gain additional web dispatch races.
  // Never hold this gate during network waits or response transmission.
  static std::mutex web_dispatch_gate;
  static constexpr std::size_t web_workers_per_listener = 4;
  class OwnedWebSocket {
  public:
    explicit OwnedWebSocket(SOCKET socket) : socket_(socket) {}
    ~OwnedWebSocket() { if (socket_ != INVALID_SOCKET) closesocket(socket_); }
    OwnedWebSocket(const OwnedWebSocket&) = delete;
    OwnedWebSocket& operator=(const OwnedWebSocket&) = delete;
  private:
    SOCKET socket_;
  };
  static bool prepare_http_socket(SOCKET socket)
  {
    return io_nonblocking(socket);
  }

  static bool read_http_request(SOCKET socket, HttpReq& req, TlsSession* tls = nullptr)
  {
    HttpRequestReader reader;
    const auto deadline = HttpClock::now() + std::chrono::seconds(5);
    if (tls && !tls->set_io_deadline(static_cast<uintptr_t>(socket), deadline)) return false;
    while (HttpClock::now() < deadline) {
      HttpRead status;
      if (tls) {
        std::vector<uint8_t> chunk;
        if (!tls->recv(static_cast<uintptr_t>(socket), chunk) || chunk.empty()) return false;
        status = reader.append(std::string_view(reinterpret_cast<const char*>(chunk.data()), chunk.size()));
      } else {
        char chunk[8192];
        int count = 0;
        if (!io_until(socket, deadline, [&] {
          count = recv(socket, chunk, sizeof(chunk), 0);
          if (count > 0) return IoStep::Complete;
          if (count < 0 && io_interrupted()) return IoStep::Retry;
          if (count < 0 && io_would_block()) return IoStep::Read;
          return IoStep::Failed;
        })) return false;
        status = reader.append(std::string_view(chunk, static_cast<std::size_t>(count)));
      }
      if (HttpClock::now() >= deadline || status == HttpRead::Invalid) return false;
      if (status == HttpRead::Complete) return reader.take(req);
    }
    return false;
  }

  static bool send_http_bytes(SOCKET socket, const std::string& bytes, TlsSession* tls = nullptr)
  {
    const auto deadline = HttpClock::now() + std::chrono::seconds(5);
    if (tls) return tls->set_io_deadline(static_cast<uintptr_t>(socket), deadline) &&
                    tls->send(static_cast<uintptr_t>(socket), std::vector<uint8_t>(bytes.begin(), bytes.end()));
    return io_write_all(socket, bytes.data(), bytes.size(), deadline);
  }

  // ── Route Table ─────────────────────────────────────────────────────────────

  struct Route
  {
    const char* method;
    const char* path;
    const char* rpc_method; // core dispatch method
    std::function<void(const HttpReq&, json::Object&)> param_fill;
  };

  static json::Object json_from(const HttpReq& req)
  {
    if (req.body.empty()) throw std::runtime_error("missing JSON body");
    const auto v = json::parse(req.body);
    if (!v.is_obj()) throw std::runtime_error("JSON body must be an object");
    return v.as_obj();
  }

  // ── HTTP Request Handler (shared by plain and TLS servers) ──────────────────

  static HttpResp handle_http_request(const HttpReq& req, CoreEngine& core,
                                      MetricsCollector* daemon_metrics, ServerState* state,
                                      const std::string& auth_token, bool read_only,
                                      bool no_clipboard, const std::string& bind_address,
                                      int port, bool tls, int redirect_https_port = 0)
  {
    // Route table
    static Route routes[] = {
        {"GET", "/api/v1/health", "daemon.health", nullptr},
        {"GET", "/api/v1/identity", "daemon.identity", nullptr},
        {"GET", "/api/v1/capabilities", "daemon.capabilities", nullptr},
        {"POST", "/api/v1/capture", "screen.capture", nullptr},
        {"GET", "/api/v1/windows", "window.listTop", nullptr},
        {"POST", "/api/v1/click", "input.mouseClick",
         [](const HttpReq& r, json::Object& p) {
           auto j = json_from(r);
           auto it = j.find("x");
           if (it != j.end())
             p["x"] = it->second;
           it = j.find("y");
           if (it != j.end())
             p["y"] = it->second;
           it = j.find("button");
           if (it != j.end())
             p["button"] = it->second;
         }},
        {"POST", "/api/v1/type", "input.text",
         [](const HttpReq& r, json::Object& p) {
           auto j = json_from(r);
           auto it = j.find("text");
           if (it != j.end())
             p["text"] = it->second;
         }},
        {"POST", "/api/v1/hotkey", "input.hotkey",
         [](const HttpReq& r, json::Object& p) {
           auto j = json_from(r);
           auto it = j.find("keys");
           if (it != j.end())
             p["keys"] = it->second;
         }},
        {"GET", "/api/v1/processes", "process.list", nullptr},
        {"POST", "/api/v1/exec", "process.execute",
         [](const HttpReq& r, json::Object& p) {
           auto j = json_from(r);
           auto it = j.find("command");
           if (it != j.end())
             p["command"] = it->second;
           it = j.find("args");
           if (it != j.end())
             p["args"] = it->second;
         }},
    };

    HttpResp resp;
    if (!web_request_origin(req, bind_address, port, tls)) {
      resp.code = 403;
      resp.status = "Forbidden";
      resp.body = R"({"error":"endpoint or origin not admitted"})";
      return resp;
    }

    // Never reflect an untrusted Host or path in HTML/redirect targets.
    if (redirect_https_port > 0) {
      resp.code = 426;
      resp.status = "Upgrade Required";
      resp.body = "{\"error\":\"Use the configured HTTPS endpoint\",\"port\":" +
                  std::to_string(redirect_https_port) + "}";
      return resp;
    }

    // No cross-origin preflight or implicit authority.
    if (req.method == "OPTIONS") {
      resp.code = 405;
      resp.status = "Method Not Allowed";
      return resp;
    }

    if (!web_bearer_admitted(req, auth_token)) {
      resp.code = 401;
      resp.status = "Unauthorized";
      resp.body = R"({"error":"unauthorized"})";
      return resp;
    }

    if (req.path == "/api/v1/events") {
      if (!web_upgrade_admitted(req)) {
        resp.code = 400;
        resp.status = "Bad Request";
        resp.body = R"({"error":"invalid WebSocket upgrade"})";
        return resp;
      }
      // Require an explicit versioned text-poll contract. No implicit
      // binary compression or negotiation of arbitrary client commands.
      const auto protocol = req.headers.find("sec-websocket-protocol");
      if (protocol == req.headers.end() || protocol->second != "wininspect.legacy-poll.v1") {
        resp.code = 400;
        resp.status = "Bad Request";
        resp.body = R"({"error":"wininspect.legacy-poll.v1 required"})";
        return resp;
      }
      resp.body = ws_upgrade_response(req.headers.at("sec-websocket-key"));
      if (resp.body.empty()) {
        resp.code = 503;
        resp.status = "Service Unavailable";
        resp.body = R"({"error":"WebSocket handshake unavailable"})";
        return resp;
      }
      resp.body.insert(resp.body.size() - 2, "Sec-WebSocket-Protocol: wininspect.legacy-poll.v1\r\n");
      resp.code = 101;
      return resp;
    }

    // Prometheus metrics endpoint
    if (req.path == "/metrics" && req.method == "GET") {
      resp.content_type = "text/plain; charset=utf-8";
      std::string controller = "none";
      if (state && state->control)
        controller = wininspect::controller_type_str(state->control->current_controller());
      int conns = state ? state->active_connections.load() : 0;
      auto& mc = daemon_metrics ? *daemon_metrics : core.metrics_collector_;
      resp.body = mc.to_prometheus("", conns, controller);
      return resp;
    }

    // Serve dashboard UI
    if (req.path == "/dashboard") {
      resp.content_type = "text/html; charset=utf-8";
      resp.body = DASHBOARD_HTML;
      return resp;
    }
    if (req.path == "/") {
      resp.code = 301;
      resp.status = "Moved";
      resp.body = "<html><body>Redirecting to <a href='/dashboard'>dashboard</a>...</body></html>";
      resp.content_type = "text/html";
      return resp;
    }

    // Find matching route
    const Route* matched = nullptr;
    for (auto& rt : routes) {
      if (req.method == rt.method && req.path == rt.path) {
        matched = &rt;
        break;
      }
    }

    if (!matched) {
      resp.code = 404;
      resp.status = "Not Found";
      resp.body = R"({"error":"not found"})";
      return resp;
    }

    // Enforce daemon flags
    if (no_clipboard && matched &&
        (matched->rpc_method == std::string("clipboard.read") ||
         matched->rpc_method == std::string("clipboard.write"))) {
      resp.code = 403;
      resp.status = "Forbidden";
      resp.body = R"({"error":"clipboard access disabled"})";
      return resp;
    }
    // Parse before dispatch. An invalid body must not turn into default
    // parameters or a request that has already reached the backend.
    json::Object params;
    try {
      if (matched->param_fill) matched->param_fill(req, params);
    } catch (...) {
      resp.body = R"({"id":"http-1","ok":false,"error_code":"E_BAD_REQUEST","error_message":"Invalid JSON request body"})";
      return resp;
    }
    if (core.is_read_only() != read_only) {
      resp.body = R"({"id":"http-1","ok":false,"error_code":"E_ACCESS_DENIED","error_message":"Web policy configuration mismatch"})";
      return resp;
    }
    // Busy is a known pre-dispatch refusal, not a request queued indefinitely.
    // Shared across HTTP and HTTPS, not a new lock for framed RPC callers.
    std::unique_lock<std::mutex> dispatch(web_dispatch_gate, std::try_to_lock);
    if (!dispatch.owns_lock()) {
      resp.body = R"({"id":"http-1","ok":false,"error_code":"E_WEB_BUSY","error_message":"Web observation busy; request not dispatched"})";
      return resp;
    }
    // Dispatch to core engine (read-only and executor policy unchanged).
    try {
      CoreRequest creq{"http-1", matched->rpc_method, params};
      auto snap = core.get_backend()->capture_snapshot();
      auto cresp = core.handle(creq, snap, nullptr);

      resp.body = json::dumps(http_response_object(cresp));
    }
    catch (...) {
      // An exception after admission cannot prove nonexecution.
      resp.body = R"({"id":"http-1","ok":false,"error_code":"E_OUTCOME_UNKNOWN","error_message":"Request outcome unknown; verify before retrying"})";
    }

    return resp;
  }

  // Legacy snapshot-diff observation, not resumable native WinEvent delivery.
  // One finite session owns its baseline. A new connection requires a new
  // baseline, and never claims to recover missed events.
  static void run_legacy_ws(std::atomic<bool>* running, SOCKET socket, CoreEngine& core,
                            TlsSession* tls = nullptr)
  {
    auto* backend = core.get_backend();
    if (!backend) return;
    const auto deadline = HttpClock::now() + std::chrono::seconds(15);
    try {
      std::unique_lock<std::mutex> dispatch(web_dispatch_gate, std::try_to_lock);
      if (!dispatch.owns_lock()) return;
      LegacySnapshotPoll<Snapshot> stream(backend->capture_snapshot());
      dispatch.unlock();
      // Bound control frames and polls within this owned connection slot.
      for (unsigned frames = 0; frames < 64 && running->load() &&
           stream.delivered() < legacy_ws_max_polls && HttpClock::now() < deadline; ++frames) {
        WsOpcode opcode = WsOpcode::Close;
        const auto command = ws_recv_frame_until(socket, opcode, tls, deadline);
        if (HttpClock::now() >= deadline || opcode == WsOpcode::Close) break;
        if (opcode == WsOpcode::Ping) {
          if (!ws_send_frame_until(socket, WsOpcode::Pong, command, tls, deadline)) break;
          continue;
        }
        if (opcode != WsOpcode::Text || command != "poll") break;
        std::unique_lock<std::mutex> poll_dispatch(web_dispatch_gate, std::try_to_lock);
        if (!poll_dispatch.owns_lock()) break;
        const bool delivered = stream.poll(
          [&] { return backend->capture_snapshot(); },
          [&](const Snapshot& current, const Snapshot& previous, unsigned sequence)
              -> std::optional<std::string> {
            const CoreRequest request{"legacy-ws", "events.poll", {{"wait_ms", 0.0}}};
            const auto response = core.handle(request, current, &previous);
            if (!response.ok || response.id != request.id || !response.result.is_arr()) return std::nullopt;
            auto payload = json::dumps(json::Object{{"t", static_cast<double>(sequence)}, {"e", response.result}});
            if (payload.size() > 1024 * 1024) return std::nullopt;
            return payload;
          },
          [&](const std::string& payload) {
            // Snapshot capture and diff are complete; do not serialize peers' I/O.
            poll_dispatch.unlock();
            return running->load() &&
                   ws_send_frame_until(socket, WsOpcode::Text, payload, tls, deadline);
          });
        if (!delivered) break;
      }
    } catch (...) {
      // No success frame or silent recovery after a failed capture/diff.
    }
  }

  // ── HTTP Server (plain) ────────────────────────────────────────────────────

  void run_http_server(std::atomic<bool>* running, int port,
                       const std::vector<NetworkAddress>& addresses, CoreEngine& core,
                       MetricsCollector* daemon_metrics, ServerState* state,
                       const std::string& auth_token, bool read_only, bool no_clipboard,
                       int redirect_https_port)
  {
    std::vector<std::string> ipv4;
    for (const auto& address : addresses)
      if (address.family != ADDR_FAMILY_IPV6) ipv4.push_back(address.address);
    const auto selected = web_bind_ipv4(ipv4, false, auth_token);
    if (!selected || port < 1 || port > 65535) {
      LOG_ERROR("Web listener: explicit single IPv4 endpoint and appropriate authentication required");
      return;
    }
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      LOG_ERROR("HTTP: Winsock init failed");
      return;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
      WSACleanup();
      return;
    }

    int on = 1;
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on)) != 0 ||
        inet_pton(AF_INET, selected->c_str(), &addr.sin_addr) != 1) {
      LOG_ERROR("Web listener: exclusive endpoint setup failed");
      closesocket(s);
      WSACleanup();
      return;
    }

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
      LOG_ERROR("HTTP: bind failed on port " + std::to_string(port));
      closesocket(s);
      WSACleanup();
      return;
    }
    u_long mode = 1;
    if (listen(s, SOMAXCONN) != 0 || ioctlsocket(s, FIONBIO, &mode) != 0) {
      LOG_ERROR("Web listener: listen/nonblocking setup failed");
      closesocket(s);
      WSACleanup();
      return;
    }

    LOG_INFO("HTTP server listening on port " + std::to_string(port));

    WebWorkers<web_workers_per_listener> workers;
    while (running->load()) {
      workers.reap();
      SOCKET c = accept(s, nullptr, nullptr);
      if (c == INVALID_SOCKET) {
        const auto error = WSAGetLastError();
        if (error != WSAEWOULDBLOCK && error != WSAEINTR) {
          LOG_ERROR("Web listener: accept failed; stopping admission");
          break;
        }
        Sleep(100);
        continue;
      }

      if (!workers.try_start([&, c] {
        OwnedWebSocket owned(c);
        if (!running->load()) return;
        if (!prepare_http_socket(c)) { return; }
        HttpReq req;
        if (!read_http_request(c, req)) {
          HttpResp resp;
          resp.code = 400;
          resp.status = "Bad Request";
          resp.body = R"({"error":"bad request"})";
          std::string out = build_response(resp);
          (void)send_http_bytes(c, out);
          return;
        }

        if (!running->load()) return;
        HttpResp resp = handle_http_request(req, core, daemon_metrics, state, auth_token, read_only,
                                            no_clipboard, *selected, port, false, redirect_https_port);

        // WebSocket upgrade?
        if (resp.code == 101) {
          if (!send_http_bytes(c, resp.body)) { return; }
          run_legacy_ws(running, c, core);
          return;
        }

        std::string out = build_response(resp);
        (void)send_http_bytes(c, out);
      })) {
        // Slot saturation or worker creation failure: acceptor still owns c.
        closesocket(c);
      }
    }
    // Stop admission first. Join every worker before Winsock/core teardown.
    workers.stop_and_join();

    closesocket(s);
    WSACleanup();
  }

  // ── HTTPS Server (TLS 1.3 wrapper around HTTP) ────────────────────────────

  void run_https_server(std::atomic<bool>* running, int port,
                        const std::vector<NetworkAddress>& addresses, wininspect::CoreEngine& core,
                        const std::string& auth_token, bool read_only, bool no_clipboard,
                        const std::string& cert_pem, const std::string& key_pem)
  {
    std::vector<std::string> ipv4;
    for (const auto& address : addresses)
      if (address.family != ADDR_FAMILY_IPV6) ipv4.push_back(address.address);
    const auto selected = web_bind_ipv4(ipv4, true, auth_token);
    if (!selected || port < 1 || port > 65535) {
      LOG_ERROR("Web listener: explicit single IPv4 endpoint and appropriate authentication required");
      return;
    }
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      LOG_ERROR("HTTPS: Winsock init failed");
      return;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
      WSACleanup();
      return;
    }

    int on = 1;
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on)) != 0 ||
        inet_pton(AF_INET, selected->c_str(), &addr.sin_addr) != 1) {
      LOG_ERROR("Web listener: exclusive endpoint setup failed");
      closesocket(s);
      WSACleanup();
      return;
    }

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
      LOG_ERROR("HTTPS: bind failed on port " + std::to_string(port));
      closesocket(s);
      WSACleanup();
      return;
    }
    u_long mode = 1;
    if (listen(s, SOMAXCONN) != 0 || ioctlsocket(s, FIONBIO, &mode) != 0) {
      LOG_ERROR("Web listener: listen/nonblocking setup failed");
      closesocket(s);
      WSACleanup();
      return;
    }

    LOG_INFO("HTTPS server listening on port " + std::to_string(port) + " (TLS 1.3)");

    WebWorkers<web_workers_per_listener> workers;
    while (running->load()) {
      workers.reap();
      SOCKET c = accept(s, nullptr, nullptr);
      if (c == INVALID_SOCKET) {
        const auto error = WSAGetLastError();
        if (error != WSAEWOULDBLOCK && error != WSAEINTR) {
          LOG_ERROR("Web listener: accept failed; stopping admission");
          break;
        }
        Sleep(100);
        continue;
      }

      if (!workers.try_start([&, c] {
        OwnedWebSocket owned(c);
        if (!running->load()) return;
        // TLS handshake uses a borrowed nonblocking socket and a fixed deadline.
        if (!prepare_http_socket(c)) { return; }
        TlsSession tls;
        if (!tls.init_server(cert_pem, key_pem)) {
          LOG_ERROR("HTTPS: TLS init_server failed");
          return;
        }
        if (!tls.set_io_deadline(static_cast<uintptr_t>(c), HttpClock::now() + std::chrono::seconds(5)) ||
            !tls.handshake((uintptr_t)c)) {
          return;
        }

        // A TLS record is not an HTTP request; assemble the complete message.
        HttpReq req;
        if (!read_http_request(c, req, &tls)) {
          HttpResp resp;
          resp.code = 400;
          resp.status = "Bad Request";
          resp.body = R"({"error":"bad request"})";
          std::string out = build_response(resp);
          (void)send_http_bytes(c, out, &tls);
          return;
        }

        if (!running->load()) return;
        HttpResp resp =
            handle_http_request(req, core, nullptr, nullptr, auth_token, read_only, no_clipboard,
                                *selected, port, true);

        // WebSocket over TLS (wss://)
        if (resp.code == 101) {
          // Send HTTP 101 Switching Protocols upgrade response over TLS
          std::string upgrade = resp.body;
          if (!send_http_bytes(c, upgrade, &tls)) { return; }

          run_legacy_ws(running, c, core, &tls);
          return;
        }

        std::string out = build_response(resp);
        (void)send_http_bytes(c, out, &tls);
      })) {
        // Slot saturation or worker creation failure: acceptor still owns c.
        closesocket(c);
      }
    }
    // Stop admission first. Join every worker before Winsock/core teardown.
    workers.stop_and_join();

    closesocket(s);
    WSACleanup();
  }

} // namespace wininspectd
