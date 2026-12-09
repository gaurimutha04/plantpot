# plantpot

Code for our MSE 131 (Group 4) self-sensing plant pot. It runs on a LilyPad Arduino 328, and the wiring is printed into the pot with conductive filament.

## what it does
- reads soil moisture, humidity and temperature
- shows them on the 16x2 LCD:
  ```
  H:45%!T:78F+ARID
  SM:10% IDEAL
  ```
  (! after humidity = outside that plant's range. after temp: - = cool, + = warm, ! = too cold/too hot)
- LED color depends on soil moisture: red blinking = very dry, yellow = getting dry, green = ideal, blue = wet, purple blinking = overwatered
- press the button to change the climate setting (arid / semi-arid / subtropical / tropical). the first press opens the menu, the next presses cycle through, and after 5 sec it goes back to the normal screen
- all the plant numbers (soil, temp, humidity) are from Katelyn's "Agenda and Soil Stuff" doc

## wiring
- A4/A5 (SDA/SCL): DHT20 + SerLCD (both on i2c)
- A0: soil moisture sensor
- 10/9/8: RGB LED r/g/b
- 11: button (to GND)

## parts
- LilyPad Arduino 328 Main Board (DEV-13342)
- SparkFun 16x2 SerLCD RGB Qwiic (LCD-16397)
- DHT20 humidity/temp sensor (SEN-18364)
- SparkFun soil moisture sensor (SEN-13322)
- RGB LED common cathode (COM-00105)
- 2Ah LiPo (PRT-13855)

## how to upload
1. install "SparkFun SerLCD Arduino Library" in the library manager
2. open PlantPot/PlantPot.ino
3. board = LilyPad Arduino, processor = ATmega328P
4. upload with the 3.3V FTDI breakout (the 328 board doesn't have usb)

## calibrating
Open the serial monitor at 9600. Put the probe in dry air and write down the soil raw number for SOIL_DRY. Then put it in water and use that number for SOIL_WET. After that, fix the cutoffs in the settings table (they're just guesses right now).

## notes
- with Electrifi the traces come out to around 1-13 ohms (from R = ρL/A), so i2c should be fine. if the LCD acts up, lower I2C_SPEED to 50000
- green/blue LEDs are dim at 3.3V since they need ~3V, so use small resistors on G/B (~10-22 ohm) and ~100-150 ohm on red
- turn down BACKLIGHT and LED_BRIGHTNESS to save battery
