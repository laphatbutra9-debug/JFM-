/*
 * JFM SMART GAUGE - ESP32-2432S028 (CYD) 2.8" ILI9341 + XPT2046
 * File: JFM_Smart_Gauge/JFM_Smart_Gauge.ino
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <XPT2046_Touchscreen.h>

// ================= CONFIG =================
static const bool DEMO_MODE = true;

// CYD Touch Pins (XPT2046) - isolated from TFT SPI
#define TOUCH_CS   33
#define TOUCH_IRQ  36
#define TOUCH_CLK  25
#define TOUCH_MOSI 32
#define TOUCH_MISO 39

// CYD Backlight Pin
#define TFT_BL_PIN 21

// Colors (High-contrast dark neon)
#define COL_BG       0x0843
#define COL_CARD     0x10A6
#define COL_CYAN     0x07FF
#define COL_GREEN    0x07E0
#define COL_YELLOW   0xFFE0
#define COL_RED      0xF800
#define COL_ORANGE   0xFD20
#define COL_WHITE    0xFFFF
#define COL_GRAY     0x8410
#define COL_BORDER   0x2C7E

TFT_eSPI tft = TFT_eSPI();
SPIClass touchSPI(VSPI);
XPT2046_Touchscreen ts(TOUCH_CS, TOUCH_IRQ);
WebServer server(80);
Preferences prefs;

// ================= STATE =================
enum ScreenID {
  SCR_MENU = 0,
  SCR_GAUGE,
  SCR_FUEL,
  SCR_MAP,
  SCR_LOGGER,
  SCR_DIAG,
  SCR_PERF,
  SCR_SETUP_1,
  SCR_SETUP_2
};

ScreenID currentScreen = SCR_MENU;
uint8_t gaugeStyle = 0; // 0..4 (5 styles)
bool e20Mode = true;
bool apEnabled = true;

// Setup & NVS values
uint8_t brightnessPct = 100; // 15, 50, 100
bool rpmAlertOn = true;
int rpmAlertVal = 9500;
bool tempAlertOn = true;
int tempAlertVal = 105;
uint8_t gearMode = 0; // 0: MT 1-4, 1: AT

// Logger state
bool isRecording = false;
bool hasExistingLog = true;
bool showOverwriteModal = false;
uint16_t logSec = 84; // 01:24

// Perf timer state
bool timerRunning = false;
unsigned long timerStartMs = 0;
float t0_60 = 2.14f;
float t0_100 = 4.82f;
float t60_100 = 2.68f;

// Live ECU / Demo telemetry
int rpmVal = 6850;
int speedVal = 112;
int tempVal = 88;
float afrVal = 13.8f;
int tpsVal = 78;
float voltVal = 14.2f;
uint8_t gearVal = 4;

// DTC sample list
struct DTCItem { const char* code; const char* desc; };
DTCItem dtcs[2] = {
  {"P0118", "ECT HIGH"},
  {"P0122", "TPS LOW"}
};
uint8_t dtcCount = 2;

unsigned long lastUiTick = 0;
unsigned long lastTouchMs = 0;

// ================= HELPERS =================
void applyBrightness() {
  uint8_t duty = map(brightnessPct, 0, 100, 0, 255);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcAttach(TFT_BL_PIN, 5000, 8);
  ledcWrite(TFT_BL_PIN, duty);
#else
  ledcSetup(0, 5000, 8);
  ledcAttachPin(TFT_BL_PIN, 0);
  ledcWrite(0, duty);
#endif
}

void loadPrefs() {
  prefs.begin("jfm_gauge", true);
  brightnessPct = prefs.getUChar("bright", 100);
  rpmAlertOn    = prefs.getBool("rpm_on", true);
  rpmAlertVal   = prefs.getInt("rpm_val", 9500);
  tempAlertOn   = prefs.getBool("tmp_on", true);
  tempAlertVal  = prefs.getInt("tmp_val", 105);
  gearMode      = prefs.getUChar("gear_m", 0);
  gaugeStyle    = prefs.getUChar("g_style", 0);
  e20Mode       = prefs.getBool("e20", true);
  prefs.end();
}

void savePrefs() {
  prefs.begin("jfm_gauge", false);
  prefs.putUChar("bright", brightnessPct);
  prefs.putBool("rpm_on", rpmAlertOn);
  prefs.putInt("rpm_val", rpmAlertVal);
  prefs.putBool("tmp_on", tempAlertOn);
  prefs.putInt("tmp_val", tempAlertVal);
  prefs.putUChar("gear_m", gearMode);
  prefs.putUChar("g_style", gaugeStyle);
  prefs.putBool("e20", e20Mode);
  prefs.end();
}

void drawHeader(const char* title, const char* leftBtn, bool showNext = false, const char* rightBtn = "NEXT >") {
  tft.fillRect(0, 0, 320, 34, COL_BG);
  tft.drawFastHLine(0, 34, 320, COL_BORDER);

  // Left button
  tft.fillRoundRect(6, 5, 62, 24, 5, COL_CARD);
  tft.drawRoundRect(6, 5, 62, 24, 5, COL_CYAN);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_CYAN, COL_CARD);
  tft.drawString(leftBtn, 37, 17, 2);

  // Title
  tft.setTextColor(COL_WHITE, COL_BG);
  tft.drawString(title, 162, 17, 2);

  // Right status / button
  if (showNext) {
    tft.fillRoundRect(250, 5, 64, 24, 5, COL_CARD);
    tft.drawRoundRect(250, 5, 64, 24, 5, COL_GREEN);
    tft.setTextColor(COL_GREEN, COL_CARD);
    tft.drawString(rightBtn, 282, 17, 2);
  } else {
    tft.setTextDatum(MR_DATUM);
    tft.setTextColor(apEnabled ? COL_GREEN : COL_GRAY, COL_BG);
    tft.drawString(apEnabled ? "AP:ON" : "AP:OFF", 314, 17, 1);
  }
}

void drawCard(int x, int y, int w, int h, uint16_t borderCol, uint16_t fillCol = COL_CARD) {
  tft.fillRoundRect(x, y, w, h, 8, fillCol);
  tft.drawRoundRect(x, y, w, h, 8, borderCol);
}

// ================= SCREENS =================
void drawMenu() {
  tft.fillScreen(COL_BG);
  drawHeader("JFM SMART GAUGE", "< BACK");

  const char* labels[6][2] = {
    {"1. GAUGE", "MAIN"},
    {"2. FUEL", "RICH-LEAN"},
    {"3. MAP", "TPSxRPM"},
    {"4. LOGGER", "REC LOG"},
    {"5. DIAG", "DTC READ"},
    {"6. PERF", "0-100"}
  };
  int idx = 0;
  for (int r = 0; r < 2; r++) {
    for (int c = 0; c < 3; c++) {
      int x = 6 + c * 104;
      int y = 40 + r * 66;
      drawCard(x, y, 100, 60, COL_CYAN);
      tft.setTextDatum(MC_DATUM);
      tft.setTextColor(COL_WHITE, COL_CARD);
      tft.drawString(labels[idx][0], x + 50, y + 22, 2);
      tft.setTextColor(COL_CYAN, COL_CARD);
      tft.drawString(labels[idx][1], x + 50, y + 44, 1);
      idx++;
    }
  }
  drawCard(6, 178, 308, 54, COL_CYAN);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("7. CYD SETUP / SHIFT", 160, 198, 2);
  tft.setTextColor(COL_GRAY, COL_CARD);
  tft.drawString("192.168.4.1  |  STYLE SWITCH", 160, 218, 1);
}

void drawGauge() {
  tft.fillScreen(COL_BG);
  const char* styleNames[5] = {
    "STYLE 1: RACING BAR",
    "STYLE 2: CIRCULAR",
    "STYLE 3: DRAG BIG",
    "STYLE 4: F1 / MOTOGP",
    "STYLE 5: DARK HUD"
  };
  drawHeader(styleNames[gaugeStyle], "< MENU", true, "NEXT");

  if (gaugeStyle == 0) {
    // Racing bar
    int barW = map(constrain(rpmVal, 0, 10000), 0, 10000, 0, 300);
    tft.drawRect(10, 44, 300, 22, COL_GRAY);
    uint16_t barCol = (rpmVal >= rpmAlertVal) ? COL_RED : (rpmVal > 7000 ? COL_YELLOW : COL_GREEN);
    tft.fillRect(11, 45, barW, 20, barCol);

    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_WHITE, COL_BG);
    tft.drawNumber(rpmVal, 160, 104, 7);
    tft.setTextColor(COL_CYAN, COL_BG);
    tft.drawString("RPM", 275, 118, 2);

    drawCard(8, 152, 73, 76, COL_BORDER);
    drawCard(85, 152, 73, 76, COL_BORDER);
    drawCard(162, 152, 73, 76, COL_BORDER);
    drawCard(239, 152, 73, 76, COL_BORDER);
    tft.setTextColor(COL_GRAY, COL_CARD);
    tft.drawString("SPD", 44, 166, 1);
    tft.drawString("TMP", 121, 166, 1);
    tft.drawString("AFR", 198, 166, 1);
    tft.drawString("TPS", 275, 166, 1);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawNumber(speedVal, 44, 198, 4);
    tft.drawNumber(tempVal, 121, 198, 4);
    tft.setTextColor(COL_GREEN, COL_CARD);
    tft.drawFloat(afrVal, 1, 198, 198, 4);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawNumber(tpsVal, 275, 198, 4);
  } else if (gaugeStyle == 1) {
    // Circular tacho
    int cx = 82, cy = 136, r = 62;
    tft.drawCircle(cx, cy, r, COL_CYAN);
    tft.drawCircle(cx, cy, r - 1, COL_BORDER);
    float ang = map(constrain(rpmVal, 0, 10000), 0, 10000, -220, 40) * DEG_TO_RAD;
    int px = cx + cos(ang) * (r - 10);
    int py = cy + sin(ang) * (r - 10);
    tft.drawLine(cx, cy, px, py, COL_RED);
    tft.fillCircle(cx, cy, 5, COL_WHITE);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_WHITE, COL_BG);
    tft.drawNumber(rpmVal, cx, cy + 32, 2);

    drawCard(158, 44, 154, 184, COL_BORDER);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(COL_CYAN, COL_CARD);
    tft.drawString("GEAR: " + String(gearVal), 168, 56, 2);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawString("SPD:  " + String(speedVal) + " km/h", 168, 92, 2);
    tft.drawString("TMP:  " + String(tempVal) + " C", 168, 126, 2);
    tft.setTextColor(COL_GREEN, COL_CARD);
    tft.drawString("AFR:  " + String(afrVal, 1), 168, 160, 2);
    tft.setTextColor(COL_YELLOW, COL_CARD);
    tft.drawString("TPS:  " + String(tpsVal) + "%", 168, 194, 2);
  } else if (gaugeStyle == 2) {
    // Drag big numbers
    drawCard(8, 44, 214, 116, COL_CYAN);
    drawCard(228, 44, 84, 116, (rpmVal >= rpmAlertVal) ? COL_RED : COL_ORANGE);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawNumber(rpmVal, 115, 96, 7);
    tft.setTextColor(COL_GRAY, COL_CARD);
    tft.drawString("RPM", 115, 142, 2);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawNumber(gearVal, 270, 96, 7);
    tft.setTextColor(COL_ORANGE, COL_CARD);
    tft.drawString("GEAR", 270, 142, 2);

    drawCard(8, 168, 304, 62, COL_BORDER);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawString("SPD " + String(speedVal) + "  TMP " + String(tempVal) + "C  AFR " + String(afrVal, 1) + "  " + String(voltVal, 1) + "V", 160, 199, 2);
  } else if (gaugeStyle == 3) {
    // F1 / MotoGP
    for (int i = 0; i < 10; i++) {
      uint16_t c = (i < 4) ? COL_GREEN : (i < 8 ? COL_YELLOW : COL_RED);
      int lit = map(rpmVal, 0, 10000, 0, 10);
      tft.fillCircle(35 + i * 27, 50, 8, (i < lit) ? c : COL_CARD);
      tft.drawCircle(35 + i * 27, 50, 8, COL_BORDER);
    }
    drawCard(108, 68, 104, 128, COL_CYAN);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawNumber(gearVal, 160, 136, 7);
    tft.setTextColor(COL_CYAN, COL_CARD);
    tft.drawString("GEAR", 160, 84, 2);

    tft.setTextColor(COL_WHITE, COL_BG);
    tft.drawNumber(speedVal, 54, 108, 4);
    tft.drawNumber(rpmVal, 266, 108, 4);
    tft.setTextColor(COL_GREEN, COL_BG);
    tft.drawFloat(afrVal, 1, 54, 168, 4);
    tft.setTextColor(COL_YELLOW, COL_BG);
    tft.drawNumber(tempVal, 266, 168, 4);
    tft.drawFastHLine(8, 206, 304, COL_BORDER);
    tft.setTextColor(COL_GRAY, COL_BG);
    tft.drawString("TPS " + String(tpsVal) + "%   VOLT " + String(voltVal, 1) + "V   " + (e20Mode ? "E20" : "GAS"), 160, 222, 2);
  } else {
    // Minimal dark HUD
    int w = map(constrain(rpmVal, 0, 10000), 0, 10000, 0, 300);
    tft.fillRect(10, 44, w, 10, COL_CYAN);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_WHITE, COL_BG);
    tft.drawNumber(speedVal, 148, 124, 8);
    tft.setTextColor(COL_GRAY, COL_BG);
    tft.drawString("km/h", 272, 142, 2);
    tft.setTextColor(COL_CYAN, COL_BG);
    tft.drawString(String(rpmVal) + " RPM", 160, 184, 4);
    tft.drawFastHLine(0, 212, 320, COL_BORDER);
    tft.setTextColor(COL_GRAY, COL_BG);
    tft.drawString("G:" + String(gearVal) + "  TMP:" + String(tempVal) + "C  AFR:" + String(afrVal, 1) + "  " + String(voltVal, 1) + "V", 160, 226, 1);
  }
}

void drawFuel() {
  tft.fillScreen(COL_BG);
  drawHeader("2. FUEL CHECK", "< MENU");

  const char* titles[3] = {"LOW", "MID", "HIGH"};
  const char* vals[3]   = {"12.4", "13.8", "14.9"};
  const char* subs[3]   = {"RICH", "OK", "LEAN"};
  uint16_t cols[3]      = {COL_RED, COL_GREEN, COL_YELLOW};

  for (int i = 0; i < 3; i++) {
    int x = 8 + i * 103;
    drawCard(x, 44, 98, 186, cols[i]);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(cols[i], COL_CARD);
    tft.drawString(titles[i], x + 49, 74, 2);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawString(vals[i], x + 49, 134, 4);
    tft.setTextColor(cols[i], COL_CARD);
    tft.drawString(subs[i], x + 49, 192, 2);
  }
}

void drawMap() {
  tft.fillScreen(COL_BG);
  drawHeader("3. GRAPH MAP", "< MENU");

  const char* colsHdr[5] = {"2k", "4k", "6k", "8k", "10k"};
  const char* rowsHdr[4] = {"100%", "75%", "50%", "25%"};
  float mapTbl[4][5] = {
    {12.8f, 12.5f, 12.2f, 12.0f, 11.8f},
    {13.6f, 13.2f, 12.9f, 12.4f, 12.1f},
    {14.7f, 14.2f, 13.5f, 13.2f, 12.6f},
    {14.7f, 14.7f, 14.4f, 13.8f, 13.5f}
  };

  tft.setTextDatum(MC_DATUM);
  for (int c = 0; c < 5; c++) {
    tft.setTextColor(COL_CYAN, COL_BG);
    tft.drawString(colsHdr[c], 76 + c * 48, 48, 2);
  }
  for (int r = 0; r < 4; r++) {
    tft.setTextColor(COL_GRAY, COL_BG);
    tft.drawString(rowsHdr[r], 28, 76 + r * 40, 2);
    for (int c = 0; c < 5; c++) {
      float v = mapTbl[r][c];
      uint16_t bg = (v < 12.7f) ? COL_RED : (v < 13.9f ? COL_YELLOW : COL_GREEN);
      int x = 54 + c * 48;
      int y = 60 + r * 40;
      tft.fillRoundRect(x, y, 44, 34, 4, bg);
      if (r == 1 && c == 2) tft.drawRoundRect(x - 1, y - 1, 46, 36, 5, COL_CYAN);
      tft.setTextColor(COL_BG, bg);
      tft.drawFloat(v, 1, x + 22, y + 17, 2);
    }
  }
}

void drawLogger() {
  tft.fillScreen(COL_BG);
  drawHeader("4. LOGGER", "< MENU");

  drawCard(8, 42, 148, 62, COL_BORDER);
  drawCard(164, 42, 148, 62, COL_BORDER);
  drawCard(8, 110, 148, 62, COL_BORDER);
  drawCard(164, 110, 148, 62, COL_BORDER);

  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_GRAY, COL_CARD);
  tft.drawString("RPM", 82, 54, 1);
  tft.drawString("SPEED", 238, 54, 1);
  tft.drawString("AFR", 82, 122, 1);
  tft.drawString("TEMP", 238, 122, 1);

  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawNumber(rpmVal, 82, 82, 4);
  tft.drawNumber(speedVal, 238, 82, 4);
  tft.setTextColor(COL_GREEN, COL_CARD);
  tft.drawFloat(afrVal, 1, 82, 150, 4);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawNumber(tempVal, 238, 150, 4);

  // Timeline
  tft.setTextColor(COL_CYAN, COL_BG);
  tft.drawString("01:24", 26, 188, 2);
  tft.drawString("03:00", 292, 188, 2);
  tft.fillRect(58, 184, 204, 8, COL_CARD);
  tft.fillRect(58, 184, map(logSec, 0, 180, 0, 204), 8, COL_CYAN);

  // Bottom buttons
  drawCard(8, 202, 96, 32, COL_CYAN);
  drawCard(112, 202, 96, 32, isRecording ? COL_RED : COL_GREEN);
  drawCard(216, 202, 96, 32, COL_CYAN);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("< PREV", 56, 218, 2);
  tft.drawString(isRecording ? "STOP" : "REC", 160, 218, 2);
  tft.drawString("NEXT >", 264, 218, 2);

  if (showOverwriteModal) {
    drawCard(24, 52, 272, 144, COL_RED, COL_BG);
    tft.setTextColor(COL_YELLOW, COL_BG);
    tft.drawString("LOG WARNING", 160, 74, 2);
    tft.setTextColor(COL_WHITE, COL_BG);
    tft.drawString("Existing log found!", 160, 102, 2);
    tft.drawString("Overwrite and start new?", 160, 124, 1);
    tft.fillRoundRect(38, 148, 114, 36, 6, COL_RED);
    tft.drawRoundRect(168, 148, 114, 36, 6, COL_CYAN);
    tft.setTextColor(COL_WHITE, COL_RED);
    tft.drawString("OVERWRITE", 95, 166, 2);
    tft.setTextColor(COL_CYAN, COL_BG);
    tft.drawString("CANCEL", 225, 166, 2);
  }
}

void drawDiag() {
  tft.fillScreen(COL_BG);
  drawHeader("5. DIAGNOSTIC", "< MENU");

  for (int i = 0; i < dtcCount; i++) {
    int y = 46 + i * 58;
    drawCard(10, y, 300, 50, COL_BORDER);
    tft.setTextDatum(ML_DATUM);
    tft.setTextColor(COL_YELLOW, COL_CARD);
    tft.drawString(dtcs[i].code, 22, y + 25, 4);
    tft.setTextColor(COL_WHITE, COL_CARD);
    tft.drawString(dtcs[i].desc, 130, y + 25, 2);
  }
  if (dtcCount == 0) {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_GREEN, COL_BG);
    tft.drawString("NO DTC CODES FOUND", 160, 110, 2);
  }

  drawCard(10, 192, 146, 38, COL_CYAN);
  drawCard(164, 192, 146, 38, COL_RED);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("SCAN", 83, 211, 2);
  tft.drawString("CLEAR", 237, 211, 2);
}

void drawPerf() {
  tft.fillScreen(COL_BG);
  drawHeader("6. PERFORMANCE", "< MENU");

  drawCard(8, 44, 188, 138, COL_BORDER);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(COL_GRAY, COL_CARD);
  tft.drawString("0 - 60 km/h", 18, 56, 2);
  tft.drawString("0 - 100 km/h", 18, 102, 2);
  tft.drawString("60 - 100 km/h", 18, 148, 2);
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(COL_GREEN, COL_CARD);
  tft.drawString(String(t0_60, 2) + " s", 188, 56, 2);
  tft.drawString(String(t0_100, 2) + " s", 188, 102, 2);
  tft.drawString(String(t60_100, 2) + " s", 188, 148, 2);

  drawCard(204, 44, 108, 66, COL_BORDER);
  drawCard(204, 116, 108, 66, COL_BORDER);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_GRAY, COL_CARD);
  tft.drawString("SPEED", 258, 58, 1);
  tft.drawString("RPM", 258, 130, 1);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawNumber(timerRunning ? speedVal : 0, 258, 86, 4);
  tft.drawNumber(rpmVal, 258, 158, 2);

  drawCard(8, 192, 150, 40, COL_GREEN);
  drawCard(162, 192, 150, 40, COL_RED);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString(timerRunning ? "STOP TIMER" : "START TIMER", 83, 212, 2);
  tft.drawString("RESET", 237, 212, 2);
}

void drawSetup1() {
  tft.fillScreen(COL_BG);
  drawHeader("7. SETUP [1/2]", "< MENU", true, "NEXT >");

  // Brightness
  drawCard(8, 40, 304, 44, COL_BORDER);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("BRIGHTNESS", 16, 62, 2);
  int bVals[3] = {15, 50, 100};
  for (int i = 0; i < 3; i++) {
    int x = 148 + i * 54;
    bool act = (brightnessPct == bVals[i]);
    tft.fillRoundRect(x, 46, 48, 32, 4, act ? COL_CYAN : COL_BG);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(act ? COL_BG : COL_WHITE, act ? COL_CYAN : COL_BG);
    tft.drawString(String(bVals[i]) + "%", x + 24, 62, 2);
  }

  // Alerts
  drawCard(8, 90, 304, 44, COL_BORDER);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("RPM " + String(rpmAlertVal), 16, 112, 2);
  tft.drawString("TMP " + String(tempAlertVal) + "C", 162, 112, 2);

  // Gear & Wi-Fi
  drawCard(8, 140, 148, 44, COL_BORDER);
  drawCard(164, 140, 148, 44, COL_CYAN);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString(gearMode == 0 ? "GEAR: MT 1-4" : "GEAR: AT", 82, 162, 2);
  tft.setTextColor(COL_CYAN, COL_CARD);
  tft.drawString("WI-FI QR", 238, 162, 2);

  // Reboot & Save
  drawCard(8, 192, 148, 40, COL_RED);
  drawCard(164, 192, 148, 40, COL_GREEN);
  tft.setTextColor(COL_RED, COL_CARD);
  tft.drawString("REBOOT", 82, 212, 2);
  tft.setTextColor(COL_GREEN, COL_CARD);
  tft.drawString("SAVE & EXIT", 238, 212, 2);
}

void drawSetup2() {
  tft.fillScreen(COL_BG);
  drawHeader("7. SETUP [2/2]", "< PREV");

  drawCard(8, 42, 304, 62, COL_ORANGE);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_ORANGE, COL_CARD);
  tft.drawString("JFM SMART GAUGE", 160, 60, 4);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("FW: ESP32-CYD-JFM V2.4.5", 160, 88, 1);

  drawCard(8, 112, 148, 72, COL_BORDER);
  drawCard(164, 112, 148, 72, COL_BORDER);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(COL_CYAN, COL_CARD);
  tft.drawString("HARDWARE", 16, 120, 1);
  tft.drawString("ECU LINK", 172, 120, 1);
  tft.setTextColor(COL_WHITE, COL_CARD);
  tft.drawString("ESP32 240MHz", 16, 136, 1);
  tft.drawString("ILI9341 320x240", 16, 150, 1);
  tft.drawString("XPT2046 TOUCH", 16, 164, 1);
  tft.drawString("ISO 9141 / K-LINE", 172, 136, 1);
  tft.drawString("UART 10.4 kbps", 172, 150, 1);
  tft.drawString("AP 192.168.4.1", 172, 164, 1);

  drawCard(8, 192, 148, 40, COL_RED);
  drawCard(164, 192, 148, 40, COL_GREEN);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_RED, COL_CARD);
  tft.drawString("REBOOT", 82, 212, 2);
  tft.setTextColor(COL_GREEN, COL_CARD);
  tft.drawString("SAVE & EXIT", 238, 212, 2);
}

void drawCurrentScreen() {
  switch (currentScreen) {
    case SCR_MENU:    drawMenu(); break;
    case SCR_GAUGE:   drawGauge(); break;
    case SCR_FUEL:    drawFuel(); break;
    case SCR_MAP:     drawMap(); break;
    case SCR_LOGGER:  drawLogger(); break;
    case SCR_DIAG:    drawDiag(); break;
    case SCR_PERF:    drawPerf(); break;
    case SCR_SETUP_1: drawSetup1(); break;
    case SCR_SETUP_2: drawSetup2(); break;
  }
}

// ================= TOUCH =================
void handleTouch() {
  if (millis() - lastTouchMs < 220) return;
  if (!ts.touched()) return;

  TS_Point p = ts.getPoint();
  int x = map(p.x, 300, 3800, 0, 320);
  int y = map(p.y, 300, 3800, 0, 240);
  x = constrain(x, 0, 319);
  y = constrain(y, 0, 239);
  lastTouchMs = millis();

  // Header back / next
  if (y < 36 && x < 72) {
    if (currentScreen == SCR_SETUP_2) currentScreen = SCR_SETUP_1;
    else currentScreen = SCR_MENU;
    drawCurrentScreen();
    return;
  }
  if (y < 36 && x > 246) {
    if (currentScreen == SCR_GAUGE) {
      gaugeStyle = (gaugeStyle + 1) % 5;
      drawCurrentScreen();
      return;
    }
    if (currentScreen == SCR_SETUP_1) {
      currentScreen = SCR_SETUP_2;
      drawCurrentScreen();
      return;
    }
  }

  if (currentScreen == SCR_MENU) {
    if (y >= 40 && y < 106) {
      if (x < 110) currentScreen = SCR_GAUGE;
      else if (x < 214) currentScreen = SCR_FUEL;
      else currentScreen = SCR_MAP;
    } else if (y >= 106 && y < 172) {
      if (x < 110) currentScreen = SCR_LOGGER;
      else if (x < 214) currentScreen = SCR_DIAG;
      else currentScreen = SCR_PERF;
    } else if (y >= 176) {
      currentScreen = SCR_SETUP_1;
    }
    drawCurrentScreen();
  } else if (currentScreen == SCR_LOGGER) {
    if (showOverwriteModal) {
      if (y >= 146 && y <= 188) {
        if (x < 160) { isRecording = true; logSec = 0; }
        showOverwriteModal = false;
      }
      drawCurrentScreen();
      return;
    }
    if (y >= 200) {
      if (x < 108) logSec = (logSec > 10) ? logSec - 10 : 0;
      else if (x < 212) {
        if (!isRecording && hasExistingLog) showOverwriteModal = true;
        else isRecording = !isRecording;
      } else {
        logSec = min<uint16_t>(180, logSec + 10);
      }
      drawCurrentScreen();
    }
  } else if (currentScreen == SCR_DIAG && y >= 190) {
    if (x < 160) dtcCount = 2;
    else dtcCount = 0;
    drawCurrentScreen();
  } else if (currentScreen == SCR_PERF && y >= 190) {
    if (x < 160) {
      timerRunning = !timerRunning;
      if (timerRunning) timerStartMs = millis();
    } else {
      timerRunning = false;
      t0_60 = 0; t0_100 = 0; t60_100 = 0;
    }
    drawCurrentScreen();
  } else if (currentScreen == SCR_SETUP_1) {
    if (y >= 44 && y < 86) {
      if (x < 200) brightnessPct = 15;
      else if (x < 254) brightnessPct = 50;
      else brightnessPct = 100;
      applyBrightness();
    } else if (y >= 138 && y < 186) {
      if (x < 160) gearMode = (gearMode == 0) ? 1 : 0;
    } else if (y >= 190) {
      if (x < 160) ESP.restart();
      else { savePrefs(); currentScreen = SCR_MENU; }
    }
    drawCurrentScreen();
  } else if (currentScreen == SCR_SETUP_2 && y >= 190) {
    if (x < 160) ESP.restart();
    else { savePrefs(); currentScreen = SCR_MENU; }
    drawCurrentScreen();
  }
}

// ================= WEB PORTAL =================
void setupWebPortal() {
  WiFi.mode(WIFI_AP);
  WiFi.softAP("JFM-SMART-GAUGE", "12345678");
  server.on("/", []() {
    String html = "<html><body><h2>JFM SMART GAUGE</h2>"
                  "<p>RPM: " + String(rpmVal) + " | SPD: " + String(speedVal) + " | AFR: " + String(afrVal, 1) + "</p>"
                  "<p><a href='/style'>Switch Gauge Style</a></p></body></html>";
    server.send(200, "text/html", html);
  });
  server.on("/style", []() {
    gaugeStyle = (gaugeStyle + 1) % 5;
    drawCurrentScreen();
    server.sendHeader("Location", "/");
    server.send(302, "text/plain", "");
  });
  server.begin();
}

void setup() {
  Serial.begin(115200);
  loadPrefs();
  applyBrightness();

  tft.init();
  tft.setRotation(1); // 320x240 landscape

  touchSPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
  ts.begin(touchSPI);
  ts.setRotation(1);

  setupWebPortal();
  drawCurrentScreen();
}

void loop() {
  server.handleClient();
  handleTouch();

  if (millis() - lastUiTick >= 250) {
    lastUiTick = millis();
    if (DEMO_MODE) {
      static float phase = 0.0f;
      phase += 0.12f;
      rpmVal   = 6200 + (int)(sin(phase) * 1400);
      speedVal = 98 + (int)(cos(phase * 0.7f) * 18);
      tempVal  = 86 + (int)(sin(phase * 0.2f) * 3);
      afrVal   = 13.6f + sin(phase * 0.5f) * 0.4f;
      tpsVal   = 65 + (int)(abs(sin(phase * 0.6f)) * 28);
      if (isRecording && logSec < 180) logSec++;
      if (timerRunning) {
        float sec = (millis() - timerStartMs) / 1000.0f;
        t0_60 = sec * 0.45f;
        t0_100 = sec;
        t60_100 = sec * 0.55f;
      }
    }
    if (currentScreen == SCR_GAUGE || currentScreen == SCR_LOGGER || currentScreen == SCR_PERF) {
      drawCurrentScreen();
    }
  }
}
