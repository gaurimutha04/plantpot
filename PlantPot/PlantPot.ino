// MSE 131 Group 4 - plant pot code
// board: LilyPad Arduino 328 (3.3V, 8MHz)
//
// pins (from Ariel's pinout):
//   A4/A5 = SDA/SCL -> DHT20 (0x38) and the SerLCD (0x72), both on the same i2c bus
//   A0 = soil moisture sensor (analog)
//   9, 10, 11 = RGB LED r/g/b (common cathode, both leds wired together)
//   4 = button (other side to GND)
//
// need the "SparkFun SerLCD Arduino Library" from library manager
// DHT20 is read manually over i2c so no library for that
//
// uploading: Tools > Board > LilyPad Arduino, processor ATmega328P
// the 328 board has no usb so use the 3.3V FTDI breakout
//
// button: 1st press = selection mode (doesn't change anything yet),
// then each press goes to the next setting. after 5s of nothing it goes
// back to the normal screen. setting gets saved in EEPROM so it stays after power off
//
// TODO: calibrate soil sensor (SOIL_DRY / SOIL_WET) + fix thresholds, all numbers are guesses rn

#include <Wire.h>
#include <EEPROM.h>
#include <SerLCD.h>

// pins
#define BUTTON_PIN 4
#define LED_R 9
#define LED_G 10
#define LED_B 11
#define SOIL_PIN A0

// if we end up powering the soil sensor from a digital pin (sparkfun says this
// stops the probe from corroding as fast) put the pin here, otherwise leave -1
#define SOIL_POWER_PIN -1

#define USE_F 1      // 1 = fahrenheit, 0 = celsius
#define DEBUG 1      // prints stuff to serial monitor (9600)

// raw analogRead values for calibration
// put probe in dry air -> SOIL_DRY, put it in a cup of water -> SOIL_WET
int SOIL_DRY = 0;
int SOIL_WET = 880;

// i2c speed, 100k is normal. if the lcd/sensor acts weird bc of the printed
// traces try 50000
#define I2C_SPEED 100000

// lcd backlight brightness (0-255). keeping it lower to save battery
#define BACKLIGHT 120

// overall led brightness 0-255
#define LED_BRIGHTNESS 255

// timing stuff (ms)
#define SELECT_TIMEOUT 5000
#define BLINK_TIME 400
#define DHT_TIME 2000
#define SOIL_TIME 1000
#define LCD_TIME 250
#define DEBOUNCE 30

// led colors
// at 3.3V the green and blue leds are a lot dimmer than red (they need ~3V vs ~2V
// for red) so yellow and purple use less red or it just looks red/pink
// will need to adjust these once the leds are actually in the pot
struct Color { byte r, g, b; };
Color RED    = {255, 0, 0};
Color YELLOW = {90, 255, 0};
Color GREEN  = {0, 255, 0};
Color BLUE   = {0, 0, 255};
Color PURPLE = {80, 0, 255};
Color OFF    = {0, 0, 0};

// plant settings
// cutoffs = soil moisture % between the 5 levels:
//   below c[0] very dry, c[0]-c[1] dry, c[1]-c[2] ok, c[2]-c[3] moist, above c[3] very moist
// temp is in F, humidity in %
// name is shown when selecting, code is the 4 letter thing on the main screen
struct Setting {
  const char *name;
  const char *code;
  byte cutoffs[4];
  int tMin, tMax;
  int hMin, hMax;
};

Setting settings[] = {
  {"GENERAL",  "GEN ", {20, 40, 60, 80}, 60, 85, 30, 70},
  {"TROPICAL", "TROP", {30, 50, 70, 85}, 65, 90, 50, 90},
  {"DESERT",   "DSRT", {10, 20, 40, 60}, 60, 95, 10, 50},
  {"MARINE",   "MARN", {25, 45, 65, 80}, 55, 75, 40, 75},
};
int numSettings = sizeof(settings) / sizeof(settings[0]);
int currentSetting = 0;

// moisture levels
#define VERY_DRY 0
#define DRY 1
#define OKAY 2
#define MOIST 3
#define VERY_MOIST 4
const char *levelNames[] = {"VERY DRY", "DRY", "OK", "MOIST", "VERYMOIST"};

SerLCD lcd;

bool selectMode = false;

float humidity = 0;
float tempC = 0;
bool dhtGood = false;
int dhtFails = 0;

int soilRaw = 0;
float soilPercent = 0;
bool firstSoilRead = true;

unsigned long lastPress = 0;
unsigned long lastSoil = 0;
unsigned long lastLcd = 0;
bool redrawNow = true;

// what's currently on the lcd, so we only rewrite lines that changed (less flicker)
char lcdText[2][17] = {"", ""};

// EEPROM: byte 0 = check value, byte 1 = setting number
#define EEPROM_CHECK 0xA5


// ---------------- DHT20 ----------------
// datasheet steps: send 0xAC 0x33 0x00, wait 80ms, read 7 bytes
// (status, 20 bits humidity, 20 bits temp, crc)
// did it without delay(80) so the button/blinking don't freeze

#define DHT_ADDR 0x38

bool dhtWaiting = false;
unsigned long dhtTimer = 0;

// from the aosong example code, only needed if the sensor says it's not calibrated
void dhtResetReg(byte reg) {
  byte vals[3] = {0, 0, 0};
  Wire.beginTransmission(DHT_ADDR);
  Wire.write(reg);
  Wire.write(0x00);
  Wire.write(0x00);
  Wire.endTransmission();
  delay(5);
  Wire.requestFrom(DHT_ADDR, 3);
  for (int i = 0; i < 3 && Wire.available(); i++) vals[i] = Wire.read();
  delay(10);
  Wire.beginTransmission(DHT_ADDR);
  Wire.write(0xB0 | reg);
  Wire.write(vals[1]);
  Wire.write(vals[2]);
  Wire.endTransmission();
  delay(5);
}

bool dhtStart() {
  delay(100); // needs 100ms after power on

  // check if it's actually there
  Wire.beginTransmission(DHT_ADDR);
  if (Wire.endTransmission() != 0) return false;

  Wire.requestFrom(DHT_ADDR, 1);
  byte status = Wire.available() ? Wire.read() : 0xFF;
  if ((status & 0x18) != 0x18) {
    dhtResetReg(0x1B);
    dhtResetReg(0x1C);
    dhtResetReg(0x1E);
  }
  return true;
}

// crc check from the datasheet (poly 0x31, start 0xFF)
byte crc8(byte *data, int len) {
  byte crc = 0xFF;
  for (int i = 0; i < len; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) {
      if (crc & 0x80) crc = (crc << 1) ^ 0x31;
      else crc = crc << 1;
    }
  }
  return crc;
}

void readDHT(unsigned long now) {
  if (!dhtWaiting) {
    if (now - dhtTimer >= DHT_TIME) {
      // start a measurement
      Wire.beginTransmission(DHT_ADDR);
      Wire.write(0xAC);
      Wire.write(0x33);
      Wire.write(0x00);
      Wire.endTransmission();
      dhtTimer = now;
      dhtWaiting = true;
    }
    return;
  }

  if (now - dhtTimer < 85) return; // still measuring

  byte data[7];
  int n = Wire.requestFrom(DHT_ADDR, 7);
  for (int i = 0; i < 7; i++) data[i] = Wire.available() ? Wire.read() : 0;

  // bit 7 of status = still busy
  bool busy = (n == 7) && (data[0] & 0x80);
  if (busy && now - dhtTimer < 300) return;

  dhtWaiting = false;

  if (n == 7 && !busy && crc8(data, 6) == data[6]) {
    unsigned long rawH = ((unsigned long)data[1] << 12) | ((unsigned long)data[2] << 4) | (data[3] >> 4);
    unsigned long rawT = ((unsigned long)(data[3] & 0x0F) << 16) | ((unsigned long)data[4] << 8) | data[5];
    // formulas from datasheet, 2^20 = 1048576
    humidity = rawH * 100.0 / 1048576.0;
    tempC = rawT * 200.0 / 1048576.0 - 50;
    dhtGood = true;
    dhtFails = 0;
  } else {
    dhtFails++;
    if (dhtFails >= 3) dhtGood = false; // shows -- on screen
  }
}


// ---------------- soil ----------------

void readSoil(unsigned long now) {
  if (!firstSoilRead && now - lastSoil < SOIL_TIME) return;
  lastSoil = now;

  if (SOIL_POWER_PIN >= 0) {
    digitalWrite(SOIL_POWER_PIN, HIGH);
    delay(10);
  }

  // average 8 readings
  long total = 0;
  for (int i = 0; i < 8; i++) total += analogRead(SOIL_PIN);
  soilRaw = total / 8;

  if (SOIL_POWER_PIN >= 0) digitalWrite(SOIL_POWER_PIN, LOW);

  float pct = (soilRaw - SOIL_DRY) * 100.0 / (SOIL_WET - SOIL_DRY);
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;

  // smoothing so the led doesn't keep flipping colors right at a cutoff
  if (firstSoilRead) {
    soilPercent = pct;
    firstSoilRead = false;
  } else {
    soilPercent = 0.7 * soilPercent + 0.3 * pct;
  }
}

int moistureLevel() {
  byte *c = settings[currentSetting].cutoffs;
  if (soilPercent < c[0]) return VERY_DRY;
  if (soilPercent < c[1]) return DRY;
  if (soilPercent < c[2]) return OKAY;
  if (soilPercent < c[3]) return MOIST;
  return VERY_MOIST;
}

float tempF() {
  return tempC * 9.0 / 5.0 + 32;
}

bool humidityBad() {
  if (!dhtGood) return false;
  return humidity < settings[currentSetting].hMin || humidity > settings[currentSetting].hMax;
}

bool tempBad() {
  if (!dhtGood) return false;
  float f = tempF();
  return f < settings[currentSetting].tMin || f > settings[currentSetting].tMax;
}


// ---------------- led ----------------

void setColor(Color c) {
  // common cathode so higher = brighter
  analogWrite(LED_R, (unsigned int)c.r * LED_BRIGHTNESS / 255);
  analogWrite(LED_G, (unsigned int)c.g * LED_BRIGHTNESS / 255);
  analogWrite(LED_B, (unsigned int)c.b * LED_BRIGHTNESS / 255);
}

void updateLED(bool blinkOn) {
  int level = moistureLevel();
  if (level == VERY_DRY) {
    if (blinkOn) setColor(RED);
    else setColor(OFF);
  } else if (level == DRY) {
    setColor(YELLOW);
  } else if (level == OKAY) {
    setColor(GREEN);
  } else if (level == MOIST) {
    setColor(BLUE);
  } else {
    if (blinkOn) setColor(PURPLE);
    else setColor(OFF);
  }
}


// ---------------- button ----------------
// returns true once when the button gets pressed (with debounce)

bool lastReading = HIGH;
bool buttonState = HIGH;
unsigned long lastChange = 0;

bool checkButton(unsigned long now) {
  bool reading = digitalRead(BUTTON_PIN);
  if (reading != lastReading) {
    lastChange = now;
    lastReading = reading;
  }
  if (now - lastChange > DEBOUNCE && reading != buttonState) {
    buttonState = reading;
    if (buttonState == LOW) return true; // LOW = pressed bc of pullup
  }
  return false;
}


// ---------------- lcd ----------------

// only writes the line if it's different from what's already there
// pads to 16 chars so leftover letters get cleared
void writeLine(int row, const char *text) {
  char buf[17];
  snprintf(buf, sizeof(buf), "%-16s", text);
  if (strcmp(buf, lcdText[row]) == 0) return;
  strcpy(lcdText[row], buf);
  lcd.setCursor(0, row);
  lcd.print(buf);
}

// rounds and keeps it 2 digits so the layout doesn't shift
int twoDigits(float x) {
  int v = (int)(x + 0.5);
  if (v < 0) v = 0;
  if (v > 99) v = 99;
  return v;
}

// normal screen:
//   H:45%!T:72F TROP    <- ! shows up if humidity/temp is out of range
//   SM:38% OK
void showMonitor() {
  char line[17];
  char unit = USE_F ? 'F' : 'C';

  if (dhtGood) {
    float t = USE_F ? tempF() : tempC;
    snprintf(line, sizeof(line), "H:%2d%%%cT:%2d%c%c%s",
             twoDigits(humidity), humidityBad() ? '!' : ' ',
             twoDigits(t), unit, tempBad() ? '!' : ' ',
             settings[currentSetting].code);
  } else {
    snprintf(line, sizeof(line), "H:--%% T:--%c %s", unit, settings[currentSetting].code);
  }
  writeLine(0, line);

  snprintf(line, sizeof(line), "SM:%2d%% %s", twoDigits(soilPercent), levelNames[moistureLevel()]);
  writeLine(1, line);
}

// selection screen, name blinks so you know it's temporary (Ariel's idea)
void showSelect(bool blinkOn) {
  writeLine(0, "SELECTED CLIMATE");
  if (blinkOn) writeLine(1, settings[currentSetting].name);
  else writeLine(1, "");
}


// ---------------- eeprom ----------------

void loadSetting() {
  if (EEPROM.read(0) == EEPROM_CHECK) {
    int s = EEPROM.read(1);
    if (s < numSettings) currentSetting = s;
  }
}

void saveSetting() {
  // update only writes if it changed, eeprom has limited writes
  EEPROM.update(0, EEPROM_CHECK);
  EEPROM.update(1, currentSetting);
}


void setup() {
  if (DEBUG) Serial.begin(9600);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  if (SOIL_POWER_PIN >= 0) {
    pinMode(SOIL_POWER_PIN, OUTPUT);
    digitalWrite(SOIL_POWER_PIN, LOW);
  }
  setColor(OFF);

  Wire.begin();
  Wire.setClock(I2C_SPEED);

  lcd.begin(Wire);
  lcd.setBacklight(BACKLIGHT, BACKLIGHT, BACKLIGHT);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Plant Pot");
  lcd.setCursor(0, 1);
  lcd.print("starting...");

  bool found = dhtStart();
  if (DEBUG) {
    if (found) Serial.println("DHT20 found");
    else Serial.println("DHT20 not found, check SDA/SCL");
  }
  if (!found) {
    lcd.setCursor(0, 1);
    lcd.print("no H/T sensor!  ");
    delay(1500);
  }

  loadSetting();
  readSoil(millis());
  dhtTimer = millis() - DHT_TIME; // so it reads the DHT right away

  lcd.clear();
}


void loop() {
  unsigned long now = millis();
  bool blinkOn = (now / BLINK_TIME) % 2 == 0;

  readSoil(now);
  readDHT(now);

  // button logic (same as the flowchart)
  if (checkButton(now)) {
    if (!selectMode) {
      selectMode = true; // first press just opens selection mode
    } else {
      currentSetting++;
      if (currentSetting >= numSettings) currentSetting = 0;
    }
    lastPress = now;
    redrawNow = true;
  }

  // go back to normal screen after 5s
  if (selectMode && now - lastPress > SELECT_TIMEOUT) {
    selectMode = false;
    saveSetting();
    redrawNow = true;
  }

  updateLED(blinkOn);

  if (redrawNow || now - lastLcd >= LCD_TIME) {
    lastLcd = now;
    redrawNow = false;
    if (selectMode) showSelect(blinkOn);
    else showMonitor();
  }

  // print values for calibrating
  if (DEBUG) {
    static unsigned long lastPrint = 0;
    if (now - lastPrint >= 2000) {
      lastPrint = now;
      Serial.print("soil raw: ");
      Serial.print(soilRaw);
      Serial.print("  soil %: ");
      Serial.print(soilPercent);
      Serial.print("  ");
      Serial.print(levelNames[moistureLevel()]);
      if (dhtGood) {
        Serial.print("  hum: ");
        Serial.print(humidity);
        Serial.print("  temp F: ");
        Serial.print(tempF());
      } else {
        Serial.print("  no dht data");
      }
      Serial.print("  setting: ");
      Serial.println(settings[currentSetting].name);
    }
  }
}
