#pragma once
// Copy to include/secrets.h and fill in. Never share that file or a built .bin.
#define WIFI_SSID       "your-wifi"            // 2.4 GHz only
#define WIFI_PASS       "your-password"
#define OCTOPUS_API_KEY "sk_live_..."
#define OCTOPUS_ACCOUNT "A-XXXXXXXX"

#define BILL_DAY        1       // day of month your bill period starts (1-28)
#define GAS_IN_M3       1       // 1 = SMETS2 meter (API gives m3), 0 = SMETS1 (kWh)
#define GAS_CALORIFIC   39.5    // MJ/m3, printed on your gas bill
#define ECO7_NIGHT_START 30     // Economy 7 only: minutes after midnight UTC
#define ECO7_NIGHT_END   450
#define LIVE_SECONDS    90      // Home Mini polling. Octopus allows ~100 calls an hour, shared with the app
