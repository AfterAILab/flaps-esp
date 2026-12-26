#!/bin/bash

mv ESP.ino flaps-esp.ino
"/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli" compile --fqbn esp32:esp32:esp32c3 --output-dir ./out .
mv flaps-esp.ino ESP.ino
