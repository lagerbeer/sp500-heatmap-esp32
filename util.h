// util.h - small JSON helpers.
#pragma once
#include <Arduino.h>

// Pull a number for "key": out of a flat JSON text. Returns false on null/missing.
static bool jsonNum(const String& body, const char* key, float& out) {
  String k = String('"') + key + "\":";
  int i = body.indexOf(k);
  if (i < 0) return false;
  const char* p = body.c_str() + i + k.length();
  while (*p == ' ') p++;
  char* end;
  float v = strtof(p, &end);
  if (end == p) return false;  // "null" or garbage
  out = v;
  return true;
}

// Quote and escape a string for JSON output.
static String jsonStr(const char* s) {
  String o = "\"";
  for (; *s; s++) {
    char c = *s;
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o + "\"";
}
static String jsonStr(const String& s) { return jsonStr(s.c_str()); }

static String jsonFloat(float v, int decimals = 2) {
  if (isnan(v) || isinf(v)) return "null";
  return String(v, decimals);
}
