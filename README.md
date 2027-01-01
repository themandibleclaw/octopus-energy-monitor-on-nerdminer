# octopus-energy-monitor-on-nerdminer

Octopus energy monitor for the 2.8" ESP32 display (CYD).

Shows power and price now, today's electricity and gas, the last complete day, the bill so far,
a forecast, account balance and a 14-day chart. The price is green when cheap and red when dear
compared with the day's average.

![Mockup of the monitor's screen](docs/screen-mockup.png)

With solar or battery export, a green column shows what you sold:

![Mockup of the screen for a home with solar export](docs/screen-solar.png)

*Mockups drawn with the firmware's own screen code, using made-up figures.*

## Install
1. Open the [installer page](https://themandibleclaw.github.io/octopus-energy-monitor-on-nerdminer/) in Chrome or Edge on a computer.
2. Plug the board in with a USB data cable and press **Connect and install**. This replaces any miner software.
3. Scan the code on the monitor's screen with your phone and fill in the page that opens.

If you have more than one property or electricity meter, the monitor lists them on its screen. Tap BOOT to move down
the list and hold it to choose. To choose again, tick **Choose a different home or meter** under More options in setup.

Hold the BOOT button for 3 seconds to change settings later.

## Build it yourself
1. Install VS Code with the pioarduino (or PlatformIO) extension and open this folder.
2. To keep the original firmware, back it up first: `esptool.py read_flash 0 0x400000 miner-backup.bin`
3. Run `pio run -e cyd -t upload`, or `-e cyd2usb` for boards with two USB ports or if the colours look wrong.
   If the upload cannot connect, hold BOOT while it starts.

`scripts/build_site.sh` builds the installer page into `site/`. GitHub does this on every push to `main`.

Before committing, turn on the hook that blocks `secrets.h` and `.bin` files (once per clone):
`git config core.hooksPath .githooks`

## Limits
- Octopus publishes half-hourly readings about a day late, so the bill and chart lag by a day.
- With an Octopus Home Mini, electricity use now and today's electricity and gas (without standing charges) also show.
  Gas updates every 30 minutes, because that is how often the meter reports.
- Prices follow how you pay, which you choose in setup. Homes without gas get an electricity-only screen.
- Octopus reportedly allows about 100 calls an hour, shared with its app. Raise the time between live updates in setup if live data drops out.
- The bill is an estimate: the gas calorific value varies, and credits or discounts are not included.
- Single-rate tariffs, Agile, Economy 7 (set its night hours in setup) and Intelligent Octopus Go / Go Max are supported.
- Intelligent Octopus Go: 23:30-05:30 and smart-charging half-hours are priced off-peak, up to 6 hours of charging
  from midday to midday. Octopus may only return recent charging slots, so older daytime charging can be overpriced.
- The API key and Wi-Fi password are stored unencrypted on the board. Before giving it away, use **Erase all settings**
  in setup and regenerate the key.
- One home is shown at a time. The balance covers the whole Octopus account, which can include several homes.
- Solar or battery export is taken off the bill and forecast, and shown in green. This is untested on a real solar home,
  so check it against your Octopus bill. Payments from a different export supplier are not included.
- There are no automatic updates. Install again from the page, without erasing, to update.
- An independent project, not made or endorsed by Octopus Energy.
