// MSE 131 Group 4 - plant pot code
// board: LilyPad Arduino 328 (3.3V, 8MHz)
//
// pins (from Ariel's pinout):
//   A4/A5 = SDA/SCL -> DHT20 (0x38) and the SerLCD (0x72), both on the same i2c bus
//   A0 = soil moisture sensor (analog)
//   10, 9, 8 = RGB LED r/g/b (common cathode, both leds wired together)
//   11 = button (other side to GND)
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
// turning off: HOLD the button for 3s, or pick the last option "TURN OFF" and leave
// it for 5s. the screen, backlight, led and sensors all turn off and the arduino goes
// to sleep. press the button again to turn everything back on (same climate as before)
//
// TODO: re-measure CAL_IDEAL_RAW / CAL_WET_RAW with the real soil for better accuracy

#include <Wire.h>
#include <EEPROM.h>
#include <SerLCD.h>
#include <avr/sleep.h>
#include <avr/interrupt.h>

// pins
#define BUTTON_PIN 11
#define LED_R 10
#define LED_G 9
#define LED_B 8
#define SOIL_PIN A0

// if we end up powering the soil sensor from a digital pin (sparkfun says this
// stops the probe from corroding as fast) put the pin here, otherwise leave -1
#define SOIL_POWER_PIN -1

#define USE_F 1      // 1 = fahrenheit, 0 = celsius
#define DEBUG 1      // prints stuff to serial monitor (9600)

// soil calibration
// the sensor is NOT linear - any damp soil already reads close to the "in water"
// value - so a straight line from dry to wet gave way too high %. instead we use
// 3 measured points and draw straight lines between them:
//   dry air        -> 0%
//   ideal soil     -> the middle of the selected climate's ideal range
//                     (so a well watered pot shows IDEAL for every climate)
//   cup of water   -> 80% (overwatered for every climate)
// to recalibrate: read "soil raw" in the serial monitor with the probe in each
// situation and put the numbers here (they have to go smallest -> biggest)
#define CAL_DRY_RAW   0     // probe in dry air
#define CAL_IDEAL_RAW 803   // our pot with ideal watered soil (measured 12/10)
#define CAL_WET_RAW   880   // probe in a cup of water
#define CAL_WET_PCT   80

// sensor connected check:
// every reading we also turn on the A0 internal pull-up for a moment.
// if nothing is plugged in, the pull-up pulls A0 all the way up (~1023).
// if the sensor is plugged in, it holds A0 down so it reads lower.
// so if the pull-up reading is above this -> no sensor.
// if it says "NO SENSOR" even when it's plugged in, raise this a bit (check "pullup raw" in serial)
#define SOIL_DISCONNECT_LEVEL 1000

// i2c speed. 100k is normal, 50k is slower but more reliable over the
// printed traces / long wires (less garbage on the lcd)
#define I2C_SPEED 50000

// lcd backlight brightness (0-255). keeping it lower to save battery
#define BACKLIGHT 255

// lcd contrast (0-255). this is just the starting value.
// the screen looks different on battery (3.7-4.2V) vs usb (3.3V), so you can
// change it on the pot itself: HOLD the button while turning it on / pressing reset
// -> "CONTRAST" mode. each press changes it by 10. after 5s of no presses it saves
// (stays saved after power off) and goes to the normal screen.
#define LCD_CONTRAST 80
#define CONTRAST_STEP 10

// overall led brightness 0-255
#define LED_BRIGHTNESS 255

// timing stuff (ms)
#define SELECT_TIMEOUT 5000
#define BLINK_TIME 400
#define DHT_TIME 2000
#define SOIL_TIME 1000
#define LCD_TIME 250
#define LCD_FULL_REDRAW 5000   // rewrite the whole screen every 5s in case a glitch messed it up
#define DEBOUNCE 30
#define LONG_PRESS 3000        // hold the button this long (ms) to turn off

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

// plant settings - all numbers from the "Agenda and Soil Stuff" doc (Katelyn)
//
// soil[] and temp[] are the 4 cutoffs between the 5 levels in the doc tables:
//   below c[0]      -> level 0  (very low / too cold)
//   c[0] to c[1]    -> level 1  (getting dry / cool)
//   c[1] to c[2]    -> level 2  (ideal)
//   c[2] to c[3]    -> level 3  (wet / warm)
//   above c[3]      -> level 4  (overwatered / too hot)
// e.g. arid (echeveria) soil: <5 | 5-7 | 8-12 | 13-15 | >15  ->  {5, 8, 13, 15}
//
// humidity is just one ideal range per plant type (from the climate table)
// arid 10-30, semi-arid 30-50, subtropical 40-60, tropical 60-80
// temps are in F
struct Setting {
  const char *name;
  const char *code;
  byte soil[4];
  byte temp[4];
  byte hMin, hMax;
};

Setting settings[] = {
  // name           code    soil cutoffs %       temp cutoffs F      humidity %
  // (numbers are from the example plant in the doc for each climate)
  // arid = echeveria, semi-arid = zz plant, subtropical = monstera, tropical = peace lily
  {"ARID",        "ARID", { 5,  8, 13, 15}, {65, 69, 77, 80}, 10, 30},
  {"SEMI-ARID",   "SEMI", {10, 13, 18, 20}, {65, 68, 73, 75}, 30, 50},
  {"SUBTROPICAL", "SUBT", {20, 26, 35, 40}, {65, 70, 81, 85}, 40, 60},
  {"TROPICAL",    "TROP", {40, 46, 55, 60}, {65, 69, 77, 80}, 60, 80},
};
int numSettings = sizeof(settings) / sizeof(settings[0]);
int currentSetting = 0;

// in selection mode we go through the climates and then one extra option: TURN OFF
// selectIndex = numSettings means TURN OFF is selected
int selectIndex = 0;

// moisture levels (names from the doc, max 9 chars so they fit on the lcd)
#define VERY_DRY 0
#define DRY 1
#define OKAY 2
#define MOIST 3
#define VERY_MOIST 4
const char *levelNames[] = {"VERY DRY", "DRY", "IDEAL", "WET", "OVERWATER"};

// temp levels
#define TOO_COLD 0
#define COOL 1
#define TEMP_IDEAL 2
#define WARM 3
#define TOO_HOT 4
const char *tempNames[] = {"too cold", "cool", "ideal", "warm", "too hot"};

SerLCD lcd;

bool selectMode = false;

float humidity = 0;
float tempC = 0;
bool dhtGood = false;
int dhtFails = 0;

int soilRaw = 0;
int soilPullupRaw = 0;
float soilPercent = 0;
bool firstSoilRead = true;
bool soilConnected = true;

unsigned long lastPress = 0;
unsigned long lastSoil = 0;
unsigned long lastLcd = 0;
bool redrawNow = true;

// what's currently on the lcd, so we only rewrite lines that changed (less flicker)
char lcdText[2][17] = {"", ""};

// EEPROM: byte 0 = check value, byte 1 = setting number
//         byte 2 = check value for contrast, byte 3 = contrast
#define EEPROM_CHECK 0xA5
#define EEPROM_CONTRAST_CHECK 0x5A
int lcdContrast = LCD_CONTRAST;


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

// turns a raw reading into soil moisture % using the 3 calibration points at the top.
// the middle point is the middle of the selected climate's ideal range
// e.g. semi-arid ideal is 13-17% -> ideal soil (803) shows 15%
float rawToPercent(int raw) {
  byte *c = settings[currentSetting].soil;
  float idealPct = (c[1] + c[2]) / 2.0;   // middle of the ideal range

  if (raw <= CAL_DRY_RAW) return 0;
  if (raw >= CAL_WET_RAW) return CAL_WET_PCT;
  if (raw <= CAL_IDEAL_RAW) {
    // between dry and ideal
    return idealPct * (raw - CAL_DRY_RAW) / (float)(CAL_IDEAL_RAW - CAL_DRY_RAW);
  }
  // between ideal and water
  return idealPct + (CAL_WET_PCT - idealPct) * (raw - CAL_IDEAL_RAW) / (float)(CAL_WET_RAW - CAL_IDEAL_RAW);
}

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

  // connected check (see SOIL_DISCONNECT_LEVEL at the top)
  pinMode(SOIL_PIN, INPUT_PULLUP);
  delay(2);
  analogRead(SOIL_PIN);               // first read after switching is sometimes off, throw it away
  soilPullupRaw = analogRead(SOIL_PIN);
  pinMode(SOIL_PIN, INPUT);           // pull-up off again so normal readings aren't affected

  if (SOIL_POWER_PIN >= 0) digitalWrite(SOIL_POWER_PIN, LOW);

  bool wasConnected = soilConnected;
  soilConnected = soilPullupRaw < SOIL_DISCONNECT_LEVEL;
  if (!soilConnected) return;          // don't update the % with garbage
  if (!wasConnected) firstSoilRead = true; // just plugged back in, start fresh

  float pct = rawToPercent(soilRaw);

  // smoothing so the led doesn't keep flipping colors right at a cutoff
  if (firstSoilRead) {
    soilPercent = pct;
    firstSoilRead = false;
  } else {
    soilPercent = 0.7 * soilPercent + 0.3 * pct;
  }
}

// sorts a value into one of the 5 levels using the 4 cutoffs (works for soil and temp)
int getLevel(float value, byte *c) {
  if (value < c[0]) return 0;
  if (value < c[1]) return 1;
  if (value < c[2]) return 2;
  if (value <= c[3]) return 3;
  return 4;
}

int moistureLevel() {
  return getLevel(soilPercent, settings[currentSetting].soil);
}

float tempF() {
  return tempC * 9.0 / 5.0 + 32;
}

int tempLevel() {
  return getLevel(tempF(), settings[currentSetting].temp);
}

bool humidityBad() {
  if (!dhtGood) return false;
  return humidity < settings[currentSetting].hMin || humidity > settings[currentSetting].hMax;
}

// symbol after the temp on the lcd:
// ' ' ideal, '-' cool, '+' warm, '!' too cold or too hot
char tempSymbol() {
  if (!dhtGood) return ' ';
  int lvl = tempLevel();
  if (lvl == COOL) return '-';
  if (lvl == WARM) return '+';
  if (lvl == TOO_COLD || lvl == TOO_HOT) return '!';
  return ' ';
}


// ---------------- led ----------------

void setColor(Color c) {
  // common cathode so higher = brighter
  analogWrite(LED_R, (unsigned int)c.r * LED_BRIGHTNESS / 255);
  analogWrite(LED_G, (unsigned int)c.g * LED_BRIGHTNESS / 255);
  analogWrite(LED_B, (unsigned int)c.b * LED_BRIGHTNESS / 255);
}

void updateLED(bool blinkOn) {
  // no sensor -> led off so it doesn't pretend the soil is dry
  if (!soilConnected) {
    setColor(OFF);
    return;
  }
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
//   H:45%!T:72F+ARID    <- ! after humidity = outside the plant's range
//   SM:10% IDEAL           after temp: - cool, + warm, ! too cold/hot
void showMonitor() {
  char line[17];
  char unit = USE_F ? 'F' : 'C';

  if (dhtGood) {
    float t = USE_F ? tempF() : tempC;
    snprintf(line, sizeof(line), "H:%2d%%%cT:%2d%c%c%s",
             twoDigits(humidity), humidityBad() ? '!' : ' ',
             twoDigits(t), unit, tempSymbol(),
             settings[currentSetting].code);
  } else {
    snprintf(line, sizeof(line), "H:--%% T:--%c %s", unit, settings[currentSetting].code);
  }
  writeLine(0, line);

  if (soilConnected) {
    snprintf(line, sizeof(line), "SM:%2d%% %s", twoDigits(soilPercent), levelNames[moistureLevel()]);
  } else {
    snprintf(line, sizeof(line), "SM: NO SENSOR!");
  }
  writeLine(1, line);
}

// selection screen, name blinks so you know it's temporary (Ariel's idea)
void showSelect(bool blinkOn) {
  writeLine(0, "SELECTED PLANT");
  const char *name;
  if (selectIndex == numSettings) name = "TURN OFF";
  else name = settings[selectIndex].name;
  if (blinkOn) writeLine(1, name);
  else writeLine(1, "");
}


// ---------------- eeprom ----------------

void loadSetting() {
  if (EEPROM.read(0) == EEPROM_CHECK) {
    int s = EEPROM.read(1);
    if (s < numSettings) currentSetting = s;
  }
}

void loadContrast() {
  if (EEPROM.read(2) == EEPROM_CONTRAST_CHECK) lcdContrast = EEPROM.read(3);
}

void saveContrast() {
  EEPROM.update(2, EEPROM_CONTRAST_CHECK);
  EEPROM.update(3, lcdContrast);
}

// hold the button while starting up to get here.
// each press: contrast + 10 (goes back to 0 after 250). no press for 5s -> save + exit
// the screen might be all boxes at first, just keep pressing until the text shows up
void contrastMode() {
  if (DEBUG) Serial.println("contrast mode");
  // wait for the button to be let go first
  while (digitalRead(BUTTON_PIN) == LOW) delay(10);
  delay(50);

  unsigned long lastAction = millis();
  bool changed = true;
  while (millis() - lastAction < SELECT_TIMEOUT) {
    if (changed) {
      lcd.setContrast(lcdContrast);
      delay(50);
      lcd.clear();
      lcd.setCursor(0, 0);
      lcd.print("CONTRAST: ");
      lcd.print(lcdContrast);
      lcd.setCursor(0, 1);
      lcd.print("press to change");
      if (DEBUG) {
        Serial.print("contrast: ");
        Serial.println(lcdContrast);
      }
      changed = false;
    }
    if (digitalRead(BUTTON_PIN) == LOW) {
      delay(DEBOUNCE);
      if (digitalRead(BUTTON_PIN) == LOW) {
        lcdContrast += CONTRAST_STEP;
        if (lcdContrast > 250) lcdContrast = 0;
        changed = true;
        lastAction = millis();
        while (digitalRead(BUTTON_PIN) == LOW) delay(10); // wait for release
      }
    }
  }
  saveContrast();
  if (DEBUG) Serial.println("contrast saved");
}

void saveSetting() {
  // update only writes if it changed, eeprom has limited writes
  EEPROM.update(0, EEPROM_CHECK);
  EEPROM.update(1, currentSetting);
}


// ---------------- off / sleep ----------------
// the button is on pin 11, which can wake the arduino from sleep with a
// "pin change interrupt". this function just has to exist, it doesn't do anything
ISR(PCINT0_vect) {}

// turns off the screen, backlight and led, then puts the arduino into deep sleep
// (uses almost no battery). pressing the button wakes it back up.
// note: the soil sensor and lcd are still connected to the battery so they use a
// tiny bit of power. to fully cut power use the hardware switch
void turnOff() {
  if (DEBUG) Serial.println("turning off...");

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Turning off...");
  lcd.setCursor(0, 1);
  lcd.print("press to wake");
  delay(1500);

  setColor(OFF);
  lcd.clear();
  lcd.setBacklight(0, 0, 0);
  lcd.noDisplay();

  // wait until the button is let go so it doesn't wake up right away
  while (digitalRead(BUTTON_PIN) == LOW) delay(10);
  delay(100);
  if (DEBUG) Serial.flush();

  // turn on the pin change interrupt for pin 11 (PB3 / PCINT3)
  PCIFR |= bit(PCIF0);    // clear any old flag
  PCMSK0 |= bit(PCINT3);
  PCICR |= bit(PCIE0);

  byte adcWas = ADCSRA;
  ADCSRA = 0;             // adc off while sleeping (saves power)

  set_sleep_mode(SLEEP_MODE_PWR_DOWN);
  sleep_enable();
  sleep_cpu();            // <- stops here until the button is pressed
  sleep_disable();

  // woke up
  PCICR &= ~bit(PCIE0);
  PCMSK0 &= ~bit(PCINT3);
  ADCSRA = adcWas;

  // wait for the button to be let go so this press doesn't count as a menu press
  delay(DEBOUNCE);
  while (digitalRead(BUTTON_PIN) == LOW) delay(10);
  delay(50);
  lastReading = HIGH;
  buttonState = HIGH;

  if (DEBUG) Serial.println("waking up");

  lcd.display();
  lcd.setBacklight(BACKLIGHT, BACKLIGHT, BACKLIGHT);
  lcd.setContrast(lcdContrast);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Plant Pot");
  lcd.setCursor(0, 1);
  lcd.print("waking up...");
  delay(1000);
  lcd.clear();
  lcdText[0][0] = '\0';
  lcdText[1][0] = '\0';

  // go back to the climate it was on before turning off
  selectIndex = currentSetting;
  firstSoilRead = true;     // fresh soil reading
  dhtWaiting = false;
  dhtTimer = millis() - DHT_TIME;
}


void setup() {
  if (DEBUG) {
    Serial.begin(9600);
    Serial.println();
    Serial.println("plant pot starting...");
  }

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
  // if SDA/SCL get stuck (loose wire, lcd not powered, short on a trace) the
  // arduino can freeze forever waiting. this makes it give up after 25ms instead
  Wire.setWireTimeout(25000, true);
  if (DEBUG) Serial.println("i2c started");

  lcd.begin(Wire);
  lcd.setBacklight(BACKLIGHT, BACKLIGHT, BACKLIGHT);
  loadContrast();
  // button held at startup -> adjust contrast
  if (digitalRead(BUTTON_PIN) == LOW) contrastMode();
  lcd.setContrast(lcdContrast);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("Plant Pot");
  lcd.setCursor(0, 1);
  lcd.print("starting...");
  if (DEBUG) Serial.println("lcd done");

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
      selectIndex = currentSetting;
    } else {
      // next option: climates 0..numSettings-1, then numSettings = TURN OFF, then back to 0
      selectIndex++;
      if (selectIndex > numSettings) selectIndex = 0;
      if (selectIndex < numSettings) {
        currentSetting = selectIndex;
        firstSoilRead = true;   // % depends on the climate, so redo it straight away
      }
    }
    lastPress = now;
    redrawNow = true;
  }

  // holding the button down for 3s -> turn off
  static unsigned long holdStart = 0;
  if (digitalRead(BUTTON_PIN) == LOW) {
    if (holdStart == 0) holdStart = now;
    if (now - holdStart >= LONG_PRESS) {
      holdStart = 0;
      selectMode = false;
      turnOff();            // sleeps here until the button is pressed again
      redrawNow = true;
      return;
    }
  } else {
    holdStart = 0;
  }

  // after 5s of no presses: either turn off, or go back to the normal screen
  if (selectMode && now - lastPress > SELECT_TIMEOUT) {
    selectMode = false;
    if (selectIndex == numSettings) {
      turnOff();            // sleeps here until the button is pressed again
    } else {
      saveSetting();
    }
    redrawNow = true;
    return;
  }

  updateLED(blinkOn);

  // every few seconds forget what's on the screen so both lines get rewritten.
  // if a noisy i2c write ever puts garbage on the lcd, this fixes it automatically
  static unsigned long lastFullRedraw = 0;
  if (now - lastFullRedraw >= LCD_FULL_REDRAW) {
    lastFullRedraw = now;
    lcdText[0][0] = '\0';
    lcdText[1][0] = '\0';
    redrawNow = true;
  }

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
      if (soilConnected) {
        Serial.print("soil raw: ");
        Serial.print(soilRaw);
        Serial.print("  soil %: ");
        Serial.print(soilPercent);
        Serial.print("  ");
        Serial.print(levelNames[moistureLevel()]);
      } else {
        Serial.print("SOIL SENSOR NOT CONNECTED");
      }
      Serial.print("  (pullup raw: ");
      Serial.print(soilPullupRaw);
      Serial.print(")");
      if (dhtGood) {
        Serial.print("  hum: ");
        Serial.print(humidity);
        Serial.print("  temp F: ");
        Serial.print(tempF());
        Serial.print(" (");
        Serial.print(tempNames[tempLevel()]);
        Serial.print(")");
      } else {
        Serial.print("  no dht data");
      }
      Serial.print("  setting: ");
      Serial.println(settings[currentSetting].name);
    }
  }
}
