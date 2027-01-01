# octopus-energy-monitor-on-nerdminer

Octopus energy monitor for the 2.8" ESP32 display (CYD).

Shows power and price now, today's electricity and gas, the last complete day, the bill so far,
a forecast, account balance and a 14-day chart. The price is green when cheap and red when dear
compared with the day's average.

![Mockup of the monitor's screen](docs/screen-mockup.png)

*Mockup drawn with the firmware's own screen code, using made-up figures.*

## Set up
0. After cloning, turn on the commit hook that blocks `secrets.h` and `.bin` files (once per clone):
   `git config core.hooksPath .githooks`
1. Install VS Code with the pioarduino (or PlatformIO) extension and open this folder.
2. Copy `include/secrets.example.h` to `include/secrets.h` and fill it in.
   Your API key and account number are in your Octopus online account, under API access.
3. Back up the original firmware if you may want the miner back:
   `esptool.py read_flash 0 0x400000 miner-backup.bin`
4. Plug in by USB and run `pio run -e cyd -t upload`. If the upload cannot connect, hold BOOT while it starts.
5. Colours inverted or wrong? Use `-e cyd2usb` instead.

## Limits
- Octopus publishes half-hourly readings about a day late, so the bill and chart lag by a day.
- With an Octopus Home Mini, electricity use now and today's electricity and gas (without standing charges) also show.
  Gas updates every 30 minutes, because that is how often the meter reports.
- Octopus reportedly allows about 100 calls an hour, shared with its app. Raise `LIVE_SECONDS` if live data drops out.
- The bill is an estimate: the gas calorific value varies, and credits or discounts are not included.
- Single-rate tariffs, Agile, Economy 7 (set its night hours in `secrets.h`) and Intelligent Octopus Go / Go Max are supported.
- Intelligent Octopus Go: 23:30-05:30 and smart-charging half-hours are priced off-peak, up to 6 hours of charging
  from midday to midday. Octopus may only return recent charging slots, so older daytime charging can be overpriced.
- The API key is stored unencrypted on the device. Regenerate it if you give the device away.
