// mqtt_ha.h - publish market summary to an MQTT broker with Home Assistant discovery.
// Sensors appear automatically under one device "S&P 500 Heatmap" in Home Assistant
// (Settings -> Devices & services -> MQTT) once the broker details are set on /admin.
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include "util.h"
#include "applog.h"
#include "settings.h"
#include "fetch.h"

static WiFiClient mqttNet;
static PubSubClient mqtt(mqttNet);
static uint32_t mqttLastTry = 0, mqttLastPub = 0;
static int mqttLastRc = 0;
static bool mqttEverTried = false;

static String mqttDevId() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char b[24];
  snprintf(b, sizeof b, "sp500hm_%02x%02x%02x", mac[3], mac[4], mac[5]);
  return b;
}
static String mqttBase() { return cfg.host; }

static String mqttStatusText() {
  if (!cfg.mqttOn) return "disabled";
  if (mqtt.connected()) return "connected to " + cfg.mqttHost;
  if (!mqttEverTried) return "connecting...";
  // PubSubClient state codes
  switch (mqttLastRc) {
    case -4: return "timeout connecting to " + cfg.mqttHost;
    case -2: return "cannot reach " + cfg.mqttHost + ":" + String(cfg.mqttPort);
    case 4: return "bad username or password";
    case 5: return "not authorized";
    default: return "disconnected (code " + String(mqttLastRc) + ")";
  }
}

static void mqttDiscovery() {
  struct S { const char *id, *name, *unit, *icon, *cls; };
  static const S defs[] = {
    {"spy",       "S&P 500 change",        "%",   "mdi:chart-line",       "measurement"},
    {"spy_price", "SPY price",             "USD", "mdi:currency-usd",     "measurement"},
    {"avg",       "Weighted avg change",   "%",   "mdi:chart-areaspline", "measurement"},
    {"adv",       "Advancers",             "",    "mdi:arrow-up-bold",    "measurement"},
    {"dec",       "Decliners",             "",    "mdi:arrow-down-bold",  "measurement"},
    {"gainer",    "Top gainer",            "",    "mdi:trending-up",      ""},
    {"loser",     "Top loser",             "",    "mdi:trending-down",    ""},
    {"market",    "Market status",         "",    "mdi:clock-outline",    ""},
    {"loaded",    "Quotes loaded",         "",    "mdi:database",         "measurement"},
  };
  const String id = mqttDevId(), base = mqttBase();
  String dev = "{\"ids\":[" + jsonStr(id) + "],\"name\":\"S&P 500 Heatmap\",\"mdl\":\"ESP32-C3\","
               "\"mf\":\"DIY\",\"cu\":" + jsonStr("http://" + WiFi.localIP().toString() + "/") + "}";
  for (const S& d : defs) {
    String p = "{\"name\":" + jsonStr(d.name) + ",\"uniq_id\":" + jsonStr(id + "_" + d.id) +
               ",\"stat_t\":" + jsonStr(base + "/state") +
               ",\"val_tpl\":" + jsonStr(String("{{ value_json.") + d.id + " }}") +
               ",\"avty_t\":" + jsonStr(base + "/status") + ",\"ic\":" + jsonStr(d.icon);
    if (*d.unit) p += ",\"unit_of_meas\":" + jsonStr(d.unit);
    if (*d.cls) p += ",\"stat_cla\":" + jsonStr(d.cls);
    p += ",\"dev\":" + dev + "}";
    mqtt.publish(("homeassistant/sensor/" + id + "/" + d.id + "/config").c_str(), p.c_str(), true);
  }
}

static void mqttPublishState() {
  Summary s = summarize();
  char mover[24];
  String j = "{";
  j += "\"avg\":" + jsonFloat(s.avg);
  if (spyT) j += ",\"spy\":" + jsonFloat(spyChg) + ",\"spy_price\":" + jsonFloat(spyPrice);
  j += ",\"adv\":" + String(s.adv) + ",\"dec\":" + String(s.dec);
  if (s.top >= 0) { snprintf(mover, sizeof mover, "%s %+.2f%%", STOCKS[s.top].sym, live[s.top].chg); j += ",\"gainer\":" + jsonStr(mover); }
  if (s.bottom >= 0) { snprintf(mover, sizeof mover, "%s %+.2f%%", STOCKS[s.bottom].sym, live[s.bottom].chg); j += ",\"loser\":" + jsonStr(mover); }
  j += ",\"market\":" + jsonStr(mktName(curMkt));
  j += ",\"loaded\":" + String(quotesReady);
  j += "}";
  mqtt.publish((mqttBase() + "/state").c_str(), j.c_str(), true);
}

// Call from loop(). Reconnects at most every 30 s; publishes every 60 s.
static void mqttLoop() {
  if (!cfg.mqttOn || cfg.mqttHost.isEmpty() || WiFi.status() != WL_CONNECTED) return;
  if (!mqtt.connected()) {
    if (mqttEverTried && millis() - mqttLastTry < 30000) return;
    mqttLastTry = millis();
    mqttEverTried = true;
    mqtt.setServer(cfg.mqttHost.c_str(), cfg.mqttPort);
    mqtt.setBufferSize(1024);
    mqtt.setSocketTimeout(5);
    mqttNet.setTimeout(5000);
    const String status = mqttBase() + "/status";
    bool ok = mqtt.connect(mqttDevId().c_str(),
                           cfg.mqttUser.isEmpty() ? nullptr : cfg.mqttUser.c_str(),
                           cfg.mqttUser.isEmpty() ? nullptr : cfg.mqttPass.c_str(),
                           status.c_str(), 0, true, "offline");
    mqttLastRc = mqtt.state();
    if (!ok) { logf("MQTT: %s", mqttStatusText().c_str()); return; }
    logf("MQTT connected to %s", cfg.mqttHost.c_str());
    mqtt.publish(status.c_str(), "online", true);
    mqttDiscovery();
    mqttLastPub = 0;
  }
  mqtt.loop();
  if ((mqttLastPub == 0 || millis() - mqttLastPub > 60000) && (spyT || millis() > 180000)) {
    mqttLastPub = millis();
    mqttPublishState();
  }
}
