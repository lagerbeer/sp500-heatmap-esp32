// settings.h - configuration kept in NVS flash, plus persisted market caps.
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include "stocks.h"

// ---------- first-boot defaults (afterwards, use the /admin page) ----------
// Optionally create secrets.h with #define DEF_SSID / DEF_PASS / DEF_KEY to pre-load
// credentials on first boot; otherwise configure via the setup hotspot.
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef DEF_SSID
#define DEF_SSID ""
#endif
#ifndef DEF_PASS
#define DEF_PASS ""
#endif
#ifndef DEF_KEY
#define DEF_KEY ""
#endif
#define DEF_HOST   "spheatmap"
#define DEF_ADMIN  "admin"
#define DEF_GAP_MS 1100

struct Config {
  String ssid, pass, key, host, admin;
  uint32_t gap;
  bool demo, yahoo;
  bool mqttOn;
  String mqttHost, mqttUser, mqttPass;
  uint16_t mqttPort;
  String sysHost;
  uint16_t sysPort;
};

static Config cfg;
static Preferences prefs;

static void saveConfig() {
  prefs.begin("cfg", false);
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("pass", cfg.pass);
  prefs.putString("key", cfg.key);
  prefs.putString("host", cfg.host);
  prefs.putString("admin", cfg.admin);
  prefs.putUInt("gap", cfg.gap);
  prefs.putBool("demo", cfg.demo);
  prefs.putBool("yahoo", cfg.yahoo);
  prefs.putBool("mqttOn", cfg.mqttOn);
  prefs.putString("mqttHost", cfg.mqttHost);
  prefs.putUShort("mqttPort", cfg.mqttPort);
  prefs.putString("mqttUser", cfg.mqttUser);
  prefs.putString("mqttPass", cfg.mqttPass);
  prefs.putString("sysHost", cfg.sysHost);
  prefs.putUShort("sysPort", cfg.sysPort);
  prefs.end();
}

// Returns true on the very first boot (nothing stored yet).
static bool loadConfig() {
  prefs.begin("cfg", false);
  const bool fresh = !prefs.isKey("host");
  cfg.ssid     = prefs.getString("ssid", DEF_SSID);
  cfg.pass     = prefs.getString("pass", DEF_PASS);
  cfg.key      = prefs.getString("key", DEF_KEY);
  cfg.host     = prefs.getString("host", DEF_HOST);
  cfg.admin    = prefs.getString("admin", DEF_ADMIN);
  cfg.gap      = prefs.getUInt("gap", DEF_GAP_MS);
  cfg.demo     = prefs.getBool("demo", cfg.key.isEmpty());
  cfg.yahoo    = prefs.getBool("yahoo", true);
  cfg.mqttOn   = prefs.getBool("mqttOn", false);
  cfg.mqttHost = prefs.getString("mqttHost", "");
  cfg.mqttPort = prefs.getUShort("mqttPort", 1883);
  cfg.mqttUser = prefs.getString("mqttUser", "");
  cfg.mqttPass = prefs.getString("mqttPass", "");
  cfg.sysHost  = prefs.getString("sysHost", "");
  cfg.sysPort  = prefs.getUShort("sysPort", 514);
  prefs.end();
  if (fresh) saveConfig();
  return fresh;
}

static void factoryReset() {
  prefs.begin("cfg", false);
  prefs.clear();
  prefs.end();
}

// ---------- restart reason (written just before a deliberate restart) ----------
static void saveRestartReason(const char* why) {
  prefs.begin("sys", false);
  prefs.putString("why", why);
  prefs.end();
}

static String takeRestartReason() {
  prefs.begin("sys", false);
  String why = prefs.getString("why", "");
  prefs.remove("why");
  prefs.end();
  return why;
}

// ---------- market caps (so tile sizes are right immediately after a restart) ----------
// Stored with a signature of the symbol list, so a firmware with a different list
// never applies caps to the wrong stocks.
static uint32_t symbolListSignature() {
  uint32_t h = 2166136261u;  // FNV-1a
  for (size_t i = 0; i < N_STOCKS; i++) {
    for (const char* p = STOCKS[i].sym; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    h ^= ','; h *= 16777619u;
  }
  return h;
}

static void saveCaps(const float* caps) {
  prefs.begin("caps", false);
  prefs.putUInt("sig", symbolListSignature());
  prefs.putBytes("v", caps, N_STOCKS * sizeof(float));
  prefs.end();
}

static bool loadCaps(float* caps) {
  prefs.begin("caps", true);
  bool ok = prefs.getUInt("sig", 0) == symbolListSignature() &&
            prefs.getBytesLength("v") == N_STOCKS * sizeof(float) &&
            prefs.getBytes("v", caps, N_STOCKS * sizeof(float)) == N_STOCKS * sizeof(float);
  prefs.end();
  return ok;
}
