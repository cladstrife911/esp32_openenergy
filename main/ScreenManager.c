/*
 * OLED screen manager (SSD1306 128x32, I2C).
 *
 * Main screen layout (128x32):
 *
 *   +------------------------------------------------+
 *   | history of last 6 hours        :         4380  |  <- current value (VA)
 *   | (80 bars, 1 bar = average      :                |
 *   |  of 270 s, newest on the right): HC     ^5120  |  <- tariff, max of the 6 hours
 *   |                                : (wifi) v 310  |  <- wifi logo, min of the 6 hours
 *   +------------------------------------------------+
 *
 * The whole screen is redrawn on every update (state kept in this module).
 */
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "esp_system.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "assert.h"

#include "MainApplication_cfg.h"
#include "ScreenManager.h"

#if (defined(USE_OLED_SCREEN) && (USE_OLED_SCREEN==1))
#include "ssd1306.h"
#include "ssd1306_draw.h"
#include "ssd1306_font.h"
#include "ssd1306_default_if.h"

/***************** LOCAL MACROS *****************/

#define DISPLAY_I2C_ADDRESS (0x3C)
#define DISPLAY_WIDTH       (128)
#define DISPLAY_HEIGHT      (32)
#define DISPLAY_RESET_PIN   (-1)

/* Time covered by the graph and by the max / min values, in seconds (800 minimum:
 * a slot must not be shorter than the 10 s between two measurements) */
#define HISTORY_DURATION_S  (6 * 3600)
/* One slot = one graph column (4 min 30 s for 6 hours) */
#define HISTORY_NB_SLOTS    (80)
#define HISTORY_SLOT_US     ((HISTORY_DURATION_S * 1000000LL) / HISTORY_NB_SLOTS)

/* Graph area (left part of the screen) */
#define GRAPH_X             (0)
#define GRAPH_WIDTH         (HISTORY_NB_SLOTS)
#define GRAPH_HEIGHT        (DISPLAY_HEIGHT)
/* Fixed full scale of the graph (VA), higher values are drawn at full height */
#define GRAPH_FULL_SCALE    (8000)
#define SEPARATOR_X         (GRAPH_X + GRAPH_WIDTH + 1)

/* Right panel */
#define PANEL_X             (SEPARATOR_X + 2)
#define PANEL_ROW_MAX_Y     (16)
#define PANEL_ROW_MIN_Y     (25)

/* Special glyphs of the small font */
#define GLYPH_ARROW_UP      "\x01"
#define GLYPH_ARROW_DOWN    "\x02"

/* Small 5x7 font */
#define SMALL_CHAR_W        (5)
#define SMALL_CHAR_H        (7)
#define SMALL_CHAR_ADVANCE  (6)

/* Duration of the "connected, IP address" screen */
#define IP_SCREEN_DURATION_US (10LL * 1000000LL)

/***************** LOCAL TYPES *****************/

typedef struct
{
  int64_t s64Slot;    /* slot number (time since boot / HISTORY_SLOT_US) */
  int32_t s32Min;
  int32_t s32Max;
  int32_t s32Sum;
  uint16_t u16Count;
}tstrHistorySlot;

typedef struct
{
  char c;
  uint8_t au8Rows[SMALL_CHAR_H]; /* 5 bits per row, bit 4 = leftmost pixel */
}tstrSmallGlyph;

/***************** LOCAL FUNCTIONS *****************/

static void vidRedraw(void);
static void vidDrawMainScreen(void);
static void vidDrawSetupScreen(void);
static void vidDrawIpScreen(void);
static void vidDrawSmallString(int x, int y, const char *pcText);
static int s32SmallStringWidth(const char *pcText);
static void vidDrawWifiIcon(int x, int y, bool bConnected);
static void vidDrawBigStringRight(int xRight, int y, const char *pcText);
static void vidHistoryAdd(int s32Value);
static bool bHistoryGetMinMax(int *ps32Min, int *ps32Max);

/***************** LOCAL VAR *****************/

static const char *TAG = "[ScreenMgr]";

static struct SSD1306_Device LOC_strDisplay;
static bool LOC_bDisplayOk = false;
static SemaphoreHandle_t LOC_hMutex = NULL;

static tstrHistorySlot LOC_astrHistory[HISTORY_NB_SLOTS];
static int LOC_s32CurrentValue = -1;   /* -1: no TIC data */
static bool LOC_bIsHp = true;
static bool LOC_bWifiOk = false;
static char LOC_acIpAddr[16] = "";
static int64_t LOC_s64IpScreenUntil = 0;
static char LOC_acSetupSsid[33] = "";  /* not empty: configuration portal running */

/* 5x7 font: digits, upper case letters (lower case is drawn as upper case) */
static const tstrSmallGlyph LOC_astrSmallFont[] = {
  {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
  {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
  {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
  {'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
  {'3', {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
  {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
  {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
  {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
  {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
  {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
  {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
  {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
  {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
  {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
  {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
  {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
  {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
  {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
  {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
  {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
  {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
  {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
  {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
  {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
  {'N', {0x11,0x11,0x19,0x15,0x13,0x11,0x11}},
  {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
  {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
  {'Q', {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}},
  {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
  {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
  {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
  {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
  {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
  {'W', {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}},
  {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
  {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
  {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
  {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
  {',', {0x00,0x00,0x00,0x00,0x0C,0x04,0x08}},
  {':', {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}},
  {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
  {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
  {'_', {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}},
  {'?', {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}},
  {'\x01', {0x00,0x04,0x0E,0x1F,0x00,0x00,0x00}}, /* up arrow (max) */
  {'\x02', {0x00,0x00,0x00,0x1F,0x0E,0x04,0x00}}, /* down arrow (min) */
};

#endif

/***************** GLOBAL FUNCTIONS *****************/
#if (defined(USE_OLED_SCREEN) && (USE_OLED_SCREEN==1))
void ScreenMgr_vidInit(void)
{
  LOC_hMutex = xSemaphoreCreateMutex();
  memset(LOC_astrHistory, 0, sizeof(LOC_astrHistory));
  for (int i = 0; i < HISTORY_NB_SLOTS; i++) {
    LOC_astrHistory[i].s64Slot = -1;
  }

  if ((SSD1306_I2CMasterInitDefault() == true) &&
      (SSD1306_I2CMasterAttachDisplayDefault(&LOC_strDisplay, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                             DISPLAY_I2C_ADDRESS, DISPLAY_RESET_PIN) == true)) {
    LOC_bDisplayOk = true;
    SSD1306_SetFont(&LOC_strDisplay, &Font_droid_sans_mono_7x13);

    /* Splash screen, replaced at the first update */
    SSD1306_Clear(&LOC_strDisplay, SSD_COLOR_BLACK);
    vidDrawBigStringRight((DISPLAY_WIDTH + SSD1306_FontMeasureString(&LOC_strDisplay, "OpenEnergy")) / 2,
                          3, "OpenEnergy");
    vidDrawSmallString((DISPLAY_WIDTH - s32SmallStringWidth("STARTING...")) / 2, 22, "STARTING...");
    SSD1306_Update(&LOC_strDisplay);
  } else {
    ESP_LOGE(TAG, "Display init failed");
  }
}

void ScreenMgr_vidTest(void)
{
  static int i = 0;
  i = (i + 97) % 6000;
  ScreenMgr_vidPrintNumber(i);
}

/* Add a sample of the apparent power "PAPP" to the history and display it
* \param number in VA, -1 when error (no TIC data)*/
void ScreenMgr_vidPrintNumber(int number)
{
  if (!LOC_bDisplayOk) return;
  xSemaphoreTake(LOC_hMutex, portMAX_DELAY);
  LOC_s32CurrentValue = number;
  if (number >= 0) {
    vidHistoryAdd(number);
  }
  vidRedraw();
  xSemaphoreGive(LOC_hMutex);
}

void ScreenMgr_vidPrintNetworkStatus(bool bNetworkStatus)
{
  if (!LOC_bDisplayOk) return;
  xSemaphoreTake(LOC_hMutex, portMAX_DELAY);
  LOC_bWifiOk = bNetworkStatus;
  vidRedraw();
  xSemaphoreGive(LOC_hMutex);
}

void ScreenMgr_vidPrintNetworkIP(char *ipAddr)
{
  if (!LOC_bDisplayOk) return;
  xSemaphoreTake(LOC_hMutex, portMAX_DELAY);
  strlcpy(LOC_acIpAddr, ipAddr, sizeof(LOC_acIpAddr));
  LOC_s64IpScreenUntil = esp_timer_get_time() + IP_SCREEN_DURATION_US;
  vidRedraw();
  xSemaphoreGive(LOC_hMutex);
}

/*Print HP (Heures Pleines) or HC (Heures creuses)
* \param bIsHp to true when in HP, false for HC
*/
void ScreenMgr_vidPrintHPHC(bool bIsHp)
{
  if (!LOC_bDisplayOk) return;
  xSemaphoreTake(LOC_hMutex, portMAX_DELAY);
  LOC_bIsHp = bIsHp;
  vidRedraw();
  xSemaphoreGive(LOC_hMutex);
}

void ScreenMgr_vidPrintSetupInfo(const char *pcApSsid)
{
  if (!LOC_bDisplayOk) return;
  xSemaphoreTake(LOC_hMutex, portMAX_DELAY);
  strlcpy(LOC_acSetupSsid, pcApSsid, sizeof(LOC_acSetupSsid));
  vidRedraw();
  xSemaphoreGive(LOC_hMutex);
}
#else
void ScreenMgr_vidInit(void) {}
void ScreenMgr_vidTest(void) {}
void ScreenMgr_vidPrintNumber(int number) {}
void ScreenMgr_vidPrintNetworkStatus(bool bNetworkStatus) {}
void ScreenMgr_vidPrintNetworkIP(char *ipAddr) {}
void ScreenMgr_vidPrintHPHC(bool bIsHp) {}
void ScreenMgr_vidPrintSetupInfo(const char *pcApSsid) {}
#endif

/***************** LOCAL FUNCTIONS *****************/
#if (defined(USE_OLED_SCREEN) && (USE_OLED_SCREEN==1))

static void vidRedraw(void)
{
  SSD1306_Clear(&LOC_strDisplay, SSD_COLOR_BLACK);

  if (LOC_acSetupSsid[0] != '\0') {
    vidDrawSetupScreen();
  } else if ((LOC_acIpAddr[0] != '\0') && (esp_timer_get_time() < LOC_s64IpScreenUntil)) {
    vidDrawIpScreen();
  } else {
    vidDrawMainScreen();
  }

  SSD1306_Update(&LOC_strDisplay);
}

static void vidDrawMainScreen(void)
{
  char acText[12];
  int s32Min = 0;
  int s32Max = 0;
  bool bHasHistory = bHistoryGetMinMax(&s32Min, &s32Max);

  /* ---- History graph: 1 column per slot, newest on the right ---- */
  int64_t s64Now = esp_timer_get_time() / HISTORY_SLOT_US;

  for (int i = 0; i < GRAPH_WIDTH; i++) {
    int64_t s64Slot = s64Now - (GRAPH_WIDTH - 1) + i;
    if (s64Slot < 0) {
      continue;
    }
    const tstrHistorySlot *pstrSlot = &LOC_astrHistory[s64Slot % HISTORY_NB_SLOTS];
    if ((pstrSlot->s64Slot != s64Slot) || (pstrSlot->u16Count == 0)) {
      continue; /* no data for this slot */
    }
    int s32Avg = pstrSlot->s32Sum / pstrSlot->u16Count;
    int s32Height = (s32Avg * (GRAPH_HEIGHT - 1)) / GRAPH_FULL_SCALE + 1;
    if (s32Height > GRAPH_HEIGHT) {
      s32Height = GRAPH_HEIGHT;
    }
    for (int y = GRAPH_HEIGHT - s32Height; y < GRAPH_HEIGHT; y++) {
      SSD1306_DrawPixel(&LOC_strDisplay, GRAPH_X + i, y, SSD_COLOR_WHITE);
    }
  }

  /* dotted separator between graph and values */
  for (int y = 0; y < DISPLAY_HEIGHT; y += 2) {
    SSD1306_DrawPixel(&LOC_strDisplay, SEPARATOR_X, y, SSD_COLOR_WHITE);
  }

  /* ---- Right panel ---- */
  /* current value, big font, top right */
  if (LOC_s32CurrentValue >= 0) {
    snprintf(acText, sizeof(acText), "%d", LOC_s32CurrentValue);
  } else {
    snprintf(acText, sizeof(acText), "ERR");
  }
  vidDrawBigStringRight(DISPLAY_WIDTH, 0, acText);

  /* tariff and WiFi logo on the left of the max / min rows */
  vidDrawSmallString(PANEL_X, PANEL_ROW_MAX_Y, LOC_bIsHp ? "HP" : "HC");
  vidDrawWifiIcon(PANEL_X, PANEL_ROW_MIN_Y + 1, LOC_bWifiOk);

  /* max / min of the history, right aligned */
  if (bHasHistory) {
    snprintf(acText, sizeof(acText), GLYPH_ARROW_UP "%d", s32Max);
  } else {
    snprintf(acText, sizeof(acText), GLYPH_ARROW_UP "---");
  }
  vidDrawSmallString(DISPLAY_WIDTH - s32SmallStringWidth(acText), PANEL_ROW_MAX_Y, acText);
  if (bHasHistory) {
    snprintf(acText, sizeof(acText), GLYPH_ARROW_DOWN "%d", s32Min);
  } else {
    snprintf(acText, sizeof(acText), GLYPH_ARROW_DOWN "---");
  }
  vidDrawSmallString(DISPLAY_WIDTH - s32SmallStringWidth(acText), PANEL_ROW_MIN_Y, acText);
}

static void vidDrawSetupScreen(void)
{
  vidDrawSmallString(0, 0, "WIFI SETUP, JOIN:");
  vidDrawSmallString(0, 8, LOC_acSetupSsid);
  vidDrawSmallString(0, 17, "THEN OPEN");
  vidDrawSmallString(0, 25, "HTTP://192.168.4.1");
}

static void vidDrawIpScreen(void)
{
  vidDrawSmallString(0, 0, "WIFI CONNECTED - IP:");
  vidDrawBigStringRight(DISPLAY_WIDTH, 13, LOC_acIpAddr);
}

static const tstrSmallGlyph *pstrFindGlyph(char c)
{
  c = (char)toupper((unsigned char)c);
  for (size_t i = 0; i < sizeof(LOC_astrSmallFont) / sizeof(LOC_astrSmallFont[0]); i++) {
    if (LOC_astrSmallFont[i].c == c) {
      return &LOC_astrSmallFont[i];
    }
  }
  return pstrFindGlyph('?');
}

static void vidDrawSmallString(int x, int y, const char *pcText)
{
  for (; *pcText != '\0'; pcText++, x += SMALL_CHAR_ADVANCE) {
    const tstrSmallGlyph *pstrGlyph = pstrFindGlyph(*pcText);
    for (int row = 0; row < SMALL_CHAR_H; row++) {
      for (int col = 0; col < SMALL_CHAR_W; col++) {
        if (pstrGlyph->au8Rows[row] & (0x10 >> col)) {
          SSD1306_DrawPixel(&LOC_strDisplay, x + col, y + row, SSD_COLOR_WHITE);
        }
      }
    }
  }
}

static int s32SmallStringWidth(const char *pcText)
{
  int s32Len = (int)strlen(pcText);
  return (s32Len == 0) ? 0 : (s32Len * SMALL_CHAR_ADVANCE - 1);
}

/* 7x6 WiFi logo, followed by a cross when disconnected */
static void vidDrawWifiIcon(int x, int y, bool bConnected)
{
  static const uint8_t au8Icon[6] = {0x3E, 0x41, 0x1C, 0x22, 0x08, 0x08};
  for (int row = 0; row < 6; row++) {
    for (int col = 0; col < 7; col++) {
      if (au8Icon[row] & (0x40 >> col)) {
        SSD1306_DrawPixel(&LOC_strDisplay, x + col, y + row, SSD_COLOR_WHITE);
      }
    }
  }
  if (!bConnected) {
    /* small cross on the right of the logo */
    for (int i = 0; i < 5; i++) {
      SSD1306_DrawPixel(&LOC_strDisplay, x + 9 + i, y + i, SSD_COLOR_WHITE);
      SSD1306_DrawPixel(&LOC_strDisplay, x + 13 - i, y + i, SSD_COLOR_WHITE);
    }
  }
}

/* Draw text with the big font, right aligned on xRight */
static void vidDrawBigStringRight(int xRight, int y, const char *pcText)
{
  int s32Width = SSD1306_FontMeasureString(&LOC_strDisplay, pcText);
  SSD1306_FontDrawString(&LOC_strDisplay, xRight - s32Width, y, pcText, SSD_COLOR_WHITE);
}

static void vidHistoryAdd(int s32Value)
{
  int64_t s64Slot = esp_timer_get_time() / HISTORY_SLOT_US;
  tstrHistorySlot *pstrSlot = &LOC_astrHistory[s64Slot % HISTORY_NB_SLOTS];

  if (pstrSlot->s64Slot != s64Slot) {
    /* slot reused: drop its expired data */
    pstrSlot->s64Slot = s64Slot;
    pstrSlot->s32Min = s32Value;
    pstrSlot->s32Max = s32Value;
    pstrSlot->s32Sum = 0;
    pstrSlot->u16Count = 0;
  }
  if (s32Value < pstrSlot->s32Min) pstrSlot->s32Min = s32Value;
  if (s32Value > pstrSlot->s32Max) pstrSlot->s32Max = s32Value;
  pstrSlot->s32Sum += s32Value;
  pstrSlot->u16Count++;
}

/* Min / max of all the samples received during the last HISTORY_DURATION_S */
static bool bHistoryGetMinMax(int *ps32Min, int *ps32Max)
{
  int64_t s64Now = esp_timer_get_time() / HISTORY_SLOT_US;
  bool bFound = false;

  for (int i = 0; i < HISTORY_NB_SLOTS; i++) {
    const tstrHistorySlot *pstrSlot = &LOC_astrHistory[i];
    if ((pstrSlot->u16Count == 0) || (pstrSlot->s64Slot < 0) ||
        (pstrSlot->s64Slot <= s64Now - HISTORY_NB_SLOTS)) {
      continue;
    }
    if (!bFound || (pstrSlot->s32Min < *ps32Min)) *ps32Min = pstrSlot->s32Min;
    if (!bFound || (pstrSlot->s32Max > *ps32Max)) *ps32Max = pstrSlot->s32Max;
    bFound = true;
  }
  return bFound;
}
#endif
