# Biscuit Cluster Display

An animated status display for an ESP32-S3 cluster centerpiece. It drives a
Waveshare 1.69-inch ST7789V2 LCD in landscape orientation, renders the spinning
Biscuit logo, and shows a filtered battery-voltage and charge estimate.

The included configuration matches the tested build:

- ESP32-S3 N16R8 development board (16 MB flash, 8 MB octal PSRAM)
- Waveshare 1.69-inch ST7789V2, 240 × 280
- 1S lithium pack (3.7 V nominal, 6300 mAh, 4.2 V when full)
- 200 kΩ / 100 kΩ battery-sense divider feeding GPIO 5
- PlatformIO with Arduino-ESP32 and TFT_eSPI

![Biscuit logo](assets/biscuit-logo-turntable.gif)

## Bill of materials

| Item | Specification | Source |
|---|---|---|
| LCD | 1.69-inch ST7789V2, 240 × 280, **3.3 V** | [Exact screen used](https://amzn.to/4zGLMt1) |
| Controller | ESP32-S3 N16R8 development board | Choose a compatible 16 MB flash / 8 MB PSRAM board |
| Battery divider | Two resistors sized for the selected pack | See the battery-divider section below |
| Power converter | Regulated 5 V buck converter, when the battery exceeds 5 V | Size it for the ESP32 and attached hardware |
| Optional filter | 100 nF ceramic capacitor | GPIO 5 to GND for additional ADC filtering |

## Important electrical safety

This particular LCD is a **3.3 V device**. Never connect its VCC pin to 5 V.
Never connect a battery pack above 5 V directly to the ESP32-S3, and never
connect a source above 3.3 V to the LCD.

- Feed a higher-voltage battery into a suitable regulated **5 V buck
  converter**.
- Feed the regulated 5 V output only to the ESP32's **5V/VBUS** input.
- Power LCD VCC from the ESP32's regulated **3V3** pin. If using a separate
  3.3 V regulator, connect its ground to the ESP32 ground.
- Join the battery, converter, ESP32, and LCD grounds.
- Battery voltage is measured separately through a resistor divider.
- GPIO 5 must remain below 3.3 V; this project targets 2.8 V or less at the
  maximum possible charging voltage.
- Avoid powering the 5 V rail externally while USB is connected unless your
  board explicitly supports that arrangement without back-feeding USB.

## LCD wiring

Turn power off while wiring.

| LCD pin | ESP32-S3 connection | Notes |
|---|---:|---|
| VCC | 3V3 | This LCD version is 3.3 V only—do not use 5 V |
| GND | GND | Common ground |
| DIN | GPIO 11 | SPI MOSI |
| CLK | GPIO 12 | SPI clock |
| CS | GPIO 10 | Chip select |
| DC | GPIO 9 | Data/command |
| RST | 3V3 | Tested stable configuration; not GPIO-controlled |
| BL | GPIO 4 | Backlight enable |

The firmware deliberately defines `TFT_RST=-1` because LCD RST is tied to
3.3 V. The display receives a software reset during initialization.

## Battery-sense divider

Wire the divider to the **unregulated battery voltage**, before the 5 V buck:

```text
Battery + ---- R_TOP ----+---- GPIO 5
                         |
                      R_BOTTOM
                         |
Battery - / GND ----------+---- ESP32 GND
```

The ADC voltage is:

```text
Vadc = Vbattery × R_BOTTOM / (R_TOP + R_BOTTOM)
```

### Tested 1S configuration (3.7 V pack)

`R_TOP` = 200 kΩ, `R_BOTTOM` = 100 kΩ. A 3.0 – 4.2 V pack then puts about
1.0 – 1.4 V on GPIO 5. The firmware picks the ADC range automatically from
`BATTERY_SERIES_CELLS` and the divider (6 dB here), and converts voltage to
charge with a per-cell lithium discharge table in
[`include/user_config.h`](include/user_config.h).

### Other packs

- **2S (8.4 V full):** same divider, set `BATTERY_SERIES_CELLS = 2`.
- **3S (12.6 V full):** `R_TOP = 100 kΩ`, `R_BOTTOM = 22 kΩ`,
  `BATTERY_CALIBRATION = 1.0f`, `BATTERY_SERIES_CELLS = 3`.

Measure the completed divider before connecting GPIO 5, and recalculate it
if the battery system can exceed the voltage you designed for.

## Calibration

No rebuild is needed. With the battery connected:

1. Measure the pack voltage with a multimeter.
2. Open the board's UART serial port at 115200 baud.
3. Send `cal 3.87` (the voltage you measured). The trim is saved in flash.

`status` prints the current reading and `cal reset` clears the trim. A status
line is also printed every 5 seconds.

The firmware takes one conversion every half second (faster sampling loads
the high-resistance divider and reads low), drops the highest and lowest of
every four, smooths the result, and shows 0.01 V steps. `diag` prints
wiring diagnostics. The
percentage only changes after a full point of movement. Every few seconds it
also checks that a pack is really attached; with the sense wire loose the
screen shows NOT CONNECTED instead of a made-up level.

The percentage is estimated from voltage, so it reads a little low while the
cluster is drawing heavy current and a little high while charging.

## Build and upload

1. Install [Visual Studio Code](https://code.visualstudio.com/) and the
   [PlatformIO extension](https://platformio.org/install/ide?install=vscode).
2. Clone or download this repository.
3. Open the repository folder in PlatformIO.
4. Review `include/user_config.h` before applying power.
5. Connect the ESP32-S3 by USB.
6. Select **PlatformIO: Upload**.

The included `platformio.ini` targets a generic ESP32-S3 N16R8 and uses the
tested 20 MHz LCD bus. If your board has different flash or PSRAM, update the
PlatformIO board settings before uploading.

## Custom logo

Replace `assets/biscuit-logo-turntable.gif`, then regenerate the embedded
frames:

```text
python tools/generate_logo.py
```

The script requires Pillow (`python -m pip install pillow`). It produces
`src/logo_frames.h`; no SD card or filesystem is required at runtime.

## Project layout

```text
assets/                 Source animation
include/user_config.h   User-editable battery and display settings
src/main.cpp            Display and battery-monitor firmware
src/logo_frames.h       Generated embedded animation frames
tools/generate_logo.py  GIF-to-XBitmap conversion tool
platformio.ini          Reproducible build configuration
```

## License

Software and included project files are released under the [MIT License](LICENSE).
