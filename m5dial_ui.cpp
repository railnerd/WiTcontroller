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
#ifndef KEYPAD_USE_OPERATION
  #define KEYPAD_USE_OPERATION 0
#endif
#ifndef KEYPAD_USE_ENTER_WITHROTTLE_SERVER
  #define KEYPAD_USE_ENTER_WITHROTTLE_SERVER 4
#endif
#ifndef KEYPAD_USE_SELECT_FUNCTION
  #define KEYPAD_USE_SELECT_FUNCTION 9
#endif

static const char kSsidPasswordBlankChar = 164;

// Additional globals defined in WiTcontroller.ino
extern WiThrottleProtocol wiThrottleProtocol;
extern bool guestModeActive;
extern bool menuIsShowing;
extern bool dropBeforeAcquire;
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
static bool lastArrayIsNumericEntry = false;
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
static char activeInlineKey = 0;

// Large scrollable menu/list state
static int listItemsIdx[MAX_FUNCTIONS];
static int listItemCount = 0;
static int listScrollOffset = 0;
static int listSelectedIdx = 0;
static String lastListSignature = "";
static bool listIsUnifiedFunctions = false;
static uint32_t lastRenderedFnMask = 0;
static bool suppressSpeedRender = false;

// Auto-dim & touch gesture state
static unsigned long lastActivityMs = 0;
static bool screenDimmed = false;
static const unsigned long kDimTimeoutMs = 60000;
static const uint8_t kBrightActive = 128;
static const uint8_t kBrightDim = 16;

static bool touchWakeConsumed = false;
static char activeFunctionKey = 0;
static int activeDirectFn = -1;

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
  // Positioned above the lower chord of the 240x240 circle (y = 178..208)
  canvas.setFont(&fonts::Font2);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(1);

  if (midLabel == nullptr || midLabel[0] == '\0') {
    if (rightLabel == nullptr || rightLabel[0] == '\0') {
      // 1 centered button
      canvas.fillRoundRect(76, 178, 88, 30, 6, kColBtnBg);
      canvas.drawRoundRect(76, 178, 88, 30, 6, kColBtnBorder);
      canvas.setTextColor(TFT_WHITE, kColBtnBg);
      canvas.drawString(leftLabel, 120, 193);
    } else {
      // 2 wider buttons
      canvas.fillRoundRect(40, 178, 76, 30, 6, kColBtnBg);
      canvas.drawRoundRect(40, 178, 76, 30, 6, kColBtnBorder);
      canvas.setTextColor(TFT_WHITE, kColBtnBg);
      canvas.drawString(leftLabel, 78, 193);

      canvas.fillRoundRect(124, 178, 76, 30, 6, kColBtnBg);
      canvas.drawRoundRect(124, 178, 76, 30, 6, kColBtnBorder);
      canvas.setTextColor(TFT_WHITE, kColBtnBg);
      canvas.drawString(rightLabel, 162, 193);
    }
  } else {
    // 3 buttons
    canvas.fillRoundRect(28, 178, 56, 30, 6, kColBtnBg);
    canvas.drawRoundRect(28, 178, 56, 30, 6, kColBtnBorder);
    canvas.setTextColor(TFT_WHITE, kColBtnBg);
    canvas.drawString(leftLabel, 56, 193);

    canvas.fillRoundRect(90, 178, 60, 30, 6, kColHighlight);
    canvas.drawRoundRect(90, 178, 60, 30, 6, TFT_WHITE);
    canvas.setTextColor(TFT_WHITE, kColHighlight);
    canvas.drawString(midLabel, 120, 193);

    canvas.fillRoundRect(156, 178, 56, 30, 6, kColBtnBg);
    canvas.drawRoundRect(156, 178, 56, 30, 6, kColBtnBorder);
    canvas.setTextColor(TFT_WHITE, kColBtnBg);
    canvas.drawString(rightLabel, 184, 193);
  }
  canvas.setFont(&fonts::Font0);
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

static bool isNumericEntryScreen() {
  if (keypadUseType == KEYPAD_USE_ENTER_WITHROTTLE_SERVER) return true;
  if (menuCommandStarted && menuCommand.length() >= 1 && oledText[0].startsWith(">> ")) {
    return true;
  }
  return false;
}

static void drawInlineNumericEntry() {
  lastArrayIsNumericEntry = true;
  keypadOverlayActive = false;

  canvas.fillScreen(kColBg);
  canvas.drawCircle(120, 120, 118, kColArcBg);

  // Top prompt title
  String title = oledText[0];
  title.trim();
  if (title.startsWith(">> ")) title = title.substring(3);
  if (title.endsWith(":")) title = title.substring(0, title.length() - 1);
  if (title == "Add Loco") title = "Select Loco";
  if (keypadUseType == KEYPAD_USE_ENTER_WITHROTTLE_SERVER) {
    title = "Server IP:Port";
  }
  if (title.length() > 20) title = title.substring(0, 20);

  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(1);
  canvas.setTextColor(kColHeader, kColBg);
  canvas.drawString(title, 120, 22);

  // Typed address / number readout + backspace button '<'
  String val = (keypadUseType == KEYPAD_USE_ENTER_WITHROTTLE_SERVER)
                   ? witServerIpAndPortConstructed
                   : menuCommand.substring(1);
  if (keypadUseType != KEYPAD_USE_ENTER_WITHROTTLE_SERVER) {
    val += "_";
  }

  canvas.fillRoundRect(36, 33, 134, 27, 5, 0x18E3);
  canvas.drawRoundRect(36, 33, 134, 27, 5, kColBtnBorder);
  canvas.setTextColor(TFT_WHITE, 0x18E3);
  canvas.setTextSize(val.length() > 9 ? 1 : 2);
  canvas.drawString(val, 103, 46);

  // Backspace button '<'
  uint16_t bkBg = (activeInlineKey == 'B') ? kColHighlight : kColBtnBg;
  canvas.fillRoundRect(174, 33, 30, 27, 5, bkBg);
  canvas.drawRoundRect(174, 33, 30, 27, 5, kColBtnBorder);
  canvas.setTextSize(2);
  canvas.setTextColor(TFT_WHITE, bkBg);
  canvas.drawString("<", 189, 46);

  // Always-visible 4x3 keypad
  static const char keyMap[4][3] = {
    {'1', '2', '3'},
    {'4', '5', '6'},
    {'7', '8', '9'},
    {'*', '0', '#'}
  };

  const int startX = 42;
  const int startY = 66;
  const int cellW = 50;
  const int cellH = 34;
  const int gap = 4;

  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      char k = keyMap[r][c];
      int x = startX + c * (cellW + gap);
      int y = startY + r * (cellH + gap);
      bool pressed = (activeInlineKey == k);
      uint16_t bg = pressed ? kColHighlight : kColBtnBg;
      if (!pressed && k == '*') bg = 0x6000;
      if (!pressed && k == '#') bg = 0x03E0;
      canvas.fillRoundRect(x, y, cellW, cellH, 5, bg);
      canvas.drawRoundRect(x, y, cellW, cellH, 5, kColBtnBorder);
      canvas.setTextColor(TFT_WHITE, bg);
      if (k == '*') {
        canvas.setTextSize(1);
        canvas.drawString("*CLR", x + cellW / 2, y + cellH / 2);
      } else if (k == '#') {
        canvas.setTextSize(1);
        canvas.drawString("#GO", x + cellW / 2, y + cellH / 2);
      } else {
        canvas.setTextSize(2);
        char buf[2] = {k, '\0'};
        canvas.drawString(buf, x + cellW / 2, y + cellH / 2);
      }
    }
  }
  canvas.setTextSize(1);
  canvas.pushSprite(&M5Dial.Display, 0, 0);
}

static char hitTestInlineKeypad(int x, int y) {
  if (x >= 172 && x <= 210 && y >= 30 && y <= 62) {
    return 'B';
  }
  static const char keyMap[4][3] = {
    {'1', '2', '3'},
    {'4', '5', '6'},
    {'7', '8', '9'},
    {'*', '0', '#'}
  };
  const int startX = 42;
  const int startY = 66;
  const int cellW = 50;
  const int cellH = 34;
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

static bool isDotsOnly(const String& s) {
  bool hasDot = false;
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s.charAt(i);
    if (c == '.') {
      hasDot = true;
    } else if (c != ' ') {
      return false;
    }
  }
  return hasDot;
}

static String collapseSpaces(String s) {
  s.trim();
  String out = "";
  bool prevSpace = false;
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s.charAt(i);
    if (c == ' ') {
      if (!prevSpace) out += c;
      prevSpace = true;
    } else {
      out += c;
      prevSpace = false;
    }
  }
  return out;
}

static String stripLeadingDigitPrefix(const String& s) {
  unsigned int i = 0;
  while (i < s.length() && s.charAt(i) == ' ') i++;
  if (i < s.length() && s.charAt(i) >= '0' && s.charAt(i) <= '9') {
    i++;
    if (i < s.length() && s.charAt(i) == ':') {
      i++;
      while (i < s.length() && s.charAt(i) == ' ') i++;
      String rest = s.substring(i);
      if (rest.length() > 0) return rest;
    }
  }
  return s;
}

static bool markUserActivity() {
  lastActivityMs = millis();
  if (screenDimmed) {
    M5Dial.Display.setBrightness(kBrightActive);
    screenDimmed = false;
    return true;
  }
  return false;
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

static bool isHiddenMenuItem(const String& rawText) {
  if (!menuIsShowing || keypadUseType != KEYPAD_USE_OPERATION) return false;
  String label = stripLeadingDigitPrefix(collapseSpaces(rawText));
  if (label.length() == 0 || (label.length() == 2 && label.charAt(1) == ':')) return true; // hides blank TBA item
  // Main menu items to hide
  if (label == "Toggle Dir") return true;
  if (label == "X SpeedStep") return true;
  if (label == "Function") return true;
  // Extras sub-menu items to hide
  if (label == "Fnc/Key Tgl") return true;
  if (label == "Edt Consist") return true;
  if (label == "Heartbt Tgl") return true;
  if (label == "#Throttles +") return true;
  if (label == "#Throttles -") return true;
  if (label == "1 Loco Tgl") return true;
  return false;
}

static uint32_t buildFunctionStateMask() {
  uint32_t mask = 0;
  for (int i = 0; i < MAX_FUNCTIONS && i < 32; i++) {
    if (functionStates[currentThrottleIndex][i]) mask |= (1UL << i);
  }
  return mask;
}

static void collectSelectableListItems(int numberOfColumns) {
  listItemCount = 0;
  listIsUnifiedFunctions = false;
  bool hasDigitItem = false;

  if (keypadUseType == KEYPAD_USE_SELECT_FUNCTION) {
    char throttleChar = '0' + currentThrottleIndex;
    if (wiThrottleProtocol.getNumberOfLocomotives(throttleChar) > 0) {
      listIsUnifiedFunctions = true;
      bool hasAnyLabel = false;
      for (int fn = 0; fn < MAX_FUNCTIONS; fn++) {
        String lbl = functionLabels[currentThrottleIndex][fn];
        lbl.trim();
        if (lbl.length() > 0) {
          hasAnyLabel = true;
          break;
        }
      }
      if (hasAnyLabel) {
        for (int fn = 0; fn < MAX_FUNCTIONS; fn++) {
          String lbl = functionLabels[currentThrottleIndex][fn];
          lbl.trim();
          if (lbl.length() > 0) {
            listItemsIdx[listItemCount++] = fn;
          }
        }
      } else {
        int maxFallback = (MAX_FUNCTIONS < 29) ? MAX_FUNCTIONS : 29;
        for (int fn = 0; fn < maxFallback; fn++) {
          listItemsIdx[listItemCount++] = fn;
        }
      }
      String sig = "FN|" + String(currentThrottleIndex) + "|" + String(listItemCount);
      if (sig != lastListSignature) {
        lastListSignature = sig;
        listScrollOffset = 0;
        listSelectedIdx = 0;
      } else {
        if (listSelectedIdx >= listItemCount) listSelectedIdx = listItemCount - 1;
        if (listSelectedIdx < 0) listSelectedIdx = 0;
        if (listScrollOffset > listSelectedIdx) listScrollOffset = listSelectedIdx;
        if (listScrollOffset + 4 <= listSelectedIdx) listScrollOffset = listSelectedIdx - 3;
        if (listScrollOffset < 0) listScrollOffset = 0;
      }
      return;
    }
  }

  if (numberOfColumns == 3) {
    for (int col = 0; col < 3; col++) {
      int baseIdx = col * 6;
      for (int row = 1; row <= 4; row++) {
        int idx = baseIdx + row;
        if (oledText[idx].length() > 0 && extractLeadingDigit(oledText[idx]) != 0) {
          listItemsIdx[listItemCount++] = idx;
          hasDigitItem = true;
        }
      }
    }
  } else {
    for (int i = 0; i <= 4; i++) {
      if (oledText[i].length() > 0 && extractLeadingDigit(oledText[i]) != 0) {
        if (isHiddenMenuItem(oledText[i])) continue;
        listItemsIdx[listItemCount++] = i;
        hasDigitItem = true;
      }
    }
    for (int i = 6; i <= 10; i++) {
      if (oledText[i].length() > 0 && extractLeadingDigit(oledText[i]) != 0) {
        if (isHiddenMenuItem(oledText[i])) continue;
        listItemsIdx[listItemCount++] = i;
        hasDigitItem = true;
      }
    }
  }

  if (!hasDigitItem) {
    listItemCount = 0;
    return;
  }

  String sig = oledText[0] + "|" + oledText[1] + "|" + String(listItemCount);
  if (sig != lastListSignature) {
    lastListSignature = sig;
    listScrollOffset = 0;
    listSelectedIdx = 0;
  } else {
    if (listSelectedIdx >= listItemCount) listSelectedIdx = listItemCount - 1;
    if (listSelectedIdx < 0) listSelectedIdx = 0;
    if (listScrollOffset > listSelectedIdx) listScrollOffset = listSelectedIdx;
    if (listScrollOffset + 4 <= listSelectedIdx) listScrollOffset = listSelectedIdx - 3;
    if (listScrollOffset < 0) listScrollOffset = 0;
  }
}

static void drawFnIcon(int fn, int cx, int cy, bool isOn) {
  if (fn == 0) {
    // Lightbulb / Headlight
    uint16_t bulbCol = isOn ? TFT_YELLOW : TFT_WHITE;
    canvas.fillCircle(cx, cy - 2, 4, bulbCol);
    canvas.fillRect(cx - 2, cy + 3, 5, 3, 0xC618);
    if (isOn) {
      canvas.drawLine(cx, cy - 9, cx, cy - 7, TFT_YELLOW);
      canvas.drawLine(cx - 7, cy - 2, cx - 5, cy - 2, TFT_YELLOW);
      canvas.drawLine(cx + 5, cy - 2, cx + 7, cy - 2, TFT_YELLOW);
      canvas.drawLine(cx - 6, cy - 7, cx - 4, cy - 5, TFT_YELLOW);
      canvas.drawLine(cx + 4, cy - 5, cx + 6, cy - 7, TFT_YELLOW);
    }
  } else if (fn == 1) {
    // Bell
    uint16_t bellCol = isOn ? TFT_YELLOW : TFT_WHITE;
    canvas.fillCircle(cx, cy - 7, 1, bellCol);
    canvas.fillCircle(cx, cy - 2, 4, bellCol);
    canvas.fillRect(cx - 4, cy - 2, 9, 5, bellCol);
    canvas.fillRect(cx - 6, cy + 3, 13, 2, bellCol);
    canvas.fillCircle(cx, cy + 6, 1, bellCol);
    if (isOn) {
      canvas.drawLine(cx - 9, cy - 3, cx - 7, cy - 1, TFT_YELLOW);
      canvas.drawLine(cx + 7, cy - 1, cx + 9, cy - 3, TFT_YELLOW);
    }
  } else if (fn == 2) {
    // Horn / Trumpet
    uint16_t hornCol = TFT_WHITE;
    canvas.fillRect(cx - 8, cy - 2, 3, 4, hornCol);
    canvas.fillRect(cx - 5, cy - 1, 7, 2, hornCol);
    canvas.fillTriangle(cx + 1, cy - 1, cx + 7, cy - 6, cx + 7, cy + 6, hornCol);
    canvas.fillTriangle(cx + 1, cy + 1, cx + 1, cy - 1, cx + 7, cy + 6, hornCol);
    if (isOn) {
      canvas.drawLine(cx + 9, cy - 3, cx + 11, cy - 5, TFT_YELLOW);
      canvas.drawLine(cx + 9, cy, cx + 12, cy, TFT_YELLOW);
      canvas.drawLine(cx + 9, cy + 3, cx + 11, cy + 5, TFT_YELLOW);
    }
  }
}

void m5dial_init() {
  auto cfg = M5.config();
  M5Dial.begin(cfg, true, false);
  M5Dial.Display.setBrightness(kBrightActive);

  canvas.setColorDepth(8);
  canvas.createSprite(240, 240);
  canvas.setTextWrap(false);

  lastEncoderDetent = M5Dial.Encoder.read() / 4;
  lastActivityMs = millis();
  screenDimmed = false;
  dropBeforeAcquire = true;
}

void m5dial_render_speed(const String& sLocos,
                         const String& sSpeed,
                         const String& sDirection,
                         bool hasLoco,
                         bool foundNextThrottle,
                         const String& sNextThrottleNo,
                         const String& sNextThrottleSpeedAndDirection) {
  if (suppressSpeedRender) return;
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

  // Non-interactive track power status dot
  uint16_t pwrCol = (trackPower == PowerOn) ? 0x04A0 : ((trackPower == PowerOff) ? kColStop : 0x4208);
  canvas.fillCircle(120, 34, 5, pwrCol);
  canvas.drawCircle(120, 34, 6, kColBtnBorder);

  // Loco name / address (Font4 for short addresses, Font2 for long consists)
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(1);
  canvas.setTextColor(TFT_WHITE, kColBg);
  String locoDisplay = hasLoco ? collapseSpaces(sLocos) : "No Loco";
  if (hasLoco && locoDisplay.length() <= 11) {
    canvas.setFont(&fonts::Font4);
  } else {
    canvas.setFont(&fonts::Font2);
    if (locoDisplay.length() > 16) {
      locoDisplay = locoDisplay.substring(0, 16);
    }
  }
  canvas.drawString(locoDisplay, 120, 58);
  canvas.setFont(&fonts::Font0);

  // Center speed readout
  if (hasLoco) {
    uint16_t dirCol = (currentDirection[currentThrottleIndex] == Forward) ? kColFwd : kColRev;
    uint16_t spdCol = (currentSpeed[currentThrottleIndex] == 0) ? TFT_WHITE : dirCol;

    canvas.setFont(&fonts::FreeSansBold24pt7b);
    canvas.setTextSize(1);
    canvas.setTextColor(spdCol, kColBg);
    canvas.drawString(sSpeed, 120, 104);

    canvas.setFont(&fonts::FreeSansBold12pt7b);
    canvas.setTextSize(1);
    canvas.setTextColor(dirCol, kColBg);
    canvas.drawString(sDirection, 120, 134);
  } else {
    canvas.setFont(&fonts::Font2);
    canvas.setTextSize(1);
    canvas.setTextColor(0x8410, kColBg);
    canvas.drawString("Tap *MENU", 120, 104);
    canvas.setFont(&fonts::Font0);
    canvas.drawString("to select loco", 120, 128);
  }
  canvas.setFont(&fonts::Font0);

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

  // Tactile F0 (Light), F1 (Bell), F2 (Horn) icon buttons on throttle face
  if (hasLoco) {
    for (int fn = 0; fn < 3; fn++) {
      int bx = 38 + fn * 56;
      bool isOn = functionStates[currentThrottleIndex][fn] || (activeDirectFn == fn);
      uint16_t bg = isOn ? ((fn == 2) ? kColRev : kColHighlight) : kColBtnBg;
      uint16_t border = isOn ? TFT_WHITE : kColBtnBorder;
      canvas.fillRoundRect(bx, 148, 52, 24, 5, bg);
      canvas.drawRoundRect(bx, 148, 52, 24, 5, border);
      drawFnIcon(fn, bx + 26, 160, isOn);
    }
  }

  drawBottomBar("*MENU", nullptr, "#FN");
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
    lastArrayIsNumericEntry = false;
    canvas.fillScreen(kColBg);
    canvas.drawCircle(120, 120, 118, kColArcBg);

    // Header
    canvas.setFont(&fonts::Font2);
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextSize(1);
    canvas.fillRoundRect(46, 18, 148, 22, 5, kColHeader);
    canvas.setTextColor(TFT_WHITE, kColHeader);
    canvas.drawString("WiFi Password", 120, 29);

    // SSID subtitle
    String ssidDisp = selectedSsid;
    ssidDisp.trim();
    if (ssidDisp.length() > 20) ssidDisp = ssidDisp.substring(0, 20);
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
      if (pwDisp.length() > 18) {
        canvas.setFont(&fonts::Font0);
        pwDisp = ".." + pwDisp.substring(pwDisp.length() - 24);
      }
      canvas.setTextColor(TFT_WHITE, 0x18E3);
      canvas.drawString(pwDisp, 120, 74);
    }
    canvas.setFont(&fonts::Font0);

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

    drawBottomBar("DEL", "ADD", "GO");
    canvas.pushSprite(&M5Dial.Display, 0, 0);
    return;
  }

  if (isNumericEntryScreen()) {
    listItemCount = 0;
    drawInlineNumericEntry();
    return;
  }
  lastArrayIsNumericEntry = false;

  collectSelectableListItems(numberOfColumns);
  if (listItemCount > 0) {
    canvas.fillScreen(kColBg);
    canvas.drawCircle(120, 120, 118, kColArcBg);

    const int visibleRows = 4;
    canvas.setFont(&fonts::Font2);
    canvas.setTextDatum(ML_DATUM);
    canvas.setTextSize(1);

    for (int r = 0; r < visibleRows; r++) {
      int itemPos = listScrollOffset + r;
      if (itemPos >= listItemCount) break;
      int idx = listItemsIdx[itemPos];
      int x = (r == 0) ? 46 : 26;
      int y = 32 + r * 33;
      int w = (r == 0) ? 148 : 188;
      int h = 29;

      bool isFocused = (itemPos == listSelectedIdx);
      String txt;
      uint16_t bg = 0x18E3;
      if (listIsUnifiedFunctions) {
        int fn = idx;
        bool isOn = functionStates[currentThrottleIndex][fn] || (activeDirectFn == fn);
        bg = isOn ? kColHighlight : 0x18E3;
        String lbl = functionLabels[currentThrottleIndex][fn];
        lbl.trim();
        txt = (lbl.length() > 0) ? ("F" + String(fn) + " " + lbl) : ("F" + String(fn));
      } else {
        bool isInverted = oledTextInvert[idx];
        txt = stripLeadingDigitPrefix(collapseSpaces(oledText[idx]));
        bg = isInverted ? kColHighlight : 0x18E3;
        if (menuIsShowing && keypadUseType == KEYPAD_USE_OPERATION) {
          if (txt == "Add Loco") {
            txt = "Select Loco";
          } else if (txt == "Drop Loco") {
            txt = "Release Loco";
          } else if (txt == "Trk Power") {
            if (trackPower == PowerOn) {
              txt = "Trk Power: ON";
              if (!isInverted) bg = 0x0320;
            } else if (trackPower == PowerOff) {
              txt = "Trk Power: OFF";
              if (!isInverted) bg = 0x6000;
            }
          }
        }
      }
      uint16_t fg = TFT_WHITE;
      uint16_t border = isFocused ? TFT_WHITE : kColBtnBorder;

      canvas.fillRoundRect(x, y, w, h, 7, bg);
      canvas.drawRoundRect(x, y, w, h, 7, border);
      if (isFocused) {
        canvas.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 6, kColFwd);
      }

      int maxChars = (r == 0) ? 17 : 21;
      if (txt.length() > maxChars) txt = txt.substring(0, maxChars);
      canvas.setTextColor(fg, bg);
      canvas.drawString(txt, x + 8, y + h / 2);
    }

    canvas.setFont(&fonts::Font0);
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextColor(0xAD55, kColBg);
    bool isSingleBackList = listIsUnifiedFunctions || (menuIsShowing && keypadUseType == KEYPAD_USE_OPERATION);
    if (listIsUnifiedFunctions) {
      lastRenderedFnMask = buildFunctionStateMask();
    }
    if (listItemCount > visibleRows) {
      int startItem = listScrollOffset + 1;
      int endItem = min(listScrollOffset + visibleRows, listItemCount);
      canvas.drawString(String(startItem) + "-" + String(endItem) + " of " + String(listItemCount) + "  (turn dial)", 120, 168);
    } else if (!listIsUnifiedFunctions) {
      String hint = oledText[5];
      hint.trim();
      if (hint.length() > 26) hint = hint.substring(0, 26);
      if (hint.length() > 0) canvas.drawString(hint, 120, 168);
    }
    if (isSingleBackList) {
      drawBottomBar("Back", nullptr, nullptr);
    } else {
      drawBottomBar("* Back", nullptr, "# Next");
    }

    canvas.pushSprite(&M5Dial.Display, 0, 0);
    return;
  }

  // Clean circular Startup / Wi-Fi / Status screen
  canvas.fillScreen(kColBg);
  canvas.drawCircle(120, 120, 117, kColHighlight);
  canvas.drawCircle(120, 120, 116, kColArcBg);

  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(1);

  String title = collapseSpaces(oledText[0]);
  if (title.length() > 22) title = title.substring(0, 22);
  if (title.length() > 0) {
    canvas.setFont(title.length() <= 14 ? &fonts::Font4 : &fonts::Font2);
    canvas.setTextColor(TFT_WHITE, kColBg);
    canvas.drawString(title, 120, 58);
  }

  String ver = collapseSpaces(oledText[6]);
  if (ver.length() > 0 && ver.startsWith("v")) {
    canvas.setFont(&fonts::Font2);
    canvas.setTextColor(0xAD55, kColBg);
    canvas.drawString(ver, 120, 82);
    canvas.drawFastHLine(44, 94, 152, kColArcBg);
  } else if (title.length() > 0) {
    canvas.drawFastHLine(44, 78, 152, kColArcBg);
  }

  String lines[4];
  int lineCount = 0;
  int dotCount = 0;
  for (int i = 1; i <= 4; i++) {
    String s = collapseSpaces(oledText[i]);
    if (s.length() == 0) continue;
    if (isDotsOnly(s)) {
      for (unsigned int k = 0; k < s.length(); k++) {
        if (s.charAt(k) == '.') dotCount++;
      }
      continue;
    }
    if (lineCount < 4) {
      lines[lineCount++] = s;
    }
  }
  if (ver.length() > 0 && !ver.startsWith("v") && lineCount < 4) {
    lines[lineCount++] = ver;
  }

  int startY = (lineCount <= 1) ? 128 : ((lineCount == 2) ? 116 : 108);
  for (int i = 0; i < lineCount && i < 3; i++) {
    String s = lines[i];
    uint16_t col = TFT_WHITE;
    if (s.indexOf("Connected") >= 0 || s.indexOf("Enabled") >= 0) {
      col = kColFwd;
    } else if (s.indexOf("failed") >= 0 || s.indexOf("No ") >= 0 || s.indexOf("low") >= 0 || s.indexOf("Disabled") >= 0) {
      col = kColStop;
    } else if (s.indexOf("Sleep") >= 0 || s.indexOf("Trying") >= 0) {
      col = TFT_YELLOW;
    }

    if (s.length() <= 12) {
      canvas.setFont(&fonts::Font4);
    } else if (s.length() <= 28) {
      canvas.setFont(&fonts::Font2);
    } else {
      canvas.setFont(&fonts::Font0);
      if (s.length() > 30) s = s.substring(0, 30);
    }
    canvas.setTextColor(col, kColBg);
    canvas.drawString(s, 120, startY + i * 26);
  }

  if (dotCount > 0) {
    int activeDot = (dotCount - 1) % 5;
    int dotY = (oledText[5].length() > 0) ? 166 : 186;
    for (int d = 0; d < 5; d++) {
      int dx = 84 + d * 18;
      uint16_t dCol = (d <= activeDot) ? kColFwd : kColArcBg;
      canvas.fillCircle(dx, dotY, 5, dCol);
    }
  }

  canvas.setFont(&fonts::Font0);
  if (oledText[5].length() > 0) {
    drawBottomBar("* Back", nullptr, "# Next");
  }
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

  if (currentScreenMode == SCREEN_ARRAY && listIsUnifiedFunctions && !keypadOverlayActive) {
    if (buildFunctionStateMask() != lastRenderedFnMask) {
      redrawCurrentScreen();
    }
  }

  // 1. Rotary encoder (4 counts per physical detent on M5Dial)
  long rawPos = M5Dial.Encoder.read();
  long detent = rawPos / 4;
  if (detent != lastEncoderDetent) {
    long delta = detent - lastEncoderDetent;
    lastEncoderDetent = detent;
    markUserActivity();

    if ((millis() - lastBezelButtonPressMs) >= ROTARY_ENCODER_DEBOUNCE_TIME) {
      if (currentScreenMode == SCREEN_ARRAY && !lastArrayIsPassword && !lastArrayIsNumericEntry && listItemCount > 0) {
        int dir = (delta > 0) ? 1 : -1;
        int nextIdx = listSelectedIdx + dir;
        if (nextIdx < 0) nextIdx = 0;
        if (nextIdx >= listItemCount) nextIdx = listItemCount - 1;
        if (nextIdx != listSelectedIdx) {
          listSelectedIdx = nextIdx;
          if (listSelectedIdx < listScrollOffset) listScrollOffset = listSelectedIdx;
          if (listSelectedIdx >= listScrollOffset + 4) listScrollOffset = listSelectedIdx - 3;
          M5Dial.Speaker.tone(3200, 8);
          redrawCurrentScreen();
        }
      } else if (encoderUseType == ENCODER_USE_OPERATION) {
        char throttleChar = '0' + currentThrottleIndex;
        if (wiThrottleProtocol.getNumberOfLocomotives(throttleChar) > 0) {
          int prevSpeed = currentSpeed[currentThrottleIndex];
          int step = computeVelocitySpeedStep(delta, millis());
          encoderSpeedChange(delta > 0, step);
          int newSpeed = currentSpeed[currentThrottleIndex];
          if (newSpeed == 0 && prevSpeed > 0) {
            M5Dial.Speaker.tone(1800, 35);
          } else if (newSpeed != prevSpeed) {
            M5Dial.Speaker.tone(2400 + newSpeed * 12, 6);
          }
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
    markUserActivity();
    if (encoderUseType == ENCODER_USE_OPERATION) {
      M5Dial.Speaker.tone(2500, 40);
      speedEstop();
    }
  }
  if (M5Dial.BtnA.wasReleased()) {
    markUserActivity();
    if (!longPressEstopFired) {
      lastBezelButtonPressMs = millis();
      if (currentScreenMode == SCREEN_ARRAY && !lastArrayIsPassword && !lastArrayIsNumericEntry && listItemCount > 0 && listSelectedIdx >= 0 && listSelectedIdx < listItemCount) {
        if (listIsUnifiedFunctions) {
          int fn = listItemsIdx[listSelectedIdx];
          M5Dial.Speaker.tone(4000, 15);
          suppressSpeedRender = true;
          doFunction(currentThrottleIndex, fn, true);
          doFunction(currentThrottleIndex, fn, false);
          suppressSpeedRender = false;
          redrawCurrentScreen();
        } else {
          M5Dial.Speaker.tone(4000, 15);
          bool isReleaseLoco = menuIsShowing && keypadUseType == KEYPAD_USE_OPERATION &&
                               stripLeadingDigitPrefix(collapseSpaces(oledText[listItemsIdx[listSelectedIdx]])) == "Drop Loco";
          char d = extractLeadingDigit(oledText[listItemsIdx[listSelectedIdx]]);
          if (d != 0) {
            doKeyPress(d, true);
            doKeyPress(d, false);
            if (isReleaseLoco) {
              doKeyPress('#', true);
              doKeyPress('#', false);
            }
          }
        }
      } else {
        Direction prevDir = currentDirection[currentThrottleIndex];
        rotary_onButtonClick();
        if (currentScreenMode == SCREEN_SPEED && currentDirection[currentThrottleIndex] != prevDir) {
          M5Dial.Speaker.tone((currentDirection[currentThrottleIndex] == Forward) ? 4400 : 2800, 25);
        } else {
          M5Dial.Speaker.tone(4000, 15);
        }
      }
    }
    longPressEstopFired = false;
  }

  // 3. Capacitive touch (FT3267)
  auto t = M5Dial.Touch.getDetail();

  if (t.wasPressed()) {
    if (markUserActivity()) {
      touchWakeConsumed = true;
      return;
    }
    touchWakeConsumed = false;
  }
  if (touchWakeConsumed) {
    if (t.wasReleased()) touchWakeConsumed = false;
    return;
  }

  // Always release any held momentary function regardless of screen transition
  if (activeFunctionKey != 0) {
    if (t.wasReleased() || !t.isPressed()) {
      char rel = activeFunctionKey;
      activeFunctionKey = 0;
      doKeyPress(rel, false);
    }
    return;
  }

  // Always release any held F0/F1/F2 throttle-face or unified-function-list button
  if (activeDirectFn >= 0) {
    if (t.wasReleased() || !t.isPressed()) {
      int fn = activeDirectFn;
      activeDirectFn = -1;
      bool stayOnFnList = (currentScreenMode == SCREEN_ARRAY && listIsUnifiedFunctions);
      if (stayOnFnList) suppressSpeedRender = true;
      doFunction(currentThrottleIndex, fn, false);
      if (stayOnFnList) {
        suppressSpeedRender = false;
        redrawCurrentScreen();
      }
    }
    return;
  }

  // Auto-dim backlight after inactivity
  if (!screenDimmed && (millis() - lastActivityMs >= kDimTimeoutMs)) {
    M5Dial.Display.setBrightness(kBrightDim);
    screenDimmed = true;
  }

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
        M5DialScreenMode prevScreen = currentScreenMode;
        doKeyPress(k, true);
        if (keypadUseType != prevUseType || currentScreenMode != prevScreen) {
          keypadOverlayActive = false;
          redrawCurrentScreen();
        }
      }
    } else if (t.wasReleased() && activeTouchKey != 0) {
      char releasedKey = activeTouchKey;
      activeTouchKey = 0;
      int prevUseType = keypadUseType;
      M5DialScreenMode prevScreen = currentScreenMode;
      doKeyPress(releasedKey, false);
      if (keypadUseType != prevUseType || currentScreenMode != prevScreen) {
        keypadOverlayActive = false;
        redrawCurrentScreen();
      } else if (keypadOverlayActive) {
        drawKeypadOverlay();
      }
    }
    return;
  }

  // Always-visible inline numeric keypad (Add/Drop Loco, Function #, Turnout #, Route #, IP:Port)
  if (currentScreenMode == SCREEN_ARRAY && lastArrayIsNumericEntry) {
    if (t.wasPressed()) {
      char k = hitTestInlineKeypad(t.x, t.y);
      if (k == 'B') {
        M5Dial.Speaker.tone(3200, 10);
        activeInlineKey = 'B';
        if (keypadUseType == KEYPAD_USE_ENTER_WITHROTTLE_SERVER) {
          doKeyPress('*', true);
          doKeyPress('*', false);
        } else if (menuCommand.length() > 1) {
          menuCommand.remove(menuCommand.length() - 1);
          writeOledMenu(menuCommand, true);
        }
      } else if (k != 0) {
        M5Dial.Speaker.tone(3500, 12);
        activeInlineKey = k;
        drawInlineNumericEntry();
        doKeyPress(k, true);
      }
    } else if (t.wasReleased() && activeInlineKey != 0) {
      char releasedKey = activeInlineKey;
      activeInlineKey = 0;
      if (releasedKey != 'B') {
        doKeyPress(releasedKey, false);
      }
      if (currentScreenMode == SCREEN_ARRAY && lastArrayIsNumericEntry) {
        drawInlineNumericEntry();
      }
    }
    return;
  }

  // Press-and-hold momentary functions on the unified Function list screen
  if (currentScreenMode == SCREEN_ARRAY && !lastArrayIsPassword && !lastArrayIsNumericEntry &&
      listItemCount > 0 && listIsUnifiedFunctions) {
    if (t.wasPressed()) {
      for (int r = 0; r < 4; r++) {
        int itemPos = listScrollOffset + r;
        if (itemPos >= listItemCount) break;
        int bx = (r == 0) ? 42 : 24;
        int bw = (r == 0) ? 156 : 192;
        int by = 32 + r * 33;
        if (t.x >= bx && t.x <= bx + bw && t.y >= by && t.y <= by + 29) {
          listSelectedIdx = itemPos;
          int fn = listItemsIdx[itemPos];
          activeDirectFn = fn;
          M5Dial.Speaker.tone(3500, 12);
          suppressSpeedRender = true;
          doFunction(currentThrottleIndex, fn, true);
          suppressSpeedRender = false;
          redrawCurrentScreen();
          return;
        }
      }
    }
  }

  // Non-overlay touch handling (immediate tap on press)
  if (t.wasPressed()) {
    int tx = t.x;
    int ty = t.y;

    // Bottom bar hit-testing (shared across Speed and Array screens)
    if (ty >= 174 && ty <= 216) {
      bool isSingleBackList = (currentScreenMode == SCREEN_ARRAY) && !lastArrayIsPassword &&
                              !lastArrayIsNumericEntry && listItemCount > 0 &&
                              (listIsUnifiedFunctions || (menuIsShowing && keypadUseType == KEYPAD_USE_OPERATION));
      if (isSingleBackList) {
        if (tx >= 64 && tx <= 176) {
          M5Dial.Speaker.tone(3500, 12);
          doKeyPress('*', true);
          doKeyPress('*', false);
          return;
        }
        return;
      }
      bool hasMidBtn = (currentScreenMode == SCREEN_ARRAY) && lastArrayIsPassword;
      if (hasMidBtn) {
        if (tx >= 28 && tx <= 88) {
          M5Dial.Speaker.tone(3500, 12);
          doKeyPress('*', true);
          doKeyPress('*', false);
          return;
        } else if (tx >= 90 && tx <= 150) {
          M5Dial.Speaker.tone(3500, 12);
          rotary_onButtonClick();
          return;
        } else if (tx >= 152 && tx <= 212) {
          M5Dial.Speaker.tone(3500, 12);
          doKeyPress('#', true);
          doKeyPress('#', false);
          return;
        }
      } else {
        if (tx >= 34 && tx <= 118) {
          M5Dial.Speaker.tone(3500, 12);
          doKeyPress('*', true);
          doKeyPress('*', false);
          return;
        } else if (tx >= 122 && tx <= 206) {
          M5Dial.Speaker.tone(3500, 12);
          doKeyPress('#', true);
          doKeyPress('#', false);
          return;
        }
      }
    }

    if (currentScreenMode == SCREEN_SPEED) {
      // Tactile F0, F1, F2 buttons on throttle face
      if (lastSpeedHasLoco && ty >= 145 && ty <= 174) {
        int fn = -1;
        if (tx >= 36 && tx <= 91) fn = 0;
        else if (tx >= 92 && tx <= 147) fn = 1;
        else if (tx >= 148 && tx <= 204) fn = 2;
        if (fn >= 0) {
          activeDirectFn = fn;
          M5Dial.Speaker.tone(3600, 12);
          doFunction(currentThrottleIndex, fn, true);
          return;
        }
      }
      // Center speed readout -> stop / toggle direction
      if (ty >= 70 && ty <= 143 && tx >= 60 && tx <= 180) {
        M5Dial.Speaker.tone(4000, 15);
        rotary_onButtonClick();
        return;
      }
    } else if (lastArrayIsPassword) {
      // Dedicated password character picker hit-testing
      if (ty >= 96 && ty <= 152) {
        if (tx >= 18 && tx <= 66) {
          M5Dial.Speaker.tone(3200, 10);
          stepPasswordChar(-1);
          return;
        } else if (tx >= 70 && tx <= 170) {
          M5Dial.Speaker.tone(4000, 15);
          rotary_onButtonClick();
          return;
        } else if (tx >= 174 && tx <= 222) {
          M5Dial.Speaker.tone(3200, 10);
          stepPasswordChar(1);
          return;
        }
      }
    } else if (listItemCount > 0 && !listIsUnifiedFunctions) {
      // Large 4-row scrollable list hit-testing
      for (int r = 0; r < 4; r++) {
        int itemPos = listScrollOffset + r;
        if (itemPos >= listItemCount) break;
        int bx = (r == 0) ? 42 : 24;
        int bw = (r == 0) ? 156 : 192;
        int by = 32 + r * 33;
        if (tx >= bx && tx <= bx + bw && ty >= by && ty <= by + 29) {
          listSelectedIdx = itemPos;
          bool isReleaseLoco = menuIsShowing && keypadUseType == KEYPAD_USE_OPERATION &&
                               stripLeadingDigitPrefix(collapseSpaces(oledText[listItemsIdx[itemPos]])) == "Drop Loco";
          char d = extractLeadingDigit(oledText[listItemsIdx[itemPos]]);
          if (d != 0) {
            M5Dial.Speaker.tone(3500, 12);
            doKeyPress(d, true);
            doKeyPress(d, false);
            if (isReleaseLoco) {
              doKeyPress('#', true);
              doKeyPress('#', false);
            }
          }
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
            if (tx >= bx && tx <= bx + colW - 4 && ty >= by && ty <= by + 26) {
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
            if (tx >= bx && tx <= bx + colW && ty >= by && ty <= by + rowH) {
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
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_14, 0);  // FT3267 touch INT for USB wake
  M5Dial.Power.powerOff();
  esp_deep_sleep_start();
}

#endif  // TARGET_M5DIAL
