#!/bin/sh
# Builds both firmware versions and the installer website into site/
set -eu
cd "$(dirname "$0")/.."
PIO=${PIO:-pio}
CORE=${PLATFORMIO_CORE_DIR:-$HOME/.platformio}
VERSION=${VERSION:-$(git log -1 --format=%cd-%h --date=format:%Y.%m.%d)}

"$PIO" run -e cyd -e cyd2usb

rm -rf site && mkdir site
cp docs/screen-mockup.png docs/screen-solar.png site/
sed "s/__VERSION__/$VERSION/" web/index.html > site/index.html

npm pack --silent --pack-destination site esp-web-tools@10.5.2 >/dev/null
tar xzf site/esp-web-tools-*.tgz -C site package/dist/web package/LICENSE
mv site/package/dist/web site/esp-web-tools
mv site/package/LICENSE site/esp-web-tools/
rm -r site/package site/esp-web-tools-*.tgz

for env in cyd cyd2usb; do
  mkdir "site/$env"
  cp ".pio/build/$env/bootloader.bin" ".pio/build/$env/partitions.bin" ".pio/build/$env/firmware.bin" "site/$env/"
  cp "$CORE/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin" "site/$env/"
  # Separate parts skip the settings area at 0x9000, so reinstalling keeps settings
  cat > "site/manifest-$env.json" <<JSON
{
  "name": "Energy monitor",
  "version": "$VERSION",
  "new_install_prompt_erase": true,
  "new_install_improv_wait_time": 0,
  "builds": [{
    "chipFamily": "ESP32",
    "parts": [
      {"path": "$env/bootloader.bin", "offset": 4096},
      {"path": "$env/partitions.bin", "offset": 32768},
      {"path": "$env/boot_app0.bin", "offset": 57344},
      {"path": "$env/firmware.bin", "offset": 65536}
    ]
  }]
}
JSON
done
echo "Built site/ version $VERSION"
