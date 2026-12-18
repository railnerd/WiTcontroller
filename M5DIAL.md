# M5Stack Dial v1.1 Port (`TARGET_M5DIAL`)

This document describes the port of **WiTcontroller** to the **M5Stack Dial v1.1** (`m5dial-port` branch), detailing the minimal changes made to the core WiTcontroller files and the M5Dial-specific hardware/UI layer.

---

## 1. Overview & Architecture

The M5Stack Dial v1.1 uses an **ESP32-S3FN8** (M5Stamp-S3A, 8 MB embedded flash) with:
- **240×240 round GC9A01 TFT**
- **FT3267 capacitive touch** (interrupt on `GPIO_NUM_14`)
- **16-detent rotary encoder** (`GPIO 40/41`, 4 counts per detent)
- **Bezel push button** (`GPIO 42` / `M5Dial.BtnA`)
- **Built-in piezo buzzer** (`M5Dial.Speaker`)

### Isolation Strategy
To keep merges from `upstream/main` (`flash62au/WiTcontroller`) clean and preserve standard `lolin32_lite` builds:
- All M5Dial hardware initialization, input handling, and circular TFT rendering live in **[m5dial_hal.h](m5dial_hal.h)** and **[m5dial_ui.cpp](m5dial_ui.cpp)**, both guarded by `#ifdef TARGET_M5DIAL`.
- Core files (**[WiTcontroller.ino](WiTcontroller.ino)**, **[WiTcontroller.h](WiTcontroller.h)**, **[static.h](static.h)**) only contain minimal `#ifdef TARGET_M5DIAL` / `#ifndef TARGET_M5DIAL` hooks and Wi-Fi/NVS auto-connect improvements.

---

## 2. File Summary

| File | Status | Purpose |
| --- | --- | --- |
| `m5dial_hal.h` | Added | HAL interface between `WiTcontroller.ino` and `m5dial_ui.cpp` |
| `m5dial_ui.cpp` | Added | Complete M5Dial UI, touch/encoder/bezel input, audio, and sleep/dimming |
| `WiTcontroller.ino` | Modified | `#ifdef TARGET_M5DIAL` lifecycle/display hooks + Wi-Fi/NVS auto-connect |
| `WiTcontroller.h` | Modified | `#ifndef TARGET_M5DIAL` guards on `readEncoderISR()` and `keypadEvent()` |
| `static.h` | Modified | `#ifndef TARGET_M5DIAL` hardware guards + M5Dial default config overrides |
| `platformio.ini` | Modified | Added `[env:m5dial]` build environment |
| `.gitignore` | Modified | Added `resume` |

---

## 3. Changes to Core WiTcontroller Files

### `WiTcontroller.ino`
1. **Library Includes & HAL Include**
   - Wrapped `<Keypad.h>`, `<U8g2lib.h>`, and `<AiEsp32RotaryEncoder.h>` in `#ifndef TARGET_M5DIAL`.
   - Added `#include "m5dial_hal.h"` under `#ifdef TARGET_M5DIAL`.

2. **Lifecycle & Input Hooks**
   - `setup()`: Calls `m5dial_init()` instead of `u8g2.begin()`, `rotaryEncoder.begin()`, and `esp_sleep_enable_ext0_wakeup(GPIO_NUM_13, 0)`.
   - `loop()`: Skips `keypad.getKey()` under `#ifndef TARGET_M5DIAL`.
   - `rotary_loop()`: Dispatches to `m5dial_loop()` under `#ifdef TARGET_M5DIAL` instead of `rotaryEncoder.encoderChanged()`.
   - `deepSleepStart()`: Calls `m5dial_deep_sleep()` under `#ifdef TARGET_M5DIAL` instead of `u8g2.setPowerSave(1); esp_deep_sleep_start();`.
   - `keypadEvent()`: Guarded with `#ifndef TARGET_M5DIAL`.

3. **Display Redirects**
   - `writeOledSpeed()`: Redirects to `m5dial_render_speed(...)` under `#ifdef TARGET_M5DIAL`.
   - `writeOledArray()`: Redirects to `m5dial_render_array(...)` under `#ifdef TARGET_M5DIAL`.
   - Guarded `u8g2`-specific helpers and calls with `#ifndef TARGET_M5DIAL`: `writeOledSpeedStepMultiplier()`, `writeOledGuestMode()`, `writeOledBattery()`, `writeOledFunctions()`, and the `u8g2.sendBuffer()` call in `connectWitServer()`.

4. **Wi-Fi & NVS Auto-Connect Improvements**
   - Added `autoConnectAttempted` to prevent infinite auto-connect retry loops when a network fails.
   - Updated `browseSsids()` to run a two-pass match on first scan:
     - **Pass 1:** Checks networks defined in `config_network.h` (`ssids[]`) in priority order.
     - **Pass 2:** Checks NVS-saved networks (`retrieveSavedPasswordForSsid()`), preferring the strongest RSSI.
   - Improved NVS credential lookup (`retrieveSavedPasswordForSsid()`) to check both `lastSsid`/`lastPwd` and truncated 15-character `ssid_*` keys, and fixed an upstream dangling `.c_str()` pointer bug.
   - In `connectSsid()`, on failure under `#ifdef TARGET_M5DIAL`, sets `autoConnectAttempted = true` and `ssidSelectionSource = SSID_CONNECTION_SOURCE_BROWSE` so it falls back cleanly to the Wi-Fi scan-and-select screen.
   - In `browseWitServers()` / `connectWitServer()`, supports auto-selecting the WiThrottle server when `autoConnectToFirstWiThrottleServer` is enabled.

### `WiTcontroller.h`
- Wrapped `void IRAM_ATTR readEncoderISR(void);` and `void keypadEvent(KeypadEvent);` in `#ifndef TARGET_M5DIAL`.

### `static.h`
- **Hardware Guards (`#ifndef TARGET_M5DIAL`):**
  - Skips physical `Keypad` matrix instantiation (`keys`, `pin_rows`, `pin_column`, `keypad`).
  - Skips `U8G2` OLED header includes and display object instantiation.
- **M5Dial Default Overrides (`#ifdef TARGET_M5DIAL`):**
  - `ENCODER_ROTATION_CLOCKWISE_IS_INCREASE_SPEED` → `true`
  - `AUTO_CONNECT_TO_FIRST_DEFINED_SERVER` → `true`
  - `AUTO_CONNECT_TO_FIRST_WITHROTTLE_SERVER` → `true`
  - `HASH_SHOWS_FUNCTIONS_INSTEAD_OF_KEY_DEFS` → `true`

### `platformio.ini`
- Added `[env:m5dial]`:
  - `platform = espressif32 @ ^6.10.0`
  - `board = m5stack-stamps3`
  - `board_build.partitions = default_8MB.csv`
  - `board_upload.flash_size = 8MB`
  - `lib_deps`: `m5stack/M5Dial @ ^1.0.3`, `m5stack/M5Unified @ ^0.1.17`, `flash62au/WiThrottleProtocol @ ^1.1.27`
  - `build_flags`: `-Wall -D TARGET_M5DIAL -D ESP32 -D ARDUINO_USB_CDC_ON_BOOT=1`

### `.gitignore`
- Added `resume` alongside the gitignored local config files (`config_network.h`, `config_buttons.h`, `config_buttons_keep.h`).

---

## 4. M5Dial-Localized UI & UX (`m5dial_hal.h` & `m5dial_ui.cpp`)

All M5Dial-specific UI/UX features are implemented inside `m5dial_ui.cpp` without modifying upstream logic:
- **Flicker-free circular rendering:** 8-bit `M5Canvas` sprite (`240×240`) pushed to `M5Dial.Display`.
- **Single-throttle, single-locomotive workflow:** Sets `dropBeforeAcquire = true` on init, renames `Add Loco` / `Drop Loco` to **Select Loco** / **Release Loco**, and makes **Release Loco** immediately release all locos on a single tap/click.
- **Throttle face:**
  - 270° outer speed arc and `FreeSansBold` speed/direction readouts colored by direction (`Fwd` green, `Rev` amber/red).
  - Non-interactive Track Power status dot at the top (`PWR` moved into the main menu as `Trk Power: ON/OFF`).
  - Direct tactile **F0 (Light)**, **F1 (Bell)**, and **F2 (Horn)** icon buttons with press-and-hold momentary release.
- **Velocity-based rotary acceleration & audio:** Slow turns step 1 unit at a time; medium/fast/very-fast turns scale up to 5 / 12 / 20 steps (capped at 40), with pitch-mapped buzzer feedback and distinct tones for speed `0` and direction changes.
- **Inline 4×3 numeric keypad:** Dedicated on-screen keypad with `<` backspace for loco addresses, turnout/route numbers, and server IP:Port.
- **Pruned menus & unified Function List:** Hides unused/desktop-only menu items (`Toggle Dir`, `X SpeedStep`, `Function`, `Fnc/Key Tgl`, `Edt Consist`, `Heartbt Tgl`, `#Throttles +/-`, `1 Loco Tgl`, and blank `TBA` slots), and displays all locomotive functions in a single dial-scrollable list that stays open until you tap `Back`.
- **Power management:** 60-second inactivity auto-dim (`kBrightDim = 16`, tap-to-wake without triggering underlying buttons) and `GPIO_NUM_14` FT3267 touch interrupt wakeup from deep sleep.

---

## 5. Building & Flashing

Local Wi-Fi and button overrides live in `config_network.h` and `config_buttons.h` (both gitignored).

### Arduino CLI
Compile:
```zsh
arduino-cli compile \
  --fqbn esp32:esp32:m5stack_dial:FlashSize=8M,PartitionScheme=default_8MB \
  --build-property build.extra_flags="-DTARGET_M5DIAL -DESP32" \
  /Users/dave/Documents/GitHub/WiTcontroller
```

Upload (replace port if needed):
```zsh
arduino-cli upload \
  -p /dev/cu.usbmodem1101 \
  --fqbn esp32:esp32:m5stack_dial:FlashSize=8M,PartitionScheme=default_8MB \
  /Users/dave/Documents/GitHub/WiTcontroller
```

### PlatformIO
```zsh
pio run -e m5dial -t upload
```

---

## 6. Hardware & Technical Notes

- **8 MB Flash Partitioning:** Both `FlashSize=8M` and `PartitionScheme=default_8MB` must match the Dial v1.1's 8 MB embedded flash; mismatched 4 MB defaults cause boot crashes.
- **`-DESP32` Flag:** Required on Arduino-ESP32 4.0.0 so `M5Dial/src/utility/Encoder.h` resolves `IO_REG_TYPE`.
- **Canvas Static Init Order:** `M5Canvas` is default-constructed (`static M5Canvas canvas;`) and pushed explicitly via `canvas.pushSprite(&M5Dial.Display, 0, 0)` to avoid static initialization order crashes before `M5Dial.begin()`.
- **Deep Sleep Wakeup:** On ESP32-S3, the bezel button (`GPIO 42`) is not RTC-wake capable, so `m5dial_deep_sleep()` configures `esp_sleep_enable_ext0_wakeup(GPIO_NUM_14, 0)` (FT3267 capacitive touch interrupt).
