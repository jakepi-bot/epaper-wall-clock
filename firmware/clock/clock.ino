// Wi-Fi e-paper wall clock - AtomS3 Lite + 7.5" 800x480 UC8179 e-paper (GxEPD2_750_T7).
// Minute wakes advance an RTC epoch and push a partial window; the hourly wake syncs
// the JSON feed and does a full refresh. Copy secrets.h.example to secrets.h and fill
// in your WiFi credentials and feed host before compiling.
#include <WiFi.h>
#include <SPI.h>
#include <HTTPClient.h>
#include <GxEPD2_BW.h>
#include "glyphs.h"
#include "secrets.h"

#define EPD_CS   5
#define EPD_DC   6
#define EPD_RST  7
#define EPD_BUSY 8
#define EPD_SCK  39
#define EPD_MOSI 38

#ifndef FEED_HOST
#error "Copy secrets.h.example to secrets.h and set FEED_HOST / FEED_PORT"
#endif
#ifndef FEED_PORT
#define FEED_PORT 8099
#endif

// Vendor guidance is a full refresh after at most 5 partials. The face only
// changes a few digits, so a full refresh every 60 partials (hourly) keeps it
// clean without the 6-minute multi-flash wipe; the hourly sync wake coincides.
#define FULL_REFRESH_MINUTES 60
// Serial diagnostics are off in production: Serial.begin + delay(700) cost
// about a third of every minute-wake's awake time on battery.
#define CLOCK_DEBUG 0

GxEPD2_BW<GxEPD2_750_T7, GxEPD2_750_T7::HEIGHT> display(
    GxEPD2_750_T7(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));

RTC_DATA_ATTR uint32_t epoch = 0;          // unix seconds, advanced 60 s per wake
RTC_DATA_ATTR uint16_t wakes = 0;
RTC_DATA_ATTR uint16_t sync_min = 60;
RTC_DATA_ATTR int16_t  in_temp = -999;
RTC_DATA_ATTR int16_t  out_temp = -999;
RTC_DATA_ATTR char     dow_txt[24] = "";
RTC_DATA_ATTR char     date_txt[24] = "";
RTC_DATA_ATTR char     line_txt[64] = "";
RTC_DATA_ATTR char     evt_title[56] = "";
RTC_DATA_ATTR char     evt_date[20] = "";
RTC_DATA_ATTR char     evt_time[20] = "";
RTC_DATA_ATTR uint8_t  since_full = 0;      // partials since the last full refresh
RTC_DATA_ATTR uint8_t  last_day = 0;
RTC_DATA_ATTR uint8_t  last_mon = 0;

// ---------------------------------------------------------------- glyph blitting
static void blitInk(int x, int y, int rowbytes, int h, const uint8_t* bits) {
  for (int row = 0; row < h; row++) {
    const uint8_t* p = bits + row * rowbytes;
    for (int col = 0; col < rowbytes * 8; col++) {
      if ((p[col >> 3] & (0x80 >> (col & 7))) && x + col >= 0 && y + row >= 0 &&
          x + col < 800 && y + row < 480) {
        display.drawPixel(x + col, y + row, GxEPD_BLACK);
      }
    }
  }
}

// digit sets are ASCII-ordered from '0'
static int digitIndex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c == ':') return 10;
  if (c == 'F') return 11;              // temperatures read 68F / 38F
  return -1;
}

// text sets are emitted in generator order: " ABC...Z a...z 0-9 ,./:-"
static int textIndex(char c) {
  if (c == ' ') return 0;
  if (c >= 'A' && c <= 'Z') return 1 + (c - 'A');
  if (c >= 'a' && c <= 'z') return 27 + (c - 'a');
  if (c >= '0' && c <= '9') return 53 + (c - '0');
  switch (c) {
    case ',': return 63; case '.': return 64; case '/': return 65;
    case ':': return 66; case '-': return 67;
  }
  return -1;
}

static int digitWidth(const char* s, const uint16_t* adv) {
  int w = 0;
  for (const char* p = s; *p; p++) { int i = digitIndex(*p); if (i >= 0) w += pgm_read_word(&adv[i]); }
  return w;
}

static void drawDigits(const char* s, int x, int y, int rowbytes, int h,
                       const uint8_t* bits, const uint16_t* adv) {
  int cell = rowbytes * h;
  for (const char* p = s; *p; p++) {
    int i = digitIndex(*p);
    if (i < 0) continue;
    blitInk(x, y, rowbytes, h, bits + (size_t)i * cell);
    x += pgm_read_word(&adv[i]);
  }
}

static int textWidth(const char* s, const uint16_t* adv) {
  int w = 0;
  for (const char* p = s; *p; p++) { int i = textIndex(*p); if (i >= 0) w += pgm_read_word(&adv[i]); }
  return w;
}

static void drawText(const char* s, int x, int y, int rowbytes, int h,
                     const uint8_t* bits, const uint16_t* adv) {
  int cell = rowbytes * h;
  for (const char* p = s; *p; p++) {
    int i = textIndex(*p);
    if (i < 0) continue;
    blitInk(x, y, rowbytes, h, bits + (size_t)i * cell);
    x += pgm_read_word(&adv[i]);
  }
}

static void drawTextCentered(const char* s, int cx, int y, int rowbytes, int h,
                             const uint8_t* bits, const uint16_t* adv) {
  drawText(s, cx - textWidth(s, adv) / 2, y, rowbytes, h, bits, adv);
}

// Draws only what fits in maxw px. Event titles vary in length, and an unclipped
// one ran off the panel in the mock (483 px against a 385 px column).
static void drawTextClipped(const char* s, int x, int y, int maxw, int rowbytes, int h,
                            const uint8_t* bits, const uint16_t* adv) {
  const int end = x + maxw;
  const int cell = rowbytes * h;
  for (const char* p = s; *p; p++) {
    int i = textIndex(*p);
    if (i < 0) continue;
    int w = pgm_read_word(&adv[i]);
    if (x + w > end) break;
    blitInk(x, y, rowbytes, h, bits + (size_t)i * cell);
    x += w;
  }
}

// ---------------------------------------------------------------- face
void drawFace(int hour, int minute) {
  int h12 = hour % 12;
  if (h12 == 0) h12 = 12;
  const char* ampm = (hour < 12) ? "AM" : "PM";

  char hhmm[8];
  snprintf(hhmm, sizeof(hhmm), "%d:%02d", h12, minute);

  char dateline[56];
  if (dow_txt[0] && date_txt[0]) snprintf(dateline, sizeof(dateline), "%s, %s", dow_txt, date_txt);
  else snprintf(dateline, sizeof(dateline), "--");

  display.fillScreen(GxEPD_WHITE);

  // AM/PM at top right. y=4 sat only 4 px from the panel edge and the case bezel
  // nearly clipped it, so the whole top block moved down: AM/PM y=22, time y=97.
  drawText(ampm, 770 - textWidth(ampm, TEXT_AMP_ADV), 22,
           TEXT_AMP_ROWBYTES, TEXT_AMP_H, (const uint8_t*)TEXT_AMP_BITS, TEXT_AMP_ADV);

  // time, centred; must clear AM/PM which now ends at y=93
  drawDigits(hhmm, (800 - digitWidth(hhmm, GLYPH_BIG_ADV)) / 2, 97,
             GLYPH_BIG_ROWBYTES, GLYPH_BIG_H, (const uint8_t*)GLYPH_BIG_BITS, GLYPH_BIG_ADV);

  // rule + date
  display.drawFastHLine(96, 264, 608, GxEPD_BLACK);
  drawTextCentered(dateline, 400, 278, TEXT_DATE_ROWBYTES, TEXT_DATE_H,
                   (const uint8_t*)TEXT_DATE_BITS, TEXT_DATE_ADV);

  // Bottom band: temperatures left of the divider, next family event right of it.
  display.drawFastVLine(390, 336, 134, GxEPD_BLACK);

  char t[8];
  drawTextCentered("INDOOR", 100, 340, TEXT_LABEL_ROWBYTES, TEXT_LABEL_H,
                   (const uint8_t*)TEXT_LABEL_BITS, TEXT_LABEL_ADV);
  if (in_temp > -999) {
    snprintf(t, sizeof(t), "%dF", in_temp);
    drawDigits(t, 100 - digitWidth(t, GLYPH_SMALL_ADV) / 2, 376,
               GLYPH_SMALL_ROWBYTES, GLYPH_SMALL_H, (const uint8_t*)GLYPH_SMALL_BITS, GLYPH_SMALL_ADV);
  } else {
    drawTextCentered("--", 100, 376, TEXT_LABEL_ROWBYTES, TEXT_LABEL_H,
                     (const uint8_t*)TEXT_LABEL_BITS, TEXT_LABEL_ADV);
  }

  drawTextCentered("OUTDOOR", 275, 340, TEXT_LABEL_ROWBYTES, TEXT_LABEL_H,
                   (const uint8_t*)TEXT_LABEL_BITS, TEXT_LABEL_ADV);
  if (out_temp > -999) {
    snprintf(t, sizeof(t), "%dF", out_temp);
    drawDigits(t, 275 - digitWidth(t, GLYPH_SMALL_ADV) / 2, 376,
               GLYPH_SMALL_ROWBYTES, GLYPH_SMALL_H, (const uint8_t*)GLYPH_SMALL_BITS, GLYPH_SMALL_ADV);
  } else {
    drawTextCentered("--", 275, 376, TEXT_LABEL_ROWBYTES, TEXT_LABEL_H,
                     (const uint8_t*)TEXT_LABEL_BITS, TEXT_LABEL_ADV);
  }

  // Next family event (layout B: title small, date and time at date size).
  if (evt_title[0]) {
    drawTextClipped(evt_title, 405, 334, 790 - 405, TEXT_LABEL_ROWBYTES, TEXT_LABEL_H,
                    (const uint8_t*)TEXT_LABEL_BITS, TEXT_LABEL_ADV);
    if (evt_date[0]) {
      drawTextClipped(evt_date, 405, 368, 790 - 405, TEXT_DATE_ROWBYTES, TEXT_DATE_H,
                      (const uint8_t*)TEXT_DATE_BITS, TEXT_DATE_ADV);
    }
    if (evt_time[0]) {
      drawTextClipped(evt_time, 405, 422, 790 - 405, TEXT_DATE_ROWBYTES, TEXT_DATE_H,
                      (const uint8_t*)TEXT_DATE_BITS, TEXT_DATE_ADV);
    }
  }
}

// ---------------------------------------------------------------- central time
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {   // Hinnant
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}

static void civilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t yy = (int64_t)yoe + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp + (mp < 10 ? 3 : -9);
  y = (int)(yy + (m <= 2 ? 1 : 0));
}

// US central: DST 2nd Sun Mar 02:00 CST -> 1st Sun Nov 02:00 CDT
static int centralOffset(time_t t) {
  int y; unsigned mo, da;
  civilFromDays(t / 86400, y, mo, da);
  int dowMar1 = (int)((daysFromCivil(y, 3, 1) + 4) % 7);   // 0 = Sunday
  int firstSunMar = (dowMar1 == 0) ? 1 : 8 - dowMar1;
  int64_t dstStart = daysFromCivil(y, 3, firstSunMar + 7) * 86400 + 8 * 3600;
  int dowNov1 = (int)((daysFromCivil(y, 11, 1) + 4) % 7);
  int firstSunNov = (dowNov1 == 0) ? 1 : 8 - dowNov1;
  int64_t dstEnd = daysFromCivil(y, 11, firstSunNov) * 86400 + 7 * 3600;
  return (t >= dstStart && t < dstEnd) ? -5 * 3600 : -6 * 3600;
}

static void localTime(time_t t, struct tm* out) {
  time_t loc = t + centralOffset(t);
  int64_t days = loc / 86400;
  int secs = (int)(loc - days * 86400);
  int y; unsigned mo, da;
  civilFromDays(days, y, mo, da);
  memset(out, 0, sizeof(*out));
  out->tm_year = y - 1900;
  out->tm_mon = (int)mo - 1;
  out->tm_mday = (int)da;
  out->tm_hour = secs / 3600;
  out->tm_min = (secs % 3600) / 60;
  out->tm_sec = secs % 60;
  out->tm_wday = (int)((days + 4) % 7);
}

// ---------------------------------------------------------------- feed
static long jsonNum(const String& s, const char* key, long def) {
  int i = s.indexOf(key);
  if (i < 0) return def;
  int c = s.indexOf(':', i);
  if (c < 0) return def;
  return s.substring(c + 1).toInt();
}

static void jsonStr(const String& s, const char* key, char* out, size_t n) {
  out[0] = 0;
  int i = s.indexOf(key);
  if (i < 0) return;
  int c = s.indexOf(':', i);
  if (c < 0) return;
  int q1 = s.indexOf('"', c + 1);
  if (q1 < 0) return;
  int q2 = s.indexOf('"', q1 + 1);
  if (q2 < 0) return;
  String v = s.substring(q1 + 1, q2);
  strncpy(out, v.c_str(), n - 1);
  out[n - 1] = 0;
}

static bool syncClock() {
  setCpuFrequencyMhz(160);   // fast associate; minute wakes stay at 80 MHz
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(100);
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    return false;
  }

  HTTPClient http;
  http.begin(String("http://") + FEED_HOST + ":" + String(FEED_PORT) + "/clock");
  http.setTimeout(8000);
  bool ok = false;
  if (http.GET() == 200) {
    String body = http.getString();
    long ts = jsonNum(body, "\"ts\"", 0);
    if (ts > 1000000000) epoch = (uint32_t)ts;
    long sm = jsonNum(body, "\"sync_min\"", 60);
    if (sm >= 5 && sm <= 720) sync_min = (uint16_t)sm;
    long inT = jsonNum(body, "\"indoor\"", -999);
    long outT = jsonNum(body, "\"outdoor\"", -999);
    in_temp = (inT > -999 && inT < 200) ? (int16_t)inT : -999;
    out_temp = (outT > -999 && outT < 200) ? (int16_t)outT : -999;
    jsonStr(body, "\"dow\"", dow_txt, sizeof(dow_txt));
    jsonStr(body, "\"date\"", date_txt, sizeof(date_txt));
    jsonStr(body, "\"line\"", line_txt, sizeof(line_txt));
    jsonStr(body, "\"event_title\"", evt_title, sizeof(evt_title));
    jsonStr(body, "\"event_date\"", evt_date, sizeof(evt_date));
    jsonStr(body, "\"event_time\"", evt_time, sizeof(evt_time));
    ok = true;
  }
  http.end();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  return ok;
}

// ---------------------------------------------------------------- setup
void setup() {
  // Wall-clock reference for this wake: the sleep below must cover 60 s MINUS the
  // time spent awake, or every cycle runs long and the clock drifts behind
  // (~3 s/minute, ~3 min/hour, which is what was observed).
  uint32_t t0 = millis();
#if CLOCK_DEBUG
  Serial.begin(115200);
  delay(700);
  Serial.println("boot");
#endif
  neopixelWrite(35, 0, 0, 0);          // AtomS3 Lite WS2812C off (GPIO35)
  setCpuFrequencyMhz(80);              // minute wake only draws and sleeps

  SPI.begin(EPD_SCK, -1, EPD_MOSI, EPD_CS);
  display.init(CLOCK_DEBUG ? 115200 : 0, false, 2, false);   // initial_refresh=false: never clear on wake

  bool synced = false;
  // Also sync when the event block has never been populated: RTC data survives a
  // flash, so after a reflash epoch is valid and wakes is below sync_min, and the
  // event would stay blank for up to an hour.
  if (epoch == 0 || wakes >= sync_min || !evt_title[0]) {
    synced = syncClock();
    wakes = 0;                     // restart the interval, or we would sync every wake
  }

  epoch += 60;                       // one minute per wake
  struct tm lt;
  localTime((time_t)epoch, &lt);

  // Vendor cadence for UC8179 7.5": at most 5 partials in a row, then a full refresh
  // (wiki: >=180 s between full refreshes). We stretch that to 60 partials (hourly,
  // trial approved 2026-12-22) because only a few digits change per minute; watch
  // for ghosting and shorten if it appears. Partial = single quiet transition for
  // the digits; full = the multi-flash wipe, now once an hour.
  esp_reset_reason_t why = esp_reset_reason();
  bool dateChanged = (lt.tm_mday != last_day) || (lt.tm_mon != last_mon);
  bool fullRefresh = (why != ESP_RST_DEEPSLEEP) || dateChanged ||
                     (since_full >= FULL_REFRESH_MINUTES - 1);
#if CLOCK_DEBUG
  Serial.printf("DBG why=%d dateChg=%d(%d/%d vs %d/%d) since_full=%d full=%d\n",
                (int)why, dateChanged, lt.tm_mday, lt.tm_mon, last_day, last_mon,
                since_full, fullRefresh);
#endif

  if (fullRefresh) {
    display.setFullWindow();
    display.firstPage();
    do { drawFace(lt.tm_hour, lt.tm_min); } while (display.nextPage());
    since_full = 0;
    last_day = lt.tm_mday;
    last_mon = lt.tm_mon;
  } else {
    // Top block: AM/PM (22..93), time (97..256) and the rule (264). The window
    // must contain ALL of it — when it ended at y=247 the bottom 9 rows of the
    // digits fell into the band window below, which only runs on a sync wake, so
    // the base of the numbers went stale every minute and self-repaired hourly.
    display.setPartialWindow(0, 0, 800, 266);
    display.firstPage();
    do { drawFace(lt.tm_hour, lt.tm_min); } while (display.nextPage());
    since_full++;
    // on a sync wake, also refresh the date/temperature band without a full wipe
    if (synced) {
      display.setPartialWindow(0, 270, 800, 210);   // date + temps + event, full width
      display.firstPage();
      do { drawFace(lt.tm_hour, lt.tm_min); } while (display.nextPage());
    }
  }

  // Do NOT hibernate() the panel between partial updates. The UC8179's deep
  // sleep loses the old-data plane, and GxEPD2's partial path depends on the
  // controller's previous frame; after hibernate every partial overlapped the
  // old face and the screen turned into a multi-exposure mess. Leaving the
  // controller powered across deep sleep is what made partial updates work.

#if CLOCK_DEBUG
  Serial.printf("%02d:%02d %04d-%02d-%02d dow=%d in=%d out=%d\n",
                lt.tm_hour, lt.tm_min, lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                lt.tm_wday, in_temp, out_temp);
#endif
  // No Serial.flush() here: on the S3 CDC it can block when no host has the port
  // open, which would wedge the clock before deep sleep (observed after a flash).

  wakes++;
  uint32_t elapsed = millis() - t0;             // awake time this cycle
  uint32_t sleep_ms = (elapsed < 60000) ? (60000 - elapsed) : 1000;
#if CLOCK_DEBUG
  Serial.printf("DBG awake=%ums sleep=%ums\n", elapsed, sleep_ms);
#endif
  esp_sleep_enable_timer_wakeup((uint64_t)sleep_ms * 1000ULL);
  esp_deep_sleep_start();
}

void loop() {}
