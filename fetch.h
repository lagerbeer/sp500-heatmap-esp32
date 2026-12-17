// fetch.h - background task that keeps live[] up to date.
//
// Primary source: Finnhub (free key, 60 calls/min). Backup: Yahoo Finance's public
// chart endpoint (unofficial; used only when a Finnhub call fails or is rate-limited,
// or for everything if the Finnhub key is rejected).
//
// Schedule, one API call per tick (cfg.gap ms apart):
//   * every 20th tick: SPY (S&P 500 ETF) for the index change
//   * profile (market cap): every 2nd tick while caps are missing, else every 10th
//   * otherwise a quote, alternating between the TOP_COUNT largest stocks and the rest,
//     so the big tiles refresh ~4x faster than the small ones.
// Polling slows down when the market is closed (after one full refresh of closing prices).
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Update.h>
#include "util.h"
#include "applog.h"
#include "stocks.h"
#include "settings.h"
#include "market.h"

enum : uint8_t { LV_OK = 1, LV_YAHOO = 2, LV_CAP_LIVE = 4 };

struct Live {
  float cap;     // $B; 0 = unknown
  float price;
  float chg;     // %
  uint32_t t;    // epoch of last quote
  uint8_t flags;
};

static Live live[N_STOCKS];
static float spyPrice = 0, spyChg = 0;
static uint32_t spyT = 0;

static volatile Mkt curMkt = MKT_UNKNOWN;
static uint32_t lastUpdate = 0;           // epoch of the newest quote
static uint32_t quotesReady = 0, capsMissing = 0;
static uint32_t callsOk = 0, callsErr = 0, yahooOk = 0;
static uint32_t lastOkMs = 0, fetchHeartbeatMs = 0;
static bool capsDirty = false;
static char lastErr[64] = "";

static const uint32_t CLOSED_GAP_MS = 30000;

static void initLive() {
  float saved[N_STOCKS];
  bool haveSaved = loadCaps(saved);
  capsMissing = 0;
  for (size_t i = 0; i < N_STOCKS; i++) {
    float c = (haveSaved && saved[i] > 0) ? saved[i] : STOCKS[i].capB;
    live[i] = {c, 0, 0, 0, 0};
    if (c <= 0) capsMissing++;
  }
  logf("Market caps: %s, %u still unknown", haveSaved ? "restored from flash" : "built-in estimates",
       (unsigned)capsMissing);
}

static void noteError(const char* sym, const char* what, int code) {
  callsErr++;
  const char* why = code == 401 ? "invalid API key" : code == 403 ? "access denied"
                  : code == 429 ? "rate limited" : nullptr;
  if (why) snprintf(lastErr, sizeof lastErr, "%s %s: %s", sym, what, why);
  else if (code < 0) snprintf(lastErr, sizeof lastErr, "%s %s: %s", sym, what, HTTPClient::errorToString(code).c_str());
  else snprintf(lastErr, sizeof lastErr, "%s %s: HTTP %d", sym, what, code);
  logf("%s", lastErr);
}

// ---------------- Finnhub ----------------
static WiFiClientSecure fhNet;
static HTTPClient fh;
static uint32_t fhPausedUntil = 0;  // millis; Finnhub skipped (rate limit / bad key) until then

static bool finnhubUsable() {
  return !cfg.key.isEmpty() && (int32_t)(millis() - fhPausedUntil) >= 0;
}

// GET a Finnhub path; returns the HTTP code (body filled on 200).
static int finnhubGet(const String& path, String& body) {
  if (!fh.begin(fhNet, "https://finnhub.io/api/v1/" + path + "&token=" + cfg.key)) return -1;
  int code = fh.GET();
  if (code == 200) body = fh.getString();
  fh.end();
  if (code == 429) fhPausedUntil = millis() + 15000;
  if (code == 401 || code == 403) fhPausedUntil = millis() + 600000;
  return code;
}

static bool finnhubQuote(const char* sym, float& price, float& chg) {
  String body;
  int code = finnhubGet(String("quote?symbol=") + sym, body);
  if (code != 200) { noteError(sym, "Finnhub quote", code); return false; }
  float c, dp;
  if (jsonNum(body, "c", c) && c > 0 && jsonNum(body, "dp", dp)) { price = c; chg = dp; return true; }
  noteError(sym, "Finnhub quote", 0);  // symbol unknown to Finnhub (returns zeros)
  return false;
}

// ---------------- Yahoo (backup) ----------------
static bool yahooQuote(const char* sym, float& price, float& chg) {
  String ysym(sym);
  ysym.replace('.', '-');  // BRK.B -> BRK-B
  WiFiClientSecure net;
  net.setInsecure();
  HTTPClient http;
  http.setTimeout(8000);
  http.setUserAgent("Mozilla/5.0");
  if (!http.begin(net, "https://query1.finance.yahoo.com/v8/finance/chart/" + ysym + "?range=1d&interval=1d")) return false;
  int code = http.GET();
  String body = code == 200 ? http.getString() : String();
  http.end();
  if (code != 200) { noteError(sym, "Yahoo", code); return false; }
  float p, pc, pct;
  if (!jsonNum(body, "regularMarketPrice", p) || p <= 0) { noteError(sym, "Yahoo", 0); return false; }
  if (jsonNum(body, "regularMarketChangePercent", pct)) chg = pct;
  else if (jsonNum(body, "chartPreviousClose", pc) && pc > 0) chg = (p / pc - 1.0f) * 100.0f;
  else { noteError(sym, "Yahoo", 0); return false; }
  price = p;
  yahooOk++;
  return true;
}

// Quote from Finnhub, falling back to Yahoo. src gets LV_YAHOO if Yahoo answered.
static bool getQuote(const char* sym, float& price, float& chg, uint8_t& src) {
  src = 0;
  if (finnhubUsable() && finnhubQuote(sym, price, chg)) return true;
  if (cfg.yahoo && yahooQuote(sym, price, chg)) { src = LV_YAHOO; return true; }
  return false;
}

static void quoteStock(size_t i) {
  float p, c;
  uint8_t src;
  if (!getQuote(STOCKS[i].sym, p, c, src)) return;
  callsOk++;
  lastOkMs = millis();
  uint32_t now = time(nullptr);
  live[i].price = p;
  live[i].chg = c;
  live[i].t = now;
  if (!(live[i].flags & LV_OK)) quotesReady++;
  live[i].flags = (live[i].flags & LV_CAP_LIVE) | LV_OK | src;
  lastUpdate = now;
}

static void quoteSpy() {
  float p, c;
  uint8_t src;
  if (!getQuote("SPY", p, c, src)) return;
  callsOk++;
  lastOkMs = millis();
  spyPrice = p;
  spyChg = c;
  spyT = time(nullptr);
}

static void profileStock(size_t i) {
  if (!finnhubUsable()) return;  // Yahoo has no keyless market-cap endpoint
  String body;
  int code = finnhubGet(String("stock/profile2?symbol=") + STOCKS[i].sym, body);
  if (code != 200) { noteError(STOCKS[i].sym, "profile", code); return; }
  callsOk++;
  lastOkMs = millis();
  float v;
  if (jsonNum(body, "marketCapitalization", v) && v > 0) {
    if (live[i].cap <= 0 && capsMissing) capsMissing--;
    live[i].cap = v / 1000.0f;  // $M -> $B
    live[i].flags |= LV_CAP_LIVE;
    capsDirty = true;  // saved to flash by the main loop
  } else if (live[i].cap <= 0) {
    // No cap available (e.g. symbol not covered): use a small placeholder so we stop asking.
    live[i].cap = 5;
    if (capsMissing) capsMissing--;
  }
}

static size_t nextMissingCap(size_t from) {
  for (size_t k = 0; k < N_STOCKS; k++) {
    size_t i = (from + k) % N_STOCKS;
    if (live[i].cap <= 0) return i;
  }
  return from % N_STOCKS;
}

// Rough time for one stock to be refreshed again, used to flag stale tiles.
static uint32_t refreshCycleSec(size_t i) {
  const float share = capsMissing ? 0.45f : 0.85f;  // fraction of ticks that are quotes
  const float gapS = cfg.gap / 1000.0f;
  if (TOP_COUNT >= N_STOCKS) return N_STOCKS / share * gapS;
  const size_t group = i < TOP_COUNT ? TOP_COUNT : N_STOCKS - TOP_COUNT;
  return group * 2 / share * gapS;
}

static bool isStale(size_t i, uint32_t now) {
  if (!(live[i].flags & LV_OK) || cfg.demo || now < 1700000000) return false;
  uint32_t age = now - live[i].t;
  if (curMkt == MKT_OPEN) return age > max<uint32_t>(600, refreshCycleSec(i) * 5 / 2);
  return age > 4 * 86400;  // closed: last session's prices are fine unless days old
}

static void fetchTask(void*) {
  fhNet.setInsecure();  // public market data; certificate pinning not worth the flash
  fh.setReuse(true);    // keep the TLS session alive between calls
  fh.setTimeout(8000);

  uint32_t tick = 0, qn = 0, fastLeft = 0;
  size_t ti = 0, ri = 0, pi = 0;
  Mkt prev = MKT_UNKNOWN;

  for (;;) {
    fetchHeartbeatMs = millis();
    if (WiFi.status() != WL_CONNECTED || Update.isRunning()) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }

    Mkt m = marketState(time(nullptr));
    if (m != prev) {
      if (prev != MKT_UNKNOWN || m != MKT_UNKNOWN) logf("Market is %s", mktName(m));
      if (m == MKT_CLOSED) fastLeft = 2 * N_STOCKS + 50;  // one full pass for closing prices
      prev = m;
      curMkt = m;
    }

    tick++;
    if (tick % 20 == 0) {
      quoteSpy();
    } else if ((capsMissing && finnhubUsable() && (tick & 1)) || tick % 10 == 5) {
      pi = capsMissing ? nextMissingCap(pi) : pi % N_STOCKS;
      profileStock(pi);
      pi++;
    } else {
      size_t i;
      if (TOP_COUNT >= N_STOCKS) i = ti++ % N_STOCKS;
      else if (qn++ % 2 == 0) i = ti++ % TOP_COUNT;
      else i = TOP_COUNT + ri++ % (N_STOCKS - TOP_COUNT);
      quoteStock(i);
      if (fastLeft) fastLeft--;
    }

    uint32_t wait = cfg.gap;
    if (!capsMissing && quotesReady >= N_STOCKS) {
      if (m == MKT_CLOSED && !fastLeft) wait = max(cfg.gap, CLOSED_GAP_MS);
      else if (m == MKT_PRE || m == MKT_POST) wait = cfg.gap * 2;
    }
    vTaskDelay(pdMS_TO_TICKS(wait));
  }
}

// Demo mode: random-walk prices so the page can be tried without an API key.
static void demoTask(void*) {
  for (size_t i = 0; i < N_STOCKS; i++) {
    live[i].price = 20 + (esp_random() % 500);
    live[i].chg = ((int)(esp_random() % 700) - 300) / 100.0f;
    live[i].flags |= LV_OK;
    if (live[i].cap <= 0) live[i].cap = 5 + esp_random() % 40;
  }
  quotesReady = N_STOCKS;
  capsMissing = 0;
  spyPrice = 600;
  for (;;) {
    fetchHeartbeatMs = millis();
    curMkt = marketState(time(nullptr));
    uint32_t now = time(nullptr);
    for (int n = 0; n < 25; n++) {
      size_t i = esp_random() % N_STOCKS;
      float step = ((int)(esp_random() % 61) - 30) / 100.0f;
      live[i].chg = constrain(live[i].chg + step, -12.0f, 12.0f);
      live[i].price *= 1.0f + step / 100.0f;
      live[i].t = now;
    }
    spyChg = constrain(spyChg + ((int)(esp_random() % 21) - 10) / 100.0f, -4.0f, 4.0f);
    spyT = now;
    lastUpdate = now;
    lastOkMs = millis();
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}

// ---------------- summary (shared by the web page, MQTT) ----------------
struct Summary {
  int adv = 0, dec = 0, unch = 0;
  float avg = 0;  // market-cap weighted % change
  int top = -1, bottom = -1;
};

static Summary summarize() {
  Summary s;
  double wsum = 0, w = 0;
  for (size_t i = 0; i < N_STOCKS; i++) {
    const Live& L = live[i];
    if (!(L.flags & LV_OK)) continue;
    if (L.chg > 0.005f) s.adv++;
    else if (L.chg < -0.005f) s.dec++;
    else s.unch++;
    if (L.cap > 0) { wsum += L.chg * L.cap; w += L.cap; }
    if (s.top < 0 || L.chg > live[s.top].chg) s.top = i;
    if (s.bottom < 0 || L.chg < live[s.bottom].chg) s.bottom = i;
  }
  s.avg = w > 0 ? wsum / w : 0;
  return s;
}
