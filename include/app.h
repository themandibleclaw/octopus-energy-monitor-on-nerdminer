// Shared between main.cpp and setup_mode.cpp
#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>
#include "settings.h"

extern TFT_eSPI tft;
extern Settings cfg;

int text(const String& s, int x, int y, int font, uint16_t colour, bool right = false);
void status(const String& s);

void loadSettings();
void saveHome(const std::string& account, const std::string& home);
size_t pickHome(const std::vector<std::string>& labels);  // waits for a choice on the screen
bool settingsUntested();            // saved, but never yet joined Wi-Fi
void markSettingsTested();
[[noreturn]] void runSetup(const std::string& error, bool canTimeOut);
void checkSetupButton();            // hold BOOT for 3 seconds to open setup
