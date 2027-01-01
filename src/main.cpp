#include <Arduino.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "app.h"
#include "energy.h"

extern const uint8_t bundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t bundleEnd[] asm("_binary_x509_crt_bundle_end");

static const char* API = "https://api.octopus.energy";
static const uint32_t REFRESH_MS = 30UL * 60 * 1000;
static const uint32_t TODAY_MS = 10UL * 60 * 1000;
static const uint32_t GAS_MS = 30UL * 60 * 1000;  // gas meters only report every 30 minutes
static const size_t CHUNK_DAYS = 4;  // days per request: fewer calls, but still fits in RAM

struct Day {
  time_t start = 0;
  double kwh[3] = {0, 0, 0}, pence[3] = {0, 0, 0}, standing[3] = {0, 0, 0};
  bool done[3] = {false, false, false};
  double cost(int f) const { return pence[f] + standing[f]; }
  double net() const { return cost(0) + cost(1) - pence[2] + standing[2]; }
};

TFT_eSPI tft;
Settings cfg;
WiFiClientSecure tls;
Fuel fuels[3];                       // 0 electricity, 1 gas, 2 electricity sold (export)
std::vector<Day> days;
double balance = NAN;
String problem;
String token;                        // GraphQL login, valid for an hour
uint32_t tokenAt = 0;
std::string device[2];               // Home Mini meter IDs, empty if none
bool deviceChecked = false;
Tariff todayTariff[3];
SmartSlots smart;                    // Intelligent Octopus Go charging slots
bool smartFailed = false;
std::set<time_t> cheapNow;           // the same slots plus planned ones, for the price display
std::vector<std::string> chargers;   // cars and chargers Octopus controls
bool chargersChecked = false;
Day latest;                          // newest complete day
time_t todayStart[3] = {0, 0, 0};
double todayKwh[3] = {NAN, NAN, NAN}, todayPence[3] = {NAN, NAN, NAN}, liveWatts = NAN;
double billPence[3] = {0, 0, 0};
const uint16_t COL[3] = {TFT_CYAN, TFT_ORANGE, 0xAFE5};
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
  if (auth) http.setAuthorization(cfg.key.c_str(), "");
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
    if (post(String("mutation{obtainKrakenToken(input:{APIKey:\"") + cfg.key.c_str() + "\"}){token}}", "", a))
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
  if (graphql(String("{account(accountNumber:\"") + cfg.account.c_str() + "\"){balance}}", d)) {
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
  const char* kind = f == 1 ? "gas" : "electricity";
  String base = String("/v1/products/") + productCode(ag.tariff).c_str() + "/" + kind +
                "-tariffs/" + ag.tariff.c_str() + "/";
  auto rates = [&](const char* name, std::vector<Rate>& r) {
    JsonDocument doc;
    if (!getJson(base + name + "/" + range(from, to), false, doc, "Tariff")) return false;
    r = parseRates(doc, cfg.directDebit);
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
    if (!getJson(String("/v1/") + (f == 1 ? "gas" : "electricity") + "-meter-points/" +
                 fuel.point.c_str() + "/meters/" + fuel.serials[i].c_str() + "/consumption/" +
                 range(from, to), true, doc, "Usage"))
      return false;
    slots = parseSlots(doc);
  }
  // Readings still missing after 5 days are unlikely to come, so stop asking
  const time_t giveUp = time(nullptr) - 5 * 86400;
  for (size_t i = a; i < b; i++)
    if (slots.empty() && dayEnd(days[i].start) < giveUp) days[i].done[f] = true;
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
      double k = f == 1 ? gasKwh(s.used, cfg.gasM3, cfg.calorific) : s.used;
      double c = tariff.cost(k, s.from, cfg.eco7Start, cfg.eco7End, smart);
      if (isnan(c)) { problem = "Tariff: missing rate"; return false; }
      kwh += k; pence += c; n++;
    }
    bool old = end < giveUp;
    if (!n) { d.done[f] = old; continue; }
    double sc = rateAt(tariff.standing, d.start);
    d.kwh[f] = kwh; d.pence[f] = pence; d.standing[f] = isnan(sc) ? 0 : sc;
    d.done[f] = old || n >= (size_t)((end - d.start) / 1800);
  }
  return true;
}

void fetchFuel(int f) {
  for (size_t i = 0; i < days.size();) {
    checkSetupButton();
    const Agreement* ag = agreementAt(fuels[f], days[i].start);
    if (!ag) days[i].done[f] = true;
    if (days[i].done[f]) { i++; continue; }
    size_t j = i + 1;
    while (j < days.size() && j - i < CHUNK_DAYS && !days[j].done[f] &&
           agreementAt(fuels[f], days[j].start) == ag) j++;
    status(String("Loading ") + (f == 0 ? "electricity" : f == 1 ? "gas" : "export") + ", day " + String(i + 1) +
           " of " + String(days.size()));
    fetchDays(f, i, j, *ag);
    i = j;
  }
}

void fetchPlanned(std::vector<Dispatch>& out) {
  if (!chargersChecked) {
    JsonDocument d;
    if (!graphql(String("{devices(accountNumber:\"") + cfg.account.c_str() + "\"){id __typename}}", d)) return;
    for (JsonObject x : d["data"]["devices"].as<JsonArray>()) {
      std::string type = x["__typename"] | "";
      if (type == "SmartFlexVehicle" || type == "SmartFlexChargePoint") chargers.push_back(x["id"] | "");
    }
    chargersChecked = true;
  }
  for (auto& id : chargers) {
    JsonDocument d;
    if (graphql(String("{flexPlannedDispatches(deviceId:\"") + id.c_str() + "\"){start end type}}", d))
      addPlanned(d["data"]["flexPlannedDispatches"], out);
  }
}

// Intelligent Octopus Go only: when the car was smart-charged
void fetchSmart() {
  const Agreement* ag = agreementAt(fuels[0], time(nullptr));
  if (!ag || !isIntelligentGo(*ag)) return;
  JsonDocument d;
  if (!graphql(String("{completedDispatches(accountNumber:\"") + cfg.account.c_str() + "\")"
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
  fetchPlanned(all);
  cheapNow = smartSlots(all).cheap;
  if (smartFailed) for (auto& day : days) day.done[0] = false;  // price those days again
  smartFailed = false;
}

void findMini() {
  JsonDocument d;
  if (!graphql(String("{account(accountNumber:\"") + cfg.account.c_str() + "\"){"
               "electricityAgreements(active:true){meterPoint{mpan meters(includeInactive:false)"
               "{smartImportElectricityMeter{deviceId}}}}"
               "gasAgreements(active:true){meterPoint{mprn meters(includeInactive:false)"
               "{smartGasMeter{deviceId}}}}}}", d))
    return;                          // try again at the next refresh
  for (int f = 0; f < 2; f++)
    if (fuels[f].point.size()) device[f] = findDevice(d, f, fuels[f].point);
  deviceChecked = true;
}

// Loads today's prices once a day
bool loadTodayTariff(int f) {
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  time_t start = localMidnight(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  if (start == todayStart[f]) return true;
  todayKwh[f] = todayPence[f] = NAN;
  const Agreement* ag = agreementAt(fuels[f], now);
  String before = problem;
  if (ag && fetchTariff(f, *ag, start, dayEnd(start), todayTariff[f])) todayStart[f] = start;
  problem = before;
  return start == todayStart[f];
}

// Today's export so far. Not every meter reports it, so it can stay empty.
void sumExport(JsonDocument& d, time_t start) {
  if (!agreementAt(fuels[2], start) || !loadTodayTariff(2)) return;
  double kwh = 0, pence = 0;
  auto slots = parseExport(d);
  for (auto& s : slots) {
    if (s.from < start) continue;
    kwh += s.used;
    pence += todayTariff[2].cost(s.used, s.from, cfg.eco7Start, cfg.eco7End, SmartSlots());
  }
  if (slots.size()) { todayKwh[2] = kwh; todayPence[2] = pence; }
}

// Today's use so far, from the Home Mini
void fetchToday(int f) {
  if (!loadTodayTariff(f)) return;
  time_t now = time(nullptr), start = todayStart[f];
  JsonDocument d;
  if (!graphql(String("{smartMeterTelemetry(deviceId:\"") + device[f].c_str() + "\",start:\"" +
               isoUtc(start).c_str() + "\",end:\"" + isoUtc(now).c_str() +
               "\",grouping:HALF_HOURLY){readAt consumptionDelta export}}", d)) return;
  if (f == 0) sumExport(d, start);
  double kwh = 0, pence = 0;
  size_t n = 0;
  for (auto& s : parseTelemetry(d)) {
    if (s.from < start) continue;
    kwh += s.used; n++;
    pence += todayTariff[f].cost(s.used, s.from, cfg.eco7Start, cfg.eco7End, smart);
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

// Draws text where '#' stands for a pound sign, which the built-in fonts lack.
// Fonts 2 and 4 only. Returns the width.
int text(const String& s, int x, int y, int font, uint16_t colour, bool right) {
  static const uint8_t POUND[10] = {0x0E, 0x11, 0x10, 0x10, 0x3C, 0x10, 0x10, 0x10, 0x20, 0x3F};
  const int scale = font == 4 ? 2 : 1, poundW = font == 4 ? 15 : 8;
  int at = s.indexOf('#');
  String a = at < 0 ? s : s.substring(0, at), b = at < 0 ? String("") : s.substring(at + 1);
  int wa = tft.textWidth(a, font), w = wa + (at < 0 ? 0 : poundW + tft.textWidth(b, font));
  if (right) x -= w;
  tft.setTextDatum(TL_DATUM); tft.setTextColor(colour, TFT_BLACK);
  if (a.length()) tft.drawString(a, x, y, font);
  if (at < 0) return w;
  int top = y + (font == 4 ? 1 : 3), row = 0;
  for (int i = 0; i < 10; i++) {
    if (scale == 2 && i == 3) continue;  // font 4 digits are 18 pixels tall
    for (int c = 0; c < 6; c++)
      if (POUND[i] & (0x20 >> c)) tft.fillRect(x + wa + c * scale + 1, top + row * scale, scale, scale, colour);
    row++;
  }
  if (b.length()) tft.drawString(b, x + wa + poundW, y, font);
  return w;
}

// False for a fuel this home doesn't have, or stopped having before the days shown
bool hasFuel(int f) {
  if (fuels[f].point.empty()) return false;
  if (agreementAt(fuels[f], time(nullptr))) return true;
  for (auto& d : days) if (d.kwh[f] > 0) return true;
  return false;
}

String dayName(time_t t) {
  struct tm l; localtime_r(&t, &l);
  char b[12]; strftime(b, sizeof b, "%a %d", &l);
  return b;
}

double electricityPrice(time_t t) {
  SmartSlots slots; slots.cheap = cheapNow;
  return todayTariff[0].cost(1, t, cfg.eco7Start, cfg.eco7End, slots);
}

// Top of the screen: power and price now, then today's totals
void drawLive() {
  char b[48];
  const int columns = hasFuel(0) + hasFuel(1) + hasFuel(2);
  tft.fillRect(0, 0, 320, columns == 3 ? 128 : 94, TFT_BLACK);
  if (device[0].size()) {
    text("Now", 4, 12, 2, DIM);
    if (isnan(liveWatts)) text("--", 36, 8, 4, TFT_WHITE);
    else {
      bool kw = fabs(liveWatts) >= 9999.5;
      snprintf(b, sizeof b, kw ? "%.1f" : "%.0f", kw ? liveWatts / 1000 : liveWatts);
      uint16_t colour = liveWatts < 0 ? COL[2] : TFT_WHITE;  // negative: selling
      tft.setTextDatum(TL_DATUM); tft.setTextColor(colour, TFT_BLACK);
      tft.drawString(b, 36, 2, 6);
      text(kw ? "kW" : "W", 40 + tft.textWidth(b, 6), 19, 4, colour);
    }
  }
  if (todayStart[0]) {
    time_t now = halfHour(time(nullptr));
    double price = electricityPrice(now), sum = 0;
    int n = 0;
    for (time_t t = todayStart[0]; t < dayEnd(todayStart[0]); t += 1800) {
      double x = electricityPrice(t);
      if (!isnan(x)) { sum += x; n++; }
    }
    if (!isnan(price)) {
      int level = priceLevel(price, n ? sum / n : NAN);
      text("Price now", 316, 0, 2, DIM, true);
      snprintf(b, sizeof b, "%.1fp", price);
      text(b, 316, 19, 4, level < 0 ? TFT_GREEN : level > 0 ? TFT_RED : TFT_WHITE, true);
    }
  }
  static const char* const NAMES[3] = {"Electricity ", "Gas ", "Export "};
  const bool narrow = columns == 3;
  int column = 0;
  for (int f = 0; f < 3; f++) {
    if (!hasFuel(f)) continue;
    int x = 4 + column++ * (narrow ? 106 : 160);
    bool live = f == 2 ? !isnan(todayKwh[2]) : device[f].size() > 0;
    // Without live data, show the latest full day instead
    double kwh = live ? todayKwh[f] : latest.start ? latest.kwh[f] : NAN;
    double pence = live ? todayPence[f] : latest.start ? latest.cost(f) : NAN;
    text(String(narrow && f == 0 ? "Elec " : NAMES[f]) +
         (live || !latest.start ? String("today") : dayName(latest.start)), x, 48, 2, COL[f]);
    int w = 0;
    if (isnan(pence)) w = text("--", x, 67, 4, TFT_WHITE);
    else { snprintf(b, sizeof b, "#%.2f", pence / 100); w = text(b, x, 67, 4, TFT_WHITE); }
    if (!isnan(kwh)) {
      snprintf(b, sizeof b, "%.1f kWh", kwh);
      if (narrow) text(b, x, 94, 2, TFT_WHITE);
      else text(b, x + w + 6, 71, 2, TFT_WHITE);
    }
    if (narrow) {
      if (live && latest.start) {
        snprintf(b, sizeof b, " #%.2f", latest.cost(f) / 100);
        text(dayName(latest.start).substring(0, 3) + b, x, 111, 2, DIM);
      } else {
        snprintf(b, sizeof b, "Bill #%.2f", billPence[f] / 100);
        text(b, x, 111, 2, DIM);
      }
    }
    if (columns == 1 && live && latest.start) {  // use the space for the latest full day
      text(dayName(latest.start), 164, 48, 2, COL[f]);
      snprintf(b, sizeof b, "#%.2f", latest.cost(f) / 100);
      w = text(b, 164, 67, 4, TFT_WHITE);
      snprintf(b, sizeof b, "%.1f kWh", latest.kwh[f]);
      text(b, 164 + w + 6, 71, 2, TFT_WHITE);
    }
  }
}

// Pence to "#1.23", or "-#1.23" when export earned more than was spent
String money(double pence) {
  char b[24]; snprintf(b, sizeof b, "%s#%.2f", pence <= -0.5 ? "-" : "", fabs(pence) / 100);
  return b;
}

void draw(time_t periodStart, time_t periodEnd) {
  tft.fillScreen(TFT_BLACK);
  char b[48];
  double total = 0, dayTotal = 0, use[3] = {0, 0, 0};
  int counted = 0;
  for (double& p : billPence) p = 0;
  for (auto& d : days) {
    bool full = d.done[0] && d.done[1];
    if (full) latest = d;
    if (d.start < periodStart) continue;
    for (int f = 0; f < 3; f++) { use[f] += d.kwh[f]; billPence[f] += d.cost(f); }
    total += d.net();
    if (full && d.done[2]) { dayTotal += d.net(); counted++; }
  }
  int length = lround((periodEnd - periodStart) / 86400.0);
  drawLive();

  const int columns = hasFuel(0) + hasFuel(1) + hasFuel(2);
  int column = 0;
  for (int f = 0; f < 3 && columns == 2; f++) {
    if (!hasFuel(f)) continue;
    int x = 4 + column++ * 160;
    if (latest.start) {
      snprintf(b, sizeof b, " #%.2f, %.0f kWh", latest.cost(f) / 100, latest.kwh[f]);
      text(dayName(latest.start).substring(0, 3) + b, x, 95, 2, DIM);
    }
    snprintf(b, sizeof b, "Bill: #%.2f, %.0f kWh", billPence[f] / 100, use[f]);
    text(b, x, 111, 2, DIM);
  }
  const int totalsY = columns > 1 ? 130 : 98;
  text("Bill so far " + money(total), 4, totalsY, 2, TFT_WHITE);
  if (counted) text("Forecast " + money(dayTotal / counted * length), 316, totalsY, 2, TFT_WHITE, true);

  // Last 14 days, stacked: electricity below, gas on top, export beside them
  const int base = 210, height = columns > 1 ? 60 : 90, n = 14, w = 22;
  size_t first = days.size() > n ? days.size() - n : 0;
  double peak = 1;
  for (size_t i = first; i < days.size(); i++)
    peak = max(peak, max(days[i].cost(0) + days[i].cost(1), days[i].pence[2]));
  const int bar = hasFuel(2) ? 11 : w - 5;
  for (size_t i = first; i < days.size(); i++) {
    int x = 8 + (i - first) * w, y = base;
    for (int f = 0; f < 2; f++) {
      int h = max(0L, lround(days[i].cost(f) / peak * height));  // Agile can go negative
      tft.fillRect(x, y - h, bar, h, COL[f]);
      y -= h;
    }
    int sold = max(0L, lround(days[i].pence[2] / peak * height));
    if (sold) tft.fillRect(x + bar + 1, base - sold, w - 6 - bar, sold, COL[2]);
    struct tm t; localtime_r(&days[i].start, &t);
    tft.setTextDatum(TC_DATUM); tft.setTextColor(DIM, TFT_BLACK);
    tft.drawString(String(t.tm_mday), x + (w - 5) / 2, base + 3, 1);
  }
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  strftime(b, sizeof b, "Updated %H:%M", &t);
  status(problem.length() ? problem : String(b));
  if (!problem.length() && !isnan(balance)) {
    snprintf(b, sizeof b, "Balance #%.2f %s", fabs(balance), balance < 0 ? "owed" : "credit");
    text(b, 316, 224, 2, balance < 0 ? TFT_RED : TFT_GREEN, true);
  }
}

// Finds the meters to show, asking on the screen if there is more than one home
bool findHome() {
  status("Finding your meters...");
  const char* badLogin = "Login failed. Hold BOOT to check your key";
  std::vector<std::string> accounts;
  if (cfg.account.size()) accounts.push_back(cfg.account);
  else {
    JsonDocument d;
    if (graphql("{viewer{accounts{number}}}", d))
      for (JsonObject a : d["data"]["viewer"]["accounts"].as<JsonArray>()) {
        std::string number = a["number"] | "";
        if (isToken(number) && accounts.size() < 10) accounts.push_back(number);
      }
    if (accounts.empty()) { problem = badLogin; return false; }
  }
  std::vector<Home> homes;
  for (auto& account : accounts) {
    JsonDocument doc;
    if (!getJson(String("/v1/accounts/") + account.c_str() + "/", true, doc, "Account")) {
      if (problem.endsWith("check API key")) problem = badLogin;
      return false;
    }
    parseHomes(doc, account, time(nullptr), homes);
  }
  if (homes.empty()) { problem = "No meters found on your account"; return false; }
  size_t at = homes.size();
  for (size_t i = 0; i < homes.size(); i++) if (homes[i].id() == cfg.home) at = i;
  if (homes.size() == 1) at = 0;
  if (at == homes.size()) {
    std::vector<std::string> labels;
    for (auto& h : homes) labels.push_back(h.label);
    at = pickHome(labels);
  }
  saveHome(homes[at].account, homes.size() > 1 ? homes[at].id() : "");
  fuels[0] = homes[at].elec;
  fuels[1] = homes[at].gas;
  fuels[2] = homes[at].sold;
  return true;
}

void refresh() {
  problem = "";
  if (fuels[0].point.empty() && fuels[1].point.empty() && !findHome()) { status(problem); return; }
  time_t now = time(nullptr);
  struct tm t; localtime_r(&now, &t);
  int y = t.tm_year + 1900, m = t.tm_mon + 1;
  if (t.tm_mday < cfg.billDay) m--;
  time_t pStart = localMidnight(y, m, cfg.billDay), pEnd = localMidnight(y, m + 1, cfg.billDay);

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
  fetchFuel(2);
  if (!deviceChecked) findMini();
  fetchBalance();
  draw(pStart, pEnd);
}

void setup() {
  Serial.begin(115200);
  tft.init(); tft.setRotation(1); tft.fillScreen(TFT_BLACK);
  pinMode(TFT_BL, OUTPUT); digitalWrite(TFT_BL, HIGH);
  pinMode(0, INPUT_PULLUP);          // BOOT button
  loadSettings();
  if (!cfg.complete()) runSetup("", false);
  status("Joining Wi-Fi...");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  for (int i = 0; WiFi.status() != WL_CONNECTED; i++) {
    delay(500);
    checkSetupButton();
    if (i < 60 || i % 60) continue;
    // New settings that never worked go back to setup. Old ones keep trying,
    // because the router may just be restarting.
    if (settingsUntested()) runSetup("Couldn't join Wi-Fi. Check the password", false);
    status("No Wi-Fi, retrying. Hold BOOT for setup");
    WiFi.disconnect();
    WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  }
  markSettingsTested();
  tls.setCACertBundle(bundleStart, bundleEnd - bundleStart);
  configTzTime("GMT0BST,M3.5.0/1,M10.5.0", "pool.ntp.org", "time.google.com");
  status("Setting clock...");
  while (time(nullptr) < 1700000000) { checkSetupButton(); delay(200); }
}

void loop() {
  checkSetupButton();
  static uint32_t last = 0, lastToday = 0, lastGas = 0, lastLive = 0;
  static bool ran = false, started = false;
  uint32_t wait = problem.length() ? 5UL * 60 * 1000 : REFRESH_MS;
  if (!ran || millis() - last > wait) { refresh(); last = millis(); ran = true; }
  bool redraw = !started || millis() - lastLive > cfg.liveSeconds * 1000UL;
  auto due = [&](int f, uint32_t& at, uint32_t every) {
    if (device[f].empty() || (started && millis() - at <= every)) return false;
    at = millis();
    return redraw = true;
  };
  if (due(0, lastToday, TODAY_MS)) fetchToday(0);
  if (due(1, lastGas, GAS_MS)) fetchToday(1);
  if (redraw) {
    lastLive = millis();
    if (device[0].size()) fetchLive();
    if (fuels[0].point.size()) loadTodayTariff(0);
    if (days.size()) drawLive();
    started = true;
  }
  delay(200);
}
