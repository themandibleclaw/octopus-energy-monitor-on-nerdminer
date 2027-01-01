#include <Arduino.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "energy.h"
#include "secrets.h"

extern const uint8_t bundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t bundleEnd[] asm("_binary_x509_crt_bundle_end");

static const char* API = "https://api.octopus.energy";
static const uint32_t REFRESH_MS = 30UL * 60 * 1000;
static const uint32_t TODAY_MS = 10UL * 60 * 1000;
static const uint32_t GAS_MS = 30UL * 60 * 1000;  // gas meters only report every 30 minutes
static const size_t CHUNK_DAYS = 4;  // days per request: fewer calls, but still fits in RAM
#ifndef LIVE_SECONDS
#define LIVE_SECONDS 90
#endif

struct Day {
  time_t start = 0;
  double kwh[2] = {0, 0}, pence[2] = {0, 0}, standing[2] = {0, 0};
  bool done[2] = {false, false};
};

TFT_eSPI tft;
WiFiClientSecure tls;
Fuel fuels[2];                       // 0 electricity, 1 gas
std::vector<Day> days;
double balance = NAN;
String problem;
String token;                        // GraphQL login, valid for an hour
uint32_t tokenAt = 0;
std::string device[2];               // Home Mini meter IDs, empty if none
bool deviceChecked = false;
Tariff todayTariff[2];
SmartSlots smart;                    // Intelligent Octopus Go charging slots
bool smartFailed = false;
time_t todayStart[2] = {0, 0};
double todayKwh[2] = {NAN, NAN}, todayPence[2] = {NAN, NAN}, liveWatts = NAN;
const uint16_t COL[2] = {TFT_CYAN, TFT_ORANGE};
const uint16_t DIM = 0x8410;

void status(const String& s) {
  Serial.println(s);
  tft.fillRect(0, 224, 320, 16, TFT_BLACK);
  tft.setTextDatum(TL_DATUM); tft.setTextColor(DIM, TFT_BLACK);
  tft.drawString(s, 4, 224, 2);
}

bool finish(HTTPClient& http, int code, JsonDocument& doc, const char* what) {
  bool ok = false;
  if (code == 200) {
    String body = http.getString();
    ok = !deserializeJson(doc, body);
    if (!ok) problem = String(what) + ": bad reply";
  } else {
    problem = String(what) + (code == 401 || code == 403 ? ": check API key" : ": error " + String(code));
  }
  http.end();
  if (!ok) Serial.println(problem);
  return ok;
}

bool getJson(const String& path, bool auth, JsonDocument& doc, const char* what) {
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  http.begin(tls, String(API) + path);
  if (auth) http.setAuthorization(OCTOPUS_API_KEY, "");
  return finish(http, http.GET(), doc, what);
}

bool post(const String& query, const String& auth, JsonDocument& doc) {
  JsonDocument q; q["query"] = query;
  String body; serializeJson(q, body);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  http.begin(tls, String(API) + "/v1/graphql/");
  http.addHeader("Content-Type", "application/json");
  if (auth.length()) http.addHeader("Authorization", auth);
  return finish(http, http.POST(body), doc, "GraphQL");
}

// Logs in when needed. These extras are optional, so they never set `problem`.
bool graphql(const String& query, JsonDocument& doc) {
  String before = problem;
  bool ok = false;
  if (!token.length() || millis() - tokenAt > 50UL * 60 * 1000) {
    JsonDocument a;
    token = "";
    if (post("mutation{obtainKrakenToken(input:{APIKey:\"" OCTOPUS_API_KEY "\"}){token}}", "", a))
      token = a["data"]["obtainKrakenToken"]["token"] | "";
    tokenAt = millis();
  }
  if (token.length()) {
    ok = post(query, token, doc) && doc["errors"].isNull();
    if (!ok) {
      const char* why = doc["errors"][0]["message"] | "request failed";
      Serial.printf("GraphQL: %s\n", why);
      token = "";
    }
  }
  problem = before;
  return ok;
}

void fetchBalance() {
  JsonDocument d;
  if (graphql("{account(accountNumber:\"" OCTOPUS_ACCOUNT "\"){balance}}", d)) {
    double v = number(d["data"]["account"]["balance"]);
    if (!isnan(v)) balance = v / 100.0;
  }
}

String range(time_t from, time_t to) {
  return "?page_size=250&period_from=" + String(isoUtc(from).c_str()) +
         "&period_to=" + String(isoUtc(to).c_str());
}

bool isIntelligentGo(const Agreement& ag) { return ag.tariff.find("-IOG-") != std::string::npos; }

bool fetchTariff(int f, const Agreement& ag, time_t from, time_t to, Tariff& out) {
  const char* kind = f ? "gas" : "electricity";
  String base = String("/v1/products/") + productCode(ag.tariff).c_str() + "/" + kind +
                "-tariffs/" + ag.tariff.c_str() + "/";
  auto rates = [&](const char* name, std::vector<Rate>& r) {
    JsonDocument doc;
    if (!getJson(base + name + "/" + range(from, to), false, doc, "Tariff")) return false;
    r = parseRates(doc);
    return true;
  };
  out = Tariff();
  if (!rates("standing-charges", out.standing)) return false;
  bool eco7 = ag.tariff.compare(0, 5, "E-2R-") == 0;
  if (!eco7 && !isIntelligentGo(ag) && !rates("standard-unit-rates", out.unit)) return false;
  if (!out.unit.empty()) return true;
  if (!rates("day-unit-rates", out.unit)) return false;
  if (out.unit.empty()) return rates("standard-unit-rates", out.unit);
  out.mode = eco7 ? Tariff::ECO7 : Tariff::EV;
  return rates("night-unit-rates", out.night);
}

time_t dayEnd(time_t start) {
  struct tm s; localtime_r(&start, &s);
  return localMidnight(s.tm_year + 1900, s.tm_mon + 1, s.tm_mday + 1);
}

// Fills one fuel for days[a..b), which share one agreement. A day stays not done
// until all its readings exist.
bool fetchDays(int f, size_t a, size_t b, const Agreement& ag) {
  Fuel& fuel = fuels[f];
  time_t from = days[a].start, to = dayEnd(days[b - 1].start);
  std::vector<Slot> slots;
  for (size_t i = fuel.serials.size(); i-- > 0 && slots.empty();) {
    JsonDocument doc;
    if (!getJson(String("/v1/") + (f ? "gas" : "electricity") + "-meter-points/" +
                 fuel.point.c_str() + "/meters/" + fuel.serials[i].c_str() + "/consumption/" +
                 range(from, to), true, doc, "Usage"))
      return false;
    slots = parseSlots(doc);
  }
  if (slots.empty()) return true;    // not published yet

  Tariff tariff;
  if (!fetchTariff(f, ag, from, to, tariff)) return false;
  for (size_t i = a; i < b; i++) {
    Day& d = days[i];
    time_t end = dayEnd(d.start);
    double kwh = 0, pence = 0;
    size_t n = 0;
    for (auto& s : slots) {
      if (s.from < d.start || s.from >= end) continue;
      double k = f ? gasKwh(s.used, GAS_IN_M3, GAS_CALORIFIC) : s.used;
      double c = tariff.cost(k, s.from, ECO7_NIGHT_START, ECO7_NIGHT_END, smart);
      if (isnan(c)) { problem = "Tariff: missing rate"; return false; }
      kwh += k; pence += c; n++;
    }
    if (!n) continue;
    double sc = rateAt(tariff.standing, d.start);
    d.kwh[f] = kwh; d.pence[f] = pence; d.standing[f] = isnan(sc) ? 0 : sc;
    d.done[f] = n >= (size_t)((end - d.start) / 1800);
  }
  return true;
}

void fetchFuel(int f) {
  for (size_t i = 0; i < days.size();) {
    const Agreement* ag = agreementAt(fuels[f], days[i].start);
    if (!ag) days[i].done[f] = true;
    if (days[i].done[f]) { i++; continue; }
    size_t j = i + 1;
    while (j < days.size() && j - i < CHUNK_DAYS && !days[j].done[f] &&
           agreementAt(fuels[f], days[j].start) == ag) j++;
    status(String("Loading ") + (f ? "gas" : "electricity") + ", day " + String(i + 1) +
           " of " + String(days.size()));
    fetchDays(f, i, j, *ag);
    i = j;
  }
}

// Intelligent Octopus Go only: when the car was smart-charged
void fetchSmart() {
  const Agreement* ag = agreementAt(fuels[0], time(nullptr));
  if (!ag || !isIntelligentGo(*ag)) return;
  JsonDocument d;
  if (!graphql("{completedDispatches(accountNumber:\"" OCTOPUS_ACCOUNT "\")"
               "{start end delta meta{source}}}", d)) {
    smartFailed = true;
    problem = "No car charging data: cost may be high";
    return;
  }
  // Keep slots already seen: Octopus may only return recent ones
  static std::map<time_t, Dispatch> seen;
  for (auto& x : parseDispatches(d)) seen[x.from] = x;
  while (seen.size() && seen.begin()->first < time(nullptr) - 40L * 86400) seen.erase(seen.begin());
  std::vector<Dispatch> all;
  for (auto& x : seen) all.push_back(x.second);
  smart = smartSlots(all);
  if (smartFailed) for (auto& day : days) day.done[0] = false;  // price those days again
  smartFailed = false;
}

void findMini() {
  JsonDocument d;
  if (!graphql("{account(accountNumber:\"" OCTOPUS_ACCOUNT "\"){"
               "electricityAgreements(active:true){meterPoint{mpan meters(includeInactive:false)"
               "{smartImportElectricityMeter{deviceId}}}}"
               "gasAgreements(active:true){meterPoint{mprn meters(includeInactive:false)"
               "{smartGasMeter{deviceId}}}}}}", d))
    return;                          // try again at the next refresh
  for (int f = 0; f < 2; f++)
    if (fuels[f].point.size()) device[f] = findDevice(d, f, fuels[f].point);
  deviceChecked = true;
}

// Today's use so far, from the Home Mini
void fetchToday(int f) {
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  time_t start = localMidnight(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  if (start != todayStart[f]) {
    todayKwh[f] = todayPence[f] = NAN;
    const Agreement* ag = agreementAt(fuels[f], now);
    String before = problem;
    if (ag && fetchTariff(f, *ag, start, dayEnd(start), todayTariff[f])) todayStart[f] = start;
    problem = before;
    if (start != todayStart[f]) return;
  }
  JsonDocument d;
  if (!graphql(String("{smartMeterTelemetry(deviceId:\"") + device[f].c_str() + "\",start:\"" +
               isoUtc(start).c_str() + "\",end:\"" + isoUtc(now).c_str() +
               "\",grouping:HALF_HOURLY){readAt consumptionDelta}}", d)) return;
  double kwh = 0, pence = 0;
  size_t n = 0;
  for (auto& s : parseTelemetry(d)) {
    if (s.from < start) continue;
    kwh += s.used; n++;
    pence += todayTariff[f].cost(s.used, s.from, ECO7_NIGHT_START, ECO7_NIGHT_END, smart);
  }
  if (!n) return;                    // nothing reported yet: don't claim zero
  todayKwh[f] = kwh; todayPence[f] = pence;  // pence is NAN if a rate is missing
}

void fetchLive() {
  liveWatts = NAN;
  JsonDocument d;
  if (!graphql(String("{smartMeterTelemetry(deviceId:\"") + device[0].c_str() +
               "\"){readAt demand}}", d)) return;
  time_t newest = time(nullptr) - 300;  // ignore anything older than 5 minutes
  for (JsonObject r : d["data"]["smartMeterTelemetry"].as<JsonArray>()) {
    time_t at = parseIso(r["readAt"]);
    if (at >= newest) { newest = at; liveWatts = number(r["demand"]); }
  }
}

bool hasMini() { return device[0].size() || device[1].size(); }

void drawLive() {
  char b[48];
  tft.fillRect(0, 125, 320, 33, TFT_BLACK);
  if (device[0].size()) {
    tft.setTextDatum(TL_DATUM); tft.setTextColor(DIM, TFT_BLACK);
    tft.drawString("Now", 4, 134, 2);
    tft.setTextColor(TFT_YELLOW, TFT_BLACK);
    if (isnan(liveWatts)) strcpy(b, "--");
    else if (fabs(liveWatts) < 9999.5) snprintf(b, sizeof b, "%.0f W", liveWatts);
    else snprintf(b, sizeof b, "%.1f kW", liveWatts / 1000);
    tft.drawString(b, 34, 131, 4);
  }
  tft.setTextDatum(TR_DATUM);
  for (int f = 0; f < 2; f++) {
    if (isnan(todayKwh[f])) continue;
    if (isnan(todayPence[f])) snprintf(b, sizeof b, "Today %.1f kWh", todayKwh[f]);
    else snprintf(b, sizeof b, "Today %.2f, %.1f kWh", todayPence[f] / 100, todayKwh[f]);
    tft.setTextColor(COL[f], TFT_BLACK);
    tft.drawString(b, 316, f ? 141 : 125, 2);
  }
}

void draw(time_t periodStart, time_t periodEnd) {
  tft.fillScreen(TFT_BLACK);
  char b[48];
  double total = 0, dayTotal = 0;
  int counted = 0;
  const Day* last = nullptr;
  double use[2] = {0, 0}, cost[2] = {0, 0};
  for (auto& d : days) {
    bool full = d.done[0] && d.done[1];
    if (full) last = &d;
    if (d.start < periodStart) continue;
    for (int f = 0; f < 2; f++) {
      use[f] += d.kwh[f];
      cost[f] += d.pence[f] + d.standing[f];
      total += d.pence[f] + d.standing[f];
      if (full) dayTotal += d.pence[f] + d.standing[f];
    }
    if (full) counted++;
  }
  int length = lround((periodEnd - periodStart) / 86400.0);

  tft.setTextDatum(TL_DATUM); tft.setTextColor(DIM, TFT_BLACK);
  tft.drawString("This bill so far", 4, 2, 2);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  snprintf(b, sizeof b, "GBP %.2f", total / 100); tft.drawString(b, 4, 20, 4);
  tft.setTextDatum(TR_DATUM); tft.setTextColor(DIM, TFT_BLACK);
  if (counted) {
    snprintf(b, sizeof b, "Forecast %.2f", dayTotal / counted * length / 100);
    tft.drawString(b, 316, 2, 2);
  }
  if (!isnan(balance)) {
    snprintf(b, sizeof b, "Balance %.2f %s", fabs(balance), balance < 0 ? "owed" : "credit");
    tft.setTextColor(balance < 0 ? TFT_RED : TFT_GREEN, TFT_BLACK);
    tft.drawString(b, 316, 22, 2);
  }

  for (int f = 0; f < 2; f++) {
    int x = f ? 164 : 4;
    tft.setTextDatum(TL_DATUM); tft.setTextColor(COL[f], TFT_BLACK);
    tft.drawString(f ? "Gas" : "Electricity", x, 50, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    if (last) snprintf(b, sizeof b, "%.2f", (last->pence[f] + last->standing[f]) / 100);
    else strcpy(b, "--");
    tft.drawString(b, x, 68, 4);
    if (last) {
      struct tm t; localtime_r(&last->start, &t);
      char day[12]; strftime(day, sizeof day, "%a %d", &t);
      snprintf(b, sizeof b, "%s: %.1f kWh", day, last->kwh[f]);
      tft.setTextColor(DIM, TFT_BLACK); tft.drawString(b, x, 92, 2);
    }
    tft.setTextColor(DIM, TFT_BLACK);
    snprintf(b, sizeof b, "Bill: %.2f, %.0f kWh", cost[f] / 100, use[f]);
    tft.drawString(b, x, 108, 2);
  }

  if (hasMini()) drawLive();

  // Last 14 days, stacked: electricity below, gas on top
  const int base = 208, height = hasMini() ? 48 : 76, n = 14, w = 22;
  size_t first = days.size() > n ? days.size() - n : 0;
  double peak = 1;
  for (size_t i = first; i < days.size(); i++)
    peak = max(peak, days[i].pence[0] + days[i].pence[1] + days[i].standing[0] + days[i].standing[1]);
  tft.setTextDatum(TC_DATUM); tft.setTextColor(DIM, TFT_BLACK);
  for (size_t i = first; i < days.size(); i++) {
    int x = 6 + (i - first) * w, y = base;
    for (int f = 0; f < 2; f++) {
      int h = lround((days[i].pence[f] + days[i].standing[f]) / peak * height);
      tft.fillRect(x, y - h, w - 5, h, COL[f]);
      y -= h;
    }
    struct tm t; localtime_r(&days[i].start, &t);
    tft.drawString(String(t.tm_mday), x + (w - 5) / 2, base + 3, 1);
  }
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  strftime(b, sizeof b, "Updated %H:%M", &t);
  status(problem.length() ? problem : String(b));
}

void refresh() {
  problem = "";
  if (fuels[0].point.empty() && fuels[1].point.empty()) {
    status("Finding your meters...");
    JsonDocument doc;
    if (!getJson("/v1/accounts/" OCTOPUS_ACCOUNT "/", true, doc, "Account")) { status(problem); return; }
    parseAccount(doc, fuels[0], fuels[1]);
    if (fuels[0].point.empty() && fuels[1].point.empty()) { status("No meters on account"); return; }
  }
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  int y = t.tm_year + 1900, m = t.tm_mon + 1;
  if (t.tm_mday < BILL_DAY) m--;
  time_t pStart = localMidnight(y, m, BILL_DAY), pEnd = localMidnight(y, m + 1, BILL_DAY);

  // Complete days from the bill start, or 14 days back if that is earlier
  std::vector<Day> next;
  int back = max(14, (int)lround((now - pStart) / 86400.0) + 1);
  for (int i = back; i >= 1; i--) {
    Day d; d.start = localMidnight(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday - i);
    if (i > 14 && d.start < pStart) continue;
    for (auto& old : days) if (old.start == d.start) d = old;
    next.push_back(d);
  }
  days = next;
  fetchSmart();
  fetchFuel(0);
  fetchFuel(1);
  if (!deviceChecked) findMini();
  fetchBalance();
  draw(pStart, pEnd);
}

void setup() {
  Serial.begin(115200);
  tft.init(); tft.setRotation(1); tft.fillScreen(TFT_BLACK);
  pinMode(TFT_BL, OUTPUT); digitalWrite(TFT_BL, HIGH);
  status("Joining Wi-Fi...");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; WiFi.status() != WL_CONNECTED; i++) {
    delay(500);
    if (i == 60) { status("No Wi-Fi: check secrets.h"); delay(10000); ESP.restart(); }
  }
  tls.setCACertBundle(bundleStart, bundleEnd - bundleStart);
  configTzTime("GMT0BST,M3.5.0/1,M10.5.0", "pool.ntp.org", "time.google.com");
  status("Setting clock...");
  while (time(nullptr) < 1700000000) delay(200);
}

void loop() {
  static uint32_t last = 0, lastToday = 0, lastGas = 0, lastLive = 0;
  static bool ran = false, mini = false;
  uint32_t wait = problem.length() ? 5UL * 60 * 1000 : REFRESH_MS;
  if (!ran || millis() - last > wait) { refresh(); last = millis(); ran = true; }
  if (hasMini()) {
    bool redraw = false;
    auto due = [&](int f, uint32_t& at, uint32_t every) {
      if (device[f].empty() || (mini && millis() - at <= every)) return false;
      at = millis();
      return redraw = true;
    };
    if (due(0, lastToday, TODAY_MS)) fetchToday(0);
    if (due(1, lastGas, GAS_MS)) fetchToday(1);
    if (due(0, lastLive, LIVE_SECONDS * 1000UL)) fetchLive();
    mini = true;
    if (redraw) drawLive();
  }
  delay(200);
}
