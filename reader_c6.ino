// Mini e-book reader: Waveshare 2.13" e-Paper HAT (V3/V4, SSD1680) on an ESP32-C6 SuperMini.
// Port of ../reader (RP2350-Zero): Wi-Fi upload instead of the USB drive, plus battery sleep.
//
// Wiring:
//   VCC -> 3V3    GND  -> GND
//   DIN -> GPIO7  CLK  -> GPIO6   CS -> GPIO18
//   DC  -> GPIO19 RST  -> GPIO20  BUSY -> GPIO3 (HIGH = busy)
//   Button between GPIO2 and GND (no resistor needed)
//   Battery + -> 100k -> GPIO1 -> 100k -> GND (battery level)
// The button must stay on GPIO0-7: only those can wake the chip from deep sleep.
//
// Reading:  tap = next page   double tap = previous page   hold = library
// Library:  tap = next item (wraps around)                 hold = open item
// The LED turns blue when a hold registers.
//
// Build command and battery notes: README.md. Flash layout: partitions.csv.

#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <functional>
#include <vector>
#include <algorithm>
#include "epd.h"
#include "ui.h"
#include "events.h"
#include "webpage.h"

// ---- Settings ----
constexpr int      FULL_REFRESH_EVERY = 10;     // partial refreshes between full (anti-ghosting) refreshes
constexpr uint32_t HOLD_MS        = 600;
constexpr uint32_t DOUBLE_MS      = 300;        // a second tap within this time makes a double tap
constexpr uint32_t SAVE_DELAY_MS  = 15000;      // write reading position to flash after this much idle time
constexpr uint32_t LIGHT_SLEEP_MS = 3000;       // idle time before light sleep (wakes instantly)
constexpr uint32_t UNPLUGGED_MS  = 2000;        // USB must be gone this long before sleeping
constexpr uint32_t DEEP_SLEEP_MS  = 10 * 60000; // idle time before deep sleep (the page stays on screen)
constexpr uint32_t WIFI_IDLE_MS   = 10 * 60000; // "Add books" switches Wi-Fi off after this much inactivity
constexpr uint32_t WIFI_JOIN_MS   = 15000;
constexpr uint8_t  PIN_BUTTON = 2, PIN_LED = 8, PIN_BATTERY = 1;
constexpr int      BATTERY_DIVIDER = 2;         // 100k + 100k: the pin sees half the battery voltage
constexpr int      LOW_BATTERY_PCT = 15;        // the reading page shows a warning from here down
constexpr uint32_t BATTERY_EVERY_MS = 60000;    // reuse a measurement for this long
constexpr size_t   MAX_PAGES = 30000;
constexpr uint32_t FS_RESERVE = 65536;          // kept free for the page index and filesystem overhead

// Survives deep sleep; reset to these values by any other kind of restart.
RTC_DATA_ATTR Mode sleptIn = M_READER;
RTC_DATA_ATTR int  sel = 0;                     // highlighted library row
RTC_DATA_ATTR int  partialCount = 0;

uint32_t lastActivity = 0;

// Onboard WS2812 LED (hold feedback).
static void led(bool on) {
  static int8_t state = -1;                     // unknown until first written
  if (on == state) return;
  state = on;
  rgbLedWrite(PIN_LED, 0, 0, on ? 24 : 0);
}

// ---------------------------------------------------------------------------
// Battery level
// ---------------------------------------------------------------------------
static int batteryMillivolts() {
  analogReadMilliVolts(PIN_BATTERY);             // the first sample after a pause is unreliable
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) { sum += analogReadMilliVolts(PIN_BATTERY); delayMicroseconds(200); }
  return sum * BATTERY_DIVIDER / 32;
}

// Approximate charge of a resting LiPo cell, or -1 if there seems to be no battery.
// Reads too high while charging.
static int batteryPercent() {
  static const struct { int mv, pct; } curve[] = {
    {3300, 0}, {3600, 8}, {3700, 20}, {3750, 35}, {3800, 48}, {3900, 65}, {4000, 80}, {4150, 100}};
  static int pct = -1;
  static uint32_t readAt = 0;
  if (readAt && millis() - readAt < BATTERY_EVERY_MS) return pct;
  readAt = millis() | 1;                         // never 0, which means "not read yet"
  int mv = batteryMillivolts();
  if (mv < 2500) return pct = -1;
  if (mv <= curve[0].mv) return pct = 0;
  for (size_t i = 1; i < sizeof(curve) / sizeof(curve[0]); i++) {
    auto &a = curve[i - 1], &b = curve[i];
    if (mv < b.mv) return pct = a.pct + (mv - a.mv) * (b.pct - a.pct) / (b.mv - a.mv);
  }
  return pct = 100;
}

// ---------------------------------------------------------------------------
// Settings and reading positions, kept in NVS (separate from the books).
// ---------------------------------------------------------------------------
struct SavedPos { uint32_t key; uint32_t pos; };
constexpr int SAVE_SLOTS = 480;
struct Settings {
  uint32_t magic;
  uint8_t  size;        // index into BODY_FONTS
  uint8_t  flip;
  uint16_t nextSlot;
  char     lastBook[64];
  SavedPos slots[SAVE_SLOTS];
};
static_assert(sizeof(Settings) <= 4096, "settings too big");
constexpr uint32_t SETTINGS_MAGIC = 0xB00C0003;

Settings st;
Preferences prefs;
bool     stDirty = false;
uint32_t stChangedAt = 0;

static uint32_t nameKey(const char *s) {          // FNV-1a
  uint32_t h = 2166136261u;
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h ? h : 1;
}
static int findSlot(uint32_t key) {
  for (int i = 0; i < SAVE_SLOTS; i++) if (st.slots[i].key == key) return i;
  return -1;
}
static bool savedPos(const String &file, uint32_t *pos) {
  int i = findSlot(nameKey(file.c_str()));
  if (i < 0) return false;
  *pos = st.slots[i].pos;
  return true;
}
static void markChanged() { stDirty = true; stChangedAt = millis(); }
static void rememberPos(const String &file, uint32_t pos) {
  uint32_t key = nameKey(file.c_str());
  int i = findSlot(key);
  if (i < 0) { i = st.nextSlot; st.nextSlot = (st.nextSlot + 1) % SAVE_SLOTS; }
  if (st.slots[i].key == key && st.slots[i].pos == pos && strcmp(st.lastBook, file.c_str()) == 0) return;
  st.slots[i] = {key, pos};
  strlcpy(st.lastBook, file.c_str(), sizeof(st.lastBook));
  markChanged();
}
static void settingsLoad() {
  prefs.begin("reader");
  size_t got = prefs.getBytes("settings", &st, sizeof(st));
  if (got != sizeof(st) || st.magic != SETTINGS_MAGIC || st.size >= SIZE_COUNT) {
    memset(&st, 0, sizeof(st));
    st.magic = SETTINGS_MAGIC;
    st.size = 1;                                  // Medium
  }
}
static void settingsCommit() {
  if (!stDirty) return;
  bool ok = prefs.putBytes("settings", &st, sizeof(st)) == sizeof(st);
  stDirty = false;
  Serial.println(ok ? "settings saved" : "saving settings FAILED");
}

// ---------------------------------------------------------------------------
// Buffered file reader for the layout engine
// ---------------------------------------------------------------------------
struct FileSource : TextSource {
  File f;
  uint32_t sz = 0;
  uint8_t cache[4096];
  uint32_t cStart = 0, cLen = 0;

  bool open(const String &name) {
    close();
    f = LittleFS.open("/" + name, "r");
    if (!f) return false;
    sz = f.size();
    return true;
  }
  void close() { if (f) f.close(); sz = 0; cLen = 0; }
  uint32_t size() override { return sz; }
  int at(uint32_t pos) override {
    if (pos >= sz) return -1;
    if (pos - cStart >= cLen) {
      cStart = pos > 256 ? pos - 256 : 0;        // keep a little look-behind
      f.seek(cStart);
      cLen = f.read(cache, sizeof(cache));
      if (pos - cStart >= cLen) return -1;
    }
    return cache[pos - cStart];
  }
};

FileSource src;     // the open book
FileSource probe;   // for scanning titles

// Project Gutenberg files start with a licence header; begin new books after it.
static uint32_t findBodyStart(TextSource &s) {
  static const char marker[] = "*** START OF";
  uint32_t n = s.size() < 40000 ? s.size() : 40000;
  for (uint32_t i = 0; i + sizeof(marker) < n; i++) {
    uint32_t k = 0;
    while (marker[k] && s.at(i + k) == marker[k]) k++;
    if (!marker[k]) {
      uint32_t p = i + k;
      while (p < s.size() && s.at(p) != '\n') p++;
      return p;
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Library
// ---------------------------------------------------------------------------
struct BookInfo { String file, title; uint32_t size; };
std::vector<BookInfo> books;
bool libraryScanned = false;     // scanned on demand, so waking up into a book is quick

static const char WELCOME[] =
  "Title: Welcome\n"
  "Welcome to your pocket reader!\n"
  "Turning pages: tap the button to go forward a page, or tap it twice quickly to go back.\n"
  "Library: hold the button until the light turns blue to open the library. There, tap to move down the list; after the last line it starts again at the top. Hold to open the highlighted book or change the setting. Your current book is highlighted at first, so holding again takes you back to it.\n"
  "Adding books: choose \xE2\x80\x9C" "Add books (Wi-Fi)\xE2\x80\x9D at the bottom of the library and follow the steps on the screen. You can add and delete plain-text (.txt) books from a phone or computer.\n"
  "Project Gutenberg's \xE2\x80\x9CPlain Text UTF-8\xE2\x80\x9D downloads work as they are. EPUB books can be converted on the computer with tools/epub2txt.py.\n"
  "The reader remembers your page in every book, even after it loses power.\n"
  "Battery: the reader sleeps by itself and keeps the page on the screen. Just press the button to carry on. Sleep, in the library, also wipes the screen.\n"
  "You can delete this book once you have added some of your own.\n";

static bool endsWithTxt(const String &n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".txt");
}

static String bookTitle(const String &file) {
  char t[64];
  String title;
  if (probe.open(file) && findTitle(probe, t, sizeof(t))) {
    title = t;
  } else {
    title = file.substring(0, file.length() - 4);
    title.replace('_', ' ');
  }
  probe.close();
  return title;
}

// Calls fn(name, size) for every book file.
static void eachBook(const std::function<void(const String &, uint32_t)> &fn) {
  File root = LittleFS.open("/");
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    String n = f.name();
    uint32_t size = f.size();
    bool dir = f.isDirectory();
    f.close();
    if (!dir && !n.startsWith(".") && endsWithTxt(n)) fn(n, size);
  }
}

static void scanLibrary() {
  books.clear();
  eachBook([](const String &n, uint32_t size) { books.push_back({n, "", size}); });
  if (books.empty()) {
    File f = LittleFS.open("/Welcome.txt", "w");
    if (f) {
      f.print(WELCOME);
      f.close();
      books.push_back({"Welcome.txt", "", (uint32_t)strlen(WELCOME)});
    }
  }
  for (auto &b : books) b.title = bookTitle(b.file);
  std::sort(books.begin(), books.end(), [](const BookInfo &a, const BookInfo &b) {
    return strcasecmp(a.title.c_str(), b.title.c_str()) < 0;
  });
  libraryScanned = true;
  Serial.printf("library: %u books\n", (unsigned)books.size());
}

// ---------------------------------------------------------------------------
// Open book
// ---------------------------------------------------------------------------
struct OpenBook {
  bool open = false;
  String file, title;
  bool reflow = false;
  int sizeUsed = -1;
  LayoutCfg L;
  std::vector<uint32_t> pages;
  int page = 0;
} bk;

static int pageForPos(uint32_t pos) {
  auto it = std::upper_bound(bk.pages.begin(), bk.pages.end(), pos,
                             [](uint32_t p, uint32_t s) { return p < posOf(s); });
  int i = (int)(it - bk.pages.begin()) - 1;
  return i < 0 ? 0 : i;
}

// Page starts of the current book, saved so that waking up or reopening it doesn't
// mean laying out the whole book again. Bump the magic if fonts or layout change.
constexpr char     INDEX_FILE[] = "/.pages";
constexpr uint32_t INDEX_MAGIC  = 0x50470001;
struct IndexHeader { uint32_t magic, key, fileSize, textSize, reflow, count; };

static bool loadIndex() {
  File f = LittleFS.open(INDEX_FILE, "r");
  if (!f) return false;
  IndexHeader h;
  if (f.read((uint8_t *)&h, sizeof(h)) != sizeof(h) || h.magic != INDEX_MAGIC ||
      h.key != nameKey(bk.file.c_str()) || h.fileSize != src.size() || h.textSize != st.size ||
      h.count == 0 || h.count > MAX_PAGES) return false;
  bk.pages.resize(h.count);
  size_t bytes = h.count * sizeof(uint32_t);
  if (f.read((uint8_t *)bk.pages.data(), bytes) != bytes) return false;
  bk.reflow = h.reflow;
  bk.L = readerLayout(st.size, bk.reflow);
  bk.sizeUsed = st.size;
  return true;
}

static void saveIndex() {
  File f = LittleFS.open(INDEX_FILE, "w");
  if (!f) return;
  IndexHeader h{INDEX_MAGIC, nameKey(bk.file.c_str()), src.size(), st.size, bk.reflow, (uint32_t)bk.pages.size()};
  size_t bytes = bk.pages.size() * sizeof(uint32_t);
  bool ok = f.write((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
            f.write((uint8_t *)bk.pages.data(), bytes) == bytes;
  f.close();
  if (!ok) LittleFS.remove(INDEX_FILE);
}

static void paginate() {
  uint32_t t = millis();
  bk.L = readerLayout(st.size, bk.reflow);
  bk.sizeUsed = st.size;
  bk.pages.clear();
  uint32_t p = PARA_FLAG;
  while (posOf(p) < src.size() && bk.pages.size() < MAX_PAGES) {
    int n;
    uint32_t q = layoutPage(src, bk.L, p, nullptr, &n);
    if (n == 0) break;
    bk.pages.push_back(p);
    if (posOf(q) <= posOf(p)) q = posOf(p) + 1;   // never stall
    p = q;
  }
  if (bk.pages.empty()) bk.pages.push_back(0);
  Serial.printf("paginated %lu bytes into %u pages in %lu ms\n",
                (unsigned long)src.size(), (unsigned)bk.pages.size(), millis() - t);
  saveIndex();
}

static uint32_t currentPos() { return posOf(bk.pages[bk.page]); }

static bool openBook(const String &file) {
  if (!src.open(file)) { Serial.printf("can't open %s\n", file.c_str()); bk.open = false; return false; }
  bk.open = true;
  bk.file = file;
  bk.title = bookTitle(file);
  if (!loadIndex()) {
    bk.reflow = detectReflow(src);
    paginate();
  }
  uint32_t pos;
  if (!savedPos(file, &pos)) pos = findBodyStart(src);
  bk.page = pageForPos(pos);
  rememberPos(file, currentPos());
  return true;
}

static void closeBook() { src.close(); }   // keeps bk.file so it can be reopened

// ---------------------------------------------------------------------------
// Display
// ---------------------------------------------------------------------------
Canvas cv;

static void show(bool full) {
  uint32_t t = millis();
  if (full || partialCount >= FULL_REFRESH_EVERY) { epdShowFull(cv.buf); partialCount = 0; }
  else { epdShowPartial(cv.buf); partialCount++; }
  Serial.printf("refresh (%s): %lu ms\n", full ? "full" : "partial", millis() - t);
}

Mode mode = M_LIBRARY;

static void renderReader(bool full) {
  if (bk.sizeUsed != st.size) {                    // text size changed: re-paginate, keep place
    uint32_t pos = currentPos();
    paginate();
    bk.page = pageForPos(pos);
  }
  cv.flip = st.flip;
  int pct = batteryPercent();
  String status = bk.title;
  if (pct >= 0 && pct <= LOW_BATTERY_PCT) status = "Low battery: " + String(pct) + "%";
  drawReaderPage(cv, src, bk.L, bk.pages[bk.page], status.c_str(), bk.page, (int)bk.pages.size());
  show(full);
}

// Library rows: books first, then settings.
enum { ROW_SIZE, ROW_ROTATE, ROW_WIFI, ROW_SLEEP, SETTING_ROWS };

static int rowCount() { return (int)books.size() + SETTING_ROWS; }

static void renderLibrary(bool full) {
  std::vector<MenuRow> rows;
  std::vector<String> notes(books.size());
  for (size_t i = 0; i < books.size(); i++) {
    uint32_t pos;
    if (savedPos(books[i].file, &pos) && books[i].size) {
      int pct = (int)((uint64_t)pos * 100 / books[i].size);
      notes[i] = pct >= 99 ? String("done") : String(pct) + "%";
    } else {
      notes[i] = "new";
    }
    rows.push_back({books[i].title.c_str(), notes[i].c_str(), false});
  }
  String sizeLabel = String("Text size: ") + SIZE_NAMES[st.size];
  rows.push_back({sizeLabel.c_str(), "", true});
  rows.push_back({"Rotate screen", "", false});
  rows.push_back({"Add books (Wi-Fi)", "", false});
  rows.push_back({"Sleep (clear screen)", "", false});

  char heading[32];
  snprintf(heading, sizeof(heading), "Library (%u)", (unsigned)books.size());
  cv.flip = st.flip;
  int pct = batteryPercent();
  String hint = "hold: open";
  if (pct >= 0) hint += "    Battery " + String(pct) + "%";
  drawMenu(cv, heading, hint.c_str(), rows.data(), (int)rows.size(), sel);
  show(full);
}

static void renderMessage(const char *heading, std::initializer_list<const char *> lines) {
  std::vector<const char *> v(lines);
  cv.flip = st.flip;
  drawMessage(cv, heading, v.data(), (int)v.size());
  show(true);
}

static void enterLibrary() {
  if (!libraryScanned) scanLibrary();
  mode = M_LIBRARY;
  sel = 0;
  for (size_t i = 0; i < books.size(); i++) if (bk.open && books[i].file == bk.file) sel = (int)i;
  renderLibrary(true);
}

static void enterReaderOrLibrary() {
  if (bk.open) { mode = M_READER; renderReader(true); }
  else enterLibrary();
}

static void goSleep() {
  settingsCommit();
  // Black then white clears any ghost image; the panel then holds a blank screen unpowered.
  cv.clear(); cv.fillRect(0, 0, SCREEN_W, SCREEN_H, true); epdShowFull(cv.buf);
  cv.clear(); epdShowFull(cv.buf);
  partialCount = 0;
  mode = M_SLEEP;
  led(0);
  Serial.println("asleep - screen cleared, safe to switch off. Press the button to wake.");
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------
static Event queue[8];
static volatile uint8_t qHead = 0, qTail = 0;
static void push(Event e) {
  uint8_t n = (qHead + 1) % 8;
  if (n != qTail) { queue[qHead] = e; qHead = n; }
}
static Event pop() {
  if (qHead == qTail) return E_NONE;
  Event e = queue[qTail]; qTail = (qTail + 1) % 8;
  return e;
}

// The push button to GND (active low, internal pull-up). A hold is reported as soon as
// HOLD_MS has passed; letting go after a hold reports nothing more. While reading, a tap
// waits DOUBLE_MS for a possible second one; elsewhere taps are reported at once, so that
// quick taps step through the library.
struct Button {
  uint8_t  hist = 0xFF;      // last samples, 1 = released
  bool     down = false, held = false;
  bool     pending = false;  // a tap that may still become a double tap
  uint32_t since = 0, tapAt = 0;

  void poll(uint32_t now) {
    bool released = digitalRead(PIN_BUTTON);
    if (!released) lastActivity = now;
    hist = (hist << 1) | released;
    uint8_t last3 = hist & 0x07;                  // 3 equal samples = debounced
    if (!down && last3 == 0x00) { down = true; held = false; since = now; }
    else if (down && last3 == 0x07) { down = false; if (!held) tapped(now); }
    else if (down && !held && last3 == 0x00 && now - since >= HOLD_MS) { held = true; flush(); push(E_HOLD); }
    else if (!down && last3 == 0x07 && now - tapAt >= DOUBLE_MS) flush();
  }
  void tapped(uint32_t now) {
    if (mode != M_READER) push(E_NEXT);
    else if (pending) { pending = false; push(E_PREV); }
    else { pending = true; tapAt = now; }
  }
  void flush() { if (pending) { pending = false; push(E_NEXT); } }
  bool busy() const { return down || pending; }
  // For the press that woke the chip from deep sleep: it began before we were running.
  void resume(bool ignore) {
    if (digitalRead(PIN_BUTTON) == LOW) { hist = 0; down = true; held = ignore; since = 0; }
    else if (!ignore) { pending = true; tapAt = millis(); }
  }
};
static Button btn;

// Called from the main loop and while the panel refreshes, so presses aren't lost.
static void pollButtons() {
  static uint32_t lastPoll = 0;
  uint32_t now = millis();
  if (now - lastPoll < 10) return;
  lastPoll = now;

  btn.poll(now);
  led(btn.down && btn.held);

  while (Serial.available()) {
    lastActivity = now;
    switch (Serial.read()) {
      case 'n': push(E_NEXT); break;
      case 'h': push(E_SELECT); break;
      case 'l': push(E_LIBRARY); break;
      case 'p': push(E_PREV); break;
      case 'i':
        Serial.printf("mode %d, book '%s' page %d/%u, %u bytes free, heap %u\n",
                      mode, bk.file.c_str(), bk.page + 1, (unsigned)bk.pages.size(),
                      (unsigned)(LittleFS.totalBytes() - LittleFS.usedBytes()), (unsigned)ESP.getFreeHeap());
        Serial.printf("battery %d mV, shown as %d%%\n", batteryMillivolts(), batteryPercent());
        break;
    }
  }
}

static void idleHook() { pollButtons(); }

// ---------------------------------------------------------------------------
// Adding books over Wi-Fi
//
// Joins the saved home network if there is one, otherwise makes its own password
// protected hotspot, and serves a page for adding and deleting books. The open book
// is closed meanwhile, so replacing or deleting it is safe.
// ---------------------------------------------------------------------------
WebServer server(80);
File   upFile;
String upName, upError;
constexpr char UPLOAD_TMP[] = "/.upload";

static uint32_t freeSpace() {
  size_t total = LittleFS.totalBytes(), used = LittleFS.usedBytes() + FS_RESERVE;
  return total > used ? total - used : 0;
}

// Safe file name for an uploaded book, or "" if it isn't a .txt file. At most 63 bytes,
// so that it fits in Settings::lastBook.
static String cleanName(const String &raw) {
  if (!endsWithTxt(raw)) return "";
  int cutAt = std::max(raw.lastIndexOf('/'), raw.lastIndexOf('\\')) + 1;
  String in = raw.substring(cutAt, raw.length() - 4), out;
  for (char c : in) if ((uint8_t)c >= 0x20 && c != 0x7F && c != '"') out += c;
  while (out.startsWith(".") || out.startsWith(" ")) out.remove(0, 1);
  if (out.length() > 59) {
    int n = 59;
    while (n > 0 && ((uint8_t)out[n] & 0xC0) == 0x80) n--;   // don't split a UTF-8 character
    out.remove(n);
  }
  return out.length() ? out + ".txt" : String();
}

static String jsonString(const String &s) {
  String o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c >= 0x20) o += c;
  }
  return o + "\"";
}

// Our own page sends this header; another web site open in the same browser can't.
static bool fromOurPage() { return server.header("X-Reader") == "1"; }

static void reply(int code, const char *text) {
  lastActivity = millis();
  server.send(code, "text/plain; charset=utf-8", text);
}

static void onList() {
  lastActivity = millis();
  String j = "{\"free\":" + String(freeSpace()) + ",\"books\":[";
  bool first = true;
  eachBook([&](const String &n, uint32_t size) {
    if (!first) j += ',';
    first = false;
    j += "{\"n\":" + jsonString(n) + ",\"s\":" + String(size) + "}";
  });
  server.send(200, "application/json", j + "]}");
}

// Books arrive in a temporary file and are renamed when complete, so a dropped
// connection never leaves half a book.
static void onUploadData() {
  HTTPUpload &u = server.upload();
  lastActivity = millis();
  if (u.status == UPLOAD_FILE_START) {
    upName = cleanName(u.filename);
    upError = !fromOurPage() ? "Not allowed." : upName.isEmpty() ? "Only .txt files work." : "";
    if (upError.isEmpty()) {
      upFile = LittleFS.open(UPLOAD_TMP, "w");
      if (!upFile) upError = "Could not write to storage.";
    }
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (upError.isEmpty() && (freeSpace() < u.currentSize || upFile.write(u.buf, u.currentSize) != u.currentSize))
      upError = "Not enough space.";
  } else {
    if (upFile) upFile.close();
    if (u.status == UPLOAD_FILE_ABORTED) upError = "Upload interrupted.";
    if (upError.isEmpty()) {
      LittleFS.remove(INDEX_FILE);               // may belong to the book being replaced
      if (!LittleFS.rename(UPLOAD_TMP, "/" + upName)) upError = "Could not save the book.";
    }
    if (!upError.isEmpty()) LittleFS.remove(UPLOAD_TMP);
    Serial.printf("upload '%s': %u bytes %s\n", upName.c_str(), (unsigned)u.totalSize, upError.c_str());
  }
}
static void onUploadDone() {
  if (upError.isEmpty()) reply(200, "Added."); else reply(400, upError.c_str());
  upError = "No file received.";
}

static void onDelete() {
  if (!fromOurPage()) return reply(403, "Not allowed.");
  String n = server.arg("name");
  if (n.isEmpty() || n.startsWith(".") || n.indexOf('/') >= 0 || !endsWithTxt(n) || !LittleFS.remove("/" + n))
    return reply(404, "Could not delete that book.");
  LittleFS.remove(INDEX_FILE);                   // a new book could reuse the name
  reply(200, "Deleted.");
}

static void onWifiSave() {
  if (!fromOurPage()) return reply(403, "Not allowed.");
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  if (ssid.length() > 32 || pass.length() > 63 || (pass.length() && pass.length() < 8))
    return reply(400, "That network name or password has the wrong length.");
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  reply(200, ssid.length() ? "Saved. It will be used next time you choose Add books." : "Home Wi-Fi forgotten.");
}

static void startWifi() {
  if (bk.open) rememberPos(bk.file, currentPos());
  settingsCommit();
  closeBook();
  mode = M_WIFI;
  const char *wait[] = {"One moment\xE2\x80\xA6"};
  cv.flip = st.flip;
  drawMessage(cv, "Add books", wait, 1);
  show(false);

  WiFi.persistent(false);                        // we keep the credentials ourselves
  String ssid = prefs.getString("ssid", ""), pass = prefs.getString("pass", "");
  bool joined = false;
  if (ssid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("reader");
    WiFi.begin(ssid.c_str(), pass.length() ? pass.c_str() : nullptr);
    uint32_t t0 = millis();
    while (!(joined = WiFi.status() == WL_CONNECTED) && millis() - t0 < WIFI_JOIN_MS) { pollButtons(); delay(10); }
    if (!joined) WiFi.disconnect(true);
  }
  if (joined) {
    MDNS.begin("reader");
    String net = "On Wi-Fi: " + ssid, url = "http://" + WiFi.localIP().toString();
    renderMessage("Add books", {net.c_str(), "On the same network, open", url.c_str(),
                                "or http://reader.local", "Press the button when done."});
  } else {
    String key = prefs.getString("appass", "");
    if (key.length() != 8) {
      key = String(10000000 + esp_random() % 90000000);
      prefs.putString("appass", key);
    }
    WiFi.mode(WIFI_AP);
    if (!WiFi.softAP("Reader", key.c_str())) Serial.println("hotspot failed to start");
    String pw = "Password: " + key, url = "2. Open http://" + WiFi.softAPIP().toString();
    renderMessage("Add books", {"1. Join the Wi-Fi network: Reader", pw.c_str(), url.c_str(),
                                "Press the button when done."});
  }
  static bool routes = false;
  if (!routes) {
    static const char *headers[] = {"X-Reader"};
    server.collectHeaders(headers, 1);
    server.on("/", HTTP_GET, [] { lastActivity = millis(); server.send(200, "text/html; charset=utf-8", PAGE); });
    server.on("/list", HTTP_GET, onList);
    server.on("/upload", HTTP_POST, onUploadDone, onUploadData);
    server.on("/delete", HTTP_POST, onDelete);
    server.on("/wifi", HTTP_POST, onWifiSave);
    server.onNotFound([] { server.send(404, "text/plain", "Not found"); });
    routes = true;
  }
  upError = "No file received.";
  server.begin();
  lastActivity = millis();
}

static void stopWifi() {
  server.stop();
  MDNS.end();
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  lastActivity = millis();
  scanLibrary();
  if (bk.open) openBook(bk.file);                // clears bk.open if the book was deleted
  enterLibrary();
}

// ---------------------------------------------------------------------------
static void handle(Event e) {
  if (e == E_HOLD) e = mode == M_READER ? E_LIBRARY : E_SELECT;
  switch (mode) {
    case M_READER:
      if (e == E_NEXT) {
        if (bk.page + 1 < (int)bk.pages.size()) { bk.page++; renderReader(false); }
      } else if (e == E_PREV) {
        if (bk.page > 0) { bk.page--; renderReader(false); }
      } else if (e == E_LIBRARY) {
        enterLibrary();
        return;
      }
      rememberPos(bk.file, currentPos());
      break;

    case M_LIBRARY: {
      int n = rowCount();
      if (e == E_NEXT)      { sel = (sel + 1) % n; renderLibrary(false); }
      else if (e == E_PREV) { sel = (sel + n - 1) % n; renderLibrary(false); }
      else if (e == E_LIBRARY) { if (bk.open) { mode = M_READER; renderReader(true); } }
      else if (e == E_SELECT) {
        int b = (int)books.size();
        if (sel < b) {
          if (!(bk.open && bk.file == books[sel].file)) {
            const char *msg[] = {books[sel].title.c_str()};
            cv.flip = st.flip;
            drawMessage(cv, "Opening\xE2\x80\xA6", msg, 1);
            show(false);
            if (bk.open) rememberPos(bk.file, currentPos());
            openBook(books[sel].file);
          }
          if (bk.open) { mode = M_READER; renderReader(true); }
        } else if (sel == b + ROW_SIZE) {
          st.size = (st.size + 1) % SIZE_COUNT; markChanged(); renderLibrary(false);
        } else if (sel == b + ROW_ROTATE) {
          st.flip ^= 1; markChanged(); renderLibrary(true);
        } else if (sel == b + ROW_WIFI) {
          startWifi();
        } else if (sel == b + ROW_SLEEP) {
          goSleep();
        }
      }
      break;
    }

    case M_WIFI:
      stopWifi();
      break;

    case M_SLEEP:
      enterReaderOrLibrary();
      break;
  }
}

// ---------------------------------------------------------------------------
// Battery: light sleep between page turns, deep sleep after a longer pause. The panel
// holds its image without power. A connected computer keeps the reader awake, because
// sleeping would drop the USB serial port.
// ---------------------------------------------------------------------------
static void lightSleep(uint32_t ms) {
  Serial.flush();
  gpio_wakeup_enable((gpio_num_t)PIN_BUTTON, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000);
  esp_light_sleep_start();
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_disable((gpio_num_t)PIN_BUTTON);
}

static void deepSleep() {
  if (bk.open) rememberPos(bk.file, currentPos());
  settingsCommit();
  LittleFS.end();
  sleptIn = mode;
  Serial.println("deep sleep");
  Serial.flush();
  epdHoldPins();
  rtc_gpio_init((gpio_num_t)PIN_BUTTON);
  rtc_gpio_set_direction((gpio_num_t)PIN_BUTTON, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pulldown_dis((gpio_num_t)PIN_BUTTON);
  rtc_gpio_pullup_en((gpio_num_t)PIN_BUTTON);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);   // keeps the pull-up working
  esp_sleep_enable_ext1_wakeup(1ULL << PIN_BUTTON, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

static void idle() {
  static uint32_t lastPlugged = 0;               // isPlugged() flickers, so one "no" isn't enough
  if (Serial.isPlugged()) lastPlugged = millis();
  if (mode == M_WIFI || btn.busy() || qHead != qTail || millis() - lastPlugged < UNPLUGGED_MS) return;
  uint32_t quiet = millis() - lastActivity;
  if (quiet < LIGHT_SLEEP_MS) return;
  if (mode == M_SLEEP || quiet >= DEEP_SLEEP_MS) deepSleep();
  uint32_t ms = DEEP_SLEEP_MS - quiet;
  if (stDirty) {
    uint32_t since = millis() - stChangedAt;
    ms = std::min(ms, since > SAVE_DELAY_MS ? 1u : SAVE_DELAY_MS - since + 1);
  }
  lightSleep(ms);
}

// ---------------------------------------------------------------------------
void setup() {
  bool woke = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1;
  rtc_gpio_deinit((gpio_num_t)PIN_BUTTON);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  delay(1);                                      // let the pull-up settle
  if (woke) btn.resume(sleptIn == M_SLEEP);      // on a wiped screen the press only wakes

  Serial.begin(115200);
  Serial.setTxTimeoutMs(10);                     // never stall when nothing is listening
  Serial.printf("\nreader: %s\n", woke ? "woke up" : "boot");
  led(false);
  epdBegin();
  for (uint8_t p : {PIN_BUTTON, PIN_LED, PIN_BATTERY, PIN_SCK, PIN_MOSI, PIN_CS, PIN_DC, PIN_RST, PIN_BUSY})
    gpio_sleep_sel_dis((gpio_num_t)p);           // keep pin states during light sleep
  epdIdleHook = idleHook;
  settingsLoad();

  if (!LittleFS.begin(false)) {
    renderMessage("Setting up", {"Preparing the book storage.", "This takes a moment."});
    if (!LittleFS.begin(true)) {
      renderMessage("Storage error", {"Could not prepare the flash storage.",
                                      "Was it built with partitions.csv?"});
      while (true) delay(1000);
    }
  }
  LittleFS.remove(UPLOAD_TMP);                   // left over if power failed during an upload

  if (st.lastBook[0] && LittleFS.exists(String("/") + st.lastBook)) openBook(st.lastBook);
  if (woke && sleptIn == M_READER && bk.open) {
    mode = M_READER;                             // the page is still on the glass; the press turns it
  } else if (woke && sleptIn == M_LIBRARY) {
    scanLibrary();
    mode = M_LIBRARY;
  } else {
    enterReaderOrLibrary();
  }
  lastActivity = millis();
}

void loop() {
  pollButtons();
  if (mode == M_WIFI) {
    server.handleClient();
    if (millis() - lastActivity > WIFI_IDLE_MS) stopWifi();
  }
  Event e = pop();
  if (e != E_NONE) { handle(e); lastActivity = millis(); }
  if (stDirty && millis() - stChangedAt > SAVE_DELAY_MS) settingsCommit();
  idle();
  delay(2);
}
