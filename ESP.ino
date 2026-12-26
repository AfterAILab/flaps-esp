#include <Arduino.h>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include "LittleFS.h"
#include <Arduino_JSON.h>
#include <Wire.h>
#include <NTPClient.h>
#include <WiFiUdp.h>
#include <ezTime.h>
#include "letters.h"
#include "env.h"
#include "utils.h"
#include "WifiFunctions.h"
#include "Timezone.h"
#include "FlapFunctions.h"
#include "nvsUtils.h"
#include "files.h"
#include "I2C.h"
#include "morseCode.h"

unsigned long lastWifiRetryMillis = 0;
long previousFlapMillis = 0;

// Create AsyncWebServer object on port 80
AsyncWebServer server(80);
bool serverIsRunning = false;

int operationMode;

/**
 * @caller setup() and loop()
 * @purpose Initialize WiFi in the requested mode and, once online, sync the time. Returns the mode actually entered.
 */
int startOperationMode(int requestedOperationMode)
{
  int mode = initWiFi(requestedOperationMode);
  if (mode == OPERATION_MODE_STA)
  {
    waitForSync(10); // Wait for 10 seconds to sync time
    applyUserTimezone();
  }
  lastWifiRetryMillis = millis();
  return mode;
}

/**
 * @caller showIpAddress()
 * @purpose Wait until no unit reports that it is moving. Units also report this while calibrating after power-up.
 * If a message is given, keep sending it until every unit has got its final letter.
 */
void waitForUnitsToStop(String message = "")
{
  unsigned long startedAtMillis = millis();
  bool anyRotating;
  do
  {
    delay(500); // Also gives the units time to start moving
    fetchAndSetUnitStates();
    anyRotating = message.length() > 0 && !showMessage(message);
    for (int i = 0; i < MAX_NUM_UNITS; i++)
    {
      anyRotating = anyRotating || getFetchedStates()[i].rotating;
    }
  } while (anyRotating && millis() - startedAtMillis < UNITS_STOP_TIMEOUT_MILLIS);
}

/**
 * @caller setup()
 * @purpose Show the IP address, in several parts if it is longer than the display
 */
void showIpAddress()
{
  String ip = WiFi.localIP().toString();
  int numUnits = max(1, getNvsInt(PARAM_NUM_UNITS, 1));
  waitForUnitsToStop();
  for (int start = 0; start < ip.length(); start += numUnits)
  {
    String part = ip.substring(start, start + numUnits);
    showMessage(part);
    waitForUnitsToStop(part);
    // Delay for the user to read it
    delay(5000);
  }
}

void setup()
{
  // Serial port for debugging purposes
  Serial.begin(115200);
  Serial.println("===== AfterAI Flaps ESP 1.2.0 =====");
  Wire.begin(SDA_PIN, SCL_PIN); // SDA, SCL pins
  pinMode(MODE_PIN, INPUT);     // Boot pin. While running, it is used as a toggle button for operation mode change. Externally pulled up.
  pinMode(LED_PIN, OUTPUT);     // Indicator LED pin
  // LED_PIN=HIGH means start of setup
  digitalWrite(LED_PIN, HIGH);

  // Do not save the result: it may be the AP fallback rather than the mode the user chose
  operationMode = startOperationMode(getNvsInt(PARAM_OPERATION_MODE, OPERATION_MODE_STA));
  flashMorseCode(String(operationMode));
  initFS(); // initializes filesystem

  // Web Server Root URL
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request)
            {
      debugF("Root URL\n");
     request->send(LittleFS, "/index.html", "text/html"); });

  server.serveStatic("/", LittleFS, "/");

  server.on("/meta", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    String chipId = getChipId();
    JSONVar j;
    j["chipId"] = chipId;
    String json = JSON.stringify(j);
    request->send(200, "application/json", json); });

  server.on("/main", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    JSONVar values;

    String alignment = getNvsString(PARAM_ALIGNMENT, "left");
    int rpm = getNvsInt(PARAM_RPM, 10);
    String mode = getNvsString(PARAM_MODE, "text");
    int numUnits = getNvsInt(PARAM_NUM_UNITS, 1);
    String text = getNvsString(PARAM_TEXT, "");

    values[PARAM_ALIGNMENT] = alignment;
    values[PARAM_RPM] = rpm;
    values[PARAM_MIN_DIRECT_MOVE] = getNvsInt(PARAM_MIN_DIRECT_MOVE, DEFAULT_MIN_DIRECT_MOVE);
    values[PARAM_MODE] = mode;
    values[PARAM_NUM_UNITS] = numUnits;
    values[PARAM_TEXT] = text;

    String jsonString = JSON.stringify(values);
    request->send(200, "application/json", jsonString); });

  server.on("/main", HTTP_POST, [](AsyncWebServerRequest *request) {}, NULL, [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
            {
    String jsonInputString = String((char*)data).substring(0, len);
    JSONVar jsonObj = JSON.parse(jsonInputString);

  if (JSON.typeof(jsonObj) == "undefined") {
      Serial.println("Parsing input failed!");
      request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
      return;
  }
  // Print key-value pairs of the JSON object
  for (int i = 0; i < jsonObj.length(); i++) {
      Serial.print(jsonObj.keys()[i]);
  }
  // Print the stringified JSON object
  Serial.println(jsonInputString);

  if (jsonObj.hasOwnProperty(PARAM_ALIGNMENT)) {
      putNvsString(PARAM_ALIGNMENT, (const char*) jsonObj[PARAM_ALIGNMENT]);
      Serial.print("Alignment set to: ");
      String alignment = getNvsString(PARAM_ALIGNMENT);
      Serial.println(alignment);
  }

  if (jsonObj.hasOwnProperty("rpm")) {
      JSONVar rpm = jsonObj["rpm"];
      if (JSON.typeof(rpm) == "number" && (int)rpm >= MIN_RPM && (int)rpm <= MAX_RPM) {
          // Process the rpm value
          Serial.print("rpm set to: ");
          Serial.println(rpm);
          putNvsInt("rpm", rpm);
      } else {
          Serial.println("rpm is not a valid number.");
          request->send(400, "application/json", "{\"error\":\"rpm must be a number from 1 to 12\"}");
          return;
      }
  }

  if (jsonObj.hasOwnProperty(PARAM_MIN_DIRECT_MOVE)) {
      JSONVar minDirectMove = jsonObj[PARAM_MIN_DIRECT_MOVE];
      if (JSON.typeof(minDirectMove) == "number" && (int)minDirectMove >= 1 && (int)minDirectMove <= MAX_MIN_DIRECT_MOVE) {
          putNvsInt(PARAM_MIN_DIRECT_MOVE, minDirectMove);
      } else {
          Serial.println("minDirectMove is not a valid number.");
          request->send(400, "application/json", "{\"error\":\"minDirectMove must be a number from 1 to 23\"}");
          return;
      }
  }

  if (jsonObj.hasOwnProperty("mode")) {
      putNvsString("mode", (const char*) jsonObj["mode"]);
      Serial.print("Mode set to: ");
      Serial.println(getNvsString("mode"));
  }

  if (jsonObj.hasOwnProperty(PARAM_NUM_UNITS)) {
      JSONVar numUnits = jsonObj[PARAM_NUM_UNITS];
      if (JSON.typeof(numUnits) == "number") {
          // Process the numUnits value
          Serial.print("numUnits set to: ");
          Serial.println(numUnits);
          putNvsInt(PARAM_NUM_UNITS, numUnits);
      } else {
          Serial.println("numUnits is not a valid number.");
          request->send(400, "application/json", "{\"error\":\"numUnits must be a number\"}");
          return;
      }
  }

  if (jsonObj.hasOwnProperty("text")) {
      putNvsString("text", (const char*) jsonObj["text"]);
      Serial.print("Input 1 set to: ");
      Serial.println(getNvsString("text"));
  }

  JSONVar values;

  String alignment = getNvsString(PARAM_ALIGNMENT, "left");
  int rpm = getNvsInt(PARAM_RPM, 10);
  String mode = getNvsString(PARAM_MODE, "text");
  int numUnits = getNvsInt(PARAM_NUM_UNITS, 1);
  String text = getNvsString(PARAM_TEXT, "");

  values[PARAM_ALIGNMENT] = alignment;
  values[PARAM_RPM] = rpm;
  values[PARAM_MIN_DIRECT_MOVE] = getNvsInt(PARAM_MIN_DIRECT_MOVE, DEFAULT_MIN_DIRECT_MOVE);
  values[PARAM_MODE] = mode;
  values[PARAM_NUM_UNITS] = numUnits;
  values[PARAM_TEXT] = text;

  String jsonOutputString = JSON.stringify(values);
  request->send(200, "application/json", jsonOutputString); });

  server.on("/wifi", HTTP_GET, [](AsyncWebServerRequest *request)
            {
      JSONVar j;
      j["ssid"] = getNvsString("ssid");
      // json["password"] = getNvsString("password");
      j["ipAssignment"] = getNvsString("ipAssignment", "dynamic");
      j["ip"] = getNvsString("ip");
      j["subnet"] = getNvsString("subnet");
      j["gateway"] = getNvsString("gateway");
      j["dns"] = getNvsString("dns");
      String json = JSON.stringify(j);
      request->send(200, "application/json", json); });

  server.on("/wifi", HTTP_POST, [](AsyncWebServerRequest *request) {}, NULL, [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
            {
        String jsonString = String((char*)data).substring(0, len);
        JSONVar jsonObj = JSON.parse(jsonString);

        if (JSON.typeof(jsonObj) == "undefined") {
            Serial.println("Parsing input failed!");
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }

        if (jsonObj.hasOwnProperty("ssid")) {
            putNvsString("ssid", (const char*) jsonObj["ssid"]);
        }

        if (jsonObj.hasOwnProperty("password")) {
            putNvsString("password", (const char*) jsonObj["password"]);
        }

        if (jsonObj.hasOwnProperty("ipAssignment")) {
          putNvsString("ipAssignment", (const char*) jsonObj["ipAssignment"]);
        }

        String ipAssignment = getNvsString("ipAssignment", "dynamic");
        bool isStatic = ipAssignment == "static";

        // ip
        if (isStatic && jsonObj.hasOwnProperty("ip")) {
          putNvsString("ip", (const char*) jsonObj["ip"]);
        }

        // subnet
        if (isStatic && jsonObj.hasOwnProperty("subnet")) {
          putNvsString("subnet", (const char*) jsonObj["subnet"]);
        }

        // gateway
        if (isStatic && jsonObj.hasOwnProperty("gateway")) {
          putNvsString("gateway", (const char*) jsonObj["gateway"]);
        }

        // DNS
        if (isStatic && jsonObj.hasOwnProperty("dns")) {
          putNvsString("dns", (const char*) jsonObj["dns"]);
        }

        JSONVar j;
        j["ssid"] = getNvsString("ssid");
        j["ipAssignment"] = getNvsString("ipAssignment");
        j["ip"] = getNvsString("ip");
        j["subnet"] = getNvsString("subnet");
        j["gateway"] = getNvsString("gateway");
        j["dns"] = getNvsString("dns");

        String jsonResponse = JSON.stringify(j);
        request->send(200, "application/json", jsonResponse); });

  server.on("/misc", HTTP_GET, [](AsyncWebServerRequest *request)
            {
      JSONVar j;
      j["timezone"] = getNvsString("timezone");
      j[PARAM_NUM_I2C_BUS_STUCK] = getNumI2CBusStuck();
      unsigned long maxUnsignedLong = 0xFFFFFFFF;
      j["lastI2CBusStuckAgoInMillis"] = getLastI2CBusStuckAtMillis() == 0 ? 0 : (millis() - getLastI2CBusStuckAtMillis()) % maxUnsignedLong;
      String json = JSON.stringify(j);
      request->send(200, "application/json", json); });

  server.on("/misc", HTTP_POST, [](AsyncWebServerRequest *request) {}, NULL, [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
            {
        String jsonString = String((char*)data).substring(0, len);
        JSONVar jsonObj = JSON.parse(jsonString);

        if (JSON.typeof(jsonObj) == "undefined") {
            Serial.println("Parsing input failed!");
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }

        if (jsonObj.hasOwnProperty("timezone")) {
            Serial.print("Setting timezone: ");
            Serial.println((const char*) jsonObj["timezone"]);
            putNvsString("timezone", (const char*) jsonObj["timezone"]);
            applyUserTimezone();
        }

        JSONVar j;
        j["timezone"] = getNvsString("timezone");
        String jsonResponse = JSON.stringify(j);
        request->send(200, "application/json", jsonResponse); });

  server.on("/clock", HTTP_GET, [](AsyncWebServerRequest *request)
            {
      String clock = getClockString();
      JSONVar j;
      j["clock"] = clock;
      String json = JSON.stringify(j);
      request->send(200, "application/json", json); });

  server.on("/offset", HTTP_GET, [](AsyncWebServerRequest *request)
            {
      // Return all the offsets in JSON format
      String json = getOffsetsInString();
      request->send(200, "application/json", json); });

  server.on("/unit", HTTP_POST, [](AsyncWebServerRequest *request) {}, NULL, [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
            {
      static String jsonString;

      // Append current chunk to jsonString
      jsonString += String((char*)data).substring(0, len);

      // Check if all data has been received
      if(index + len == total) {
        // Parse JSON
        JSONVar jsonObj = JSON.parse(jsonString);

        if (JSON.typeof(jsonObj) == "undefined") {
          Serial.println("Parsing input failed!");
          request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
          return;
        }

        Serial.printf("Received JSON: %s\n", jsonString.c_str());

        // Clear jsonString for future requests
        jsonString = "";

        // Main processing
        if (JSON.typeof(jsonObj) == "undefined") {
            Serial.println("Parsing input failed!");
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }

        Serial.printf("Unit update request jsonString: %s\n", jsonString.c_str());

        for(int i = 0; i < jsonObj.length(); i++) {
          JSONVar unit = jsonObj[i];
          int unitAddr = -1;
          int offset = -1;
          int magneticZeroPositionLetterIndex = -1;

          if (unit.hasOwnProperty(PARAM_OFFSET_UNIT_ADDR)) {
              unitAddr = (int)unit[PARAM_OFFSET_UNIT_ADDR];
          }

          if (unit.hasOwnProperty(PARAM_OFFSET_OFFSET)) {
              offset = (int)unit[PARAM_OFFSET_OFFSET];
          }

          if (unit.hasOwnProperty(PARAM_MAGNETIC_ZERO_POSITION_LETTER_INDEX)) {
              magneticZeroPositionLetterIndex = (int)unit[PARAM_MAGNETIC_ZERO_POSITION_LETTER_INDEX];
          }

          if (unitAddr != -1 && offset != -1 && magneticZeroPositionLetterIndex != -1) {
              stageUnitUpdate(unitAddr, offset, magneticZeroPositionLetterIndex);
          } else {
              Serial.println("Invalid unit address, offset or magneticZeroPositionLetterIndex");
              Serial.print("Unit address: ");
              Serial.println(unitAddr);
              Serial.print("Offset: ");
              Serial.print(offset);
              Serial.print("Magnetic zero position letter index: ");
              Serial.println(magneticZeroPositionLetterIndex);
          }
        }
        updatePendingUpdatesSerialized();

        AsyncWebServerResponse* response = request->beginChunkedResponse("application/json",
                                          [jsonStringCache = getPendingUpdatesSerialized()](uint8_t* buffer, size_t maxLen, size_t index)
        {
          const char* jsonCChar = jsonStringCache.c_str();
          if (strlen(jsonCChar) <= index)
          {
            return 0;
          }
          if (jsonCChar == NULL)
          {
            return 0;
          }
          // Copy the next chunk of the data (json) to the buffer. Return the length copied.
          size_t remainingLen = strlen(jsonCChar + index);
          int toCopy = maxLen > remainingLen ? remainingLen : maxLen;
          memcpy(buffer, jsonCChar + index, toCopy);
          return toCopy;
        });
        request -> send(response);
      } });

  server.on("/unit", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    // Return all the unit states in JSON format
    // Responding with chunks is necessary to send large data with AsyncWebServer
    // However, this impelmentation is not working as expected for MAX_NUM_UNITS=256
    // TODO: Fix this implementation
    AsyncWebServerResponse* response = request->beginChunkedResponse("application/json",
                                      [jsonStringCache = getPendingUpdatesSerialized()](uint8_t* buffer, size_t maxLen, size_t index)
    {
      const char* jsonCChar = jsonStringCache.c_str();
      if (strlen(jsonCChar) <= index)
      {
        return 0;
      }
      if (jsonCChar == NULL)
      {
        return 0;
      }
      // Copy the next chunk of the data (json) to the buffer. Return the length copied.
      size_t remainingLen = strlen(jsonCChar + index);
      int toCopy = maxLen > remainingLen ? remainingLen : maxLen;
      memcpy(buffer, jsonCChar + index, toCopy);
      return toCopy;
    });
    request -> send(response); });

  server.on("/restart", HTTP_POST, [](AsyncWebServerRequest *request) {}, NULL, [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
            {
      Serial.println("Restarting...");
      request->send(200);
      delay(1000);
      ESP.restart(); });

  if (operationMode == OPERATION_MODE_STA || operationMode == OPERATION_MODE_AP)
  {
    Serial.println("HTTP server starting");
    server.begin();
    serverIsRunning = true;
    Serial.println("HTTP server started");
  }
  if (operationMode != OPERATION_MODE_FOLLOWER)
  {
    fetchAndSetUnitStates();
  }
  if (operationMode == OPERATION_MODE_STA)
  {
    showIpAddress();
  }
  // LED_PIN=LOW means end of setup
  digitalWrite(LED_PIN, LOW);
}

void loop()
{
  // Reset loop delay
  long currentMillis = millis();

  if (millis() - lastWifiRetryMillis >= WIFI_RETRY_INTERVAL_MILLIS)
  {
    lastWifiRetryMillis = millis();
    if (operationMode == OPERATION_MODE_STA && WiFi.status() != WL_CONNECTED)
    {
      Serial.println("Lost connection, attempting to reconnect...");
      WiFi.reconnect(); // Does not block
    }
    else if (operationMode == OPERATION_MODE_AP && getNvsInt(PARAM_OPERATION_MODE, OPERATION_MODE_STA) == OPERATION_MODE_STA && getNvsString("ssid") != "" && WiFi.softAPgetStationNum() == 0)
    {
      // In AP mode only as a fallback, and nobody is using it to change settings
      // shortcut: blocks for about 10 seconds per attempt, use WIFI_AP_STA if that becomes a problem
      Serial.println("In fallback AP mode, retrying STA mode...");
      operationMode = startOperationMode(OPERATION_MODE_STA);
    }
  }

  // Check if the operation mode is changed
  if (digitalRead(MODE_PIN) == LOW)
  {
    unsigned long pressedAtMillis = millis();
    delay(1000);
    if (digitalRead(MODE_PIN) == HIGH)
    {
      Serial.println("Short press detected. Showing IP address in Morse code.");
      flashMorseCode(WiFi.localIP().toString());
    }
    else
    {
      Serial.println("Long press detected. Operation mode will change on button release.");
      while (digitalRead(MODE_PIN) == LOW)
      {
        delay(10);
      }
      if (operationMode == OPERATION_MODE_FOLLOWER && millis() - pressedAtMillis < FOLLOWER_EXIT_PRESS_MILLIS)
      {
        // Leaving follower mode by accident would put a second leader on the I2C bus
        Serial.println("Still in follower mode. Hold the button for 10 seconds to leave it.");
        return;
      }
      int requestedOperationMode = (operationMode + 1) % 4;
      putNvsInt(PARAM_OPERATION_MODE, requestedOperationMode);
      operationMode = startOperationMode(requestedOperationMode);
      flashMorseCode(String(operationMode));

      if (operationMode == OPERATION_MODE_STA || operationMode == OPERATION_MODE_AP)
      {
        if (!serverIsRunning)
        {
          server.begin();
          serverIsRunning = true;
        }
      }
      else
      {
        if (serverIsRunning)
        {
          server.end();
          serverIsRunning = false;
        }
      }
    }
  }

  if (operationMode == OPERATION_MODE_FOLLOWER)
  {
    delay(1000);
    return;
  }

  // Delay to not spam web requests
  if (currentMillis - previousFlapMillis >= 1000)
  {
    previousFlapMillis = currentMillis;

    if (isI2CBusStuck())
    {
      Serial.println("I2C bus is stuck, recovering");
      bool isRecovered = recoverI2CBus();
      Serial.printf("Is I2C bus recover success: %s\n", isRecovered ? "true" : "false");
    }

    if (operationMode == OPERATION_MODE_STA)
    {
      events(); // ezTime library function.
    }

    if (hasStagedUnitUpdates())
    {
      // Make sure that the display is on the home position
      putNvsString("mode", "text");
      putNvsString("text", " ");
      applyPendingUpdates();
    }

    fetchAndSetUnitStates();

    // Mode Selection
    String mode = getNvsString("mode");
    String alignment = getNvsString(PARAM_ALIGNMENT);
    int rpm = getNvsInt(PARAM_RPM, DEFAULT_RPM);
    switch (operationMode)
    {
    case OPERATION_MODE_STA:
    {
      IPAddress i = WiFi.localIP();
      Serial.printf("Operation mode: STA, IP Address: %s, mode: %s, alignment: %s, rpm: %d\n",
                    i.toString().c_str(),
                    mode.c_str(),
                    alignment.c_str(),
                    rpm);
      break;
    }
    case OPERATION_MODE_AP:
    {
      IPAddress i = WiFi.softAPIP();
      Serial.printf("Operation mode: AP, IP Address: %s, mode: %s, alignment: %s, rpm: %d\n",
                    i.toString().c_str(),
                    mode.c_str(),
                    alignment.c_str(),
                    rpm);
      break;
    }
    case OPERATION_MODE_OFF:
    {
      Serial.printf("Operation mode: OFF, mode: %s, alignment: %s, rpm: %d\n",
                    mode.c_str(),
                    alignment.c_str(),
                    rpm);
      break;
    }
    }
    Serial.print("Magnet: ");
    UnitState *unitStates = getFetchedStates();
    for (int i = 0; i < getNvsInt(PARAM_NUM_UNITS); i++)
    {
      if (i == 0)
      {
        Serial.print("[");
      }
      Serial.print(translateIndextoLetter(unitStates[i].magneticZeroPositionLetterIndex));
      if (i == getNvsInt(PARAM_NUM_UNITS) - 1)
      {
        Serial.printf("]\n");
      }
      else
      {
        Serial.print(", ");
      }
    }
    Serial.printf("Offsets: %s\n", getOffsetsInString().c_str());
    if (operationMode == OPERATION_MODE_OFF && Serial.available())
    {                                              // Check if data is available to read
      String input = Serial.readStringUntil('\n'); // Read input until newline character
      input.trim();                                // Remove leading and trailing whitespaces
      Serial.printf("Received: %s\n", input.c_str());
      // If argumnent is of form mode
      if (input.startsWith("mode"))
      {
        if (input.endsWith("text"))
        {
          putNvsString("mode", "text");
          return;
        }
        else if (input.endsWith("date"))
        {
          putNvsString("mode", "date");
          return;
        }
        else if (input.endsWith("clock"))
        {
          putNvsString("mode", "clock");
          return;
        }
      }
      if (input.startsWith(PARAM_ALIGNMENT))
      {
        if (input.endsWith("left"))
        {
          putNvsString(PARAM_ALIGNMENT, "left");
          return;
        }
        else if (input.endsWith("right"))
        {
          putNvsString(PARAM_ALIGNMENT, "right");
          return;
        }
        else if (input.endsWith("center"))
        {
          putNvsString(PARAM_ALIGNMENT, "center");
          return;
        }
      }
      if (input.startsWith("rpm"))
      {
        int rpm = -1;
        sscanf(input.c_str(), "rpm %d", &rpm);
        if (MIN_RPM <= rpm && rpm <= MAX_RPM)
        {
          putNvsInt("rpm", rpm);
          return;
        }
      }
      // If input is of form set unit_id offset_value, update the offset of the unit
      // Note that the lengths of unit_id and offset_value are unknown
      if (input.startsWith("offset"))
      {
        int unitAddr = -1;
        int offset = -1;
        sscanf(input.c_str(), "offset %d %d", &unitAddr, &offset);
        if (0 <= unitAddr && unitAddr < MAX_NUM_UNITS && offset != -1)
        {
          stageUnitUpdate(unitAddr, offset, unitStates[unitAddr].magneticZeroPositionLetterIndex);
          return;
        }
      }

      if (input.startsWith("magnet"))
      {
        int unitAddr = -1;
        char magneticZeroPositionLetter;
        int sscanfCount = sscanf(input.c_str(), "magnet %d %c", &unitAddr, &magneticZeroPositionLetter);
        if (sscanfCount == 1)
        {
          magneticZeroPositionLetter = ' ';
        }
        int magneticZeroPositionLetterIndex = translateLetterToIndex(magneticZeroPositionLetter);
        Serial.printf("magnet: %c, %d\n", magneticZeroPositionLetter, magneticZeroPositionLetterIndex);
        if (unitAddr != -1 && magneticZeroPositionLetterIndex != -1)
        {
          int suggestedOffset = getSuggestedOffset(magneticZeroPositionLetterIndex);
          stageUnitUpdate(unitAddr, suggestedOffset, magneticZeroPositionLetterIndex);
          return;
        }
      }

      if (input.startsWith("clock"))
      {
        char clock[6];
        sscanf(input.c_str(), "clock %s", clock);
        setOfflineClock(clock);
        return;
      }

      putNvsString("text", input);
    }

    if (mode == "text")
    {
      showMessage(getNvsString("text"));
    }
    if (mode == "date")
    {
      showMessage(getDateString());
    }
    if (mode == "clock")
    {
      if (operationMode == OPERATION_MODE_OFF)
      {
        showOfflineClock();
      }
      else
      {
        showMessage(getClockString());
      }
    }
    Serial.println();
  }
}
