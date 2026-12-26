#include <mutex>
#include <Wire.h>
#include <Arduino_JSON.h>
#include "FlapFunctions.h"
#include "WifiFunctions.h"
#include "utils.h"
#include "env.h"
#include "letters.h"
#include "extraTurn.h"
#include "nvsUtils.h"

/**
 * @purpose Maintain all unit states as a global variable
 */
UnitState fetchedStates[MAX_NUM_UNITS];

/**
 * @purpose Maintain scratchpad for unit states as a global variable
 */ 
UnitState pendingUpdates[MAX_NUM_UNITS];

/**
 * @purpose Save time from a web API request handler to serialize the unit states in a JSON string, otherwise it times out
 */
String pendingUpdatesSerialized = "";

/**
 * @purpose Units whose pending update has not been sent yet
 */
bool unitUpdateStaged[MAX_NUM_UNITS];

/**
 * @purpose Guard pendingUpdates, unitUpdateStaged and pendingUpdatesSerialized, which the web server task and loop() share. Never hold it during I2C.
 */
static std::mutex pendingUpdatesMutex;

/**
 * @purpose The letter each unit was last sent to
 */
static UnitMove unitMoves[MAX_NUM_UNITS];


/**
 * @purpose The user set current time of the day in minutes
 */
int offlineClockBasisInMinutes = 0;

/**
 * @purpose The time at which the offline clock basis was set
 */
unsigned long offlineClockBasisSetAt = 0;

/**
 * @caller POST /unit handler, offline mode offset setting handler and magnet setting handler
 * @purpose Stage an update of one unit. Ignored if the unit has never responded (its real settings are unknown) or nothing changes.
 */
void stageUnitUpdate(int unitAddr, int offset, int magneticZeroPositionLetterIndex)
{
  if (unitAddr < 0 || unitAddr >= MAX_NUM_UNITS)
  {
    return;
  }
  std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
  UnitState &pending = pendingUpdates[unitAddr];
  if (pending.lastResponseAtMillis == 0 || (pending.offset == offset && pending.magneticZeroPositionLetterIndex == magneticZeroPositionLetterIndex))
  {
    return;
  }
  pending.offset = offset;
  pending.magneticZeroPositionLetterIndex = magneticZeroPositionLetterIndex;
  unitUpdateStaged[unitAddr] = true;
}

/**
 * @caller loop() in ESP.ino
 * @purpose Tell whether any unit has an update waiting to be sent
 */
bool hasStagedUnitUpdates()
{
  std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
  for (int i = 0; i < MAX_NUM_UNITS; i++)
  {
    if (unitUpdateStaged[i])
    {
      return true;
    }
  }
  return false;
}

/**
 * @caller loop() in ESP.ino
 * @purpose Send the staged updates to the units when ESP has enough time, i.e. not in the middle of an web API handling but in the main loop.
 */
void applyPendingUpdates()
{
  for (int address = 0; address < MAX_NUM_UNITS; address++)
  {
    int offset;
    int magneticZeroPositionLetterUpdateIndex;
    {
      std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
      if (!unitUpdateStaged[address])
      {
        continue;
      }
      unitUpdateStaged[address] = false;
      offset = pendingUpdates[address].offset;
      magneticZeroPositionLetterUpdateIndex = pendingUpdates[address].magneticZeroPositionLetterIndex;
    }

    unitMoves[address] = {}; // The unit calibrates and stops at blank
    Serial.printf("Updating unit %d\n", address);
    Wire.beginTransmission(address);
    Wire.write(COMMAND_UPDATE_OFFSET);
    // Decompose offset into two bytes
    int offsetMSB = (offset >> 8) & 0xFF;
    int offsetLSB = offset & 0xFF;
    Serial.printf("Offset MSB: %d, LSB: %d\n", offsetMSB, offsetLSB);
    Wire.write(offsetMSB);
    Serial.printf("Offset MSB written\n");
    Wire.write(offsetLSB);
    Serial.printf("Offset LSB written\n");
    Wire.write(magneticZeroPositionLetterUpdateIndex);
    Serial.printf("MagneticZeroPositionLetterIndex written: %d\n", magneticZeroPositionLetterUpdateIndex);
    int retEndTransmission = Wire.endTransmission();
    Serial.printf("EndTransmission returned: %d\n", retEndTransmission);
  }
}

/**
 * @caller showMessage()
 * @purpose Send an I2C request to a flap unit to display a letter at a given RPM
 */
void writeToUnit(int address, int letter, int flapRpm)
{
  int sendArray[2] = {letter, flapRpm}; // Array with values to send to unit

  Wire.beginTransmission(address);

  // Send command to show letter
  Wire.write(COMMAND_SHOW_LETTER);

  // Write values to send to slave in buffer
  for (int i = 0; i < sizeof sendArray / sizeof sendArray[0]; i++)
  {
#ifdef serial
    Serial.print("sendArray: ");
    Serial.println(sendArray[i]);
#endif
    Wire.write(sendArray[i]);
  }
  Wire.endTransmission(); // send values to unit
}

/**
 * @caller setup() and loop() in ESP.ino
 * @purpose Decompose a message into individual letters and send each letter to a flap unit at a given RPM.
 * Short moves go by a far letter, so call this repeatedly, after fetchAndSetUnitStates(), until it returns true: every unit has its final letter.
 */
bool showMessage(String message)
{
  Serial.println("Entering showMessage function");
  int flapRpm = getNvsInt(PARAM_RPM, DEFAULT_RPM);
  if (flapRpm < MIN_RPM || flapRpm > MAX_RPM)
  {
    flapRpm = DEFAULT_RPM; // An RPM of 0 locks up the units
  }

  int minDirectMove = getNvsInt(PARAM_MIN_DIRECT_MOVE, DEFAULT_MIN_DIRECT_MOVE);
  if (minDirectMove < 1 || minDirectMove > MAX_MIN_DIRECT_MOVE)
  {
    minDirectMove = DEFAULT_MIN_DIRECT_MOVE; // Above the maximum, a unit would go from one far letter to the next forever
  }

  // Format string per alignment choice
  String alignment = getNvsString(PARAM_ALIGNMENT);
  String alignedMessage;
  if (alignment == "left")
  {
    alignedMessage = leftString(message);
  }
  else if (alignment == "right")
  {
    alignedMessage = rightString(message);
  }
  else if (alignment == "center")
  {
    alignedMessage = centerString(message);
  }

  int numUnits = getNvsInt(PARAM_NUM_UNITS, 1);
  Serial.printf("rpm: %d, numUnits: %d, input message: %s, aligned message: %s\n", flapRpm, numUnits, message.c_str(), alignedMessage.c_str());
  bool allSent = true;
  for (int i = 0; i < numUnits; i++)
  {
    char letter = alignedMessage[i];
    int letterPosition = translateLetterToIndex(letter);
#ifdef serial
    Serial.print("Unit No.: ");
    Serial.print(i);
    Serial.print(" Letter: ");
    Serial.print(message[i]);
    Serial.print(" Letter position: ");
    Serial.println(letterPosition);
#endif
    // only write to unit if char exists in letter array
    if (letterPosition != -1)
    {
      int letterToSend = nextLetterToSend(unitMoves[i], letterPosition, minDirectMove, fetchedStates[i].rotating, millis());
      writeToUnit(i, letterToSend, flapRpm);
      allSent = allSent && letterToSend == letterPosition;
    }
  }
  return allSent;
}

/**
 * @caller loop() in ESP.ino
 * @purpose Set the two global variables that maintain the basis for the offline clock
 */
void setOfflineClock(char *clock) {
  // clock is of form "HH:MM"
  int offlineClockHour = 0;
  int offlineClockMinute = 0;
  int sscanfCount = sscanf(clock, "%d:%d", &offlineClockHour, &offlineClockMinute);
  if (sscanfCount != 2) {
    Serial.println("Invalid clock format, setting to 00:00");
    offlineClockHour = 0;
    offlineClockMinute = 0;
  }
  offlineClockBasisInMinutes = offlineClockHour * 60 + offlineClockMinute;
  offlineClockBasisSetAt = millis();
}

/**
 * @caller loop() in ESP.ino
 * @purpose Show the current time of the day as a message
 */
void showOfflineClock()
{
  unsigned long currentMillis = millis();
  unsigned long elapsedMinutes = (currentMillis - offlineClockBasisSetAt) / 60000;
  unsigned long elapsedMinutesModWithOffset = (elapsedMinutes + offlineClockBasisInMinutes) % 1440;
  unsigned long elapsedHours = elapsedMinutesModWithOffset / 60;
  unsigned long elapsedMinutesMod = elapsedMinutesModWithOffset % 60;
  char clock[6];
  sprintf(clock, "%02d:%02d", (int)elapsedHours, (int)elapsedMinutesMod);
  showMessage(clock);
}

/**
 * @caller fetchAndSetUnitStates()
 * @purpose Fetch the state from a flap unit by I2C request and update the global fetchedStates array, the scratchpad for unit states, and the serialized string cache
 */
UnitState fetchUnitState(int unitAddr)
{
  int bytesRead = Wire.requestFrom(unitAddr, (int)ANSWER_SIZE, (int)true);

  if (bytesRead != ANSWER_SIZE)
  {
    Serial.printf("Failed to read from unit %d, bytesRead: %d\n", unitAddr, bytesRead);
    return fetchedStates[unitAddr];
  }
  // rotationRaw is, -1 = not connected, 0 = not rotating, 1 = rotating
  int rotatingRaw = Wire.read();
  unsigned long lastResponseAtMillis = rotatingRaw == -1 ? fetchedStates[unitAddr].lastResponseAtMillis : millis();
  bool rotating = rotatingRaw == 1;
  int offsetMSB = Wire.read();
  int offsetLSB = Wire.read();
  int offset = (offsetMSB << 8) | offsetLSB;
  int magneticZeroPositionLetterIndex = Wire.read();
  return UnitState{unitAddr, rotating, offset, magneticZeroPositionLetterIndex, lastResponseAtMillis};
}

/**
 * @caller loop() in ESP.ino
 * @purpose Fetch the state from all flap units by I2C requests and update the global fetchedStates array
 */
void fetchAndSetUnitStates()
{
  int numUnits = getNvsInt(PARAM_NUM_UNITS, 1);
  for (int i = 0; i < numUnits; i++)
  {
    fetchedStates[i] = fetchUnitState(i);
  }
  {
    std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
    for (int i = 0; i < numUnits; i++)
    {
      // Keep an update that is still waiting to be sent
      if (!unitUpdateStaged[i])
      {
        pendingUpdates[i] = fetchedStates[i];
      }
    }
  }
  updatePendingUpdatesSerialized();
}

/**
 * @caller loop() in ESP.ino
 * @purpose
 * - Log magnetic zero position letter index for each unit
 * - Update the global unitStates array, stage it for commit, and update the string cache
 */
UnitState *getFetchedStates()
{
  return fetchedStates;
}

/**
 * @caller loop() in ESP.ino
 * @purpose Update the JSON string cache of the pending updates
 */
void updatePendingUpdatesSerialized()
{
  std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
  JSONVar j;
  int numUnits = getNvsInt(PARAM_NUM_UNITS, 1);
  if (numUnits <= 0)
  {
    // Empty array for avrs
    j["avrs"] = JSON.parse("[]");
  }
  else
  {
    for (int i = 0; i < numUnits; i++)
    {
      UnitState pendingUpdate = pendingUpdates[i];
      j["avrs"][i]["unitAddr"] = i; // Not pendingUpdate.unitAddr, which is 0 until the unit responds
      j["avrs"][i]["rotating"] = pendingUpdate.rotating;
      j["avrs"][i]["magneticZeroPositionLetterIndex"] = pendingUpdate.magneticZeroPositionLetterIndex;
      j["avrs"][i]["offset"] = pendingUpdate.offset;
      j["avrs"][i]["lastResponseAtMillis"] = pendingUpdate.lastResponseAtMillis;
    }
  }
  j["esp"]["currentMillis"] = millis();
  Serial.printf("Current millis: %d\n", millis());
  pendingUpdatesSerialized = JSON.stringify(j);
}

/**
 * @caller loop() in ESP.ino
 * @purpose Quickly get the JSON string of the unit states
 */
String getPendingUpdatesSerialized()
{
  std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
  return pendingUpdatesSerialized;
}

/**
 * @caller loop() in ESP.ino
 * @purpose Respond a GET request to /offset
 * @purpose Logging the offsets of all units in the offline mode
 */
String getOffsetsInString()
{
  std::lock_guard<std::mutex> lock(pendingUpdatesMutex);
  String offsetString = "[";
  int numUnits = getNvsInt(PARAM_NUM_UNITS, 1);
  for (int i = 0; i < numUnits; i++)
  {
    offsetString += String(pendingUpdates[i].offset);
    if (i < numUnits - 1)
    {
      offsetString += ",";
    }
  }
  offsetString += "]";
  return offsetString;
}
