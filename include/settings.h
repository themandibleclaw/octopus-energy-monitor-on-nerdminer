// Settings and the phone setup page. Board-independent, so it can be tested on a PC.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <functional>
#include <string>
#include <vector>

struct Settings {
  std::string ssid, pass, key, account;
  std::string home;           // chosen home, if there are several
  int billDay = 1;            // day of month the bill period starts
  bool gasM3 = true;          // true: SMETS2 (API gives m3), false: SMETS1 (kWh)
  bool directDebit = true;    // others can pay a higher price
  double calorific = 39.5;    // MJ/m3, printed on the gas bill
  int eco7Start = 30, eco7End = 450;  // Economy 7 only: minutes after midnight UTC
  int liveSeconds = 90;       // Home Mini polling
  bool complete() const { return ssid.size() && key.size(); }
};

struct NearbyWifi { std::string ssid; int rssi; };

inline std::string escapeHtml(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else if (c == '\'') out += "&#39;";
    else out += c;
  }
  return out;
}

inline std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// Keys and account numbers go into URLs and queries, so allow nothing unusual
inline bool isToken(const std::string& s) {
  for (char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
      return false;
  return s.size() > 0 && s.size() <= 100;
}

inline std::string minutesToTime(int m) {
  char b[16]; snprintf(b, sizeof b, "%02d:%02d", m / 60 % 24, m % 60);
  return b;
}

inline bool timeToMinutes(const std::string& s, int& out) {
  int h, m;
  if (sscanf(s.c_str(), "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return false;
  out = h * 60 + m;
  return true;
}

// Applies the submitted form. Returns an error to show, or "" after updating s.
inline std::string applyForm(Settings& s, const std::function<std::string(const char*)>& field) {
  Settings n = s;
  std::string typed = field("ssid_other");
  n.ssid = typed.size() ? typed : field("ssid");
  if (n.ssid.empty() || n.ssid.size() > 32) return "Choose your Wi-Fi network.";
  std::string pass = field("pass");
  if (pass.size()) n.pass = pass;
  else if (n.ssid != s.ssid) n.pass = "";  // blank keeps the saved password, same network only
  if (n.pass.size() && (n.pass.size() < 8 || n.pass.size() > 63)) return "Wi-Fi passwords have 8 to 63 characters.";

  std::string key = trim(field("key")), account = trim(field("account"));
  if (key.size()) {
    if (!isToken(key)) return "That API key doesn't look right. Copy it again from your Octopus account.";
    if (key != n.key) n.account = n.home = "";  // a new key may belong to another account
    n.key = key;
  }
  if (n.key.empty()) return "Enter your Octopus API key.";
  // The form is pre-filled with the old account, which a new key may not open
  bool stale = n.key != s.key && account == s.account;
  if (account.size() && !stale) {
    if (!isToken(account)) return "That account number doesn't look right. It looks like A-1234ABCD.";
    if (account != s.account) n.home = "";
    n.account = account;
  }
  if (field("rehome") == "1") {
    n.home = "";
    if (account == s.account) n.account = "";  // look at every account again
  }

  n.billDay = atoi(field("bill_day").c_str());
  if (n.billDay < 1 || n.billDay > 28) return "Bill start day must be from 1 to 28.";
  n.gasM3 = field("gas") != "kwh";
  n.directDebit = field("pay") != "other";
  n.calorific = atof(field("calorific").c_str());
  if (!(n.calorific >= 30 && n.calorific <= 50)) return "Calorific value is usually between 37 and 43.";
  n.liveSeconds = atoi(field("live").c_str());
  if (n.liveSeconds < 30 || n.liveSeconds > 3600) return "Live updates must be 30 to 3600 seconds apart.";
  if (!timeToMinutes(field("eco7_start"), n.eco7Start) || !timeToMinutes(field("eco7_end"), n.eco7End))
    return "Enter the Economy 7 times as HH:MM.";
  s = n;
  return "";
}

// Turns one button into two actions: a tap, or holding it for a second
class TapOrHold {
 public:
  enum Action { NONE, TAP, HOLD };
  Action update(bool down, uint32_t now) {
    if (!armed) {                    // ignore a press that began before we started
      armed = !down;
      return NONE;
    }
    if (down && !held) { held = true; fired = false; since = now; }
    else if (down && !fired && now - since >= 1000) { fired = true; return HOLD; }
    else if (!down && held) {
      held = false;
      if (!fired && now - since >= 30) return TAP;  // shorter is contact bounce
    }
    return NONE;
  }
 private:
  bool armed = false, held = false, fired = false;
  uint32_t since = 0;
};

inline std::string pageShell(const std::string& body) {
  return "<!doctype html><html lang=en><meta charset=utf-8>"
         "<meta name=viewport content='width=device-width,initial-scale=1'><title>Energy monitor setup</title><style>"
         ":root{color-scheme:light dark}body{font:17px/1.45 system-ui,sans-serif;max-width:30rem;margin:0 auto;padding:1.25rem}"
         "h1{font-size:1.5rem}label{display:block;margin:1.1rem 0 .3rem;font-weight:600}"
         "input,select,button{font:inherit;width:100%;box-sizing:border-box;padding:.7rem;border-radius:.5rem;border:1px solid #888}"
         "button{margin-top:1.5rem;background:#0b57d0;color:#fff;border:0;font-weight:600}"
         ".plain{background:none;color:inherit;border:1px solid #888}small{display:block;margin-top:.3rem;opacity:.75}"
         "summary{margin-top:1.5rem;font-weight:600;padding:.5rem 0}"
         ".error{background:#b3261e;color:#fff;padding:.8rem;border-radius:.5rem}</style>" + body + "</html>";
}

// Saved secrets are never put into the page, only the fact that they exist.
inline std::string setupPage(const Settings& s, const std::vector<NearbyWifi>& nets, const std::string& error) {
  std::string h = "<h1>Energy monitor setup</h1>";
  if (error.size()) h += "<p class=error role=alert>" + escapeHtml(error) + "</p>";
  h += "<form method=post action=/save autocomplete=off><label for=ssid>Wi-Fi network</label><select id=ssid name=ssid>";
  bool listed = false;
  for (auto& n : nets) {
    bool mine = n.ssid == s.ssid;
    listed = listed || mine;
    h += "<option value=\"" + escapeHtml(n.ssid) + "\"" + (mine ? " selected" : "") + ">" + escapeHtml(n.ssid) + "</option>";
  }
  if (s.ssid.size() && !listed)
    h += "<option selected value=\"" + escapeHtml(s.ssid) + "\">" + escapeHtml(s.ssid) + " (saved)</option>";
  if (nets.empty() && s.ssid.empty()) h += "<option value=''>None found</option>";
  h += "</select><small>2.4 GHz networks only.</small>"
       "<label for=pass>Wi-Fi password</label><input id=pass name=pass type=password maxlength=63";
  if (s.pass.size()) h += " placeholder='Saved. Leave blank to keep it'";
  h += "><label for=key>Octopus API key</label><input id=key name=key type=password autocapitalize=off spellcheck=false";
  h += s.key.size() ? " placeholder='Saved. Leave blank to keep it'" : " placeholder='sk_live_...' required";
  h += "><small>From your Octopus online account, under API access. Copy it before joining this Wi-Fi.</small>"
       "<label for=bill_day>Bill starts on day</label><input id=bill_day name=bill_day type=number min=1 max=28 value=" +
       std::to_string(s.billDay) + "><small>Day of the month, from your last bill.</small>"
       "<label for=pay>How you pay</label><select id=pay name=pay><option value=dd" + (s.directDebit ? " selected" : "") +
       ">Direct Debit</option><option value=other" + (s.directDebit ? "" : " selected") + ">Another way</option></select>"
       "<label for=gas>Gas meter</label><select id=gas name=gas><option value=m3" + (s.gasM3 ? " selected" : "") +
       ">SMETS2, not sure, or no gas</option><option value=kwh" + (s.gasM3 ? "" : " selected") + ">SMETS1</option></select>"
       "<details><summary>More options</summary>"
       "<label for=ssid_other>Hidden Wi-Fi name</label><input id=ssid_other name=ssid_other maxlength=32 autocapitalize=off>"
       "<label for=account>Octopus account number</label><input id=account name=account autocapitalize=characters value=\"" +
       escapeHtml(s.account) + "\"><small>Leave blank to find it automatically.</small>";
  if (s.home.size())
    h += "<label><input type=checkbox name=rehome value=1 style='width:auto'> Choose a different home or meter</label>";
  char cv[16]; snprintf(cv, sizeof cv, "%.1f", s.calorific);
  h += std::string("<label for=calorific>Gas calorific value</label><input id=calorific name=calorific type=number step=0.1 value=") + cv +
       "><small>Printed on your gas bill.</small>"
       "<label for=live>Seconds between live updates</label><input id=live name=live type=number min=30 max=3600 value=" +
       std::to_string(s.liveSeconds) + "><small>Octopus reportedly allows about 100 calls an hour, shared with its app.</small>"
       "<label for=eco7_start>Economy 7 night starts (UTC)</label><input id=eco7_start name=eco7_start type=time value=" +
       minutesToTime(s.eco7Start) +
       "><label for=eco7_end>Economy 7 night ends (UTC)</label><input id=eco7_end name=eco7_end type=time value=" +
       minutesToTime(s.eco7End) + "></details><button>Save and connect</button></form>";
  if (s.complete())
    h += "<form method=post action=/erase onsubmit=\"return confirm('Erase all settings?')\">"
         "<button class=plain>Erase all settings</button></form>";
  return pageShell(h);
}
