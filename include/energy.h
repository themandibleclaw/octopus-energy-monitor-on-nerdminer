// Board-independent logic, so it can be tested on a PC.
#pragma once
#include <ArduinoJson.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <algorithm>
#include <map>
#include <set>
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

// One choice for the screen: a property, or one meter of several at a property
struct Home {
  std::string account, label;
  Fuel elec, gas, sold;              // sold: solar or battery export
  std::string id() const { return elec.point + "/" + gas.point; }
};

// The screen fonts are ASCII, and '#' is drawn as a pound sign
inline std::string plainText(const std::string& s, size_t most) {
  std::string out;
  for (unsigned char c : s) {
    if (c == '#') out += "No ";
    else if (c >= 32 && c < 127) out += (char)c;
    else if (c >= 0xC0) out += '?';  // first byte of an accented letter
  }
  return out.size() > most ? out.substr(0, most - 2) + ".." : out;
}

inline std::string lastDigits(const std::string& s) {
  return s.size() > 4 ? s.substr(s.size() - 4) : s;
}

inline bool sharesMeter(const Fuel& a, const Fuel& b) {
  for (auto& x : a.serials) for (auto& y : b.serials) if (x.size() && x == y) return true;
  return false;
}

// Adds every home on an account, leaving out old addresses
inline void parseHomes(JsonDocument& doc, const std::string& account, time_t now, std::vector<Home>& homes) {
  auto points = [&](JsonArray list, const char* id, bool sold) {
    std::vector<Fuel> current, old;
    for (JsonObject mp : list) {
      if ((mp["is_export"] | false) != sold) continue;
      Fuel f;
      f.point = mp[id] | "";
      for (JsonObject m : mp["meters"].as<JsonArray>()) f.serials.push_back(m["serial_number"] | "");
      for (JsonObject a : mp["agreements"].as<JsonArray>()) {
        Agreement g;
        g.tariff = a["tariff_code"] | "";
        g.from = parseIso(a["valid_from"]); g.to = parseIso(a["valid_to"]);
        f.agreements.push_back(g);
      }
      if (f.point.empty() || f.agreements.empty()) continue;
      (agreementAt(f, now) ? current : old).push_back(f);
    }
    if (current.empty() && old.size()) current.push_back(old[0]);
    return current;
  };
  for (JsonObject prop : doc["properties"].as<JsonArray>()) {
    time_t out = parseIso(prop["moved_out_at"]), in = parseIso(prop["moved_in_at"]);
    if ((out && out <= now) || in > now) continue;
    auto elec = points(prop["electricity_meter_points"], "mpan", false);
    auto sold = points(prop["electricity_meter_points"], "mpan", true);
    auto gas = points(prop["gas_meter_points"], "mprn", false);
    size_t n = std::max(elec.size(), gas.size());
    std::string address = plainText(prop["address_line_1"] | "", 28);
    for (size_t i = 0; i < n; i++) {
      Home h;
      h.account = account;
      if (elec.size()) h.elec = elec[std::min(i, elec.size() - 1)];
      if (gas.size()) h.gas = gas[std::min(i, gas.size() - 1)];
      // Export has its own number but uses the same physical meter as import
      for (auto& x : sold) if (h.sold.point.empty() && sharesMeter(x, h.elec)) h.sold = x;
      if (h.sold.point.empty() && sold.size() && elec.size() == 1) h.sold = sold[0];
      h.label = address.size() ? address : "Home " + std::to_string(homes.size() + 1);
      if (n > 1) h.label += ", meter " + lastDigits(elec.size() > 1 ? h.elec.point : h.gas.point);
      homes.push_back(h);
    }
  }
}

// Some tariffs list two prices, for Direct Debit and for everyone else. Others list
// one price with no payment method, which applies to both.
inline std::vector<Rate> parseRates(JsonDocument& doc, bool directDebit) {
  const char* other = directDebit ? "NON_DIRECT_DEBIT" : "DIRECT_DEBIT";
  std::vector<Rate> out, rest;
  for (JsonObject r : doc["results"].as<JsonArray>()) {
    Rate x;
    x.from = parseIso(r["valid_from"]); x.to = parseIso(r["valid_to"]);
    x.p = r["value_inc_vat"] | 0.0;
    (strcmp(r["payment_method"] | "", other) ? out : rest).push_back(x);
  }
  return out.empty() ? rest : out;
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

// Smart-charging slots on Intelligent Octopus Go
struct Dispatch { time_t from = 0, to = 0; double kwh = 0; };
struct SmartSlots {
  std::set<time_t> cheap;            // half-hours where the whole home is off-peak
  std::map<time_t, double> overCap;  // car kWh charged beyond the daily allowance
};

inline time_t halfHour(time_t t) { return t - t % 1800; }

// The first capMin minutes of smart charging, midday to midday UK time, are off-peak.
// Later car energy is billed at peak, whatever the time of day.
inline SmartSlots smartSlots(std::vector<Dispatch> ds, int capMin = 360) {
  std::sort(ds.begin(), ds.end(), [](const Dispatch& a, const Dispatch& b) { return a.from < b.from; });
  SmartSlots out;
  std::map<int, int> used;
  for (auto& d : ds) {
    if (d.to <= d.from) continue;
    double perMin = d.kwh * 60 / (d.to - d.from);
    for (time_t t = d.from; t < d.to; t += 60) {
      time_t shifted = t - 12 * 3600;
      struct tm l; localtime_r(&shifted, &l);
      if (used[l.tm_year * 400 + l.tm_yday]++ < capMin) out.cheap.insert(halfHour(t));
      else out.overCap[halfHour(t)] += perMin;
    }
  }
  return out;
}

struct Tariff {
  std::vector<Rate> standing, unit, night;  // unit is the day rate on two-rate tariffs
  enum { SINGLE, ECO7, EV } mode = SINGLE;

  // Pence for the energy used in the half-hour starting at t; NAN if a rate is missing
  double cost(double kwh, time_t t, int eco7Start, int eco7End, const SmartSlots& smart) const {
    double day = rateAt(unit, t);
    if (mode == SINGLE) return kwh * day;
    double low = rateAt(night, t);
    if (mode == ECO7) return kwh * (inWindow(t, eco7Start, eco7End) ? low : day);
    struct tm l; localtime_r(&t, &l);
    int m = l.tm_hour * 60 + l.tm_min;
    bool cheap = m >= 23 * 60 + 30 || m < 5 * 60 + 30 || smart.cheap.count(halfHour(t));
    if (!cheap) return kwh * day;
    auto o = smart.overCap.find(halfHour(t));
    double car = o == smart.overCap.end() ? 0 : std::min(kwh, o->second);
    return (kwh - car) * low + car * day;
  }
};

// GraphQL decimals may arrive as strings or numbers
inline double number(JsonVariantConst v) {
  if (v.is<const char*>()) return atof(v.as<const char*>());
  return v.is<double>() ? v.as<double>() : NAN;
}

// Device ID the Home Mini reports a meter under, or "" if there is none
inline std::string findDevice(JsonDocument& doc, bool gas, const std::string& point) {
  JsonArray ags = doc["data"]["account"][gas ? "gasAgreements" : "electricityAgreements"];
  for (JsonObject a : ags) {
    JsonObject mp = a["meterPoint"];
    if (point != (mp[gas ? "mprn" : "mpan"] | "")) continue;
    for (JsonObject m : mp["meters"].as<JsonArray>()) {
      std::string id = m[gas ? "smartGasMeter" : "smartImportElectricityMeter"]["deviceId"] | "";
      if (id.size()) return id;
    }
  }
  return "";
}

// Half-hourly telemetry to kWh slots. Octopus reports Wh for gas too, not m3.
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

// Manual boosts are not smart charging, so they earn no cheap slots
inline bool isBoost(const char* s) {
  return !strcasecmp(s, "bump-charge") || !strcasecmp(s, "boost");
}

inline std::vector<Dispatch> parseDispatches(JsonDocument& doc) {
  std::vector<Dispatch> out;
  for (JsonObject r : doc["data"]["completedDispatches"].as<JsonArray>()) {
    const char* src = r["meta"]["source"] | "";
    if (isBoost(src)) continue;
    Dispatch d;
    d.from = parseIso(r["start"]); d.to = parseIso(r["end"]);
    double k = number(r["delta"]);
    d.kwh = isnan(k) ? 0 : fabs(k);  // import is negative
    out.push_back(d);
  }
  return out;
}

// Slots planned or in progress for one car or charger
inline void addPlanned(JsonArray rows, std::vector<Dispatch>& out) {
  for (JsonObject r : rows) {
    if (isBoost(r["type"] | "")) continue;
    Dispatch d;
    d.from = parseIso(r["start"]); d.to = parseIso(r["end"]);
    out.push_back(d);
  }
}

// -1 cheap, 0 normal, 1 dear, compared with the day's average price
inline int priceLevel(double now, double average) {
  if (isnan(now) || isnan(average)) return 0;
  return now < average * 0.8 ? -1 : now > average * 1.2 ? 1 : 0;
}

// Export arrives as a running meter total in Wh. Each half-hour's export is the
// rise to the next reading, so the half-hour in progress is not counted yet.
inline std::vector<Slot> parseExport(JsonDocument& doc) {
  std::vector<Slot> totals, out;
  for (JsonObject r : doc["data"]["smartMeterTelemetry"].as<JsonArray>()) {
    double wh = number(r["export"]);
    if (isnan(wh)) continue;
    Slot s; s.from = parseIso(r["readAt"]); s.used = wh / 1000;
    totals.push_back(s);
  }
  std::sort(totals.begin(), totals.end(), [](const Slot& a, const Slot& b) { return a.from < b.from; });
  for (size_t i = 0; i + 1 < totals.size(); i++) {
    Slot s; s.from = totals[i].from; s.used = totals[i + 1].used - totals[i].used;
    if (s.used >= 0) out.push_back(s);  // a fall means the meter was replaced
  }
  return out;
}
