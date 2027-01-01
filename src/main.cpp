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

bool graphql(const String& query, const String& token, JsonDocument& doc) {
  JsonDocument q; q["query"] = query;
  String body; serializeJson(q, body);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  http.begin(tls, String(API) + "/v1/graphql/");
  http.addHeader("Content-Type", "application/json");
  if (token.length()) http.addHeader("Authorization", token);
  return finish(http, http.POST(body), doc, "Balance");
}

void fetchBalance() {
  String before = problem;
  JsonDocument a, b;
  if (graphql("mutation{obtainKrakenToken(input:{APIKey:\"" OCTOPUS_API_KEY "\"}){token}}", "", a)) {
    String token = a["data"]["obtainKrakenToken"]["token"] | "";
    if (token.length() &&
        graphql("{account(accountNumber:\"" OCTOPUS_ACCOUNT "\"){balance}}", token, b) &&
        b["data"]["account"]["balance"].is<double>())
      balance = b["data"]["account"]["balance"].as<double>() / 100.0;
  }
  problem = before;                  // balance is optional; never mask a real fault
}

String range(time_t from, time_t to) {
  return "?page_size=100&period_from=" + String(isoUtc(from).c_str()) +
         "&period_to=" + String(isoUtc(to).c_str());
}

// Fills one fuel for one day. Leaves done = false until all the day's readings exist.
bool fetchDay(int f, Day& d, time_t end) {
  Fuel& fuel = fuels[f];
  const Agreement* ag = agreementAt(fuel, d.start);
  if (!ag) { d.done[f] = true; return true; }
  const char* kind = f ? "gas" : "electricity";

  std::vector<Slot> slots;
  for (size_t i = fuel.serials.size(); i-- > 0 && slots.empty();) {
    JsonDocument doc;
    if (!getJson(String("/v1/") + kind + "-meter-points/" + fuel.point.c_str() + "/meters/" +
                 fuel.serials[i].c_str() + "/consumption/" + range(d.start, end), true, doc, "Usage"))
      return false;
    slots = parseSlots(doc);
  }

  String base = String("/v1/products/") + productCode(ag->tariff).c_str() + "/" + kind +
                "-tariffs/" + ag->tariff.c_str() + "/";
  auto rates = [&](const char* name, std::vector<Rate>& out) {
    JsonDocument doc;
    if (!getJson(base + name + "/" + range(d.start, end), false, doc, "Tariff")) return false;
    out = parseRates(doc);
    return true;
  };
  std::vector<Rate> standing, unit, night;
  bool eco7 = ag->tariff.compare(0, 5, "E-2R-") == 0;
  if (!rates("standing-charges", standing)) return false;
  if (!rates(eco7 ? "day-unit-rates" : "standard-unit-rates", unit)) return false;
  if (eco7 && !rates("night-unit-rates", night)) return false;

  double kwh = 0, pence = 0;
  size_t n = 0;
  for (auto& s : slots) {
    if (s.from < d.start || s.from >= end) continue;
    double k = f ? gasKwh(s.used, GAS_IN_M3, GAS_CALORIFIC) : s.used;
    bool isNight = eco7 && inWindow(s.from, ECO7_NIGHT_START, ECO7_NIGHT_END);
    double r = rateAt(isNight ? night : unit, s.from);
    if (isnan(r)) { problem = "Tariff: missing rate"; return false; }
    kwh += k; pence += k * r; n++;
  }
  double sc = rateAt(standing, d.start);
  d.kwh[f] = kwh; d.pence[f] = pence; d.standing[f] = isnan(sc) ? 0 : sc;
  d.done[f] = n >= (size_t)((end - d.start) / 1800);
  return true;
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

  // Last 14 days, stacked: electricity below, gas on top
  const int base = 208, height = 76, n = 14, w = 22;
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
  for (size_t i = 0; i < days.size(); i++) {
    struct tm s; localtime_r(&days[i].start, &s);
    time_t end = localMidnight(s.tm_year + 1900, s.tm_mon + 1, s.tm_mday + 1);
    for (int f = 0; f < 2; f++) {
      if (days[i].done[f]) continue;
      status("Loading day " + String(i + 1) + " of " + String(days.size()));
      fetchDay(f, days[i], end);
    }
  }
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
  static uint32_t last = 0;
  static bool ran = false;
  uint32_t wait = problem.length() ? 5UL * 60 * 1000 : REFRESH_MS;
  if (!ran || millis() - last > wait) { refresh(); last = millis(); ran = true; }
  delay(200);
}
