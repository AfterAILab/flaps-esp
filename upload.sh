#!/bin/bash

# "/Applications/Thonny.app/Contents/Frameworks/Python.framework/Versions/3.10/bin/esptool.py" --chip ESP32-C3 --port /dev/tty.usbserial-0001 --baud 115200 write_flash --flash_size=detect 0x10000 out/flaps-esp.ino.bin
/opt/homebrew/bin/esptool --chip ESP32-C3 --port /dev/tty.usbserial-0001 --baud 115200 write-flash --flash-size=detect 0x10000 out/flaps-esp.ino.bin
