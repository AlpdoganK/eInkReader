// Word-wrapping text layout over a byte source (a file on the device, memory in the simulator).
//
// A page position is a byte offset plus a "starts a paragraph" flag (bit 31),
// so any page can be laid out again from its start alone. That lets the reader
// paginate a book once into a list of page starts, then render any page on demand.
#pragma once
#include <stdint.h>
#include "canvas.h"

struct TextSource {
  virtual uint32_t size() = 0;
  virtual int at(uint32_t pos) = 0;   // byte at pos, or -1 past the end
  virtual ~TextSource() {}
};

constexpr uint32_t PARA_FLAG = 0x80000000u;
static inline uint32_t posOf(uint32_t p) { return p & ~PARA_FLAG; }

struct LayoutCfg {
  const Font *font;
  int x0, y0;        // top-left of the text block
  int width;
  int lines;         // lines per page
  int indent;        // first-line indent of a paragraph
  bool reflow;       // hard-wrapped text: single newline = space, blank line = paragraph
};

// Character classes the layout cares about.
enum : uint8_t { C_CHAR, C_SPACE, C_NL, C_PAGE, C_SKIP, C_EOF };

struct Decoded { uint32_t cp; uint8_t len; uint8_t cls; };

static inline Decoded decodeAt(TextSource &src, uint32_t pos) {
  int b = src.at(pos);
  if (b < 0) return {0, 0, C_EOF};
  uint32_t cp = (uint32_t)b;
  uint8_t len = 1;
  if (b >= 0xC0) {
    int n = (b >= 0xF0) ? 3 : (b >= 0xE0) ? 2 : 1;
    uint32_t v = b & (0x3F >> n);
    bool ok = true;
    for (int i = 1; i <= n; i++) {
      int c = src.at(pos + i);
      if (c < 0 || (c & 0xC0) != 0x80) { ok = false; break; }
      v = (v << 6) | (c & 0x3F);
    }
    if (ok) { cp = v; len = n + 1; }   // else: lone byte, shown as Latin-1
  }
  uint8_t cls = C_CHAR;
  switch (cp) {
    case ' ': case '\t': cls = C_SPACE; break;
    case '\n': cls = C_NL; break;
    case '\f': cls = C_PAGE; break;
    case 0x00AD: case 0xFEFF: case 0x200B: case 0x200C: case 0x200D: case 0x2060:
      cls = C_SKIP; break;
    case '_': {
      // Gutenberg marks italics as _word_: hide underscores touching a letter,
      // keep runs like "____" used as rules.
      int prev = pos ? src.at(pos - 1) : -1, next = src.at(pos + 1);
      auto alnum = [](int c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c >= 0x80; };
      if ((alnum(prev) && next != '_') || (alnum(next) && prev != '_')) cls = C_SKIP;
      break;
    }
    default:
      if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) cls = C_SKIP;   // \r and other controls
  }
  return {cp, len, cls};
}

static inline int advOf(const Font &f, uint32_t cp) {
  const Glyph *g = fontGlyph(f, cp);
  return g ? g->adv : 0;
}

// Lays out (and draws, if canvas is given) one page starting at `start`.
// Returns the start of the following page; *linesOut gets the number of lines used.
static uint32_t layoutPage(TextSource &src, const LayoutCfg &L, uint32_t start,
                           Canvas *cv, int *linesOut = nullptr) {
  const Font &F = *L.font;
  const int spaceW = advOf(F, ' ');
  uint32_t pos = posOf(start);
  bool para = (start & PARA_FLAG) != 0;
  int line = 0;
  bool pageEnd = false;

  while (line < L.lines && !pageEnd) {
    // ---- Skip whitespace before the first word of the line ----
    for (;;) {
      Decoded d = decodeAt(src, pos);
      if (d.cls == C_SPACE || d.cls == C_SKIP) { pos += d.len; continue; }
      if (d.cls == C_NL) {
        pos += d.len;
        if (!L.reflow) { para = true; continue; }
        // reflow: a newline followed by another newline (blank line) is a paragraph break
        uint32_t p = pos;
        Decoded e = decodeAt(src, p);
        while (e.cls == C_SPACE || e.cls == C_SKIP) { p += e.len; e = decodeAt(src, p); }
        if (e.cls == C_NL) para = true;
        continue;
      }
      if (d.cls == C_PAGE) {
        pos += d.len; para = true;
        if (line > 0) { pageEnd = true; break; }
        continue;
      }
      break;
    }
    if (pageEnd) break;
    if (decodeAt(src, pos).cls == C_EOF) break;

    const int baseline = L.y0 + F.ascent + line * F.lineHeight;
    int x = para ? L.indent : 0;
    bool hasWord = false, pendingSpace = false;
    bool nextPara = false;

    for (;;) {
      // ---- Separators ----
      Decoded d = decodeAt(src, pos);
      bool lineEnd = false;
      while (d.cls == C_SPACE || d.cls == C_SKIP || d.cls == C_NL || d.cls == C_PAGE) {
        if (d.cls == C_SPACE) { pendingSpace = true; pos += d.len; }
        else if (d.cls == C_SKIP) { pos += d.len; }
        else if (d.cls == C_PAGE) { pos += d.len; nextPara = true; pageEnd = true; lineEnd = true; break; }
        else {  // newline
          pos += d.len;
          if (!L.reflow) { nextPara = true; lineEnd = true; break; }
          uint32_t p = pos;
          Decoded e = decodeAt(src, p);
          while (e.cls == C_SPACE || e.cls == C_SKIP) { p += e.len; e = decodeAt(src, p); }
          if (e.cls == C_NL || e.cls == C_EOF) { pos = p; nextPara = true; lineEnd = true; break; }
          pendingSpace = true;
        }
        d = decodeAt(src, pos);
      }
      if (lineEnd || d.cls == C_EOF) break;

      // ---- Measure the next word ----
      uint32_t wStart = pos, wEnd = pos;
      int w = 0;
      for (;;) {
        Decoded e = decodeAt(src, wEnd);
        if (e.cls != C_CHAR && e.cls != C_SKIP) break;
        if (e.cls == C_CHAR) w += advOf(F, e.cp);
        wEnd += e.len;
        if (w > L.width) break;   // long enough to know it won't fit
      }
      int sp = (hasWord && pendingSpace) ? spaceW : 0;

      if (x + sp + w <= L.width) {
        x += sp;
        if (cv) {
          int gx = L.x0 + x;
          for (uint32_t p = wStart; p < wEnd;) {
            Decoded e = decodeAt(src, p);
            if (e.cls == C_CHAR) gx += cv->glyph(F, e.cp, gx, baseline);
            p += e.len;
          }
        }
        x += w;
        pos = wEnd;
        hasWord = true;
        pendingSpace = false;
      } else if (!hasWord) {
        // Word wider than a whole line: break it where it overflows.
        uint32_t p = wStart;
        bool any = false;
        for (;;) {
          Decoded e = decodeAt(src, p);
          if (e.cls != C_CHAR && e.cls != C_SKIP) break;
          int a = (e.cls == C_CHAR) ? advOf(F, e.cp) : 0;
          if (any && x + a > L.width) break;
          if (cv && e.cls == C_CHAR) cv->glyph(F, e.cp, L.x0 + x, baseline);
          x += a; p += e.len; any = true;
        }
        pos = p;
        break;
      } else {
        break;   // next word starts the next line
      }
    }
    para = nextPara;
    line++;
  }
  if (linesOut) *linesOut = line;
  return pos | (para ? PARA_FLAG : 0);
}

// Guess whether a text file is hard-wrapped (e.g. Project Gutenberg, ~70
// chars per line with blank lines between paragraphs) and needs reflowing.
static bool detectReflow(TextSource &src) {
  uint32_t n = src.size();
  if (n > 65536) n = 65536;
  int lines = 0, wrapped = 0, longLines = 0, len = 0;
  for (uint32_t i = 0; i < n; i++) {
    int b = src.at(i);
    if (b == '\r') continue;
    if (b == '\n') {
      if (len > 0) {
        lines++;
        if (len >= 45 && len <= 80) wrapped++;
        if (len > 85) longLines++;
      }
      len = 0;
    } else if ((b & 0xC0) != 0x80) {
      len++;
    }
  }
  if (lines < 20) return false;
  return wrapped * 10 >= lines * 5 && longLines * 20 < lines;
}

// Finds a "Title: ..." line near the top of the file (Gutenberg header, or
// added by tools/epub2txt.py). Copies it as UTF-8 into out; returns false if none.
static bool findTitle(TextSource &src, char *out, int outLen) {
  uint32_t n = src.size();
  if (n > 8192) n = 8192;
  bool lineStart = true;
  for (uint32_t i = 0; i + 6 < n; i++) {
    if (lineStart && src.at(i) == 'T' && src.at(i + 1) == 'i' && src.at(i + 2) == 't' &&
        src.at(i + 3) == 'l' && src.at(i + 4) == 'e' && src.at(i + 5) == ':') {
      uint32_t p = i + 6;
      while (src.at(p) == ' ' || src.at(p) == '\t') p++;
      int k = 0;
      for (int b = src.at(p); b >= 0 && b != '\r' && b != '\n'; b = src.at(++p)) {
        // stop before a UTF-8 sequence that would not fit whole
        int need = (b >= 0xF0) ? 4 : (b >= 0xE0) ? 3 : (b >= 0xC0) ? 2 : 1;
        if (k + need > outLen - 1) break;
        out[k++] = (char)b;
      }
      while (k > 0 && out[k - 1] == ' ') k--;
      out[k] = 0;
      return k > 0;
    }
    int b = src.at(i);
    lineStart = (b == '\n');
  }
  return false;
}
