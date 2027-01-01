// Bitmap font format produced by tools/make_font.py.
#pragma once
#include <stdint.h>

struct Glyph {
  uint16_t cp;        // Unicode code point
  uint16_t offset;    // into bitmap
  uint8_t  w, h;      // bitmap size
  uint8_t  adv;       // horizontal advance
  int8_t   xo, yo;    // offset of bitmap top-left from pen position on the baseline
};

struct Font {
  const uint8_t *bitmap;
  const Glyph   *glyphs;   // sorted by cp
  uint16_t       count;
  uint8_t        lineHeight;
  uint8_t        ascent;   // baseline distance from line top
};

// Typographic substitutes for characters the font lacks.
static inline uint32_t fontFallback(uint32_t cp) {
  switch (cp) {
    case 0x00A0: return ' ';                     // no-break space
    case 0x2212: return '-';                     // minus
    case 0x2043: case 0x2027: return 0x2022;     // bullets
    case 0x02BC: case 0x2019: return 0x2019;
    case 0x02C6: return '^';
    case 0x02DC: return '~';
    case 0x2000: case 0x2001: case 0x2002: case 0x2003: case 0x2004: case 0x2005:
    case 0x2006: case 0x2007: case 0x2008: case 0x2009: case 0x200A: case 0x202F:
      return ' ';
    default: return '?';
  }
}

static inline const Glyph *fontFind(const Font &f, uint32_t cp) {
  int lo = 0, hi = f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    uint16_t c = f.glyphs[mid].cp;
    if (c == cp) return &f.glyphs[mid];
    if (c < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}

static inline const Glyph *fontGlyph(const Font &f, uint32_t cp) {
  if (cp >= 0x20 && cp < 0x7F && f.glyphs[cp - 0x20].cp == cp) return &f.glyphs[cp - 0x20];
  const Glyph *g = fontFind(f, cp);
  if (!g) g = fontFind(f, fontFallback(cp));
  if (!g) g = fontFind(f, '?');
  return g;
}
