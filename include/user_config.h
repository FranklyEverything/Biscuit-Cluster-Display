#pragma once

// ---------- Display wiring ----------
// Waveshare 1.69" ST7789V2, 240 x 280 pixels.
constexpr int PIN_LCD_BACKLIGHT = 4;
constexpr int DISPLAY_ROTATION = 1;  // Horizontal: 280 x 240.

// ---------- Battery monitor ----------
// GPIO 5 must NEVER receive more than 3.3 V. Aim for <= 2.8 V at the
// highest possible battery/charging voltage.
constexpr int PIN_BATTERY_ADC = 5;

// Number of lithium cells in SERIES (parallel cells do not count).
// A "3.7 V" pack is 1, a "7.4 V" pack is 2, an "11.1 V" pack is 3.
constexpr int BATTERY_SERIES_CELLS = 1;
constexpr const char* BATTERY_LABEL = "3.7V 6300mAh";

// Divider resistors. Enter the actual measured values; only the ratio
// matters. This unit: R_TOP is twice R_BOTTOM (200k / 100k), which puts a
// 1S pack at about 1.0 - 1.4 V on GPIO 5 - the most linear part of the ADC.
constexpr float BATTERY_R_TOP_OHMS = 200000.0f;
constexpr float BATTERY_R_BOTTOM_OHMS = 100000.0f;

// Divider correction measured on this unit with a multimeter:
// 8.30 V at the pack gave 2.70 V at GPIO 5 (true ratio 3.074, not 3.000).
// This is a property of the resistors, so it stays valid for any pack.
constexpr float BATTERY_CALIBRATION = 8.30f / (2.70f * 3.0f);

// Final trim is done at runtime and stored in flash - no rebuild needed.
// Open the USB serial port at 115200 and send, with the battery connected:
//   cal 3.87      <- the pack voltage your multimeter shows right now
//   cal reset     <- forget the stored trim
//   status        <- print the current reading

// Voltage of ONE cell versus remaining charge, under light load.
// 0 % is set at 3.30 V: below that a lithium cell has almost nothing left
// and boost converters start to struggle. Must be in ascending order.
struct BatteryCurvePoint {
  float cellVolts;
  float percent;
};
constexpr BatteryCurvePoint BATTERY_CURVE[] = {
    {3.30f, 0},  {3.45f, 3},  {3.55f, 6},  {3.62f, 10}, {3.68f, 15},
    {3.71f, 20}, {3.74f, 25}, {3.76f, 30}, {3.78f, 35}, {3.79f, 40},
    {3.81f, 45}, {3.83f, 50}, {3.85f, 55}, {3.87f, 60}, {3.91f, 65},
    {3.95f, 70}, {3.98f, 75}, {4.02f, 80}, {4.06f, 85}, {4.10f, 90},
    {4.14f, 95}, {4.18f, 100}};

// For a 2S pack (7.4 V nominal, 8.4 V full) set BATTERY_SERIES_CELLS = 2;
// the same 200k/100k divider works. For 3S (12.6 V full) set it to 3 and
// use R_TOP = 100k, R_BOTTOM = 22k, BATTERY_CALIBRATION = 1.0f.
// A 100 nF capacitor from GPIO 5 to GND near the ESP32 reduces ADC noise.
