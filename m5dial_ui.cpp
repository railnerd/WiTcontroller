#ifdef TARGET_M5DIAL

#include "m5dial_hal.h"
#include "WiTcontroller.h"
#include <esp_sleep.h>

// Shared constants matching static.h
#ifndef ENCODER_USE_OPERATION
  #define ENCODER_USE_OPERATION 0
#endif
#ifndef ENCODER_USE_SSID_PASSWORD
  #define ENCODER_USE_SSID_PASSWORD 1
#endif
#ifndef ROTARY_ENCODER_DEBOUNCE_TIME
  #define ROTARY_ENCODER_DEBOUNCE_TIME 200
#endif
#ifndef SPEED_STEP_MULTIPLIER
  #define SPEED_STEP_MULTIPLIER 3
#endif
#ifndef MAX_FUNCTIONS
  #define MAX_FUNCTIONS 32
#endif

static const char kSsidPasswordBlankChar = 164;

// Additional globals defined in WiTcontroller.ino
extern WiThrottleProtocol wiThrottleProtocol;
extern bool guestModeActive;
extern int speedStepCurrentMultiplier;
extern String oledText[];
extern bool oledTextInvert[];
extern String selectedSsid;
extern String ssidPasswordEntered;

// Display canvas (8-bit sprite for flicker-free rendering)
static M5Canvas canvas;

// Screen state for touch hit-testing
enum M5DialScreenMode {
  SCREEN_SPEED = 0,
  SCREEN_ARRAY = 1
};

static M5DialScreenMode currentScreenMode = SCREEN_ARRAY;
static bool keypadOverlayActive = false;

// Cached array screen state so we can re-render after dismissing keypad overlay
static int lastArrayColumns = 2;
static bool lastArrayIsPassword = false;
static bool lastArrayDrawTopLine = false;
static bool lastArrayScrollItems = false;
static bool lastArrayScrollTopLine = false;

// Cached speed screen state
static String lastSpeedLocos = "";
static String lastSpeedStr = "0";
static String lastSpeedDir = "Fwd";
static bool lastSpeedHasLoco = false;
static bool lastSpeedHasNext = false;
static String lastSpeedNextNo = "";
static String lastSpeedNextInfo = "";

// Encoder / button state
static long lastEncoderDetent = 0;
static unsigned long lastEncoderMoveMs = 0;
static int lastEncoderDir = 0;
static int encoderSameDirStreak = 0;
static unsigned long lastBezelButtonPressMs = 0;
static bool longPressEstopFired = false;

// Keypad overlay state
static char activeTouchKey = 0;

// Colors
static const uint16_t kColBg         = TFT_BLACK;
static const uint16_t kColArcBg      = 0x2945;  // dark slate
static const uint16_t kColFwd        = 0x07E8;  // bright cyan-green
static const uint16_t kColRev        = 0xFD20;  // amber-orange
static const uint16_t kColStop       = 0xF800;  // red
static const uint16_t kColHeader     = 0x051D;  // steel blue
static const uint16_t kColBtnBg      = 0x2124;  // dark gray
static const uint16_t kColBtnBorder  = 0x6B6D;  // light gray
static const uint16_t kColHighlight  = 0x04BF;  // accent blue

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void drawBottomBar(const char* leftLabel, const char* midLabel, const char* rightLabel) {
  // Positioned in the lower chord of the 240x240 circle (y = 188..220)
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(1);

  // Left: MENU / * Back
  canvas.fillRoundRect(34, 188, 52, 28, 6, kColBtnBg);
  canvas.drawRoundRect(34, 188, 52, 28, 6, kColBtnBorder);
  canvas.setTextColor(TFT_WHITE, kColBtnBg);
  canvas.drawString(leftLabel, 60, 202);

  // Middle: KEYS
  canvas.fillRoundRect(94, 188, 52, 28, 6, kColHighlight);
  canvas.drawRoundRect(94, 188, 52, 28, 6, TFT_WHITE);
  canvas.setTextColor(TFT_WHITE, kColHighlight);
  canvas.drawString(midLabel, 120, 202);

  // Right: FN / # Next
  canvas.fillRoundRect(154, 188, 52, 28, 6, kColBtnBg);
  canvas.drawRoundRect(154, 188, 52, 28, 6, kColBtnBorder);
  canvas.setTextColor(TFT_WHITE, kColBtnBg);
  canvas.drawString(rightLabel, 180, 202);
}

static void drawKeypadOverlay() {
  canvas.fillScreen(kColBg);
  canvas.drawCircle(120, 120, 118, kColHighlight);

  // Top close bar
  canvas.fillRoundRect(75, 16, 90, 24, 6, 0x8000);
  canvas.drawRoundRect(75, 16, 90, 24, 6, TFT_WHITE);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(TFT_WHITE, 0x8000);
  canvas.drawString("CLOSE", 120, 28);

  static const char keyMap[4][3] = {
    {'1', '2', '3'},
    {'4', '5', '6'},
    {'7', '8', '9'},
    {'*', '0', '#'}
  };

  const int startX = 42;
  const int startY = 48;
  const int cellW = 50;
  const int cellH = 38;
  const int gap = 4;

  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      char k = keyMap[r][c];
      int x = startX + c * (cellW + gap);
      int y = startY + r * (cellH + gap);
      bool pressed = (activeTouchKey == k);
      uint16_t bg = pressed ? kColHighlight : kColBtnBg;
      canvas.fillRoundRect(x, y, cellW, cellH, 6, bg);
      canvas.drawRoundRect(x, y, cellW, cellH, 6, kColBtnBorder);
      canvas.setTextColor(TFT_WHITE, bg);
      canvas.setTextSize(2);
      char buf[2] = {k, '\0'};
      canvas.drawString(buf, x + cellW / 2, y + cellH / 2);
    }
  }
  canvas.setTextSize(1);
  canvas.pushSprite(&M5Dial.Display, 0, 0);
}

static char hitTestKeypad(int x, int y) {
  if (y >= 12 && y <= 44 && x >= 65 && x <= 175) {
    return 'X';  // close
  }
  static const char keyMap[4][3] = {
    {'1', '2', '3'},
    {'4', '5', '6'},
    {'7', '8', '9'},
    {'*', '0', '#'}
  };
  const int startX = 42;
  const int startY = 48;
  const int cellW = 50;
  const int cellH = 38;
  const int gap = 4;

  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      int bx = startX + c * (cellW + gap);
      int by = startY + r * (cellH + gap);
      if (x >= bx && x <= bx + cellW && y >= by && y <= by + cellH) {
        return keyMap[r][c];
      }
    }
  }
  return 0;
}

static char extractLeadingDigit(const String& text) {
  for (unsigned int i = 0; i < text.length(); i++) {
    char c = text.charAt(i);
    if (c == ' ') continue;
    if (c >= '0' && c <= '9') return c;
    break;
  }
  return 0;
}

static void redrawCurrentScreen() {
  if (currentScreenMode == SCREEN_SPEED) {
    m5dial_render_speed(lastSpeedLocos, lastSpeedStr, lastSpeedDir,
                        lastSpeedHasLoco, lastSpeedHasNext,
                        lastSpeedNextNo, lastSpeedNextInfo);
  } else {
    m5dial_render_array(lastArrayColumns, lastArrayIsPassword,
                        lastArrayDrawTopLine, lastArrayScrollItems,
                        lastArrayScrollTopLine);
  }
}

static void stepPasswordChar(int dir) {
  if (ssidPasswordCurrentChar == kSsidPasswordBlankChar) {
    ssidPasswordCurrentChar = (dir > 0) ? 'a' : 'Z';
  } else {
    int next = (int)(uint8_t)ssidPasswordCurrentChar + dir;
    if (next > 126) next = 32;
    if (next < 32) next = 126;
    ssidPasswordCurrentChar = (char)next;
  }
  ssidPasswordChanged = true;
  writeOledEnterPassword();
}

// ---------------------------------------------------------------------------
// Public HAL Implementation
// ---------------------------------------------------------------------------

void m5dial_init() {
  auto cfg = M5.config();
  M5Dial.begin(cfg, true, false);
  M5Dial.Display.setBrightness(128);

  canvas.setColorDepth(8);
  canvas.createSprite(240, 240);
  canvas.setTextWrap(false);

  lastEncoderDetent = M5Dial.Encoder.read() / 4;
}

void m5dial_render_speed(const String& sLocos,
                         const String& sSpeed,
                         const String& sDirection,
                         bool hasLoco,
                         bool foundNextThrottle,
                         const String& sNextThrottleNo,
                         const String& sNextThrottleSpeedAndDirection) {
  currentScreenMode = SCREEN_SPEED;
  lastSpeedLocos = sLocos;
  lastSpeedStr = sSpeed;
  lastSpeedDir = sDirection;
  lastSpeedHasLoco = hasLoco;
  lastSpeedHasNext = foundNextThrottle;
  lastSpeedNextNo = sNextThrottleNo;
  lastSpeedNextInfo = sNextThrottleSpeedAndDirection;

  if (keypadOverlayActive) {
    drawKeypadOverlay();
    return;
  }

  canvas.fillScreen(kColBg);

  // Outer 270-degree speed arc (135 deg to 405 deg)
  canvas.fillArc(120, 120, 117, 107, 135, 405, kColArcBg);

  if (hasLoco) {
    int spd = currentSpeed[currentThrottleIndex];
    if (spd < 0) spd = 0;
    if (spd > 126) spd = 126;
    if (spd > 0) {
      float endAngle = 135.0f + (270.0f * (float)spd / 126.0f);
      uint16_t arcCol = (currentDirection[currentThrottleIndex] == Forward) ? kColFwd : kColRev;
      canvas.fillArc(120, 120, 117, 107, 135, endAngle, arcCol);
    }
  }

  // Top throttle badge (T1..T6)
  canvas.fillRoundRect(52, 24, 34, 20, 5, kColHeader);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(1);
  canvas.setTextColor(TFT_WHITE, kColHeader);
  String tBadge = "T" + String(currentThrottleIndex + 1);
  canvas.drawString(tBadge, 69, 34);

  // Track power pill
  uint16_t pwrCol = (trackPower == PowerOn) ? 0x04A0 : ((trackPower == PowerOff) ? kColStop : 0x4208);
  canvas.fillRoundRect(154, 24, 38, 20, 5, pwrCol);
  canvas.setTextColor(TFT_WHITE, pwrCol);
  canvas.drawString("PWR", 173, 34);

  // Loco name / address
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(TFT_WHITE, kColBg);
  String locoDisplay = hasLoco ? sLocos : "No Loco";
  locoDisplay.trim();
  if (locoDisplay.length() > 18) {
    locoDisplay = locoDisplay.substring(0, 18);
  }
  canvas.drawString(locoDisplay, 120, 56);

  // Center speed readout
  if (hasLoco) {
    canvas.setTextSize(4);
    uint16_t spdCol = (currentSpeed[currentThrottleIndex] == 0)
                          ? TFT_WHITE
                          : ((currentDirection[currentThrottleIndex] == Forward) ? kColFwd : kColRev);
    canvas.setTextColor(spdCol, kColBg);
    canvas.drawString(sSpeed, 120, 102);

    canvas.setTextSize(2);
    canvas.setTextColor(spdCol, kColBg);
    canvas.drawString(sDirection, 120, 136);
  } else {
    canvas.setTextSize(2);
    canvas.setTextColor(0x8410, kColBg);
    canvas.drawString("Tap MENU", 120, 106);
    canvas.setTextSize(1);
    canvas.drawString("to select loco", 120, 130);
  }

  // Status indicators (multiplier, heartbeat off, guest mode)
  canvas.setTextSize(1);
  if (speedStepCurrentMultiplier > 1) {
    canvas.setTextColor(TFT_YELLOW, kColBg);
    canvas.drawString("x" + String(speedStepCurrentMultiplier), 44, 102);
  }
  if (!heartbeatCheckEnabled) {
    canvas.setTextColor(TFT_RED, kColBg);
    canvas.drawString("NO HB", 192, 102);
  }
  if (guestModeActive) {
    canvas.setTextColor(TFT_MAGENTA, kColBg);
    canvas.drawString("GUEST", 44, 118);
  }

  // Active function pills (F0..F9)
  int pillX = 36;
  int shownFns = 0;
  for (int i = 0; i < 10 && shownFns < 8; i++) {
    if (functionStates[currentThrottleIndex][i]) {
      canvas.fillRoundRect(pillX, 152, 20, 14, 3, kColHighlight);
      canvas.setTextColor(TFT_WHITE, kColHighlight);
      canvas.drawString("F" + String(i), pillX + 10, 159);
      pillX += 22;
      shownFns++;
    }
  }

  // Next throttle summary if present and no functions crowding
  if (foundNextThrottle && shownFns == 0) {
    canvas.setTextColor(0xAD55, kColBg);
    String nextTxt = "T" + sNextThrottleNo + ": " + sNextThrottleSpeedAndDirection;
    nextTxt.trim();
    canvas.drawString(nextTxt, 120, 159);
  }

  drawBottomBar("*MENU", "KEYS", "#FN");
  canvas.pushSprite(&M5Dial.Display, 0, 0);
}

void m5dial_render_array(int numberOfColumns,
                         bool isPassword,
                         bool drawTopLine,
                         bool scrollItems,
                         bool scrollTopLine) {
  currentScreenMode = SCREEN_ARRAY;
  lastArrayColumns = numberOfColumns;
  lastArrayIsPassword = isPassword;
  lastArrayDrawTopLine = drawTopLine;
  lastArrayScrollItems = scrollItems;
  lastArrayScrollTopLine = scrollTopLine;

  if (keypadOverlayActive) {
    drawKeypadOverlay();
    return;
  }

  if (isPassword) {
    canvas.fillScreen(kColBg);
    canvas.drawCircle(120, 120, 118, kColArcBg);

    // Header
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextSize(1);
    canvas.fillRect(46, 20, 148, 20, kColHeader);
    canvas.setTextColor(TFT_WHITE, kColHeader);
    canvas.drawString("WiFi Password", 120, 30);

    // SSID subtitle
    String ssidDisp = selectedSsid;
    ssidDisp.trim();
    if (ssidDisp.length() > 22) ssidDisp = ssidDisp.substring(0, 22);
    canvas.setTextColor(0xAD55, kColBg);
    canvas.drawString(ssidDisp, 120, 49);

    // Entered password box
    canvas.fillRoundRect(24, 60, 192, 28, 5, 0x18E3);
    canvas.drawRoundRect(24, 60, 192, 28, 5, kColBtnBorder);
    String pwDisp = ssidPasswordEntered;
    if (pwDisp.length() == 0) {
      canvas.setTextColor(0x7BEF, 0x18E3);
      canvas.drawString("(empty)", 120, 74);
    } else {
      if (pwDisp.length() > 18) pwDisp = ".." + pwDisp.substring(pwDisp.length() - 16);
      canvas.setTextColor(TFT_WHITE, 0x18E3);
      canvas.drawString(pwDisp, 120, 74);
    }

    // Character picker: <  [ CHAR ]  >
    canvas.fillRoundRect(22, 100, 42, 46, 6, kColBtnBg);
    canvas.drawRoundRect(22, 100, 42, 46, 6, kColBtnBorder);
    canvas.setTextSize(2);
    canvas.setTextColor(TFT_WHITE, kColBtnBg);
    canvas.drawString("<", 43, 123);

    canvas.fillRoundRect(70, 98, 100, 50, 6, kColHighlight);
    canvas.drawRoundRect(70, 98, 100, 50, 6, TFT_WHITE);
    canvas.setTextColor(TFT_WHITE, kColHighlight);
    if (ssidPasswordCurrentChar == kSsidPasswordBlankChar) {
      canvas.setTextSize(1);
      canvas.drawString("Turn dial", 120, 123);
    } else if (ssidPasswordCurrentChar == ' ') {
      canvas.setTextSize(2);
      canvas.drawString("SPACE", 120, 123);
    } else {
      canvas.setTextSize(3);
      char cBuf[2] = {ssidPasswordCurrentChar, '\0'};
      canvas.drawString(cBuf, 120, 123);
    }

    canvas.fillRoundRect(176, 100, 42, 46, 6, kColBtnBg);
    canvas.drawRoundRect(176, 100, 42, 46, 6, kColBtnBorder);
    canvas.setTextSize(2);
    canvas.setTextColor(TFT_WHITE, kColBtnBg);
    canvas.drawString(">", 197, 123);

    canvas.setTextSize(1);
    canvas.setTextColor(0xAD55, kColBg);
    canvas.drawString("Dial/Tap char, press ADD", 120, 166);

    drawBottomBar("* DEL", "ADD", "# GO");
    canvas.pushSprite(&M5Dial.Display, 0, 0);
    return;
  }

  canvas.fillScreen(kColBg);
  canvas.drawCircle(120, 120, 118, kColArcBg);

  bool row0IsItem = (numberOfColumns != 3) && (extractLeadingDigit(oledText[0]) != 0);

  // Header (oledText[0]) when it's a title rather than item 0
  if (!row0IsItem) {
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextSize(1);
    canvas.fillRect(36, 20, 168, 20, kColHeader);
    canvas.setTextColor(TFT_WHITE, kColHeader);
    String hdr = oledText[0];
    hdr.trim();
    if (hdr.length() > 24) hdr = hdr.substring(0, 24);
    canvas.drawString(hdr, 120, 30);
  }

  // Render rows inside safe inscribed box
  canvas.setTextDatum(ML_DATUM);
  if (numberOfColumns == 3) {
    int colW = 62;
    for (int col = 0; col < 3; col++) {
      int baseIdx = col * 6;
      for (int row = 1; row <= 4; row++) {
        int idx = baseIdx + row;
        if (oledText[idx].length() == 0) continue;
        int x = 28 + col * colW;
        int y = 46 + (row - 1) * 32;
        String txt = oledText[idx];
        if (txt.length() > 9) txt = txt.substring(0, 9);
        if (oledTextInvert[idx]) {
          canvas.fillRoundRect(x, y, colW - 4, 26, 4, TFT_WHITE);
          canvas.setTextColor(TFT_BLACK, TFT_WHITE);
        } else {
          canvas.fillRoundRect(x, y, colW - 4, 26, 4, 0x18E3);
          canvas.setTextColor(TFT_WHITE, 0x18E3);
        }
        canvas.drawString(txt, x + 4, y + 13);
      }
    }
  } else {
    // 1 or 2 columns: if row0IsItem, draw 0..4 (col 0) and 6..10 (col 1); otherwise 1..4 and 6..10
    bool twoCol = (numberOfColumns == 2) && (oledText[6].length() > 0 || oledText[7].length() > 0 || oledText[8].length() > 0);
    int colW = twoCol ? 90 : 182;
    int maxChars = twoCol ? 13 : 27;
    int numCols = twoCol ? 2 : 1;
    int baseY = row0IsItem ? 24 : 46;
    int stepY = row0IsItem ? 29 : 27;
    int rowH = row0IsItem ? 25 : 24;

    for (int col = 0; col < numCols; col++) {
      int startIdx = (col == 0) ? (row0IsItem ? 0 : 1) : 6;
      int maxRows = (col == 0) ? (row0IsItem ? 5 : 4) : 5;
      for (int r = 0; r < maxRows; r++) {
        int idx = startIdx + r;
        if (oledText[idx].length() == 0) continue;
        int x = 29 + col * (colW + 4);
        int y = baseY + r * stepY;
        String txt = oledText[idx];
        if (txt.length() > maxChars) txt = txt.substring(0, maxChars);

        if (isPassword && idx == 2) {
          canvas.setTextSize(2);
        } else {
          canvas.setTextSize(1);
        }

        if (oledTextInvert[idx]) {
          canvas.fillRoundRect(x, y, colW, rowH, 4, TFT_WHITE);
          canvas.setTextColor(TFT_BLACK, TFT_WHITE);
        } else {
          canvas.fillRoundRect(x, y, colW, rowH, 4, 0x18E3);
          canvas.setTextColor(TFT_WHITE, 0x18E3);
        }
        canvas.drawString(txt, x + 5, y + rowH / 2);
      }
    }
    canvas.setTextSize(1);
  }

  // Footer hint (oledText[5]) just above bottom buttons
  if (oledText[5].length() > 0) {
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextColor(0xAD55, kColBg);
    String hint = oledText[5];
    hint.trim();
    if (hint.length() > 26) hint = hint.substring(0, 26);
    canvas.drawString(hint, 120, 178);
  }

  drawBottomBar("* Back", "KEYS", "# Next");
  canvas.pushSprite(&M5Dial.Display, 0, 0);
}

static int computeVelocitySpeedStep(long delta, unsigned long nowMs) {
  int dir = (delta > 0) ? 1 : -1;
  unsigned long dt = nowMs - lastEncoderMoveMs;
  if (dir != lastEncoderDir || dt > 350) {
    encoderSameDirStreak = 0;
  } else {
    encoderSameDirStreak++;
  }
  lastEncoderMoveMs = nowMs;
  lastEncoderDir = dir;

  long count = abs(delta);
  if (count < 1) count = 1;
  unsigned long msPerDetent = dt / (unsigned long)count;

  int stepsPerDetent = 1;
  if (encoderSameDirStreak > 0) {
    if (msPerDetent < 50) {
      stepsPerDetent = 20;
    } else if (msPerDetent < 95) {
      stepsPerDetent = 12;
    } else if (msPerDetent < 180) {
      stepsPerDetent = 5;
    }
  }

  int totalStep = stepsPerDetent * (int)count * max(1, speedStepCurrentMultiplier);
  if (totalStep > 40) totalStep = 40;
  return totalStep;
}

void m5dial_loop() {
  M5Dial.update();

  // 1. Rotary encoder (4 counts per physical detent on M5Dial)
  long rawPos = M5Dial.Encoder.read();
  long detent = rawPos / 4;
  if (detent != lastEncoderDetent) {
    long delta = detent - lastEncoderDetent;
    lastEncoderDetent = detent;

    if ((millis() - lastBezelButtonPressMs) >= ROTARY_ENCODER_DEBOUNCE_TIME) {
      if (encoderUseType == ENCODER_USE_OPERATION) {
        char throttleChar = '0' + currentThrottleIndex;
        if (wiThrottleProtocol.getNumberOfLocomotives(throttleChar) > 0) {
          int step = computeVelocitySpeedStep(delta, millis());
          encoderSpeedChange(delta > 0, step);
        }
      } else {
        // ENCODER_USE_SSID_PASSWORD
        stepPasswordChar(delta > 0 ? 1 : -1);
      }
    }
  }

  // 2. Bezel button (GPIO 42 -> M5Dial.BtnA)
  if (M5Dial.BtnA.pressedFor(1200) && !longPressEstopFired) {
    longPressEstopFired = true;
    lastBezelButtonPressMs = millis();
    if (encoderUseType == ENCODER_USE_OPERATION) {
      M5Dial.Speaker.tone(2500, 40);
      speedEstop();
    }
  }
  if (M5Dial.BtnA.wasReleased()) {
    if (!longPressEstopFired) {
      lastBezelButtonPressMs = millis();
      M5Dial.Speaker.tone(4000, 15);
      rotary_onButtonClick();
    }
    longPressEstopFired = false;
  }

  // 3. Capacitive touch (FT3267)
  auto t = M5Dial.Touch.getDetail();

  if (keypadOverlayActive) {
    if (t.wasPressed()) {
      char k = hitTestKeypad(t.x, t.y);
      if (k == 'X') {
        M5Dial.Speaker.tone(3000, 12);
        keypadOverlayActive = false;
        activeTouchKey = 0;
        redrawCurrentScreen();
        return;
      } else if (k != 0) {
        M5Dial.Speaker.tone(3500, 12);
        activeTouchKey = k;
        drawKeypadOverlay();
        int prevUseType = keypadUseType;
        doKeyPress(k, true);
        if (keypadUseType != prevUseType) {
          keypadOverlayActive = false;
          redrawCurrentScreen();
        }
      }
    } else if (t.wasReleased() && activeTouchKey != 0) {
      char releasedKey = activeTouchKey;
      activeTouchKey = 0;
      int prevUseType = keypadUseType;
      doKeyPress(releasedKey, false);
      if (keypadUseType != prevUseType || (currentScreenMode == SCREEN_ARRAY && releasedKey >= '0' && releasedKey <= '9')) {
        keypadOverlayActive = false;
        redrawCurrentScreen();
      } else if (keypadOverlayActive) {
        drawKeypadOverlay();
      }
    }
    return;
  }

  // Non-overlay touch handling
  if (t.wasPressed()) {
    // Bottom bar hit-testing (shared across Speed and Array screens)
    if (t.y >= 184 && t.y <= 228) {
      if (t.x >= 28 && t.x <= 88) {
        M5Dial.Speaker.tone(3500, 12);
        doKeyPress('*', true);
        doKeyPress('*', false);
        return;
      } else if (t.x >= 90 && t.x <= 150) {
        M5Dial.Speaker.tone(3500, 12);
        if (currentScreenMode == SCREEN_ARRAY && lastArrayIsPassword) {
          rotary_onButtonClick();
        } else {
          keypadOverlayActive = true;
          activeTouchKey = 0;
          drawKeypadOverlay();
        }
        return;
      } else if (t.x >= 152 && t.x <= 212) {
        M5Dial.Speaker.tone(3500, 12);
        doKeyPress('#', true);
        doKeyPress('#', false);
        return;
      }
    }

    if (currentScreenMode == SCREEN_SPEED) {
      // Top-left throttle badge -> next throttle
      if (t.y >= 18 && t.y <= 48 && t.x >= 44 && t.x <= 94) {
        M5Dial.Speaker.tone(3800, 12);
        nextThrottle();
        return;
      }
      // Top-right power pill -> toggle track power
      if (t.y >= 18 && t.y <= 48 && t.x >= 146 && t.x <= 200) {
        M5Dial.Speaker.tone(3800, 12);
        powerToggle();
        return;
      }
      // Center speed readout -> stop / toggle direction
      if (t.y >= 70 && t.y <= 150 && t.x >= 60 && t.x <= 180) {
        M5Dial.Speaker.tone(4000, 15);
        rotary_onButtonClick();
        return;
      }
    } else if (lastArrayIsPassword) {
      // Dedicated password character picker hit-testing
      if (t.y >= 96 && t.y <= 152) {
        if (t.x >= 18 && t.x <= 66) {
          M5Dial.Speaker.tone(3200, 10);
          stepPasswordChar(-1);
          return;
        } else if (t.x >= 70 && t.x <= 170) {
          M5Dial.Speaker.tone(4000, 15);
          rotary_onButtonClick();
          return;
        } else if (t.x >= 174 && t.x <= 222) {
          M5Dial.Speaker.tone(3200, 10);
          stepPasswordChar(1);
          return;
        }
      }
    } else {
      // SCREEN_ARRAY: tap a row that starts with a digit '0'..'9'
      if (lastArrayColumns == 3) {
        int colW = 62;
        for (int col = 0; col < 3; col++) {
          int baseIdx = col * 6;
          for (int row = 1; row <= 4; row++) {
            int idx = baseIdx + row;
            if (oledText[idx].length() == 0) continue;
            int bx = 28 + col * colW;
            int by = 46 + (row - 1) * 32;
            if (t.x >= bx && t.x <= bx + colW - 4 && t.y >= by && t.y <= by + 26) {
              char d = extractLeadingDigit(oledText[idx]);
              if (d != 0) {
                M5Dial.Speaker.tone(3500, 12);
                doKeyPress(d, true);
                doKeyPress(d, false);
              }
              return;
            }
          }
        }
      } else {
        bool row0IsItem = (extractLeadingDigit(oledText[0]) != 0);
        bool twoCol = (lastArrayColumns == 2) &&
                      (oledText[6].length() > 0 || oledText[7].length() > 0 || oledText[8].length() > 0);
        int colW = twoCol ? 90 : 182;
        int numCols = twoCol ? 2 : 1;
        int baseY = row0IsItem ? 24 : 46;
        int stepY = row0IsItem ? 29 : 27;
        int rowH = row0IsItem ? 25 : 24;
        for (int col = 0; col < numCols; col++) {
          int startIdx = (col == 0) ? (row0IsItem ? 0 : 1) : 6;
          int maxRows = (col == 0) ? (row0IsItem ? 5 : 4) : 5;
          for (int r = 0; r < maxRows; r++) {
            int idx = startIdx + r;
            if (oledText[idx].length() == 0) continue;
            int bx = 29 + col * (colW + 4);
            int by = baseY + r * stepY;
            if (t.x >= bx && t.x <= bx + colW && t.y >= by && t.y <= by + rowH) {
              char d = extractLeadingDigit(oledText[idx]);
              if (d != 0) {
                M5Dial.Speaker.tone(3500, 12);
                doKeyPress(d, true);
                doKeyPress(d, false);
              }
              return;
            }
          }
        }
      }
    }
  }
}

void m5dial_deep_sleep() {
  M5Dial.Display.sleep();
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_42, 0);
  M5Dial.Power.powerOff();
  esp_deep_sleep_start();
}

#endif  // TARGET_M5DIAL
