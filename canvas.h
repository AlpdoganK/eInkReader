// 1-bit frame buffer in the SSD1680's native RAM layout, drawn in landscape.
#pragma once
#include <stdint.h>
#include <string.h>
#include "font.h"

// Panel RAM geometry (native portrait).
constexpr int EPD_W = 122;
constexpr int EPD_H = 250;
constexpr int EPD_ROW_BYTES = (EPD_W + 7) / 8;            // 16
constexpr int EPD_BUF_SIZE  = EPD_ROW_BYTES * EPD_H;       // 4000

// Logical landscape screen.
constexpr int SCREEN_W = 250;
constexpr int SCREEN_H = 122;

struct Canvas {
  uint8_t buf[EPD_BUF_SIZE];
  bool flip = false;               // rotate 180 degrees

  void clear() { memset(buf, 0xFF, sizeof(buf)); }   // 1 = white

  inline void set(int x, int y, bool black) {
    if ((unsigned)x >= (unsigned)SCREEN_W || (unsigned)y >= (unsigned)SCREEN_H) return;
    int px, py;
    if (!flip) { px = EPD_W - 1 - y; py = x; }              // same as Adafruit GFX rotation 1
    else       { px = y;             py = EPD_H - 1 - x; }  // rotation 3
    uint8_t &b = buf[py * EPD_ROW_BYTES + (px >> 3)];
    uint8_t m = 0x80 >> (px & 7);
    if (black) b &= ~m; else b |= m;
  }

  void fillRect(int x, int y, int w, int h, bool black) {
    for (int j = y; j < y + h; j++)
      for (int i = x; i < x + w; i++) set(i, j, black);
  }
  void hline(int x, int y, int w, bool black) { fillRect(x, y, w, 1, black); }
  void rect(int x, int y, int w, int h, bool black) {
    fillRect(x, y, w, 1, black); fillRect(x, y + h - 1, w, 1, black);
    fillRect(x, y, 1, h, black); fillRect(x + w - 1, y, 1, h, black);
  }

  // Draws one glyph with its pen position at (x, baseline). Returns advance.
  int glyph(const Font &f, uint32_t cp, int x, int baseline, bool black = true) {
    const Glyph *g = fontGlyph(f, cp);
    if (!g) return 0;
    const uint8_t *bm = f.bitmap + g->offset;
    int bit = 0;
    for (int j = 0; j < g->h; j++)
      for (int i = 0; i < g->w; i++, bit++)
        if (bm[bit >> 3] & (0x80 >> (bit & 7))) set(x + g->xo + i, baseline + g->yo + j, black);
    return g->adv;
  }
};

// ---- UTF-8 helpers for short strings (titles, UI text) ----
static inline uint32_t utf8Next(const char *&s) {
  uint8_t c = (uint8_t)*s++;
  if (c < 0x80) return c;
  int n = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC0) ? 1 : 0;
  if (n == 0) return c;                              // stray byte: treat as Latin-1
  uint32_t cp = c & (0x3F >> n);
  for (int i = 0; i < n; i++) {
    if (((uint8_t)*s & 0xC0) != 0x80) return '?';
    cp = (cp << 6) | ((uint8_t)*s++ & 0x3F);
  }
  return cp;
}

static inline int textWidth(const Font &f, const char *s) {
  int w = 0;
  while (*s) { const Glyph *g = fontGlyph(f, utf8Next(s)); if (g) w += g->adv; }
  return w;
}

// Draws UTF-8 text, clipped (with an ellipsis) to maxW pixels. Returns end x.
static inline int drawText(Canvas &c, const Font &f, const char *s, int x, int baseline,
                           bool black = true, int maxW = 10000) {
  int ellW = textWidth(f, "\xE2\x80\xA6");
  int start = x;
  if (textWidth(f, s) <= maxW) ellW = 0;
  while (*s) {
    const char *p = s;
    uint32_t cp = utf8Next(p);
    const Glyph *g = fontGlyph(f, cp);
    int adv = g ? g->adv : 0;
    if (x + adv - start > maxW - ellW) { x += c.glyph(f, 0x2026, x, baseline, black); break; }
    x += c.glyph(f, cp, x, baseline, black);
    s = p;
  }
  return x;
}
