// Schranken-Display Pfäffikon ZH
// Elecrow CrowPanel 5.0" (ESP32-S3, 800x480, Touch GT911)
// Holt Echtzeit-Fahrplandaten von search.ch und berechnet, wann die 5 Bahnschranken zu sind.
// Gleiches Modell wie die Webseite (index.html); gemeinsame Werte aus config.json auf GitHub Pages.

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <math.h>
#include "lgfx_crowpanel5.h"

// ---------- Einstellungen ----------
static const char *CONFIG_URL = "https://cossu299.github.io/schranken-pfaeffikon/config.json";
static const char *TZ_CH = "CET-1CEST,M3.5.0,M10.5.0/3";
static const uint32_t TRAIN_EVERY_MS = 60UL * 1000;
static const uint32_t CONFIG_EVERY_MS = 60UL * 60 * 1000;
static const int NIGHT_FROM = 22, NIGHT_TO = 6;      // Stunden mit gedimmtem Bildschirm
static const uint8_t BRIGHT_DAY = 255, BRIGHT_NIGHT = 40;
static const uint32_t SLEEP_AFTER_MS = 60UL * 1000;   // Bildschirm aus nach 1 Min ohne Berührung

bool asleep = false;
uint32_t lastActivity = 0;

// Farben (RGB565)
static const uint16_t C_BG = 0xFFFF;
static const uint16_t C_INK = 0x0000;
static const uint16_t C_RED = 0xE005;   // ~ #e4002b
static const uint16_t C_GREY = 0x8C51;
static const uint16_t C_SOFT = 0xEF7D;

// ---------- Konfiguration ----------
struct Crossing { int n; char name[24]; float x, drive, close, open; };
struct Model { float warn, clear, len, acc, dec, vmax, stop, dwell; };
struct Config {
  int version = 0;
  char station[12] = "8503301";
  float lat = 47.367086f;
  Model m = {40, 8, 150, 0.8f, 0.7f, 22, 50, 40};
  int nc = 5;
  Crossing c[5] = {
    {1, "Hochstrasse", 580, 2, 0, 0},
    {2, "Hittnauerstrasse", 345, 2, 0, 0},
    {3, "Russikerstrasse", -167, 2, 0, 0},
    {4, "Obermattstrasse", -450, 2, 0, 0},
    {5, "Kemptthalstrasse", -966, 2, 0, 0},
  };
} cfg;

// ---------- Züge ----------
struct Train {
  char z[12];
  char line[8];
  int dir;          // +1 = Richtung Kempten/Wetzikon, -1 = Richtung Fehraltorf/Zürich
  double tA, tD;    // Echtzeit Ankunft / Abfahrt (Unix-Sekunden), NAN wenn keine
};
static const int MAXT = 80;
Train trains[MAXT];
int ntrains = 0;
time_t lastOk = 0;
bool fetchError = false;

struct Iv { double a, b; };
static const int MAXIV = 40;
Iv ivs[5][MAXIV];
int niv[5];

LGFX lcd;
LGFX_Sprite spr(&lcd);
Preferences prefs;

int goMin = 0;  // «Ich fahre los in …»
const int GO[4] = {0, 2, 5, 10};

// ---------- Hilfen ----------
double nowS() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return tv.tv_sec + tv.tv_usec / 1e6;
}

double parseT(const char *s) {
  struct tm t = {};
  if (!s || sscanf(s, "%d-%d-%d %d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) < 5) return NAN;
  t.tm_year -= 1900;
  t.tm_mon -= 1;
  t.tm_isdst = -1;
  return (double)mktime(&t);
}

// Verspätung in Minuten; false = Zug fällt aus
bool parseDelay(JsonVariantConst v, int &out) {
  out = 0;
  if (v.isNull()) return true;
  if (v.is<int>()) { out = v.as<int>(); return true; }
  const char *s = v.as<const char *>();
  if (!s || !*s) return true;
  if (s[0] == 'X') return false;
  out = atoi(s);
  return true;
}

void fmtDur(double sec, char *buf, size_t n) {
  long s = lround(sec < 0 ? 0 : sec);
  snprintf(buf, n, "%ld:%02ld", s / 60, s % 60);
}

// ---------- Konfiguration laden ----------
bool applyConfigJson(const String &body) {
  JsonDocument d;
  if (deserializeJson(d, body)) return false;
  JsonArrayConst cs = d["crossings"];
  if (cs.isNull() || cs.size() == 0) return false;
  Config c = cfg;
  c.version = d["version"] | 0;
  strlcpy(c.station, d["station"]["id"] | cfg.station, sizeof(c.station));
  c.lat = d["station"]["lat"] | cfg.lat;
  JsonObjectConst m = d["model"];
  c.m.warn = m["warn"] | cfg.m.warn;
  c.m.clear = m["clear"] | cfg.m.clear;
  c.m.len = m["len"] | cfg.m.len;
  c.m.acc = m["acc"] | cfg.m.acc;
  c.m.dec = m["dec"] | cfg.m.dec;
  c.m.vmax = m["vmax"] | cfg.m.vmax;
  c.m.stop = m["stop"] | cfg.m.stop;
  c.m.dwell = m["dwell"] | cfg.m.dwell;
  c.nc = 0;
  for (JsonObjectConst x : cs) {
    if (c.nc >= 5) break;
    Crossing &k = c.c[c.nc++];
    k.n = x["n"] | c.nc;
    strlcpy(k.name, x["name"] | "?", sizeof(k.name));
    k.x = x["x"] | 0.0f;
    k.drive = x["drive"] | 2.0f;
    k.close = x["close"] | 0.0f;
    k.open = x["open"] | 0.0f;
  }
  cfg = c;
  return true;
}

void loadConfig() {
  WiFiClientSecure cli;
  cli.setInsecure();
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(10000);
  if (!http.begin(cli, CONFIG_URL)) return;
  int code = http.GET();
  if (code == 200) {
    String body = http.getString();
    if (applyConfigJson(body)) {
      prefs.putString("cfg", body);
      Serial.printf("config.json v%d geladen\n", cfg.version);
    }
  }
  http.end();
}

// ---------- Fahrplan ----------
// mode: "depart" oder "arrival". Liefert Zeit des letzten Eintrags (Horizont) oder NAN.
double fetchBoard(const char *mode, double from, Train *buf, int &n, bool arrival) {
  time_t f = (time_t)from;
  struct tm lt;
  localtime_r(&f, &lt);
  char url[220];
  snprintf(url, sizeof(url),
           "https://timetable.search.ch/api/stationboard.json?stop=%s&mode=%s&limit=40&show_delays=1&date=%04d-%02d-%02d&time=%02d:%02d",
           cfg.station, mode, lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);

  WiFiClientSecure cli;
  cli.setInsecure();  // öffentliche Fahrplandaten, kein Zertifikat hinterlegt
  HTTPClient http;
  http.useHTTP10(true);  // kein «chunked», damit der Stream direkt geparst werden kann
  http.setTimeout(10000);
  if (!http.begin(cli, url)) return NAN;
  int code = http.GET();
  // search.ch antwortet im Ankunfts-Modus mit 404, liefert aber gültige Daten
  if (code <= 0) { http.end(); return NAN; }

  JsonDocument filter;
  JsonObject fc = filter["connections"].add<JsonObject>();
  fc["time"] = true;
  fc["*Z"] = true;
  fc["line"] = true;
  fc["arr_delay"] = true;
  fc["dep_delay"] = true;
  fc["terminal"]["lat"] = true;

  JsonDocument d;
  DeserializationError err = deserializeJson(d, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (err) { Serial.printf("JSON %s: %s\n", mode, err.c_str()); return NAN; }
  JsonArrayConst cs = d["connections"];
  if (cs.isNull()) return NAN;

  double last = NAN;
  for (JsonObjectConst c : cs) {
    double t = parseT(c["time"] | (const char *)nullptr);
    if (isnan(t)) continue;
    last = t;
    int dl;
    if (!parseDelay(arrival ? c["arr_delay"] : c["dep_delay"], dl)) continue;
    char z[12];
    const char *zz = c["*Z"] | "";
    if (*zz) strlcpy(z, zz, sizeof(z));
    else snprintf(z, sizeof(z), "%s%ld", (const char *)(c["line"] | ""), (long)t);
    float tl = c["terminal"]["lat"] | cfg.lat;
    int i = -1;
    for (int k = 0; k < n; k++) if (!strcmp(buf[k].z, z)) { i = k; break; }
    if (i < 0) {
      if (n >= MAXT) continue;
      i = n++;
      Train &nt = buf[i];
      strlcpy(nt.z, z, sizeof(nt.z));
      strlcpy(nt.line, c["line"] | "", sizeof(nt.line));
      nt.tA = NAN;
      nt.tD = NAN;
      // Ankunft: terminal = Herkunft; Abfahrt: terminal = Ziel
      nt.dir = arrival ? (tl > cfg.lat ? 1 : -1) : (tl < cfg.lat ? 1 : -1);
    }
    if (arrival) buf[i].tA = t + dl * 60.0;
    else buf[i].tD = t + dl * 60.0;
  }
  return last;
}

bool loadTrains() {
  static Train buf[MAXT];
  int n = 0;
  double from = nowS() - 6 * 60;
  double lastDep = fetchBoard("depart", from, buf, n, false);
  if (isnan(lastDep)) return false;
  double lastArr = fetchBoard("arrival", from, buf, n, true);
  if (isnan(lastArr)) return false;
  double horizon = fmin(lastDep, lastArr);
  int k = 0;
  for (int i = 0; i < n; i++) {
    Train t = buf[i];
    double first = isnan(t.tA) ? t.tD : t.tA;
    if (first > horizon) continue;
    // gleiche Minute an/ab: Ankunft etwas vor der Abfahrt ansetzen
    if (!isnan(t.tA) && !isnan(t.tD) && t.tD - t.tA < cfg.m.dwell) t.tA = t.tD - cfg.m.dwell;
    trains[k++] = t;
  }
  ntrains = k;
  return true;
}

// ---------- Modell (wie index.html) ----------
double Tkin(double d, double a) {
  double v = cfg.m.vmax, dc = v * v / (2 * a);
  return d <= dc ? sqrt(2 * d / a) : v / a + (d - dc) / v;
}
double at(const Train &t, double p) {
  if (p < 0) return isnan(t.tA) ? NAN : t.tA - Tkin(-p, cfg.m.dec);
  return isnan(t.tD) ? NAN : t.tD + Tkin(p, cfg.m.acc);
}

void computeClosures() {
  const Model &g = cfg.m;
  for (int ci = 0; ci < cfg.nc; ci++) {
    const Crossing &c = cfg.c[ci];
    Iv tmp[MAXT];
    int m = 0;
    for (int i = 0; i < ntrains; i++) {
      const Train &t = trains[i];
      double u = t.dir * c.x - g.stop;
      double front = at(t, u);
      if (isnan(front)) continue;
      double rear = at(t, u + g.len);
      if (isnan(rear)) rear = (isnan(t.tA) ? front : t.tA) + 1;
      tmp[m++] = {front - g.warn + c.close, rear + g.clear + c.open};
    }
    for (int i = 1; i < m; i++) {
      Iv x = tmp[i];
      int j = i - 1;
      while (j >= 0 && tmp[j].a > x.a) { tmp[j + 1] = tmp[j]; j--; }
      tmp[j + 1] = x;
    }
    int k = 0;
    for (int i = 0; i < m; i++) {
      if (k && tmp[i].a <= ivs[ci][k - 1].b + 5) ivs[ci][k - 1].b = fmax(ivs[ci][k - 1].b, tmp[i].b);
      else if (k < MAXIV) ivs[ci][k++] = tmp[i];
    }
    niv[ci] = k;
  }
}

const Iv *stateAt(int ci, double t) {
  for (int i = 0; i < niv[ci]; i++) if (ivs[ci][i].a <= t && t < ivs[ci][i].b) return &ivs[ci][i];
  return nullptr;
}
const Iv *nextAfter(int ci, double t) {
  for (int i = 0; i < niv[ci]; i++) if (ivs[ci][i].a > t) return &ivs[ci][i];
  return nullptr;
}

// ---------- Anzeige ----------
// 800x480: Kopf 0–75, Urteil 84–148, Richtungen 156–176, Kacheln 182–382, Knöpfe 398–470
const int M = 16;                                  // Rand
const int HEAD_H = 76;
const int VER_Y = 84, VER_H = 64;
const int DIR_Y = 158;
const int TILE_Y = 182, TILE_H = 200, TILE_GAP = 12;
const int TILE_W = (800 - 2 * M - 4 * TILE_GAP) / 5;  // 144
const int BTN_Y = 398, BTN_H = 72, BTN_GAP = 12;
const int BTN_W = (800 - 2 * M - 3 * BTN_GAP) / 4;    // 183

void shortName(const char *name, char *out, size_t n) {
  strlcpy(out, name, n);
  char *p = strstr(out, "strasse");
  if (p) *p = 0;
}

void drawHeader(double now) {
  spr.createSprite(800, HEAD_H);
  spr.fillSprite(C_BG);
  spr.fillRect(0, 0, 800, 10, C_INK);
  spr.setTextColor(C_INK);
  spr.setTextDatum(textdatum_t::top_left);
  spr.setFont(&fonts::FreeSansBold18pt7b);
  spr.drawString("Schranken Pfaeffikon ZH", M, 22);
  spr.setFont(&fonts::FreeSans9pt7b);
  if (fetchError || !lastOk) {
    spr.setTextColor(C_RED);
    spr.drawString(lastOk ? "Keine Verbindung zum Fahrplan - zeige letzte Daten" : "Lade Fahrplan ...", M, 56);
  } else {
    spr.setTextColor(C_GREY);
    char b[64];
    snprintf(b, sizeof(b), "Echtzeitdaten search.ch  -  aktualisiert vor %ld s", (long)(time(nullptr) - lastOk));
    spr.drawString(b, M, 56);
  }
  time_t tt = (time_t)now;
  struct tm lt;
  localtime_r(&tt, &lt);
  char clk[12];
  snprintf(clk, sizeof(clk), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
  spr.setTextColor(C_INK);
  spr.setTextDatum(textdatum_t::top_right);
  spr.setFont(&fonts::FreeSansBold24pt7b);
  spr.drawString(clk, 800 - M, 18);
  spr.pushSprite(0, 0);
  spr.deleteSprite();
}

void drawVerdict(double now) {
  double worstWait = -1;
  int worst = -1;
  for (int ci = 0; ci < cfg.nc; ci++) {
    double ta = now + (goMin + cfg.c[ci].drive) * 60.0;
    const Iv *ca = stateAt(ci, ta);
    if (ca && ca->b - ta > worstWait) { worstWait = ca->b - ta; worst = ci; }
  }
  bool bad = worst >= 0;
  uint16_t bg = bad ? C_RED : C_INK;
  spr.createSprite(800 - 2 * M, VER_H);
  spr.fillSprite(bg);
  spr.setTextColor(C_BG);
  spr.setTextDatum(textdatum_t::middle_left);
  spr.setFont(&fonts::FreeSansBold18pt7b);
  char when[16], b[96];
  if (goMin) snprintf(when, sizeof(when), "In %d Min", goMin);
  else strlcpy(when, "Jetzt", sizeof(when));
  if (!ntrains) snprintf(b, sizeof(b), "Warte auf Fahrplandaten ...");
  else if (bad) {
    char w[10], sn[24];
    fmtDur(worstWait, w, sizeof(w));
    shortName(cfg.c[worst].name, sn, sizeof(sn));
    snprintf(b, sizeof(b), "%s: Nr. %d %s zu, %s warten", when, cfg.c[worst].n, sn, w);
  } else snprintf(b, sizeof(b), "%s: alle Schranken offen", when);
  spr.drawString(b, 20, VER_H / 2 + 2);
  spr.pushSprite(M, VER_Y);
  spr.deleteSprite();
}

void drawStatic() {
  lcd.fillScreen(C_BG);
  // Richtungen
  lcd.setFont(&fonts::FreeSans9pt7b);
  lcd.setTextColor(C_GREY, C_BG);
  lcd.setTextDatum(textdatum_t::top_left);
  lcd.drawString("< Kempten / Wetzikon", M, DIR_Y);
  lcd.setTextDatum(textdatum_t::top_right);
  lcd.drawString("Fehraltorf / Zuerich >", 800 - M, DIR_Y);
  // Gleis hinter den Kacheln (sichtbar in den Lücken)
  lcd.fillRect(0, TILE_Y + 52, 800, 8, C_INK);
}

void drawTile(int ci, double now) {
  const Crossing &c = cfg.c[ci];
  const Iv *cur = stateAt(ci, now);
  const Iv *nx = nextAfter(ci, now);
  double ta = now + (goMin + c.drive) * 60.0;
  const Iv *ca = stateAt(ci, ta);
  uint16_t bg = cur ? C_RED : C_BG, fg = cur ? C_BG : C_INK;

  spr.createSprite(TILE_W, TILE_H);
  spr.fillSprite(bg);
  if (!cur) for (int i = 0; i < 3; i++) spr.drawRect(i, i, TILE_W - 2 * i, TILE_H - 2 * i, C_INK);
  spr.setTextColor(fg);
  spr.setTextDatum(textdatum_t::top_left);
  char b[24], d[10];
  snprintf(b, sizeof(b), "%d", c.n);
  spr.setFont(&fonts::FreeSansBold24pt7b);
  spr.setTextSize(1.6f);
  spr.drawString(b, 10, 8);
  spr.setTextSize(1);
  shortName(c.name, b, sizeof(b));
  spr.setFont(&fonts::FreeSansBold9pt7b);
  spr.drawString(b, 10, 74);
  spr.setFont(&fonts::FreeSansBold18pt7b);
  spr.drawString(cur ? "ZU" : "OFFEN", 10, 96);
  spr.setFont(&fonts::FreeSans12pt7b);
  if (cur) { fmtDur(cur->b - now, d, sizeof(d)); snprintf(b, sizeof(b), "auf in %s", d); }
  else if (nx) { fmtDur(nx->a - now, d, sizeof(d)); snprintf(b, sizeof(b), "zu in %s", d); }
  else strlcpy(b, "-", sizeof(b));
  spr.drawString(b, 10, 134);
  // Zustand bei deiner Ankunft
  const int AH = 38;
  uint16_t abg, afg;
  if (ca) { abg = cur ? C_BG : C_RED; afg = cur ? C_RED : C_BG; }
  else { abg = cur ? C_INK : C_INK; afg = C_BG; }
  spr.fillRect(0, TILE_H - AH, TILE_W, AH, abg);
  spr.setTextColor(afg);
  spr.setTextDatum(textdatum_t::middle_center);
  spr.setFont(&fonts::FreeSansBold12pt7b);
  if (ca) { fmtDur(ca->b - ta, d, sizeof(d)); snprintf(b, sizeof(b), "Ank. %s", d); }
  else strlcpy(b, "Ank. ok", sizeof(b));
  spr.drawString(b, TILE_W / 2, TILE_H - AH / 2 + 1);
  spr.pushSprite(M + ci * (TILE_W + TILE_GAP), TILE_Y);
  spr.deleteSprite();
}

void drawButtons() {
  const char *lab[4] = {"jetzt", "+2 Min", "+5 Min", "+10 Min"};
  lcd.setFont(&fonts::FreeSansBold18pt7b);
  lcd.setTextDatum(textdatum_t::middle_center);
  for (int i = 0; i < 4; i++) {
    int x = M + i * (BTN_W + BTN_GAP);
    bool on = GO[i] == goMin;
    lcd.fillRect(x, BTN_Y, BTN_W, BTN_H, on ? C_INK : C_BG);
    for (int k = 0; k < 3; k++) lcd.drawRect(x + k, BTN_Y + k, BTN_W - 2 * k, BTN_H - 2 * k, C_INK);
    lcd.setTextColor(on ? C_BG : C_INK, on ? C_INK : C_BG);
    lcd.drawString(lab[i], x + BTN_W / 2, BTN_Y + BTN_H / 2 + 2);
  }
}

void drawAll() {
  double now = nowS();
  drawHeader(now);
  drawVerdict(now);
  for (int ci = 0; ci < cfg.nc; ci++) drawTile(ci, now);
}

void message(const char *a, const char *b, const char *c = nullptr) {
  lcd.fillScreen(C_BG);
  lcd.fillRect(0, 0, 800, 10, C_INK);
  lcd.setTextColor(C_INK, C_BG);
  lcd.setTextDatum(textdatum_t::top_left);
  lcd.setFont(&fonts::FreeSansBold24pt7b);
  lcd.drawString(a, 40, 80);
  lcd.setFont(&fonts::FreeSans18pt7b);
  lcd.drawString(b, 40, 170);
  if (c) lcd.drawString(c, 40, 220);
}

void updateBrightness() {
  time_t t = time(nullptr);
  if (t < 1700000000) return;
  struct tm lt;
  localtime_r(&t, &lt);
  bool night = lt.tm_hour >= NIGHT_FROM || lt.tm_hour < NIGHT_TO;
  if (!asleep) lcd.setBrightness(night ? BRIGHT_NIGHT : BRIGHT_DAY);
}

// Touch-Controller (GT911) über den I/O-Expander PCA9557 sauber zurücksetzen.
// Nötig ab Board-Version V3.0 (laut Elecrow); auf älteren Boards antwortet niemand und es passiert nichts.
void touchResetV3() {
  const uint8_t PCA = 0x18;
  auto wr = [&](uint8_t reg, uint8_t val) {
    Wire.beginTransmission(PCA);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
  };
  Wire.begin(19, 20);
  if (wr(0x03, 0x00)) {          // alle Pins Ausgang
    wr(0x01, 0x00);              // IO0 und IO1 low
    delay(20);
    wr(0x01, 0x01);              // IO0 high
    delay(100);
    wr(0x03, 0x02);              // IO1 wieder Eingang
  }
  Wire.end();
}

// ---------- Ablauf ----------
void setup() {
  Serial.begin(115200);
  touchResetV3();
  lcd.begin();
  lcd.setBrightness(BRIGHT_DAY);
  lcd.fillScreen(C_BG);
  spr.setPsram(true);  // Sprites in den PSRAM, damit genug RAM für WLAN/TLS bleibt

  prefs.begin("schranken", false);
  String saved = prefs.getString("cfg", "");
  if (saved.length()) applyConfigJson(saved);

  WiFiManager wm;
  // Beim Einschalten den Bildschirm gedrückt halten = WLAN neu einrichten
  message("Schranken Pfaeffikon ZH", "Zum WLAN neu einrichten: jetzt Bildschirm", "gedrueckt halten.");
  uint32_t t0 = millis();
  bool reset = false;
  while (millis() - t0 < 2000) {
    int32_t x, y;
    if (lcd.getTouch(&x, &y)) { reset = true; break; }
    delay(20);
  }
  if (reset) {
    message("WLAN zuruecksetzen", "Gespeichertes WLAN wird geloescht.");
    wm.resetSettings();
    delay(1500);
  }
  wm.setAPCallback([](WiFiManager *) {
    message("WLAN einrichten", "Handy mit WLAN \"Schranken-Setup\" verbinden,", "dann dein Heim-WLAN waehlen.");
  });
  wm.setConfigPortalTimeout(600);
  message("Verbinde ...", "WLAN wird verbunden.");
  if (!wm.autoConnect("Schranken-Setup")) {
    message("Kein WLAN", "Neustart in 5 Sekunden.");
    delay(5000);
    ESP.restart();
  }

  WiFi.setSleep(false);         // WLAN-Stromsparen aus: stabilere Verbindung im Dauerbetrieb
  WiFi.setAutoReconnect(true);
  configTzTime(TZ_CH, "ch.pool.ntp.org", "pool.ntp.org");
  message("Verbunden", "Hole Uhrzeit ...");
  for (int i = 0; i < 40 && time(nullptr) < 1700000000; i++) delay(250);

  loadConfig();
  drawStatic();
  drawButtons();
  updateBrightness();
  lastActivity = millis();
}

void loop() {
  static uint32_t lastTrain = 0, lastCfg = 0, lastDraw = 0, lastTouch = 0;
  static bool first = true;
  uint32_t ms = millis();

  // WLAN verloren: höchstens alle 10 s neu verbinden (nicht in jeder Schleife)
  static uint32_t lastReconnect = 0;
  if (WiFi.status() != WL_CONNECTED && ms - lastReconnect > 10000) {
    lastReconnect = ms;
    Serial.println("WLAN getrennt, verbinde neu");
    WiFi.reconnect();
  }

  if (first || ms - lastTrain > (fetchError ? 15000UL : TRAIN_EVERY_MS)) {
    first = false;
    lastTrain = ms;
    static int failStreak = 0;
    if (loadTrains()) { lastOk = time(nullptr); fetchError = false; failStreak = 0; }
    else {
      fetchError = true;
      failStreak++;
      Serial.printf("Fahrplan-Fehler %d, WLAN-Status %d, IP %s, RSSI %d\n", failStreak,
                    (int)WiFi.status(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
      // Die WLAN-Verbindung kann «verbunden» melden und trotzdem nichts mehr erreichen
      // (z. B. nach einem Router-Neustart). Dann: nach ~1 Min neu verbinden,
      // nach ~5 Min das ganze Gerät neu starten.
      if (failStreak == 4) {
        Serial.println("WLAN wird neu aufgebaut");
        WiFi.disconnect(false, false);
        delay(500);
        WiFi.reconnect();
      } else if (failStreak >= 20) {
        Serial.println("Neustart wegen Verbindungsfehler");
        delay(200);
        ESP.restart();
      }
    }
    computeClosures();
    updateBrightness();
  }
  if (ms - lastCfg > CONFIG_EVERY_MS) {
    lastCfg = ms;
    loadConfig();
    computeClosures();
  }

  int32_t x, y;
  static bool swallow = false;  // Berührung, die den Bildschirm geweckt hat, löst keinen Knopf aus
  bool touched = lcd.getTouch(&x, &y);
  if (touched) lastActivity = ms;
  if (!touched) swallow = false;

  if (asleep && touched) {
    // Aufwecken: Anzeige sofort aktualisieren, dann Licht an, Abfahrt wieder auf «jetzt»
    asleep = false;
    swallow = true;
    if (goMin) { goMin = 0; drawButtons(); }
    drawAll();
    lastDraw = ms;
    updateBrightness();
  } else if (!asleep && ms - lastActivity > SLEEP_AFTER_MS) {
    asleep = true;
    lcd.setBrightness(0);
  }

  if (!asleep && !swallow && touched && ms - lastTouch > 250) {
    lastTouch = ms;
    if (y >= BTN_Y - 8) {
      int i = (x - M) / (BTN_W + BTN_GAP);
      if (i >= 0 && i < 4 && GO[i] != goMin) {
        goMin = GO[i];
        drawButtons();
        lastDraw = 0;
      }
    }
  }

  if (!asleep && ms - lastDraw >= 1000) {
    lastDraw = ms;
    drawAll();
  }
  delay(20);
}
