#!/bin/bash
# Flash the leader firmware and the web UI. Run build.sh and "npm run build" in web/ first.
set -e
cd "$(dirname "$0")"
ESPTOOL=${ESPTOOL:-/opt/homebrew/bin/esptool}
MKLITTLEFS=$(ls -d ~/Library/Arduino15/packages/esp32/tools/mklittlefs/*/mklittlefs | tail -1)
CONNECT="--chip ESP32-C3 --port /dev/tty.usbserial-0001 --baud 115200"

# Boards differ in where the web UI is stored, so read the partition table from this one
$ESPTOOL $CONNECT --after no-reset read-flash 0x8000 0xC00 out/device-partitions.bin
read -r OFFSET SIZE < <(python3 - <<'PY'
import struct
table = open('out/device-partitions.bin', 'rb').read()
for i in range(0, len(table), 32):
    magic, kind, subtype, offset, size = struct.unpack('<HBBII', table[i:i + 12])
    if magic == 0x50AA and kind == 1 and subtype in (0x82, 0x83):  # data partition, spiffs or littlefs
        print(hex(offset), size)
        break
PY
) || { echo "No web UI partition found on the board. Nothing was written."; exit 1; }
echo "Web UI partition: $OFFSET, $SIZE bytes"

"$MKLITTLEFS" -c web/dist -p 256 -b 4096 -s "$SIZE" out/littlefs.bin
$ESPTOOL $CONNECT --before no-reset write-flash --flash-size=detect 0x10000 out/flaps-esp.ino.bin "$OFFSET" out/littlefs.bin
