// g++ -std=c++17 -Iinclude test/test_settings.cpp -o t && ./t
#include <cassert>
#include <iostream>
#include <map>
#include "settings.h"
int main(int argc, char**) {
  using Form = std::map<std::string, std::string>;
  auto apply = [](Settings& s, Form f) {
    return applyForm(s, [&](const char* k) { return f.count(k) ? f[k] : std::string(); });
  };
  const Form good = {{"ssid", "Home"}, {"pass", "password1"}, {"key", " sk_live_abc123 \n"}, {"bill_day", "7"},
                     {"gas", "m3"}, {"calorific", "39.2"}, {"live", "90"}, {"eco7_start", "00:30"}, {"eco7_end", "07:30"}};
  auto with = [&](const char* k, const char* v) { Form f = good; f[k] = v; return f; };
  Settings s;
  assert(!s.complete() && apply(s, good) == "" && s.complete());
  assert(s.key == "sk_live_abc123" && s.billDay == 7 && s.gasM3 && s.eco7Start == 30 && s.eco7End == 450);
  // Blank secrets keep the saved ones, but never send one network's password to another
  s.account = "A-1234ABCD";
  Form keep = good; keep["pass"] = ""; keep["key"] = "";
  assert(apply(s, keep) == "" && s.pass == "password1" && s.key == "sk_live_abc123" && s.account == "A-1234ABCD");
  keep["ssid"] = "Cafe";
  assert(apply(s, keep) == "" && s.ssid == "Cafe" && s.pass == "");
  // A new key clears the old account number
  assert(apply(s, with("key", "sk_live_other")) == "" && s.account == "");
  // Choosing a different home forgets the saved one, and looks at every account again
  s.account = "A-1"; s.home = "1/2"; s.key = "sk_live_abc123";
  assert(apply(s, with("account", "A-1")) == "" && s.home == "1/2" && s.account == "A-1");
  assert(setupPage(s, {}, "").find("name=rehome") != std::string::npos);
  Form again = with("account", "A-1"); again["rehome"] = "1";
  assert(apply(s, again) == "" && s.home == "" && s.account == "");
  assert(setupPage(s, {}, "").find("name=rehome") == std::string::npos);
  s.account = "A-1"; s.home = "1/2";
  assert(apply(s, with("account", "A-2")) == "" && s.home == "" && s.account == "A-2");
  // A new key drops the old account even though the form was pre-filled with it
  Form swap = with("account", "A-2"); swap["key"] = "sk_live_new";
  assert(apply(s, swap) == "" && s.key == "sk_live_new" && s.account == "");
  // Button: a press from before is ignored, bounce is ignored, tap moves, hold chooses once
  TapOrHold b;
  assert(!b.update(true, 0) && !b.update(true, 2000) && !b.update(false, 2100));
  assert(!b.update(true, 3000) && !b.update(false, 3010));
  assert(!b.update(true, 4000) && b.update(false, 4200) == TapOrHold::TAP);
  assert(!b.update(true, 5000) && !b.update(true, 5900) && b.update(true, 6000) == TapOrHold::HOLD);
  assert(!b.update(true, 9000) && !b.update(false, 9100));
  // Bad input is refused and changes nothing
  Settings before = s;
  for (auto& f : {with("ssid", ""), with("pass", "short"), with("key", "a\"){x}"), with("account", "A 1"),
                  with("bill_day", "31"), with("calorific", "nan"), with("calorific", "5"), with("live", "1"),
                  with("eco7_end", "25:00")})
    assert(apply(s, f) != "" && s.key == before.key && s.ssid == before.ssid && s.billDay == before.billDay);
  Settings empty;
  assert(apply(empty, with("key", "")) != "");
  assert(apply(s, with("ssid_other", "Hidden")) == "" && s.ssid == "Hidden");
  assert(apply(s, with("gas", "kwh")) == "" && !s.gasM3);
  assert(s.directDebit && apply(s, with("pay", "other")) == "" && !s.directDebit);
  assert(setupPage(s, {}, "").find("value=other selected") != std::string::npos);
  // Network names are other people's text, and secrets must not appear in the page
  s.pass = "SECRETPASS"; s.key = "SECRETKEY";
  std::string html = setupPage(s, {{"<script>alert(1)</script>", -40}, {"Bob's \"net\"", -50}}, "<b>");
  assert(html.find("<script>alert") == std::string::npos && html.find("value=\"Bob&#39;s &quot;net&quot;\"") != std::string::npos);
  assert(html.find("SECRET") == std::string::npos && html.find("&lt;b&gt;") != std::string::npos);
  if (argc > 1) std::cout << setupPage(Settings(), {{"HomeWifi", -40}, {"Neighbour's Wi-Fi", -70}}, "");
  else std::cout << "all passed\n";
}
