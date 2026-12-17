// market.h - US stock market session (NYSE hours, weekends, holidays).
// The device clock runs on US Eastern time (set in setup with configTzTime).
#pragma once
#include <time.h>
#include <stdint.h>

enum Mkt : uint8_t { MKT_UNKNOWN, MKT_CLOSED, MKT_PRE, MKT_OPEN, MKT_POST };

static const char* const US_EASTERN_TZ = "EST5EDT,M3.2.0,M11.1.0";

// NYSE full-day holidays (YYYYMMDD). Extend this list when 2029 dates are published.
static const uint32_t NYSE_HOLIDAYS[] = {
  20260101, 20260119, 20260216, 20260403, 20260525, 20260619, 20260703, 20260907, 20261126, 20261225,
  20270101, 20270118, 20270215, 20270326, 20270531, 20270618, 20270705, 20270906, 20271125, 20271224,
  20280117, 20280221, 20280414, 20280529, 20280619, 20280704, 20280904, 20281123, 20281225,
};
// Early closes at 1:00 pm ET.
static const uint32_t NYSE_EARLY_CLOSE[] = { 20261127, 20261224, 20271126, 20280703, 20281124 };

static bool inList(const uint32_t* list, size_t n, uint32_t v) {
  for (size_t i = 0; i < n; i++) if (list[i] == v) return true;
  return false;
}

static Mkt marketState(time_t now) {
  struct tm t;
  localtime_r(&now, &t);
  if (t.tm_year < 124) return MKT_UNKNOWN;  // clock not synced yet
  uint32_t ymd = (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
  if (t.tm_wday == 0 || t.tm_wday == 6) return MKT_CLOSED;
  if (inList(NYSE_HOLIDAYS, sizeof NYSE_HOLIDAYS / sizeof *NYSE_HOLIDAYS, ymd)) return MKT_CLOSED;
  int m = t.tm_hour * 60 + t.tm_min;
  int close = inList(NYSE_EARLY_CLOSE, sizeof NYSE_EARLY_CLOSE / sizeof *NYSE_EARLY_CLOSE, ymd) ? 13 * 60 : 16 * 60;
  if (m < 4 * 60) return MKT_CLOSED;
  if (m < 9 * 60 + 30) return MKT_PRE;
  if (m < close) return MKT_OPEN;
  if (m < 20 * 60) return MKT_POST;
  return MKT_CLOSED;
}

static const char* mktName(Mkt m) {
  switch (m) {
    case MKT_OPEN: return "open";
    case MKT_PRE: return "pre";
    case MKT_POST: return "post";
    case MKT_CLOSED: return "closed";
    default: return "unknown";
  }
}
