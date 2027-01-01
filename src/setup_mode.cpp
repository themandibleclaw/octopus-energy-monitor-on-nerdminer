// Phone setup: the monitor makes its own password-protected Wi-Fi network and
// serves a settings page on it.
#include "app.h"
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <qrcode.h>

static const int BOOT_BUTTON = 0;
static const uint32_t SETUP_TIMEOUT_MS = 10UL * 60 * 1000;

void loadSettings() {
  Preferences p;
  if (!p.begin("monitor", true)) return;  // nothing saved yet
  auto str = [&](const char* k) { return std::string(p.getString(k, "").c_str()); };
  cfg.ssid = str("ssid"); cfg.pass = str("pass"); cfg.key = str("key"); cfg.account = str("account");
  cfg.home = str("home");
  cfg.billDay = p.getInt("billDay", cfg.billDay);
  cfg.gasM3 = p.getBool("gasM3", cfg.gasM3);
  cfg.directDebit = p.getBool("directDebit", cfg.directDebit);
  cfg.calorific = p.getDouble("calorific", cfg.calorific);
  cfg.eco7Start = p.getInt("eco7Start", cfg.eco7Start);
  cfg.eco7End = p.getInt("eco7End", cfg.eco7End);
  cfg.liveSeconds = p.getInt("live", cfg.liveSeconds);
  p.end();
}

static void saveSettings() {
  Preferences p;
  p.begin("monitor", false);
  p.putString("ssid", cfg.ssid.c_str()); p.putString("pass", cfg.pass.c_str());
  p.putString("key", cfg.key.c_str()); p.putString("account", cfg.account.c_str());
  p.putString("home", cfg.home.c_str());
  p.putInt("billDay", cfg.billDay); p.putBool("gasM3", cfg.gasM3);
  p.putBool("directDebit", cfg.directDebit);
  p.putDouble("calorific", cfg.calorific);
  p.putInt("eco7Start", cfg.eco7Start); p.putInt("eco7End", cfg.eco7End);
  p.putInt("live", cfg.liveSeconds);
  p.putBool("untested", true);
  p.end();
}

void saveHome(const std::string& account, const std::string& home) {
  if (account == cfg.account && home == cfg.home) return;
  cfg.account = account; cfg.home = home;
  Preferences p; p.begin("monitor", false);
  p.putString("account", account.c_str()); p.putString("home", home.c_str());
  p.end();
}

bool settingsUntested() {
  Preferences p;
  if (!p.begin("monitor", true)) return false;
  bool v = p.getBool("untested", false); p.end();
  return v;
}

void markSettingsTested() {
  if (!settingsUntested()) return;
  Preferences p; p.begin("monitor", false); p.putBool("untested", false); p.end();
}

static void drawQr(esp_qrcode_handle_t qr) {
  const int n = esp_qrcode_get_size(qr), scale = 150 / (n + 8), size = (n + 8) * scale, top = 34;
  tft.fillRect(4, top, size, size, TFT_WHITE);
  for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++)
      if (esp_qrcode_get_module(qr, x, y))
        tft.fillRect(4 + (x + 4) * scale, top + (y + 4) * scale, scale, scale, TFT_BLACK);
}

static void drawSetup(const String& name, const String& password) {
  const uint16_t dim = 0x8410;
  tft.fillScreen(TFT_BLACK);
  text("Set up from your phone", 4, 2, 4, TFT_WHITE);
  esp_qrcode_config_t qr = ESP_QRCODE_CONFIG_DEFAULT();
  qr.display_func = drawQr;
  qr.max_qrcode_version = 6;
  qr.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
  esp_qrcode_generate(&qr, ("WIFI:T:WPA;S:" + name + ";P:" + password + ";;").c_str());
  text("1. Scan to join", 166, 36, 2, TFT_WHITE);
  text("Wi-Fi", 166, 62, 2, dim);
  text(name, 166, 78, 2, TFT_CYAN);
  text("Password", 166, 100, 2, dim);
  text(password, 166, 116, 2, TFT_CYAN);
  text("2. Fill in the page", 166, 148, 2, TFT_WHITE);
  text("If it doesn't open:", 166, 164, 2, dim);
  text("http://192.168.4.1", 166, 180, 2, TFT_CYAN);
}

void runSetup(const std::string& error, bool canTimeOut) {
  tft.fillScreen(TFT_BLACK);
  status("Looking for Wi-Fi networks...");
  WiFi.setAutoReconnect(false);
  WiFi.disconnect();
  WiFi.mode(WIFI_STA);
  std::vector<NearbyWifi> nets;
  int found = WiFi.scanNetworks();   // strongest first
  for (int i = 0; i < found && nets.size() < 20; i++) {
    std::string ssid = WiFi.SSID(i).c_str();
    bool seen = ssid.empty();
    for (auto& n : nets) seen = seen || n.ssid == ssid;
    if (!seen) nets.push_back({ssid, (int)WiFi.RSSI(i)});
  }
  WiFi.scanDelete();

  // A fresh password each time, shown only on the screen
  static const char LETTERS[] = "abcdefghjkmnpqrstuvwxyz23456789";
  String password;
  for (int i = 0; i < 10; i++) password += LETTERS[esp_random() % (sizeof LETTERS - 1)];
  char name[24]; snprintf(name, sizeof name, "Monitor-%04X", (unsigned)(ESP.getEfuseMac() >> 32) & 0xFFFF);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(name, password.c_str(), 1, 0, 2);
  delay(200);

  DNSServer dns;
  dns.start(53, "*", WiFi.softAPIP());
  WebServer web(80);
  uint32_t restartAt = 0, lastUsed = millis();
  auto page = [&](const std::string& html) {
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "text/html; charset=utf-8", html.c_str());
  };
  web.on("/", HTTP_GET, [&] { lastUsed = millis(); page(setupPage(cfg, nets, error)); });
  web.on("/save", HTTP_POST, [&] {
    lastUsed = millis();
    std::string bad = applyForm(cfg, [&](const char* k) { return std::string(web.arg(k).c_str()); });
    if (bad.size()) { page(setupPage(cfg, nets, bad)); return; }
    saveSettings();
    page(pageShell("<h1>Saved</h1><p>The monitor is restarting and joining <b>" + escapeHtml(cfg.ssid) +
                   "</b>. Watch its screen. If it can't connect, this setup network comes back.</p>"));
    restartAt = millis() + 1500;
  });
  web.on("/erase", HTTP_POST, [&] {
    Preferences p; p.begin("monitor", false); p.clear(); p.end();
    page(pageShell("<h1>Erased</h1><p>All settings are gone. The monitor is restarting.</p>"));
    restartAt = millis() + 1500;
  });
  // Any other address leads here, which makes phones open the page by themselves
  web.onNotFound([&] {
    web.sendHeader("Location", "http://192.168.4.1/");
    web.send(302, "text/plain", "");
  });
  web.begin();

  drawSetup(name, password);
  status(error.size() ? String(error.c_str()) : String("Waiting for your phone..."));
  for (;;) {
    dns.processNextRequest();
    web.handleClient();
    if (restartAt && (int32_t)(millis() - restartAt) >= 0) ESP.restart();
    if (canTimeOut && !WiFi.softAPgetStationNum() && millis() - lastUsed > SETUP_TIMEOUT_MS) ESP.restart();
    delay(2);
  }
}

static void drawHomes(const std::vector<std::string>& labels, size_t at) {
  const size_t rows = 8, first = at / rows * rows;
  tft.fillScreen(TFT_BLACK);
  text("Choose your home", 4, 2, 4, TFT_WHITE);
  for (size_t i = first; i < labels.size() && i < first + rows; i++) {
    int y = 36 + (i - first) * 22;
    if (i == at) text(">", 4, y, 2, TFT_YELLOW);
    text(labels[i].c_str(), 18, y, 2, i == at ? TFT_YELLOW : TFT_WHITE);
  }
  char b[16]; snprintf(b, sizeof b, "%u of %u", (unsigned)at + 1, (unsigned)labels.size());
  status("BOOT button: tap for next, hold to choose");
  text(b, 316, 8, 2, 0x8410, true);
}

size_t pickHome(const std::vector<std::string>& labels) {
  size_t at = 0;
  TapOrHold button;
  drawHomes(labels, at);
  for (;; delay(10)) {
    auto action = button.update(digitalRead(BOOT_BUTTON) == LOW, millis());
    if (action == TapOrHold::TAP) drawHomes(labels, at = (at + 1) % labels.size());
    if (action == TapOrHold::HOLD) break;
  }
  tft.fillScreen(TFT_BLACK);
  text(labels[at].c_str(), 4, 100, 2, TFT_WHITE);
  status("Saved. Let go of the button");
  while (digitalRead(BOOT_BUTTON) == LOW) delay(20);  // or holding on would open setup
  return at;
}

void checkSetupButton() {
  if (digitalRead(BOOT_BUTTON) == HIGH) return;
  for (uint32_t t = millis(); digitalRead(BOOT_BUTTON) == LOW; delay(20))
    if (millis() - t > 3000) runSetup("", true);
}
