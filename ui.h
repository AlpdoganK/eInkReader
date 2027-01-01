// Screen layouts shared by the firmware and the desktop simulator.
#pragma once
#include <stdio.h>
#include "textlayout.h"
#include "font_small.h"
#include "font_medium.h"
#include "font_large.h"
#include "font_ui.h"
#include "font_ui_bold.h"
#include "font_tiny.h"

static const Font *const BODY_FONTS[] = {&font_small, &font_medium, &font_large};
static const char *const SIZE_NAMES[] = {"Small", "Medium", "Large"};
constexpr int SIZE_COUNT = 3;

constexpr int STATUS_H  = 11;   // status bar at the bottom of a reading page
constexpr int MARGIN_X  = 5;

static inline LayoutCfg readerLayout(int size, bool reflow) {
  const Font *f = BODY_FONTS[size];
  int avail = SCREEN_H - STATUS_H - 1;
  int lines = avail / f->lineHeight;
  int top = (avail - lines * f->lineHeight) / 2 + 1;   // centre the text block vertically
  return LayoutCfg{f, MARGIN_X, top, SCREEN_W - 2 * MARGIN_X, lines, f->lineHeight, reflow};
}

// Reading page: text + status bar (title, progress line, page numbers).
static inline void drawReaderPage(Canvas &c, TextSource &src, const LayoutCfg &L, uint32_t start,
                                  const char *title, int page, int pageCount) {
  c.clear();
  layoutPage(src, L, start, &c);

  const int lineY = SCREEN_H - STATUS_H - 1;
  // Separator doubles as a progress bar: dotted track, thick solid line up to the current page.
  int done = pageCount > 1 ? (SCREEN_W * page) / (pageCount - 1) : SCREEN_W;
  for (int x = 0; x < SCREEN_W; x++) if (x < done || (x & 1) == 0) c.set(x, lineY, true);
  if (done > 0) c.hline(0, lineY - 1, done, true);

  char num[24];
  snprintf(num, sizeof(num), "%d / %d", page + 1, pageCount);
  int nw = textWidth(font_tiny, num);
  const int base = SCREEN_H - 2;
  drawText(c, font_tiny, num, SCREEN_W - MARGIN_X - nw, base);
  drawText(c, font_tiny, title, MARGIN_X, base, true, SCREEN_W - 2 * MARGIN_X - nw - 10);
}

// ---- Library / menu ----
struct MenuRow {
  const char *label;
  const char *right;   // small right-aligned note ("42%", "new", ...), may be empty
  bool separator;      // draw a rule above this row
};

constexpr int HEADER_H = 14;
constexpr int ROW_H    = 15;
constexpr int VISIBLE_ROWS = (SCREEN_H - HEADER_H) / ROW_H;   // 7

static inline void drawMenu(Canvas &c, const char *heading, const char *hint,
                            const MenuRow *rows, int count, int selected) {
  c.clear();
  c.fillRect(0, 0, SCREEN_W, HEADER_H - 2, true);
  drawText(c, font_ui_bold, heading, MARGIN_X, 10, false, 120);
  drawText(c, font_tiny, hint, SCREEN_W - MARGIN_X - textWidth(font_tiny, hint), 9, false);

  int first = 0;
  if (selected >= VISIBLE_ROWS) first = selected - VISIBLE_ROWS + 1;
  for (int i = 0; i < VISIBLE_ROWS && first + i < count; i++) {
    const MenuRow &r = rows[first + i];
    int y = HEADER_H + i * ROW_H;
    bool sel = (first + i == selected);
    if (sel) c.fillRect(0, y, SCREEN_W, ROW_H - 1, true);
    if (r.separator && !sel) for (int x = MARGIN_X; x < SCREEN_W - MARGIN_X; x += 2) c.set(x, y, true);
    int rw = (r.right && *r.right) ? textWidth(font_tiny, r.right) : 0;
    if (rw) drawText(c, font_tiny, r.right, SCREEN_W - MARGIN_X - rw, y + 11, !sel);
    drawText(c, font_ui, r.label, MARGIN_X, y + 11, !sel, SCREEN_W - 2 * MARGIN_X - rw - 8);
  }
  // scrollbar on the right edge when the list doesn't fit
  if (count > VISIBLE_ROWS) {
    int trackY = HEADER_H, trackH = SCREEN_H - HEADER_H;
    int barH = trackH * VISIBLE_ROWS / count;
    int barY = trackY + (trackH - barH) * first / (count - VISIBLE_ROWS);
    c.fillRect(SCREEN_W - 2, trackY, 2, trackH, false);
    c.fillRect(SCREEN_W - 2, barY, 2, barH, true);
  }
}

// Centered message screen: heading plus up to a few lines of body text.
static inline void drawMessage(Canvas &c, const char *heading, const char *const *lines, int n) {
  c.clear();
  int totalH = 18 + n * font_ui.lineHeight;
  int y = (SCREEN_H - totalH) / 2;
  int hw = textWidth(font_medium, heading);
  drawText(c, font_medium, heading, (SCREEN_W - hw) / 2, y + font_medium.ascent);
  c.hline((SCREEN_W - hw) / 2, y + 16, hw, true);
  y += 20;
  for (int i = 0; i < n; i++) {
    int w = textWidth(font_ui, lines[i]);
    drawText(c, font_ui, lines[i], (SCREEN_W - w) / 2, y + font_ui.ascent, true, SCREEN_W - 8);
    y += font_ui.lineHeight;
  }
}
