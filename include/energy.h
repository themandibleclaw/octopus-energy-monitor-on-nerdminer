// Board-independent logic, so it can be tested on a PC.
#pragma once
#include <ArduinoJson.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <string>
#include <vector>

struct Agreement { std::string tariff; time_t from = 0, to = 0; };  // to == 0: open ended
struct Fuel {
  std::string point;                 // MPAN or MPRN
  std::vector<std::string> serials;
  std::vector<Agreement> agreements;
};
struct Rate { time_t from = 0, to = 0; double p = 0; };
struct Slot { time_t from = 0; double used = 0; };

inline time_t utcEpoch(int y, int m, int d, int H, int M, int S) {
  y -= m <= 2;
  long era = y / 400, yoe = y - era * 400;
  long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (time_t)(era * 146097 + doe - 719468) * 86400 + H * 3600 + M * 60 + S;
}

// "2026-07-01T00:00:00Z" or "...+01:00"; null gives 0
inline time_t parseIso(const char* s) {
  int y, m, d, H, M, S;
  if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &m, &d, &H, &M, &S) != 6) return 0;
  time_t t = utcEpoch(y, m, d, H, M, S);
  const char* z = strpbrk(s + 19, "+-");
  int oh, om;
  if (z && sscanf(z + 1, "%d:%d", &oh, &om) == 2)
    t -= (*z == '+' ? 1 : -1) * (oh * 3600 + om * 60);
  return t;
}

inline std::string isoUtc(time_t t) {
  struct tm g; gmtime_r(&t, &g);
  char b[24]; strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
  return b;
}

// Local midnight on a day; d may be out of range (mktime normalises it)
inline time_t localMidnight(int y, int m, int d) {
  struct tm t = {};
  t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d; t.tm_isdst = -1;
  return mktime(&t);
}

// E-1R-AGILE-24-10-01-C -> AGILE-24-10-01
inline std::string productCode(const std::string& t) {
  if (t.size() < 8) return "";
  return t.substr(5, t.size() - 7);
}

inline const Agreement* agreementAt(const Fuel& f, time_t t) {
  for (auto& a : f.agreements)
    if (t >= a.from && (!a.to || t < a.to)) return &a;
  return nullptr;
}

inline void parseAccount(JsonDocument& doc, Fuel& elec, Fuel& gas) {
  elec = Fuel(); gas = Fuel();
  for (JsonObject prop : doc["properties"].as<JsonArray>()) {
    if (!prop["moved_out_at"].isNull()) continue;
    auto load = [](JsonObject mp, const char* id, Fuel& f) {
      if (f.point.size() || mp["agreements"].size() == 0) return;
      f.point = mp[id] | "";
      for (JsonObject m : mp["meters"].as<JsonArray>()) f.serials.push_back(m["serial_number"] | "");
      for (JsonObject a : mp["agreements"].as<JsonArray>()) {
        Agreement g;
        g.tariff = a["tariff_code"] | "";
        g.from = parseIso(a["valid_from"]); g.to = parseIso(a["valid_to"]);
        f.agreements.push_back(g);
      }
    };
    for (JsonObject mp : prop["electricity_meter_points"].as<JsonArray>())
      if (!(mp["is_export"] | false)) load(mp, "mpan", elec);
    for (JsonObject mp : prop["gas_meter_points"].as<JsonArray>()) load(mp, "mprn", gas);
  }
}

inline std::vector<Rate> parseRates(JsonDocument& doc) {
  std::vector<Rate> out;
  for (JsonObject r : doc["results"].as<JsonArray>()) {
    // Some tariffs list a second, dearer rate for people not on direct debit
    if (!strcmp(r["payment_method"] | "", "NON_DIRECT_DEBIT")) continue;
    Rate x;
    x.from = parseIso(r["valid_from"]); x.to = parseIso(r["valid_to"]);
    x.p = r["value_inc_vat"] | 0.0;
    out.push_back(x);
  }
  return out;
}

inline std::vector<Slot> parseSlots(JsonDocument& doc) {
  std::vector<Slot> out;
  for (JsonObject r : doc["results"].as<JsonArray>()) {
    Slot s; s.from = parseIso(r["interval_start"]); s.used = r["consumption"] | 0.0;
    out.push_back(s);
  }
  return out;
}

// Pence per kWh at t; NAN when no rate covers it
inline double rateAt(const std::vector<Rate>& rs, time_t t) {
  for (auto& r : rs) if (t >= r.from && (!r.to || t < r.to)) return r.p;
  return NAN;
}

inline double gasKwh(double v, bool m3, double cv) { return m3 ? v * 1.02264 * cv / 3.6 : v; }

inline bool inWindow(time_t t, int startMin, int endMin) {
  int m = (t % 86400) / 60;
  return startMin <= endMin ? (m >= startMin && m < endMin) : (m >= startMin || m < endMin);
}

struct Tariff {
  std::vector<Rate> standing, unit, night;
  bool eco7 = false;
  double priceAt(time_t t, int nightStart, int nightEnd) const {
    return rateAt(eco7 && inWindow(t, nightStart, nightEnd) ? night : unit, t);
  }
};

// GraphQL decimals may arrive as strings or numbers
inline double number(JsonVariantConst v) {
  if (v.is<const char*>()) return atof(v.as<const char*>());
  return v.is<double>() ? v.as<double>() : NAN;
}

// Device ID of the Home Mini's electricity meter, or "" if there is none
inline std::string findDevice(JsonDocument& doc, const std::string& mpan) {
  for (JsonObject a : doc["data"]["account"]["electricityAgreements"].as<JsonArray>()) {
    JsonObject mp = a["meterPoint"];
    if (mpan != (mp["mpan"] | "")) continue;
    for (JsonObject m : mp["meters"].as<JsonArray>())
      for (JsonObject d : m["smartDevices"].as<JsonArray>()) {
        std::string id = d["deviceId"] | "";
        if (id.size()) return id;
      }
  }
  return "";
}

// Half-hourly telemetry (Wh) to kWh slots
inline std::vector<Slot> parseTelemetry(JsonDocument& doc) {
  std::vector<Slot> out;
  for (JsonObject r : doc["data"]["smartMeterTelemetry"].as<JsonArray>()) {
    double wh = number(r["consumptionDelta"]);
    if (isnan(wh)) continue;
    Slot s; s.from = parseIso(r["readAt"]); s.used = wh / 1000;
    out.push_back(s);
  }
  return out;
}
