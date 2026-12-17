/*
  SP500Heatmap - live S&P 500 market heatmap served from an ESP32-C3.
  See README.md for setup, Home Assistant, remote access and build instructions.

  Build settings (Arduino IDE -> Tools, or arduino-cli FQBN options):
    Board:            ESP32C3 Dev Module            (esp32:esp32:esp32c3)
    USB CDC On Boot:  Enabled                       (CDCOnBoot=cdc)
    Partition Scheme: Minimal SPIFFS (1.9MB APP with OTA)   (PartitionScheme=min_spiffs)
  Libraries: PubSubClient (Nick O'Leary).
  After editing web/*.html run:  python tools/build_web.py

  Module overview
    settings.h  config in NVS flash, persisted market caps
    market.h    NYSE session / holidays
    fetch.h     Finnhub + Yahoo backup polling task, demo task, summary stats
    mqtt_ha.h   MQTT + Home Assistant discovery
    applog.h    log ring buffer + syslog
    web.h       HTTP routes (heatmap, JSON, admin, OTA)
*/

#include <WiFi.h>
#include <ESPmDNS.h>
#include <esp_task_wdt.h>
#include <time.h>
#include "util.h"
#include "applog.h"
#include "stocks.h"
#include "settings.h"
#include "market.h"
#include "fetch.h"
#include "mqtt_ha.h"
#include "web.h"

static const char* AP_SSID = "SPHeatmap-Setup";
static const char* AP_PASS = "heatmap-setup";
static const int RESET_BTN_PIN = 9;            // BOOT button on most ESP32-C3 boards
static const uint32_t LOOP_WDT_MS = 30000;     // hardware watchdog for loop()
static const uint32_t FETCH_STALL_MS = 5 * 60000;
static const uint32_t NO_DATA_MS = 30 * 60000;
static const uint32_t WIFI_LOST_MS = 10 * 60000;
static const uint32_t MIN_HEAP = 20000;
static const uint32_t CAPS_SAVE_MS = 30 * 60000;

static void saveCapsNow() {
  float caps[N_STOCKS];
  for (size_t i = 0; i < N_STOCKS; i++) caps[i] = live[i].cap;
  saveCaps(caps);
  capsDirty = false;
}

static void restartNow(const char* why) {
  logf("Restarting: %s", why);
  if (capsDirty && !cfg.demo) saveCapsNow();  // keep market-cap progress across restarts
  saveRestartReason(why);
  delay(300);
  ESP.restart();
}

static const char* resetReasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "crash (panic)";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog (loop hung)";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout (power supply dip)";
    case ESP_RST_DEEPSLEEP: return "deep sleep wake";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_USB: return "USB reset (upload or serial)";
    default: return "unknown";
  }
}

static bool connectWifi(uint32_t timeoutMs) {
  if (cfg.ssid.isEmpty()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(cfg.host.c_str());
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  Serial.printf("Connecting to %s", cfg.ssid.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) { delay(400); Serial.print('.'); }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

static void startSetupAP() {
  apMode = true;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);  // STA half allows Wi-Fi scanning from the setup page
  WiFi.softAP(AP_SSID, AP_PASS);
  dns.start(53, "*", WiFi.softAPIP());
  logf("Setup hotspot \"%s\" (password %s) -> http://%s/admin", AP_SSID, AP_PASS,
       WiFi.softAPIP().toString().c_str());
}

static void startWatchdog() {
  esp_task_wdt_config_t c = {.timeout_ms = LOOP_WDT_MS, .idle_core_mask = 0, .trigger_panic = true};
  if (esp_task_wdt_reconfigure(&c) != ESP_OK) esp_task_wdt_init(&c);
  esp_task_wdt_add(nullptr);  // watch the loop() task
}

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(RESET_BTN_PIN, INPUT_PULLUP);
  logBegin();

  String why = takeRestartReason();
  lastRestart = why.length() ? why : resetReasonText(esp_reset_reason());
  logf("Boot, firmware %s. Last restart: %s", FW_VERSION, lastRestart.c_str());

  if (loadConfig()) logf("First boot: default settings stored");
  initLive();

  if (connectWifi(20000)) {
    logf("Wi-Fi connected to %s, IP %s, %d dBm", cfg.ssid.c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
    configTzTime(US_EASTERN_TZ, "pool.ntp.org", "time.nist.gov");  // device clock = US Eastern
    if (MDNS.begin(cfg.host.c_str())) MDNS.addService("http", "tcp", 80);
    logSetSyslog(cfg.sysHost, cfg.sysPort, cfg.host);
    if (cfg.sysHost.length()) logf("Syslog -> %s:%u", cfg.sysHost.c_str(), cfg.sysPort);
  } else {
    startSetupAP();
  }

  webBegin();

  if (!apMode) {
    if (cfg.demo) xTaskCreate(demoTask, "demo", 4096, nullptr, 1, nullptr);
    else          xTaskCreate(fetchTask, "fetch", 12288, nullptr, 1, nullptr);
  }
  logf("%u stocks, %s mode. Open http://%s.local/", (unsigned)N_STOCKS,
       apMode ? "SETUP" : cfg.demo ? "DEMO" : "LIVE", cfg.host.c_str());
  fetchHeartbeatMs = lastOkMs = millis();
  startWatchdog();
}

// Restart if something is wrong in a way a restart usually fixes.
static void healthChecks() {
  static uint32_t lastCheck = 0, wifiLostAt = 0, lastCapsSave = 0;
  static bool savedWhenComplete = false;
  if (millis() - lastCheck < 10000) return;
  lastCheck = millis();

  if (ESP.getFreeHeap() < MIN_HEAP) restartNow("low memory");
  if (apMode) return;

  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiLostAt) { wifiLostAt = millis(); logf("Wi-Fi connection lost"); }
    else if (millis() - wifiLostAt > WIFI_LOST_MS) restartNow("Wi-Fi lost for 10 minutes");
    return;
  }
  if (wifiLostAt) { logf("Wi-Fi reconnected (%lus)", (unsigned long)((millis() - wifiLostAt) / 1000)); wifiLostAt = 0; }

  if (millis() - fetchHeartbeatMs > FETCH_STALL_MS) restartNow("data task stalled");
  if (millis() - lastOkMs > NO_DATA_MS) restartNow("no successful API call for 30 minutes");

  // Persist market caps: soon after the initial fetch completes, then every 30 min.
  const bool justCompleted = capsMissing == 0 && !savedWhenComplete;
  if (capsDirty && !cfg.demo && (millis() - lastCapsSave > CAPS_SAVE_MS || justCompleted)) {
    saveCapsNow();
    lastCapsSave = millis();
    if (justCompleted) { savedWhenComplete = true; logf("All market caps known; saved to flash"); }
  }
}

// USB serial recovery console (115200 baud). Physical access only, so it can reset the
// admin password without erasing the other settings. Never prints secrets.
static void serialConsole() {
  static String line;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch != '\n' && ch != '\r') { if (line.length() < 64) line += ch; continue; }
    line.trim();
    if (line.isEmpty()) continue;
    String cmd = line;
    line = "";
    if (cmd == "help") {
      Serial.println("Commands: config | reset-admin | restart | help");
    } else if (cmd == "config") {
      Serial.printf("Wi-Fi SSID: %s (password %u chars)\n", cfg.ssid.c_str(), cfg.pass.length());
      Serial.printf("Hostname: %s   IP: %s\n", cfg.host.c_str(), WiFi.localIP().toString().c_str());
      Serial.printf("Admin password: %u chars, default: %s, same as Wi-Fi password: %s\n",
                    cfg.admin.length(), cfg.admin == DEF_ADMIN ? "yes" : "no",
                    (cfg.admin == cfg.pass) ? "yes" : "no");
      Serial.printf("Finnhub key set: %s   demo: %s   yahoo backup: %s   delay: %u ms\n",
                    cfg.key.isEmpty() ? "no" : "yes", cfg.demo ? "on" : "off", cfg.yahoo ? "on" : "off", cfg.gap);
      Serial.printf("MQTT: %s  %s:%u  user '%s'  password %u chars  -> %s\n", cfg.mqttOn ? "on" : "off",
                    cfg.mqttHost.c_str(), cfg.mqttPort, cfg.mqttUser.c_str(), cfg.mqttPass.length(),
                    mqttStatusText().c_str());
      Serial.printf("Syslog: %s:%u\n", cfg.sysHost.isEmpty() ? "(off)" : cfg.sysHost.c_str(), cfg.sysPort);
    } else if (cmd == "reset-admin") {
      cfg.admin = DEF_ADMIN;
      saveConfig();
      logf("Admin password reset to default via USB console");
      Serial.println("Admin password is now 'admin'. Log in and change it.");
    } else if (cmd == "restart") {
      restartNow("restart from USB console");
    } else {
      Serial.println("Unknown command. Type 'help'.");
    }
  }
}

void loop() {
  esp_task_wdt_reset();
  serialConsole();
  if (apMode) dns.processNextRequest();
  server.handleClient();
  if (!apMode) mqttLoop();

  if (restartAt && (int32_t)(millis() - restartAt) >= 0) restartNow(restartWhy.c_str());
  healthChecks();

  // In setup mode, retry the saved Wi-Fi every 10 min if nobody is using the admin page
  // (e.g. the router was slower to boot than the ESP after a power cut).
  if (apMode && !cfg.ssid.isEmpty() && millis() > 600000 && millis() - lastAdminMs > 600000)
    restartNow("setup mode timeout, retrying Wi-Fi");

  // Hold BOOT for 5 s -> factory reset
  static uint32_t pressedAt = 0;
  if (digitalRead(RESET_BTN_PIN) == LOW) {
    if (!pressedAt) pressedAt = millis();
    else if (millis() - pressedAt > 5000) { factoryReset(); restartNow("factory reset (BOOT button)"); }
  } else {
    pressedAt = 0;
  }
  delay(2);
}
