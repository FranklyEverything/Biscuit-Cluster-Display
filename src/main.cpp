#include <Arduino.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <algorithm>
#include "logo_frames.h"
#include "user_config.h"

namespace {
constexpr uint8_t BACKLIGHT_PIN = PIN_LCD_BACKLIGHT;
constexpr uint8_t LCD_CS_PIN = 10;
constexpr uint8_t LCD_DC_PIN = 9;
constexpr uint8_t LCD_MOSI_PIN = 11;
constexpr uint8_t LCD_SCLK_PIN = 12;
constexpr bool LCD_DIAGNOSTIC = false;
constexpr bool STATIC_STABILITY_TEST = false;

constexpr int8_t BATTERY_ADC_PIN = PIN_BATTERY_ADC;
constexpr float BATTERY_DIVIDER_RATIO =
    ((BATTERY_R_TOP_OHMS + BATTERY_R_BOTTOM_OHMS) /
     BATTERY_R_BOTTOM_OHMS) * BATTERY_CALIBRATION;

constexpr uint16_t COLOR_BG = TFT_BLACK;
constexpr uint16_t COLOR_LOGO = TFT_WHITE;
constexpr uint16_t COLOR_ACCENT = 0xFD20;
constexpr uint16_t COLOR_DIM = 0x7BEF;
constexpr uint16_t COLOR_PANEL = 0x0841;
constexpr uint16_t COLOR_GREEN = 0x07E0;
constexpr uint16_t COLOR_RED = 0xF800;

TFT_eSPI tft;
TFT_eSprite logoSprite(&tft);
uint8_t currentFrame = 0;
uint32_t nextFrameAt = 0;
uint32_t nextPowerRefreshAt = 0;

// ---------- Battery measurement ----------
constexpr uint8_t CURVE_POINTS = sizeof(BATTERY_CURVE) / sizeof(BATTERY_CURVE[0]);

// Highest voltage GPIO 5 can see, used to pick the ADC range with the
// finest resolution that still covers a fully charged pack with margin.
constexpr float BATTERY_MAX_ADC_VOLTS =
    BATTERY_SERIES_CELLS * 4.30f / BATTERY_DIVIDER_RATIO;
constexpr adc_attenuation_t BATTERY_ADC_ATTENUATION =
    BATTERY_MAX_ADC_VOLTS <= 0.90f ? ADC_0db :
    BATTERY_MAX_ADC_VOLTS <= 1.20f ? ADC_2_5db :
    BATTERY_MAX_ADC_VOLTS <= 1.70f ? ADC_6db : ADC_11db;

Preferences prefs;
float userTrim = 1.0f;        // Runtime calibration, stored in flash.
float filteredAdcMv = -1.0f;  // Smoothed voltage at GPIO 5.
bool batteryPresent = false;
float lastPushHighMv = 0.0f;  // Presence-test readings, for "status".
float lastPushLowMv = 0.0f;
uint32_t nextSampleAt = 0;
uint32_t nextPresenceCheckAt = 0;
uint32_t nextReportAt = 0;

float batteryVolts() {
  return filteredAdcMv / 1000.0f * BATTERY_DIVIDER_RATIO * userTrim;
}

float batteryPercentFromVoltage(float packVolts) {
  const float cell = packVolts / BATTERY_SERIES_CELLS;
  if (cell <= BATTERY_CURVE[0].cellVolts) return 0.0f;
  for (uint8_t i = 1; i < CURVE_POINTS; ++i) {
    const BatteryCurvePoint& lo = BATTERY_CURVE[i - 1];
    const BatteryCurvePoint& hi = BATTERY_CURVE[i];
    if (cell <= hi.cellVolts) {
      return lo.percent + (cell - lo.cellVolts) /
                              (hi.cellVolts - lo.cellVolts) *
                              (hi.percent - lo.percent);
    }
  }
  return 100.0f;
}

// One noise-rejected reading of GPIO 5 in millivolts: 64 conversions,
// sorted, with the lowest and highest quarter thrown away.
// With spreadMv, the conversions are stretched over a full mains cycle and
// the spread of the readings (ignoring the extreme eighths) is reported.
float sampleAdcMillivolts(float* spreadMv = nullptr) {
  constexpr uint8_t samples = 64;
  uint16_t mv[samples];
  for (uint8_t i = 0; i < samples; ++i) {
    mv[i] = analogReadMilliVolts(BATTERY_ADC_PIN);
    if (spreadMv) delayMicroseconds(300);
  }
  std::sort(mv, mv + samples);
  if (spreadMv) *spreadMv = mv[samples - samples / 8] - mv[samples / 8];
  uint32_t sum = 0;
  for (uint8_t i = samples / 4; i < samples - samples / 4; ++i) sum += mv[i];
  return static_cast<float>(sum) / (samples / 2);
}

// Tells a real pack from an unconnected sense wire. A floating ADC pin
// drifts around 1 V and would otherwise look like a plausible battery.
// The pin is pushed to ground and then to 3.3 V for a millisecond each.
// A pack behind the divider pulls it straight back to the same voltage
// both times; a floating wire stays wherever it was pushed. The divider
// resistors limit the current to a few microamps, so this is harmless.
float readAfterPush(uint8_t level, float* spreadMv) {
  pinMode(BATTERY_ADC_PIN, OUTPUT);
  digitalWrite(BATTERY_ADC_PIN, level);
  delay(1);
  adcAttachPin(BATTERY_ADC_PIN);
  analogSetPinAttenuation(BATTERY_ADC_PIN, BATTERY_ADC_ATTENUATION);
  delay(40);  // Recovery time, enough even with a 100 nF filter capacitor.
  return sampleAdcMillivolts(spreadMv);
}

// A loose wire also picks up mains hum and can agree with itself by luck,
// so the reading must additionally be steady over a mains cycle, and the
// answer only changes after two checks in a row say the same thing.
void checkBatteryPresent() {
  float spreadHigh = 0.0f;
  float spreadLow = 0.0f;
  const float afterHigh = readAfterPush(HIGH, &spreadHigh);
  const float afterLow = readAfterPush(LOW, &spreadLow);
  lastPushHighMv = afterHigh;
  lastPushLowMv = afterLow;
  const float cellVolts = afterLow / 1000.0f * BATTERY_DIVIDER_RATIO /
                          BATTERY_SERIES_CELLS;
  const float tolerance = afterLow * 0.03f;
  const bool looksPresent = cellVolts > 2.0f &&
                            fabsf(afterHigh - afterLow) < tolerance &&
                            spreadHigh < tolerance && spreadLow < tolerance;
  static uint8_t agree = 0;
  if (looksPresent == batteryPresent) {
    agree = 0;
  } else if (++agree >= 2) {
    batteryPresent = looksPresent;
    agree = 0;
    filteredAdcMv = -1.0f;  // Start the smoothing fresh.
  }
}

// Normal measuring is deliberately gentle: one conversion every 500 ms.
// The divider is a high-resistance source and each conversion takes a
// little charge from the pin, which needs about half a second to recover.
// Measured on this unit: rapid bursts read 17 mV (0.05 V of pack) low.
// Every 4 conversions (2 s) the window is reduced to one clean value.
constexpr uint8_t WINDOW_SAMPLES = 4;
constexpr uint32_t SAMPLE_INTERVAL_MS = 500;
uint16_t windowMv[WINDOW_SAMPLES];
uint8_t windowCount = 0;
uint32_t settleUntil = 0;  // No sampling until the pin has recovered.

void restartWindow(uint32_t settleMs) {
  windowCount = 0;
  settleUntil = millis() + settleMs;
  nextSampleAt = settleUntil;
}

// Adds one conversion; returns true when a full window was processed.
bool sampleBatteryGently() {
  windowMv[windowCount++] = analogReadMilliVolts(BATTERY_ADC_PIN);
  if (windowCount < WINDOW_SAMPLES) return false;
  windowCount = 0;
  std::sort(windowMv, windowMv + WINDOW_SAMPLES);
  uint32_t sum = 0;
  for (uint8_t i = WINDOW_SAMPLES / 4; i < WINDOW_SAMPLES * 3 / 4; ++i) {
    sum += windowMv[i];
  }
  const float mv = static_cast<float>(sum) / (WINDOW_SAMPLES / 2);
  const float spread = windowMv[WINDOW_SAMPLES - 1] - windowMv[0];

  if (batteryPresent) {
    // A pack that is really there is steady and above 2 V per cell. If the
    // reading stops looking like that, run the active test to confirm.
    const float cellVolts = mv / 1000.0f * BATTERY_DIVIDER_RATIO /
                            BATTERY_SERIES_CELLS;
    if (cellVolts < 2.0f || spread > mv * 0.03f) {
      checkBatteryPresent();
      restartWindow(700);
      return true;
    }
  }

  // A jump of more than ~0.1 V per cell is a real event (charger attached,
  // heavy load switched), so follow it at once instead of creeping to it.
  const float jumpMv = 100.0f * BATTERY_SERIES_CELLS / BATTERY_DIVIDER_RATIO;
  if (filteredAdcMv < 0.0f || fabsf(mv - filteredAdcMv) > jumpMv) {
    filteredAdcMv = mv;
  } else {
    filteredAdcMv += (mv - filteredAdcMv) * 0.3f;
  }
  return true;
}

// Blocking version for start-up and calibration: one fresh, settled window.
void measureBatteryNow() {
  filteredAdcMv = -1.0f;
  windowCount = 0;
  delay(700);
  while (!sampleBatteryGently()) delay(SAMPLE_INTERVAL_MS);
  restartWindow(0);
}

void printBatteryStatus() {
  const float volts = batteryVolts();
  if (!batteryPresent) {
    Serial.printf("BAT not detected (gpio5 settles at %.0f / %.0f mV)\n",
                  lastPushLowMv, lastPushHighMv);
    return;
  }
  Serial.printf("BAT gpio5=%.0f mV  pack=%.3f V  %.1f %%  trim=%.4f\n",
                filteredAdcMv, volts, batteryPercentFromVoltage(volts),
                userTrim);
}

// Wiring troubleshooting: shows the undisturbed pin voltage and how fast it
// recovers after being pushed low and high.
void runDiagnostics() {
  delay(1000);
  for (uint8_t i = 0; i < 5; ++i) {
    float spread = 0.0f;
    const float mv = sampleAdcMillivolts(&spread);
    Serial.printf("DIAG rest %.0f mV (spread %.0f)\n", mv, spread);
    delay(200);
  }
  static constexpr uint16_t spacings[] = {100, 20, 5, 1};
  for (uint16_t spacing : spacings) {
    delay(1500);
    uint32_t sum = 0;
    for (uint8_t i = 0; i < 32; ++i) {
      sum += analogReadMilliVolts(BATTERY_ADC_PIN);
      delay(spacing);
    }
    Serial.printf("DIAG one reading every %u ms: %.1f mV\n", spacing,
                  sum / 32.0f);
  }
  for (uint8_t level = 0; level < 2; ++level) {
    pinMode(BATTERY_ADC_PIN, OUTPUT);
    digitalWrite(BATTERY_ADC_PIN, level);
    delay(1);
    adcAttachPin(BATTERY_ADC_PIN);
    analogSetPinAttenuation(BATTERY_ADC_PIN, BATTERY_ADC_ATTENUATION);
    const uint32_t start = millis();
    static constexpr uint16_t marks[] = {2, 5, 10, 20, 40, 80, 160, 320,
                                         640, 1280, 2500};
    Serial.printf("DIAG after push %s:", level ? "high" : "low");
    for (uint16_t mark : marks) {
      while (millis() - start < mark) delay(1);
      Serial.printf(" %ums=%lu", mark,
                    static_cast<unsigned long>(
                        analogReadMilliVolts(BATTERY_ADC_PIN)));
    }
    Serial.println();
  }
  restartWindow(700);
}

void handleSerialCommand(String line) {
  line.trim();
  line.toLowerCase();
  if (line == "status") {
    printBatteryStatus();
  } else if (line == "diag") {
    runDiagnostics();
  } else if (line == "cal reset") {
    userTrim = 1.0f;
    prefs.remove("trim");
    Serial.println("Calibration trim cleared");
    printBatteryStatus();
  } else if (line.startsWith("cal ")) {
    const float actual = line.substring(4).toFloat();
    if (!batteryPresent) {
      Serial.println("Rejected: no battery detected on GPIO 5");
      return;
    }
    measureBatteryNow();
    if (!batteryPresent || filteredAdcMv < 0.0f) {
      Serial.println("Rejected: battery reading is not steady");
      return;
    }
    const float untrimmed = filteredAdcMv / 1000.0f * BATTERY_DIVIDER_RATIO;
    const float trim = untrimmed > 0.1f ? actual / untrimmed : 0.0f;
    if (trim < 0.85f || trim > 1.15f) {
      Serial.printf("Rejected: %.3f V is too far from the %.3f V measured. "
                    "Check the wiring and the value.\n", actual, untrimmed);
      return;
    }
    userTrim = trim;
    prefs.putFloat("trim", userTrim);
    Serial.println("Calibration saved");
    printBatteryStatus();
  } else if (line.length() > 0) {
    Serial.println("Commands: status | diag | cal <measured volts> | cal reset");
  }
}

void pollSerial() {
  static String line;
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\n' || c == '\r') {
      handleSerialCommand(line);
      line = "";
    } else if (line.length() < 32) {
      line += c;
    }
  }
}

void drawHeader() {
  tft.fillRect(0, 0, 280, 38, COLOR_BG);
  tft.fillRoundRect(10, 6, 260, 27, 8, COLOR_PANEL);
  tft.drawRoundRect(10, 6, 260, 27, 8, COLOR_ACCENT);
  tft.setTextDatum(TC_DATUM);
  tft.setTextFont(2);
  tft.setTextColor(TFT_WHITE, COLOR_PANEL);
  tft.drawString("BISCUIT  CLUSTER", 140, 10);
}

void drawPowerStatus() {
  constexpr int16_t x = 174;
  constexpr int16_t y = 42;
  tft.fillRoundRect(x, y, 96, 188, 10, COLOR_PANEL);
  tft.drawRoundRect(x, y, 96, 188, 10, COLOR_DIM);
  tft.setTextDatum(MC_DATUM);
  tft.setTextFont(2);

  if constexpr (BATTERY_ADC_PIN >= 0) {
    const float volts = batteryVolts();
    // The percentage comes from the unrounded voltage; it only moves once
    // the reading is a full point away, so it cannot flicker between two.
    const float measuredPercent = batteryPercentFromVoltage(volts);
    static int percent = -1;
    if (percent < 0 || fabsf(measuredPercent - percent) >= 1.0f) {
      percent = static_cast<int>(lroundf(measuredPercent));
    }
    const uint16_t levelColor = percent <= 15 ? COLOR_RED :
                                (percent <= 35 ? COLOR_ACCENT : COLOR_GREEN);

    tft.setTextColor(TFT_WHITE, COLOR_PANEL);
    tft.drawString("BATTERY", x + 48, y + 18);
    if (!batteryPresent) {
      percent = -1;
      tft.drawRoundRect(x + 16, y + 65, 62, 28, 5, COLOR_DIM);
      tft.fillRect(x + 78, y + 73, 4, 12, COLOR_DIM);
      tft.setTextColor(COLOR_ACCENT, COLOR_PANEL);
      tft.drawString("NOT", x + 48, y + 112);
      tft.drawString("CONNECTED", x + 48, y + 132);
      return;
    }
    tft.setTextColor(COLOR_DIM, COLOR_PANEL);
    tft.drawString(String(volts, 2) + " V", x + 48, y + 43);

    tft.drawRoundRect(x + 16, y + 65, 62, 28, 5, COLOR_DIM);
    tft.fillRect(x + 78, y + 73, 4, 12, COLOR_DIM);
    const int16_t fillWidth = map(percent, 0, 100, 0, 54);
    if (fillWidth > 0) {
      tft.fillRoundRect(x + 20, y + 69, fillWidth, 20, 3, levelColor);
    }
    tft.setTextColor(TFT_WHITE, COLOR_PANEL);
    tft.setTextFont(4);
    tft.drawString(String(percent) + "%", x + 48, y + 122);
    tft.setTextFont(2);
    tft.setTextColor(COLOR_DIM, COLOR_PANEL);
    tft.drawString(BATTERY_LABEL, x + 48, y + 158);
  } else {
    tft.setTextColor(COLOR_ACCENT, COLOR_PANEL);
    tft.drawString("POWER ON", x + 48, y + 94);
  }
}

void drawAnimationFrame() {
  constexpr int16_t x = 12;
  constexpr int16_t y = 52;
  const uint8_t* frame = reinterpret_cast<const uint8_t*>(
      pgm_read_ptr(&LOGO_FRAMES[currentFrame]));
  logoSprite.fillSprite(COLOR_BG);
  logoSprite.drawXBitmap(0, 0, frame, LOGO_WIDTH, LOGO_HEIGHT,
                         COLOR_LOGO, COLOR_BG);
  logoSprite.pushSprite(x, y);
  currentFrame = (currentFrame + 1) % LOGO_FRAME_COUNT;
}
}  // namespace

void setup() {
  Serial.begin(115200);

  // Keep the panel quiet and dark until its 3.3 V supply and the ESP32-S3 GPIO
  // rails have settled. This module was intermittently missing
  // initialization when both devices started at the same instant.
  pinMode(BACKLIGHT_PIN, OUTPUT);
  digitalWrite(BACKLIGHT_PIN, LOW);
  pinMode(LCD_CS_PIN, OUTPUT);
  pinMode(LCD_DC_PIN, OUTPUT);
  pinMode(LCD_MOSI_PIN, OUTPUT);
  pinMode(LCD_SCLK_PIN, OUTPUT);
  digitalWrite(LCD_CS_PIN, HIGH);
  digitalWrite(LCD_DC_PIN, HIGH);
  digitalWrite(LCD_MOSI_PIN, LOW);
  digitalWrite(LCD_SCLK_PIN, LOW);
  delay(1000);

  analogReadResolution(12);
  if constexpr (BATTERY_ADC_PIN >= 0) {
    analogSetPinAttenuation(BATTERY_ADC_PIN, BATTERY_ADC_ATTENUATION);
    prefs.begin("battery", false);
    userTrim = prefs.isKey("trim") ? prefs.getFloat("trim", 1.0f) : 1.0f;
    if (userTrim < 0.85f || userTrim > 1.15f) userTrim = 1.0f;
    checkBatteryPresent();
    checkBatteryPresent();
    measureBatteryNow();
  }

  tft.init();
  tft.setRotation(DISPLAY_ROTATION);
  tft.fillScreen(COLOR_BG);
  tft.setTextWrap(false);

  if constexpr (LCD_DIAGNOSTIC) {
    tft.fillScreen(TFT_RED);
    tft.setTextDatum(MC_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(TFT_WHITE, TFT_RED);
    tft.drawString("LCD TEST", 120, 140);
    digitalWrite(BACKLIGHT_PIN, HIGH);
    Serial.println("LCD diagnostic started");
    return;
  }

  logoSprite.setColorDepth(16);
  if (!logoSprite.createSprite(LOGO_WIDTH, LOGO_HEIGHT)) {
    Serial.println("ERROR: logo sprite allocation failed");
  }

  drawHeader();
  drawPowerStatus();
  drawAnimationFrame();
  delay(100);
  digitalWrite(BACKLIGHT_PIN, HIGH);

  Serial.println("Biscuit Cluster Display ready");
  Serial.printf("Logo frames: %u, display: %dx%d\n", LOGO_FRAME_COUNT, tft.width(), tft.height());
  Serial.printf("PSRAM: %u bytes\n", ESP.getPsramSize());
}

void loop() {
  if constexpr (LCD_DIAGNOSTIC) {
    static uint8_t testColor = 0;
    static uint32_t nextColorAt = 0;
    const uint32_t now = millis();
    if (static_cast<int32_t>(now - nextColorAt) >= 0) {
      nextColorAt = now + 2000;
      static constexpr uint16_t colors[] = {
          TFT_RED, TFT_GREEN, TFT_BLUE, TFT_WHITE};
      static const char* labels[] = {"RED", "GREEN", "BLUE", "WHITE"};
      const uint16_t color = colors[testColor];
      tft.fillScreen(color);
      tft.setTextDatum(MC_DATUM);
      tft.setTextFont(4);
      tft.setTextColor(testColor == 3 ? TFT_BLACK : TFT_WHITE, color);
      tft.drawString(labels[testColor], 120, 140);
      testColor = (testColor + 1) & 3;
    }
    delay(1);
    return;
  }

  if constexpr (STATIC_STABILITY_TEST) {
    digitalWrite(BACKLIGHT_PIN, HIGH);
    delay(10);
    return;
  }

  const uint32_t now = millis();
  if (static_cast<int32_t>(now - nextFrameAt) >= 0) {
    nextFrameAt = now + LOGO_FRAME_MS;
    drawAnimationFrame();
  }
  if constexpr (BATTERY_ADC_PIN >= 0) {
    if (!batteryPresent &&
        static_cast<int32_t>(now - nextPresenceCheckAt) >= 0) {
      nextPresenceCheckAt = now + 1500;
      checkBatteryPresent();
      restartWindow(700);
    }
    if (static_cast<int32_t>(now - nextSampleAt) >= 0) {
      nextSampleAt = now + SAMPLE_INTERVAL_MS;
      sampleBatteryGently();
    }
    if (static_cast<int32_t>(now - nextReportAt) >= 0) {
      nextReportAt = now + 5000;
      printBatteryStatus();
    }
    pollSerial();
  }
  if (static_cast<int32_t>(now - nextPowerRefreshAt) >= 0) {
    nextPowerRefreshAt = now + 2000;
    drawPowerStatus();
  }
  delay(1);
}
