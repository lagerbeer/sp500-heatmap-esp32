// web.h - HTTP routes: heatmap page + JSON feeds (public), admin page + API (Basic auth).
//
// All page links are relative, so the app also works behind a reverse proxy that
// serves it under a sub-path (see README "Remote access").
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Update.h>
#include <esp_task_wdt.h>
#include "util.h"
#include "applog.h"
#include "settings.h"
#include "fetch.h"
#include "mqtt_ha.h"
#include "web_assets.h"

static const char* FW_VERSION = "2.0 (" __DATE__ " " __TIME__ ")";

static WebServer server(80);
static DNSServer dns;
static bool apMode = false;
static uint32_t restartAt = 0, lastAdminMs = 0;
static String restartWhy, lastRestart;
static bool otaAuthed = false;

static void scheduleRestart(const char* why, uint32_t inMs) {
  restartWhy = why;
  restartAt = millis() + inMs;
  if (!restartAt) restartAt = 1;
}

static void sendJson(int code, const String& s) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", s);
}

static void sendGz(const uint8_t* data, size_t len) {
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html", (PGM_P)data, len);
}

// ------------------------- public -------------------------
static void handleRoot() {
  if (apMode) { server.sendHeader("Location", "admin"); server.send(302); return; }
  sendGz(INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
}

// Static metadata: sectors, industries, company names. Fetched once per page load.
static void handleMeta() {
  server.sendHeader("Cache-Control", "no-cache");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  String out;
  out.reserve(1800);
  out = "{\"sig\":" + String(symbolListSignature()) + ",\"sec\":[";
  for (size_t i = 0; i < N_SECTORS; i++) { if (i) out += ','; out += jsonStr(SECTORS[i]); }
  out += "],\"ind\":[";
  for (size_t i = 0; i < N_INDUSTRIES; i++) {
    if (i) out += ',';
    out += "[" + jsonStr(INDUSTRIES[i].name) + "," + String(INDUSTRIES[i].sector) + "]";
    if (out.length() > 1500) { server.sendContent(out); out = ""; }
  }
  out += "],\"names\":[";
  for (size_t i = 0; i < N_STOCKS; i++) {
    if (i) out += ',';
    out += jsonStr(STOCKS[i].name);
    if (out.length() > 1500) { server.sendContent(out); out = ""; }
  }
  out += "]}";
  server.sendContent(out);
  server.sendContent("");
}

// Live data. Row: [symbol, industryIdx, capB, price, chg% | null, ageSec | -1, flags]
// flags: 1 = has quote, 2 = from Yahoo backup, 4 = stale.
static void handleData() {
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");

  const uint32_t now = time(nullptr);
  String out;
  out.reserve(1800);
  char buf[112];
  out = "{\"sig\":" + String(symbolListSignature()) + ",\"t\":" + String(lastUpdate) +
        ",\"n\":" + String(quotesReady) + ",\"demo\":" + (cfg.demo ? "true" : "false") +
        ",\"mkt\":\"" + mktName(curMkt) + "\",\"spy\":";
  if (spyT) { snprintf(buf, sizeof buf, "[%.2f,%.2f]", spyPrice, spyChg); out += buf; }
  else out += "null";
  out += ",\"s\":[";

  for (size_t i = 0; i < N_STOCKS; i++) {
    const Live L = live[i];  // copy so fields are consistent
    const bool ok = L.flags & LV_OK;
    char chg[12];
    if (ok) snprintf(chg, sizeof chg, "%.2f", L.chg); else strcpy(chg, "null");
    long age = (ok && L.t && now > 1700000000) ? (long)(now - L.t) : -1;
    int fl = (ok ? 1 : 0) | ((L.flags & LV_YAHOO) ? 2 : 0) | (isStale(i, now) ? 4 : 0);
    snprintf(buf, sizeof buf, "%s[\"%s\",%u,%.1f,%.2f,%s,%ld,%d]", i ? "," : "",
             STOCKS[i].sym, STOCKS[i].ind, L.cap, L.price, chg, age, fl);
    out += buf;
    if (out.length() > 1500) { server.sendContent(out); out = ""; }
  }
  out += "]}";
  server.sendContent(out);
  server.sendContent("");
}

// ------------------------- admin -------------------------
static bool auth() {
  if (server.authenticate("admin", cfg.admin.c_str())) { lastAdminMs = millis(); return true; }
  server.requestAuthentication(BASIC_AUTH, "SP500 Heatmap Admin");
  return false;
}

// State-changing requests must carry X-Admin (set by our page's fetch()). A cross-site
// <form> cannot add custom headers, so this blocks CSRF via cached Basic-auth credentials.
static bool authPost() {
  if (!auth()) return false;
  if (server.header("X-Admin") != "1") { sendJson(403, "{\"error\":\"missing X-Admin header\"}"); return false; }
  return true;
}

static String maskKey(const String& k) {
  if (k.isEmpty()) return "";
  if (k.length() <= 4) return "****";
  return "****" + k.substring(k.length() - 4);
}

static void handleAdmin() {
  if (!auth()) return;
  sendGz(ADMIN_HTML_GZ, ADMIN_HTML_GZ_LEN);
}

static void handleStatus() {
  if (!auth()) return;
  String j = "{";
  j += "\"ap\":" + String(apMode ? "true" : "false");
  j += ",\"ssid\":" + jsonStr(WiFi.SSID());
  j += ",\"rssi\":" + String(apMode ? 0 : WiFi.RSSI());
  j += ",\"ip\":" + jsonStr(apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString());
  j += ",\"host\":" + jsonStr(cfg.host);
  j += ",\"demo\":" + String(cfg.demo ? "true" : "false");
  j += ",\"mkt\":" + jsonStr(mktName(curMkt));
  j += ",\"n\":" + String(quotesReady) + ",\"total\":" + String(N_STOCKS);
  j += ",\"capsMissing\":" + String(capsMissing);
  j += ",\"t\":" + String(lastUpdate);
  j += ",\"ok\":" + String(callsOk) + ",\"err\":" + String(callsErr) + ",\"yahoo\":" + String(yahooOk);
  j += ",\"lastErr\":" + jsonStr(lastErr);
  j += ",\"mqtt\":" + jsonStr(mqttStatusText());
  j += ",\"up\":" + String(millis() / 1000);
  j += ",\"heap\":" + String(ESP.getFreeHeap()) + ",\"minHeap\":" + String(ESP.getMinFreeHeap());
  j += ",\"fw\":" + jsonStr(FW_VERSION);
  j += ",\"lastRestart\":" + jsonStr(lastRestart);
  j += "}";
  sendJson(200, j);
}

static void handleConfig() {
  if (!auth()) return;
  String j = "{";
  j += "\"ssid\":" + jsonStr(cfg.ssid);
  j += ",\"key\":" + jsonStr(maskKey(cfg.key));
  j += ",\"host\":" + jsonStr(cfg.host);
  j += ",\"gap\":" + String(cfg.gap);
  j += ",\"demo\":" + String(cfg.demo ? "true" : "false");
  j += ",\"yahoo\":" + String(cfg.yahoo ? "true" : "false");
  j += ",\"mqttOn\":" + String(cfg.mqttOn ? "true" : "false");
  j += ",\"mqttHost\":" + jsonStr(cfg.mqttHost);
  j += ",\"mqttPort\":" + String(cfg.mqttPort);
  j += ",\"mqttUser\":" + jsonStr(cfg.mqttUser);
  j += ",\"mqttPassSet\":" + String(cfg.mqttPass.isEmpty() ? "false" : "true");
  j += ",\"sysHost\":" + jsonStr(cfg.sysHost);
  j += ",\"sysPort\":" + String(cfg.sysPort);
  j += ",\"defaultAdmin\":" + String(cfg.admin == DEF_ADMIN ? "true" : "false");
  j += "}";
  sendJson(200, j);
}

static void handleLog() {
  if (!auth()) return;
  sendJson(200, logJson());
}

static void handleScan() {
  if (!auth()) return;
  int n = WiFi.scanNetworks();
  String j = "[";
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i).isEmpty()) continue;
    if (j.length() > 1) j += ",";
    j += "{\"ssid\":" + jsonStr(WiFi.SSID(i)) + ",\"rssi\":" + String(WiFi.RSSI(i)) +
         ",\"open\":" + String(WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
  }
  WiFi.scanDelete();
  sendJson(200, j + "]");
}

static bool validHost(const String& h) {
  if (h.isEmpty() || h.length() > 63) return false;
  for (char ch : h) if (!isalnum((unsigned char)ch) && ch != '-' && ch != '.') return false;
  return true;
}

static void handleSave() {
  if (!authPost()) return;
  Config c = cfg;
  auto fail = [](const char* msg) { sendJson(400, String("{\"error\":") + jsonStr(msg) + "}"); };

  String ssid = server.arg("ssid"); ssid.trim();
  if (ssid.isEmpty() || ssid.length() > 32) return fail("SSID must be 1-32 characters");
  c.ssid = ssid;
  if (server.arg("pass").length()) c.pass = server.arg("pass");

  String key = server.arg("key"); key.trim();
  if (key.length()) c.key = key;
  c.demo = server.arg("demo") == "1";
  c.yahoo = server.arg("yahoo") == "1";
  if (!c.demo && c.key.isEmpty() && !c.yahoo) return fail("Enter a Finnhub API key, enable the Yahoo backup, or enable demo mode");

  long gap = server.arg("gap").toInt();
  if (gap < 1000 || gap > 60000) return fail("Delay must be 1000-60000 ms");
  c.gap = gap;

  String host = server.arg("host"); host.trim(); host.toLowerCase();
  bool hostOk = host.length() >= 1 && host.length() <= 31;
  for (char ch : host) if (!isalnum((unsigned char)ch) && ch != '-') hostOk = false;
  if (!hostOk) return fail("Hostname: 1-31 of a-z, 0-9, -");
  c.host = host;

  String adm = server.arg("admin");
  if (adm.length()) {
    if (adm.length() < 4) return fail("Admin password must be at least 4 characters");
    c.admin = adm;
  }

  c.mqttOn = server.arg("mqttOn") == "1";
  c.mqttHost = server.arg("mqttHost"); c.mqttHost.trim();
  c.mqttUser = server.arg("mqttUser"); c.mqttUser.trim();
  if (server.arg("mqttPass").length()) c.mqttPass = server.arg("mqttPass");
  long mp = server.arg("mqttPort").toInt();
  if (c.mqttOn) {
    if (!validHost(c.mqttHost)) return fail("Enter the MQTT broker address");
    if (mp < 1 || mp > 65535) return fail("MQTT port must be 1-65535");
  }
  if (mp >= 1 && mp <= 65535) c.mqttPort = mp;

  c.sysHost = server.arg("sysHost"); c.sysHost.trim();
  long sp = server.arg("sysPort").toInt();
  if (c.sysHost.length()) {
    if (!validHost(c.sysHost)) return fail("Syslog server: enter an IP address or hostname");
    if (sp < 1 || sp > 65535) return fail("Syslog port must be 1-65535");
  }
  if (sp >= 1 && sp <= 65535) c.sysPort = sp;

  cfg = c;
  saveConfig();
  logf("Settings saved from %s", server.client().remoteIP().toString().c_str());
  sendJson(200, "{\"ok\":true}");
  scheduleRestart("settings saved", 1000);
}

static void handleReboot() {
  if (!authPost()) return;
  sendJson(200, "{\"ok\":true}");
  scheduleRestart("restart requested from admin page", 500);
}

static void handleReset() {
  if (!authPost()) return;
  factoryReset();
  sendJson(200, "{\"ok\":true}");
  scheduleRestart("factory reset from admin page", 500);
}

static void handleUpdateDone() {
  if (!otaAuthed) { auth(); return; }
  bool ok = !Update.hasError();
  server.send(200, "text/plain", ok ? "OK" : Update.errorString());
  if (ok) scheduleRestart("firmware updated", 800);
}

static void handleUpdateUpload() {
  HTTPUpload& up = server.upload();
  esp_task_wdt_reset();  // a full upload takes longer than the loop watchdog allows
  if (up.status == UPLOAD_FILE_START) {
    otaAuthed = server.authenticate("admin", cfg.admin.c_str()) && server.header("X-Admin") == "1";
    if (!otaAuthed) return;
    logf("Firmware upload started: %s", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) logf("OTA begin failed: %s", Update.errorString());
  } else if (!otaAuthed) {
    return;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) logf("OTA write failed: %s", Update.errorString());
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) logf("Firmware upload OK: %u bytes", (unsigned)up.totalSize);
    else logf("OTA failed: %s", Update.errorString());
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    logf("Firmware upload aborted");
  }
}

static void handleNotFound() {
  if (apMode) {  // captive portal: send every unknown URL to the setup page
    server.sendHeader("Location", "http://192.168.4.1/admin");
    server.send(302);
    return;
  }
  server.send(404, "text/plain", "not found");
}

static void webBegin() {
  const char* hdrs[] = {"X-Admin"};
  server.collectHeaders(hdrs, 1);
  server.on("/", handleRoot);
  server.on("/data.json", handleData);
  server.on("/meta.json", handleMeta);
  server.on("/admin", HTTP_GET, handleAdmin);
  server.on("/admin/api/status", HTTP_GET, handleStatus);
  server.on("/admin/api/config", HTTP_GET, handleConfig);
  server.on("/admin/api/log", HTTP_GET, handleLog);
  server.on("/admin/api/scan", HTTP_GET, handleScan);
  server.on("/admin/save", HTTP_POST, handleSave);
  server.on("/admin/reboot", HTTP_POST, handleReboot);
  server.on("/admin/reset", HTTP_POST, handleReset);
  server.on("/admin/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.onNotFound(handleNotFound);
  server.begin();
}
