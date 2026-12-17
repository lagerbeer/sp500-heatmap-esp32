// applog.h - logging to Serial, an in-memory ring buffer (shown on /admin) and,
// optionally, a remote syslog server (RFC 5424 over UDP, e.g. Home Assistant's
// syslog add-on, Synology, rsyslog).
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <stdarg.h>
#include <time.h>
#include "util.h"

static const int LOG_LINES = 50, LOG_LEN = 112;
static char logRing[LOG_LINES][LOG_LEN];
static int logHead = 0, logCount = 0;
static SemaphoreHandle_t logMtx = nullptr;

static WiFiUDP sysUdp;
static IPAddress sysIp;
static uint16_t sysPort = 0;
static String sysHostName = "spheatmap";

static void logBegin() { logMtx = xSemaphoreCreateMutex(); }

// Call once Wi-Fi is up. host may be an IP or a DNS name; empty disables syslog.
static void logSetSyslog(const String& host, uint16_t port, const String& myName) {
  sysHostName = myName;
  sysPort = 0;
  if (host.isEmpty() || port == 0) return;
  IPAddress ip;
  if (ip.fromString(host) || WiFi.hostByName(host.c_str(), ip)) { sysIp = ip; sysPort = port; }
}

static void logf(const char* fmt, ...) {
  char msg[90];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);

  char line[LOG_LEN];
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  if (t.tm_year >= 124)
    snprintf(line, sizeof line, "%02d/%02d %02d:%02d:%02d  %s", t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, msg);
  else
    snprintf(line, sizeof line, "+%lus  %s", (unsigned long)(millis() / 1000), msg);
  Serial.println(line);

  if (!logMtx) return;
  xSemaphoreTake(logMtx, portMAX_DELAY);
  strlcpy(logRing[logHead], line, LOG_LEN);
  logHead = (logHead + 1) % LOG_LINES;
  if (logCount < LOG_LINES) logCount++;
  if (sysPort && WiFi.status() == WL_CONNECTED) {
    sysUdp.beginPacket(sysIp, sysPort);
    sysUdp.printf("<134>1 - %s sp500heatmap - - - %s", sysHostName.c_str(), msg);  // local0.info
    sysUdp.endPacket();
  }
  xSemaphoreGive(logMtx);
}

// Log lines as a JSON array, oldest first.
static String logJson() {
  String j = "[";
  xSemaphoreTake(logMtx, portMAX_DELAY);
  for (int k = 0; k < logCount; k++) {
    int i = (logHead - logCount + k + LOG_LINES) % LOG_LINES;
    if (k) j += ',';
    j += jsonStr(logRing[i]);
  }
  xSemaphoreGive(logMtx);
  return j + "]";
}
