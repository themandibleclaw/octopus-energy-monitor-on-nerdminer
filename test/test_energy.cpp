// g++ -std=c++17 -Iinclude -I<ArduinoJson>/src test/test_energy.cpp -o t && ./t
#include <cassert>
#include <cstdlib>
#include <iostream>
#include "energy.h"
int main() {
  setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0", 1); tzset();
  assert(parseIso("2026-07-01T00:00:00+01:00") == parseIso("2026-06-30T23:00:00Z"));
  assert(parseIso(nullptr) == 0);
  assert(isoUtc(parseIso("2024-02-29T12:34:56Z")) == "2024-02-29T12:34:56Z");
  assert(isoUtc(localMidnight(2026, 7, 1)) == "2026-06-30T23:00:00Z");
  assert(isoUtc(localMidnight(2027, 0, 5)) == "2026-12-05T00:00:00Z");
  assert(localMidnight(2026, 3, 30) - localMidnight(2026, 3, 29) == 23 * 3600);
  assert(localMidnight(2026, 10, 26) - localMidnight(2026, 10, 25) == 25 * 3600);
  assert(productCode("E-1R-AGILE-24-10-01-C") == "AGILE-24-10-01");
  assert(productCode("G-1R-VAR-22-11-01-A") == "VAR-22-11-01");
  assert(fabs(gasKwh(1, true, 39.5) - 11.2206) < 0.001 && gasKwh(5, false, 39.5) == 5);
  assert(inWindow(1800, 30, 450) && !inWindow(27000, 30, 450) && inWindow(0, 1410, 420));
  JsonDocument d;
  deserializeJson(d, R"({"properties":[{"moved_out_at":"2020-01-01T00:00:00Z","electricity_meter_points":[{"mpan":"old","meters":[],"agreements":[{"tariff_code":"x"}]}]},
   {"moved_out_at":null,"electricity_meter_points":[
    {"mpan":"exp","is_export":true,"meters":[{"serial_number":"e"}],"agreements":[{"tariff_code":"E-1R-OUTGOING-A"}]},
    {"mpan":"123","is_export":false,"meters":[{"serial_number":"a"},{"serial_number":"b"}],"agreements":[
      {"tariff_code":"E-1R-VAR-22-11-01-C","valid_from":"2023-01-01T00:00:00Z","valid_to":"2026-07-01T00:00:00+01:00"},
      {"tariff_code":"E-1R-AGILE-24-10-01-C","valid_from":"2026-07-01T00:00:00+01:00","valid_to":null}]}],
    "gas_meter_points":[{"mprn":"9","meters":[{"serial_number":"g"}],"agreements":[{"tariff_code":"G-1R-VAR-22-11-01-C","valid_from":"2023-01-01T00:00:00Z","valid_to":null}]}]}]})");
  const time_t now = parseIso("2026-12-01T12:00:00Z");
  std::vector<Home> homes; parseHomes(d, "A-1", now, homes);
  assert(homes.size() == 1 && homes[0].label == "Home 1" && homes[0].id() == "123/9" && homes[0].account == "A-1");
  assert(homes[0].sold.point == "exp");
  Fuel e = homes[0].elec, g = homes[0].gas;
  assert(e.point == "123" && e.serials.size() == 2 && g.point == "9");
  {  // two properties, one of them with two electricity meters and no gas
    JsonDocument m;
    deserializeJson(m, R"({"properties":[
      {"address_line_1":"12 HIGH STREET","electricity_meter_points":[{"mpan":"1000000001111","meters":[],"agreements":[{"tariff_code":"E-1R-X-C","valid_from":"2023-01-01T00:00:00Z","valid_to":null}]}],
       "gas_meter_points":[{"mprn":"555","meters":[],"agreements":[{"tariff_code":"G-1R-X-C","valid_from":"2023-01-01T00:00:00Z","valid_to":null}]}]},
      {"address_line_1":"Flat #2, Caf\u00e9 Row","electricity_meter_points":[
        {"mpan":"1000000002222","meters":[],"agreements":[{"tariff_code":"E-1R-X-C","valid_from":"2023-01-01T00:00:00Z","valid_to":null}]},
        {"mpan":"1000000000000","meters":[],"agreements":[{"tariff_code":"E-1R-X-C","valid_from":"2020-01-01T00:00:00Z","valid_to":"2021-01-01T00:00:00Z"}]},
        {"mpan":"1000000003333","meters":[],"agreements":[{"tariff_code":"E-1R-X-C","valid_from":"2023-01-01T00:00:00Z","valid_to":null}]}]},
      {"address_line_1":"Next year","moved_in_at":"2027-06-01T00:00:00Z","electricity_meter_points":[{"mpan":"7","meters":[],"agreements":[{"tariff_code":"E","valid_from":"2023-01-01T00:00:00Z"}]}]}]})");
    std::vector<Home> h; parseHomes(m, "A-2", now, h);
    assert(h.size() == 3 && h[0].label == "12 HIGH STREET" && h[0].id() == "1000000001111/555");
    assert(h[1].label == "Flat No 2, Caf? Row, meter 2222" && h[2].label == "Flat No 2, Caf? Row, meter 3333");
    assert(h[2].gas.point.empty() && h[0].sold.point.empty() && plainText("abcdefgh", 6) == "abcd..");
  }
  assert(agreementAt(e, parseIso("2026-06-30T22:59:00Z"))->tariff == "E-1R-VAR-22-11-01-C");
  assert(agreementAt(e, parseIso("2026-06-30T23:00:00Z"))->tariff == "E-1R-AGILE-24-10-01-C");
  assert(!agreementAt(e, 1));
  deserializeJson(d, R"({"results":[{"value_inc_vat":30,"valid_from":"2026-01-01T00:00:00Z","valid_to":null,"payment_method":"NON_DIRECT_DEBIT"},
   {"value_inc_vat":25.5,"valid_from":"2026-01-01T00:00:00Z","valid_to":null,"payment_method":"DIRECT_DEBIT"}]})");
  assert(rateAt(parseRates(d, false), parseIso("2026-05-01T00:00:00Z")) == 30);
  JsonDocument single;
  deserializeJson(single, R"({"results":[{"value_inc_vat":20,"valid_from":"2026-01-01T00:00:00Z","valid_to":null,"payment_method":null}]})");
  assert(parseRates(single, true).size() == 1 && parseRates(single, false).size() == 1);
  deserializeJson(single, R"({"results":[{"value_inc_vat":20,"valid_from":"2026-01-01T00:00:00Z","valid_to":null,"payment_method":"DIRECT_DEBIT"}]})");
  assert(parseRates(single, false).size() == 1);  // only one price published: use it
  auto r = parseRates(d, true);
  assert(r.size() == 1 && rateAt(r, parseIso("2026-05-01T00:00:00Z")) == 25.5 && std::isnan(rateAt(r, 1)));
  deserializeJson(d, R"({"results":[{"consumption":0.25,"interval_start":"2026-07-01T00:30:00+01:00","interval_end":"x"}]})");
  auto s = parseSlots(d);
  assert(s.size() == 1 && s[0].used == 0.25 && isoUtc(s[0].from) == "2026-06-30T23:30:00Z");
  deserializeJson(d, R"({"data":{"account":{"electricityAgreements":[
    {"meterPoint":{"mpan":"exp","meters":[{"smartImportElectricityMeter":{"deviceId":"no"}}]}},
    {"meterPoint":{"mpan":"123","meters":[{"smartImportElectricityMeter":null},{"smartImportElectricityMeter":{"deviceId":"00-AB"}}]}}],
    "gasAgreements":[{"meterPoint":{"mprn":"9","meters":[{"smartGasMeter":{"deviceId":"00-CD"}}]}}]}}})");
  assert(findDevice(d, false, "123") == "00-AB" && findDevice(d, false, "zzz") == "");
  assert(findDevice(d, true, "9") == "00-CD" && findDevice(d, true, "123") == "");
  deserializeJson(d, R"({"data":{"smartMeterTelemetry":[{"readAt":"2026-07-01T00:00:00+00:00","consumptionDelta":"250.0000"},
    {"readAt":"2026-07-01T00:30:00+00:00","consumptionDelta":500},{"readAt":"2026-07-01T01:00:00+00:00","consumptionDelta":null}]}})");
  s = parseTelemetry(d);
  assert(s.size() == 2 && s[0].used == 0.25 && s[1].used == 0.5);
  SmartSlots none;
  {  // export: differences of a running total, in any order, ignoring gaps and resets
    JsonDocument x;
    deserializeJson(x, R"({"data":{"smartMeterTelemetry":[
      {"readAt":"2026-07-01T01:00:00+00:00","export":"1750"},{"readAt":"2026-07-01T00:00:00+00:00","export":"1000.0"},
      {"readAt":"2026-07-01T00:30:00+00:00","export":1250},{"readAt":"2026-07-01T01:30:00+00:00","export":null},
      {"readAt":"2026-07-01T02:00:00+00:00","export":"5"}]}})");
    auto v = parseExport(x);
    assert(v.size() == 2 && v[0].used == 0.25 && v[1].used == 0.5 && v[1].from == parseIso("2026-07-01T00:30:00Z"));
    deserializeJson(x, R"({"data":{"smartMeterTelemetry":[{"readAt":"2026-07-01T00:00:00Z","export":null}]}})");
    assert(parseExport(x).empty());
    // Two import meters: export belongs to the one with the same serial number
    deserializeJson(x, R"({"properties":[{"electricity_meter_points":[
      {"mpan":"1","meters":[{"serial_number":"A"}],"agreements":[{"tariff_code":"E-1R-X-C","valid_from":"2023-01-01T00:00:00Z"}]},
      {"mpan":"2","meters":[{"serial_number":"B"}],"agreements":[{"tariff_code":"E-1R-X-C","valid_from":"2023-01-01T00:00:00Z"}]},
      {"mpan":"3","is_export":true,"meters":[{"serial_number":"B"}],"agreements":[{"tariff_code":"E-1R-OUTGOING-VAR-24-10-26-C","valid_from":"2023-01-01T00:00:00Z"}]}]}]})");
    std::vector<Home> h; parseHomes(x, "A", now, h);
    assert(h.size() == 2 && h[0].sold.point.empty() && h[1].sold.point == "3");
  }
  Tariff tf; tf.mode = Tariff::ECO7; tf.unit = {{0, 0, 40}}; tf.night = {{0, 0, 10}};
  assert(tf.cost(1, 3600, 30, 450, none) == 10 && tf.cost(2, 43200, 30, 450, none) == 80);
  tf.mode = Tariff::EV;
  auto ev = [&](const char* t, const SmartSlots& x) { return tf.cost(2, parseIso(t), 30, 450, x); };
  // 23:30-05:30 is UK local time, in winter and summer
  assert(ev("2026-12-01T23:30:00Z", none) == 20 && ev("2026-12-01T23:00:00Z", none) == 80);
  assert(ev("2026-12-02T05:00:00Z", none) == 20 && ev("2026-12-02T05:30:00Z", none) == 80);
  assert(ev("2026-07-01T22:30:00Z", none) == 20 && ev("2026-07-02T04:30:00Z", none) == 80);
  // A 10-minute daytime dispatch makes its whole half-hour cheap; a boost does not
  deserializeJson(d, R"({"data":{"completedDispatches":[
    {"start":"2026-12-01T14:05:00+00:00","end":"2026-12-01T14:15:00+00:00","delta":"-1.20","meta":{"source":"smart-charge"}},
    {"start":"2026-12-01T16:00:00+00:00","end":"2026-12-01T16:30:00+00:00","delta":"-3","meta":{"source":"bump-charge"}}]}})");
  auto ds = parseDispatches(d);
  assert(ds.size() == 1 && fabs(ds[0].kwh - 1.2) < 1e-9);
  auto one = smartSlots(ds);
  assert(ev("2026-12-01T14:00:00Z", one) == 20 && ev("2026-12-01T14:30:00Z", one) == 80);
  assert(ev("2026-12-01T16:00:00Z", one) == 80);
  // 8 hours from 20:00 at 2 kWh an hour: cheap to 02:00, then the car's 1 kWh per slot is at peak
  auto cap = smartSlots({{parseIso("2026-12-01T20:00:00Z"), parseIso("2026-12-02T04:00:00Z"), 16}});
  assert(ev("2026-12-01T20:00:00Z", cap) == 20 && ev("2026-12-02T01:30:00Z", cap) == 20);
  assert(fabs(ev("2026-12-02T02:00:00Z", cap) - 50) < 1e-6);
  // The allowance resets at midday
  auto noon = smartSlots({{parseIso("2026-12-01T06:00:00Z"), parseIso("2026-12-01T14:00:00Z"), 16}});
  assert(ev("2026-12-01T11:30:00Z", noon) == 20 && ev("2026-12-01T13:30:00Z", noon) == 20);
  assert(isBoost("bump-charge") && isBoost("BOOST") && !isBoost("smart-charge") && !isBoost(""));
  deserializeJson(d, R"([{"start":"2026-12-01T13:00:00+00:00","end":"2026-12-01T13:30:00+00:00","type":"SMART"},
    {"start":"2026-12-01T15:00:00+00:00","end":"2026-12-01T15:30:00+00:00","type":"BOOST"}])");
  std::vector<Dispatch> plan; addPlanned(d.as<JsonArray>(), plan);
  assert(plan.size() == 1 && ev("2026-12-01T13:00:00Z", smartSlots(plan)) == 20);
  assert(priceLevel(6.5, 30) == -1 && priceLevel(37.7, 30) == 1 && priceLevel(25, 25) == 0 && priceLevel(NAN, 1) == 0);
  std::cout << "all passed\n";
}
