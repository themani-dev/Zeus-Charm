#!/usr/bin/env bash
# Copy the Waveshare board drivers (display, touch, I2C, IO expander, IMU, LVGL port) into zeus_fw/main.
# They come from Waveshare's own example repo, which has no licence file, so they are fetched, not redistributed here.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
git clone --depth 1 https://github.com/waveshareteam/ESP32-S3-Touch-LCD-1.46.git "$tmp/ws"
src="$tmp/ws/examples/esp-idf/ESP32-S3-Touch-LCD-1.46-Test/main"
for d in I2C_Driver EXIO LCD_Driver Touch_Driver LVGL_Driver QMI8658; do
    rm -rf "$here/zeus_fw/main/$d"
    cp -R "$src/$d" "$here/zeus_fw/main/$d"
done
# Zeus does not use the LVGL demos
sed -i.bak '/demos\/lv_demos.h/d' "$here/zeus_fw/main/LVGL_Driver/LVGL_Driver.h"
rm "$here/zeus_fw/main/LVGL_Driver/LVGL_Driver.h.bak"
echo "Waveshare drivers copied into zeus_fw/main"
