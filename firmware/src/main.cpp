// Schranken-Display Pfäffikon ZH
// ESP32-2432S028R («Cheap Yellow Display», 320x240, Touch)
// Holt Echtzeit-Fahrplandaten von search.ch und berechnet, wann die 5 Bahnschranken zu sind.
// Gleiches Modell wie die Webseite (index.html); gemeinsame Werte aus config.json auf GitHub Pages.

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <XPT2046_Touchscreen.h>
#include <SPI.h>
#include <time.h>
#include <math.h>

// ---------- Einstellungen ----------
static const char *CONFIG_URL = "https://cossu299.github.io/schranken-pfaeffikon/config.json";
static const char *TZ_CH = "CET-1CEST,M3.5.0,M10.5.0/3";
static const uint32_t TRAIN_EVERY_MS = 60UL * 1000;
static const uint32_t CONFIG_EVERY_MS = 60UL * 60 * 1000;

// Touch (eigener SPI-Bus auf dem CYD)
#define XPT_CLK 25
#define XPT_MISO 39
#define XPT_MOSI 32
#define XPT_CS 33
#define XPT_IRQ 36

// Farben
#define C_BG TFT_WHITE
#define C_INK TFT_BLACK
#define C_RED 0xE005   // ~ #e4002b
#define C_GREY 0x8C51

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

TFT_eSPI tft;
TFT_eSprite spr(&tft);
SPIClass touchSpi(VSPI);
XPT2046_Touchscreen ts(XPT_CS, XPT_IRQ);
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

void fmtHM(double t, char *buf, size_t n) {
  time_t tt = (time_t)t;
  struct tm lt;
  localtime_r(&tt, &lt);
  snprintf(buf, n, "%02d:%02d", lt.tm_hour, lt.tm_min);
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
int findTrain(const char *z) {
  for (int i = 0; i < ntrains; i++) if (!strcmp(trains[i].z, z)) return i;
  return -1;
}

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
    // sortieren (kleine Mengen)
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
// Layout 320x240: Kopf 0–25, Urteil 28–61, Kacheln 66–187, Knöpfe 194–239
const int TILE_W = 62, TILE_GAP = 2, TILE_Y = 66, TILE_H = 122;
const int BTN_Y = 194, BTN_H = 46, BTN_W = 77, BTN_GAP = 4;

void shortName(const char *name, char *out, size_t n) {
  // «Hittnauerstrasse» -> «Hittnauer»; auf Kachelbreite kürzen
  strlcpy(out, name, n);
  char *p = strstr(out, "strasse");
  if (p) *p = 0;
  if (strlen(out) > 7) { out[6] = '.'; out[7] = 0; }
}

void drawHeader(double now) {
  spr.createSprite(320, 26);
  spr.fillSprite(C_BG);
  spr.fillRect(0, 0, 320, 4, C_INK);
  spr.setTextDatum(TL_DATUM);
  if (fetchError || !lastOk) {
    spr.setTextColor(C_RED, C_BG);
    spr.drawString(lastOk ? "Keine Daten - zeige letzte" : "Lade Fahrplan...", 2, 8, 2);
  } else {
    spr.setTextColor(C_INK, C_BG);
    spr.drawString("SCHRANKEN PFAEFFIKON", 2, 8, 2);
  }
  time_t tt = (time_t)now;
  struct tm lt;
  localtime_r(&tt, &lt);
  char b[12];
  snprintf(b, sizeof(b), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
  spr.setTextDatum(TR_DATUM);
  spr.setTextColor(C_INK, C_BG);
  spr.drawString(b, 318, 6, 2);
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
  spr.createSprite(320, 34);
  spr.fillSprite(bg);
  spr.setTextColor(TFT_WHITE, bg);
  spr.setTextDatum(ML_DATUM);
  char when[12], b[48];
  if (goMin) snprintf(when, sizeof(when), "+%d Min", goMin);
  else strlcpy(when, "Jetzt los", sizeof(when));
  if (!ntrains) snprintf(b, sizeof(b), "Warte auf Daten");
  else if (bad) {
    char w[10];
    fmtDur(worstWait, w, sizeof(w));
    snprintf(b, sizeof(b), "%s: Nr.%d zu, %s", when, cfg.c[worst].n, w);
  } else snprintf(b, sizeof(b), "%s: alle offen", when);
  spr.drawString(b, 8, 18, 4);
  spr.pushSprite(0, 28);
  spr.deleteSprite();
}

void drawTile(int ci, double now) {
  const Crossing &c = cfg.c[ci];
  const Iv *cur = stateAt(ci, now);
  const Iv *nx = nextAfter(ci, now);
  double ta = now + (goMin + c.drive) * 60.0;
  const Iv *ca = stateAt(ci, ta);
  uint16_t bg = cur ? C_RED : C_BG, fg = cur ? TFT_WHITE : C_INK;

  spr.createSprite(TILE_W, TILE_H);
  spr.fillSprite(bg);
  if (!cur) spr.drawRect(0, 0, TILE_W, TILE_H, C_INK), spr.drawRect(1, 1, TILE_W - 2, TILE_H - 2, C_INK);
  spr.setTextColor(fg, bg);
  spr.setTextDatum(TL_DATUM);
  char b[16];
  snprintf(b, sizeof(b), "%d", c.n);
  spr.drawString(b, 6, 4, 4);
  shortName(c.name, b, sizeof(b));
  spr.drawString(b, 5, 32, 2);
  spr.drawString(cur ? "ZU" : "OFFEN", 5, 52, 2);
  char d[10];
  if (cur) { fmtDur(cur->b - now, d, sizeof(d)); snprintf(b, sizeof(b), "auf %s", d); }
  else if (nx) { fmtDur(nx->a - now, d, sizeof(d)); snprintf(b, sizeof(b), "zu %s", d); }
  else strlcpy(b, "-", sizeof(b));
  spr.drawString(b, 5, 70, 2);
  // Zustand bei Ankunft
  uint16_t abg = ca ? (cur ? TFT_WHITE : C_RED) : (cur ? C_RED : C_INK);
  uint16_t afg = ca ? (cur ? C_RED : TFT_WHITE) : TFT_WHITE;
  spr.fillRect(0, TILE_H - 28, TILE_W, 28, abg);
  spr.setTextColor(afg, abg);
  spr.setTextDatum(MC_DATUM);
  if (ca) { fmtDur(ca->b - ta, d, sizeof(d)); snprintf(b, sizeof(b), "Ank %s", d); }
  else strlcpy(b, "Ank ok", sizeof(b));
  spr.drawString(b, TILE_W / 2, TILE_H - 14, 2);
  spr.pushSprite(ci * (TILE_W + TILE_GAP), TILE_Y);
  spr.deleteSprite();
}

void drawButtons() {
  const char *lab[4] = {"jetzt", "+2", "+5", "+10"};
  for (int i = 0; i < 4; i++) {
    int x = i * (BTN_W + BTN_GAP);
    bool on = GO[i] == goMin;
    tft.fillRect(x, BTN_Y, BTN_W, BTN_H, on ? C_INK : C_BG);
    tft.drawRect(x, BTN_Y, BTN_W, BTN_H, C_INK);
    tft.drawRect(x + 1, BTN_Y + 1, BTN_W - 2, BTN_H - 2, C_INK);
    tft.setTextColor(on ? TFT_WHITE : C_INK, on ? C_INK : C_BG);
    tft.setTextDatum(MC_DATUM);
    tft.drawString(lab[i], x + BTN_W / 2, BTN_Y + BTN_H / 2, 4);
  }
}

void drawAll() {
  double now = nowS();
  drawHeader(now);
  drawVerdict(now);
  for (int ci = 0; ci < cfg.nc; ci++) drawTile(ci, now);
}

void message(const char *a, const char *b, const char *c = nullptr) {
  tft.fillScreen(C_BG);
  tft.fillRect(0, 0, 320, 6, C_INK);
  tft.setTextColor(C_INK, C_BG);
  tft.setTextDatum(TL_DATUM);
  tft.drawString(a, 10, 30, 4);
  tft.drawString(b, 10, 80, 2);
  if (c) tft.drawString(c, 10, 104, 2);
}

// ---------- Touch ----------
bool touchPoint(int &x, int &y) {
  if (!ts.tirqTouched() || !ts.touched()) return false;
  TS_Point p = ts.getPoint();
  x = map(p.x, 200, 3700, 0, 320);
  y = map(p.y, 240, 3800, 0, 240);
  x = constrain(x, 0, 319);
  y = constrain(y, 0, 239);
  return true;
}

// ---------- Ablauf ----------
void setup() {
  Serial.begin(115200);
  tft.init();
  tft.setRotation(1);
  tft.fillScreen(C_BG);

  touchSpi.begin(XPT_CLK, XPT_MISO, XPT_MOSI, XPT_CS);
  ts.begin(touchSpi);
  ts.setRotation(1);

  prefs.begin("schranken", false);
  String saved = prefs.getString("cfg", "");
  if (saved.length()) applyConfigJson(saved);

  WiFiManager wm;
  // Beim Einschalten den Bildschirm gedrückt halten = WLAN neu einrichten
  delay(300);
  if (ts.touched()) {
    message("WLAN zuruecksetzen", "Gespeichertes WLAN wird geloescht.");
    wm.resetSettings();
    delay(1500);
  }
  wm.setAPCallback([](WiFiManager *) {
    message("WLAN einrichten", "Handy mit WLAN \"Schranken-Setup\" verbinden,", "dann dein Heim-WLAN waehlen.");
  });
  wm.setConfigPortalTimeout(600);
  message("Verbinde...", "WLAN wird verbunden.");
  if (!wm.autoConnect("Schranken-Setup")) {
    message("Kein WLAN", "Neustart in 5 Sekunden.");
    delay(5000);
    ESP.restart();
  }

  configTzTime(TZ_CH, "ch.pool.ntp.org", "pool.ntp.org");
  message("Verbunden", "Hole Uhrzeit...");
  for (int i = 0; i < 40 && time(nullptr) < 1700000000; i++) delay(250);

  loadConfig();
  tft.fillScreen(C_BG);
  drawButtons();
}

void loop() {
  static uint32_t lastTrain = 0, lastCfg = 0, lastDraw = 0, lastTouch = 0;
  static bool first = true;
  uint32_t ms = millis();

  if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();

  if (first || ms - lastTrain > (fetchError ? 15000UL : TRAIN_EVERY_MS)) {
    first = false;
    lastTrain = ms;
    if (loadTrains()) { lastOk = time(nullptr); fetchError = false; }
    else fetchError = true;
    computeClosures();
  }
  if (ms - lastCfg > CONFIG_EVERY_MS) {
    lastCfg = ms;
    loadConfig();
    computeClosures();
  }

  int x, y;
  if (ms - lastTouch > 250 && touchPoint(x, y) && y >= BTN_Y - 6) {
    lastTouch = ms;
    int i = x / (BTN_W + BTN_GAP);
    if (i >= 0 && i < 4 && GO[i] != goMin) {
      goMin = GO[i];
      drawButtons();
      lastDraw = 0;
    }
  }

  if (ms - lastDraw >= 1000) {
    lastDraw = ms;
    drawAll();
  }
  delay(20);
}
