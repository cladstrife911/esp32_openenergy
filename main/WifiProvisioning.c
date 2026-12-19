/*
 * WiFi provisioning module.
 *
 * On first boot (no credentials in NVS), the ESP32 starts its own access point
 * and serves a small web page where the user enters the SSID and password of
 * the WiFi network to use. Credentials are saved in NVS and the ESP32 reboots
 * in station mode.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/gpio.h"

#include "lwip/sockets.h"
#include "lwip/inet.h"

#include "WifiProvisioning.h"
#include "ScreenManager.h"

/****************** local macros and constants *****************/
/* Prefix of the access point name, the last 3 bytes of the MAC are appended */
#define PROV_AP_SSID_PREFIX   "OpenEnergy-"
/* Access point password. Empty string => open network.
 * If set, it must be at least 8 characters long (WPA2). */
#define PROV_AP_PASSWORD      ""
#define PROV_AP_CHANNEL       (1)
#define PROV_AP_MAX_CONN      (4)

/* Button used to erase the stored configuration: hold it PROV_RESET_HOLD_MS
 * while the application is running. GPIO0 is the "BOOT" button on most ESP32
 * dev boards (it must NOT be held during reset, the ESP32 would enter
 * download mode). */
#define PROV_RESET_GPIO       (GPIO_NUM_0)
#define PROV_RESET_HOLD_MS    (5000)
#define PROV_RESET_POLL_MS    (100)

#define PROV_NVS_NAMESPACE    "wifi_cfg"
#define PROV_NVS_KEY_SSID     "ssid"
#define PROV_NVS_KEY_PASS     "pass"
#define PROV_NVS_KEY_MQTT     "mqtt"

#define PROV_MAX_SCAN_RESULTS (20)
#define PROV_MAX_POST_LEN     (512)
/* Delay before a rescan, so that the "Scanning" page reaches the browser first */
#define PROV_RESCAN_DELAY_MS  (500)

#define PROV_DNS_PORT         (53)

/****************** local types *****************/
typedef struct
{
  char acSsid[WIFIPROV_SSID_MAX_LEN];
  int8_t s8Rssi;
}tstrScanEntry;

/****************** local variables *****************/
static const char *TAG = "[WifiProv]";

static httpd_handle_t LOC_hHttpServer = NULL;
static bool LOC_bPortalRunning = false;
static esp_timer_handle_t LOC_hRebootTimer = NULL;

/* Last scan results, shared between the scan task and the HTTP server */
static SemaphoreHandle_t LOC_hScanMutex = NULL;
static TaskHandle_t LOC_hScanTask = NULL;
static tstrScanEntry LOC_astrScan[PROV_MAX_SCAN_RESULTS];
static int LOC_s32ScanCount = 0;

/****************** HTML *****************/
static const char LOC_sHtmlHead[] =
  "<!DOCTYPE html><html><head><meta charset='utf-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1'>"
  "<title>OpenEnergy WiFi setup</title>"
  "<style>"
  "body{font-family:sans-serif;background:#f2f4f7;margin:0;padding:20px}"
  ".c{max-width:360px;margin:auto;background:#fff;padding:20px;border-radius:8px;"
  "box-shadow:0 2px 6px rgba(0,0,0,.15)}"
  "h1{font-size:1.3em;margin-top:0}"
  "label{display:block;margin-top:12px;font-weight:bold}"
  "input{width:100%;padding:8px;margin-top:4px;box-sizing:border-box;font-size:1em}"
  "button{margin-top:18px;width:100%;padding:10px;font-size:1em;background:#2a7ae2;"
  "color:#fff;border:0;border-radius:4px}"
  "a{color:#2a7ae2}small{color:#666}"
  "</style></head><body><div class='c'>";

static const char LOC_sHtmlTail[] = "</div></body></html>";

/****************** local functions declarations *****************/
static void vidReboot(void *pvArg);
static void vidScheduleReboot(uint32_t u32DelayMs);
static void vidHtmlEscape(const char *pcIn, char *pcOut, size_t u32OutLen);
static void vidUrlDecode(char *pcStr);
static bool bGetFormField(const char *pcBody, const char *pcKey, char *pcOut, size_t u32OutLen);
static esp_err_t enuRootGetHandler(httpd_req_t *req);
static esp_err_t enuRescanGetHandler(httpd_req_t *req);
static esp_err_t enuSavePostHandler(httpd_req_t *req);
static esp_err_t enuNotFoundHandler(httpd_req_t *req, httpd_err_code_t err);
static void vidDnsServerTask(void *pvParameters);
static void vidScanTask(void *pvParameters);
static void vidResetButtonTask(void *pvParameters);
static bool bIsValidMqttServer(const char *pcServer);

/****************** global functions definitions *****************/

bool WifiProv_bLoadConfig(tstrWifiProv_Config *pstrCfg)
{
  nvs_handle_t hNvs;
  bool bRet = false;
  size_t u32Len;

  memset(pstrCfg, 0, sizeof(*pstrCfg));
  strlcpy(pstrCfg->acMqttServer, WIFIPROV_MQTT_DEFAULT, sizeof(pstrCfg->acMqttServer));

  if (nvs_open(PROV_NVS_NAMESPACE, NVS_READONLY, &hNvs) != ESP_OK) {
    return false;
  }

  u32Len = sizeof(pstrCfg->acSsid);
  if ((nvs_get_str(hNvs, PROV_NVS_KEY_SSID, pstrCfg->acSsid, &u32Len) == ESP_OK) &&
      (pstrCfg->acSsid[0] != '\0')) {
    bRet = true;
  } else {
    pstrCfg->acSsid[0] = '\0';
  }

  u32Len = sizeof(pstrCfg->acPass);
  if (nvs_get_str(hNvs, PROV_NVS_KEY_PASS, pstrCfg->acPass, &u32Len) != ESP_OK) {
    pstrCfg->acPass[0] = '\0';
  }

  u32Len = sizeof(pstrCfg->acMqttServer);
  if ((nvs_get_str(hNvs, PROV_NVS_KEY_MQTT, pstrCfg->acMqttServer, &u32Len) != ESP_OK) ||
      (pstrCfg->acMqttServer[0] == '\0')) {
    strlcpy(pstrCfg->acMqttServer, WIFIPROV_MQTT_DEFAULT, sizeof(pstrCfg->acMqttServer));
  }

  nvs_close(hNvs);
  return bRet;
}

bool WifiProv_bSaveConfig(const tstrWifiProv_Config *pstrCfg)
{
  nvs_handle_t hNvs;
  esp_err_t err = nvs_open(PROV_NVS_NAMESPACE, NVS_READWRITE, &hNvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
    return false;
  }
  err = nvs_set_str(hNvs, PROV_NVS_KEY_SSID, pstrCfg->acSsid);
  if (err == ESP_OK) {
    err = nvs_set_str(hNvs, PROV_NVS_KEY_PASS, pstrCfg->acPass);
  }
  if (err == ESP_OK) {
    err = nvs_set_str(hNvs, PROV_NVS_KEY_MQTT, pstrCfg->acMqttServer);
  }
  if (err == ESP_OK) {
    err = nvs_commit(hNvs);
  }
  nvs_close(hNvs);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Saving configuration failed: %s", esp_err_to_name(err));
    return false;
  }
  ESP_LOGI(TAG, "Configuration saved: SSID=%s, MQTT server=%s",
           pstrCfg->acSsid, pstrCfg->acMqttServer);
  return true;
}

void WifiProv_vidEraseCredentials(void)
{
  nvs_handle_t hNvs;
  if (nvs_open(PROV_NVS_NAMESPACE, NVS_READWRITE, &hNvs) == ESP_OK) {
    nvs_erase_all(hNvs);
    nvs_commit(hNvs);
    nvs_close(hNvs);
    ESP_LOGW(TAG, "WiFi credentials erased");
  }
}

void WifiProv_vidStartResetButtonMonitor(void)
{
  gpio_config_t strIoCfg = {
    .pin_bit_mask = (1ULL << PROV_RESET_GPIO),
    .mode = GPIO_MODE_INPUT,
    .pull_up_en = GPIO_PULLUP_ENABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type = GPIO_INTR_DISABLE,
  };
  gpio_config(&strIoCfg);
  xTaskCreate(vidResetButtonTask, "prov_btn", 2048, NULL, 2, NULL);
}

bool WifiProv_bIsPortalRunning(void)
{
  return LOC_bPortalRunning;
}

void WifiProv_vidStartPortal(unsigned int u32TimeoutSec)
{
  if (LOC_bPortalRunning) {
    return;
  }
  LOC_bPortalRunning = true;

  /* Build the AP name from the MAC address so that several devices can coexist */
  uint8_t au8Mac[6];
  esp_read_mac(au8Mac, ESP_MAC_WIFI_SOFTAP);

  wifi_config_t strApCfg = {0};
  int s32SsidLen = snprintf((char *)strApCfg.ap.ssid, sizeof(strApCfg.ap.ssid),
                            PROV_AP_SSID_PREFIX "%02X%02X%02X", au8Mac[3], au8Mac[4], au8Mac[5]);
  strApCfg.ap.ssid_len = (uint8_t)s32SsidLen;
  strApCfg.ap.channel = PROV_AP_CHANNEL;
  strApCfg.ap.max_connection = PROV_AP_MAX_CONN;
  if (strlen(PROV_AP_PASSWORD) == 0) {
    strApCfg.ap.authmode = WIFI_AUTH_OPEN;
  } else {
    strlcpy((char *)strApCfg.ap.password, PROV_AP_PASSWORD, sizeof(strApCfg.ap.password));
    strApCfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
  }

  /* APSTA so that a scan of the surrounding networks is possible */
  esp_wifi_disconnect();
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &strApCfg));
  ESP_ERROR_CHECK(esp_wifi_start());

  ESP_LOGW(TAG, "Configuration portal started");
  ESP_LOGW(TAG, "  -> connect to WiFi \"%s\"%s", (char *)strApCfg.ap.ssid,
           (strApCfg.ap.authmode == WIFI_AUTH_OPEN) ? " (open)" : "");
  ESP_LOGW(TAG, "  -> open http://192.168.4.1");
  ScreenMgr_vidPrintSetupInfo((const char *)strApCfg.ap.ssid);

  /* First scan right now, before a client has time to connect */
  LOC_hScanMutex = xSemaphoreCreateMutex();
  configASSERT(LOC_hScanMutex != NULL);
  if (xTaskCreate(vidScanTask, "prov_scan", 4096, NULL, 4, &LOC_hScanTask) != pdPASS) {
    ESP_LOGE(TAG, "Unable to start the scan task");
    LOC_hScanTask = NULL;
  }

  /* HTTP server */
  httpd_config_t strHttpCfg = HTTPD_DEFAULT_CONFIG();
  strHttpCfg.stack_size = 8192;
  strHttpCfg.lru_purge_enable = true;
  if (httpd_start(&LOC_hHttpServer, &strHttpCfg) == ESP_OK) {
    static const httpd_uri_t strRootUri = {
      .uri = "/", .method = HTTP_GET, .handler = enuRootGetHandler, .user_ctx = NULL
    };
    static const httpd_uri_t strRescanUri = {
      .uri = "/rescan", .method = HTTP_GET, .handler = enuRescanGetHandler, .user_ctx = NULL
    };
    static const httpd_uri_t strSaveUri = {
      .uri = "/save", .method = HTTP_POST, .handler = enuSavePostHandler, .user_ctx = NULL
    };
    httpd_register_uri_handler(LOC_hHttpServer, &strRootUri);
    httpd_register_uri_handler(LOC_hHttpServer, &strRescanUri);
    httpd_register_uri_handler(LOC_hHttpServer, &strSaveUri);
    /* Any other URL (captive portal detection...) is redirected to the form */
    httpd_register_err_handler(LOC_hHttpServer, HTTPD_404_NOT_FOUND, enuNotFoundHandler);
  } else {
    ESP_LOGE(TAG, "Unable to start HTTP server");
  }

  /* Captive DNS: every name resolves to the ESP32 */
  xTaskCreate(vidDnsServerTask, "prov_dns", 3072, NULL, 5, NULL);

  if (u32TimeoutSec != 0) {
    ESP_LOGW(TAG, "Portal will reboot in %u s if nothing is submitted", u32TimeoutSec);
    vidScheduleReboot(u32TimeoutSec * 1000U);
  }
}

/****************** local functions definitions *****************/

/* Erase the configuration and reboot when the button is held long enough */
static void vidResetButtonTask(void *pvParameters)
{
  uint32_t u32HeldMs = 0;

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(PROV_RESET_POLL_MS));
    if (gpio_get_level(PROV_RESET_GPIO) == 0) {
      u32HeldMs += PROV_RESET_POLL_MS;
      if (u32HeldMs >= PROV_RESET_HOLD_MS) {
        ESP_LOGW(TAG, "Reset button held %u ms", (unsigned int)u32HeldMs);
        WifiProv_vidEraseCredentials();
        vidReboot(NULL);
      }
    } else {
      u32HeldMs = 0;
    }
  }
}

static void vidReboot(void *pvArg)
{
  ESP_LOGW(TAG, "Rebooting...");
  esp_restart();
}

static void vidScheduleReboot(uint32_t u32DelayMs)
{
  if (LOC_hRebootTimer == NULL) {
    const esp_timer_create_args_t strArgs = {
      .callback = &vidReboot,
      .name = "prov_reboot"
    };
    ESP_ERROR_CHECK(esp_timer_create(&strArgs, &LOC_hRebootTimer));
  } else {
    esp_timer_stop(LOC_hRebootTimer);
  }
  esp_timer_start_once(LOC_hRebootTimer, (uint64_t)u32DelayMs * 1000ULL);
}

static void vidHtmlEscape(const char *pcIn, char *pcOut, size_t u32OutLen)
{
  size_t j = 0;
  for (size_t i = 0; pcIn[i] != '\0'; i++) {
    const char *pcRep = NULL;
    char acOne[2] = {pcIn[i], '\0'};
    switch (pcIn[i]) {
      case '&':  pcRep = "&amp;";  break;
      case '<':  pcRep = "&lt;";   break;
      case '>':  pcRep = "&gt;";   break;
      case '"':  pcRep = "&quot;"; break;
      case '\'': pcRep = "&#39;";  break;
      default:   pcRep = acOne;    break;
    }
    size_t u32RepLen = strlen(pcRep);
    if (j + u32RepLen >= u32OutLen) {
      break;
    }
    memcpy(&pcOut[j], pcRep, u32RepLen);
    j += u32RepLen;
  }
  pcOut[j] = '\0';
}

static int s32HexVal(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Decode application/x-www-form-urlencoded string in place */
static void vidUrlDecode(char *pcStr)
{
  char *pcSrc = pcStr;
  char *pcDst = pcStr;
  while (*pcSrc) {
    if (*pcSrc == '+') {
      *pcDst++ = ' ';
      pcSrc++;
    } else if ((*pcSrc == '%') && (s32HexVal(pcSrc[1]) >= 0) && (s32HexVal(pcSrc[2]) >= 0)) {
      *pcDst++ = (char)((s32HexVal(pcSrc[1]) << 4) | s32HexVal(pcSrc[2]));
      pcSrc += 3;
    } else {
      *pcDst++ = *pcSrc++;
    }
  }
  *pcDst = '\0';
}

/* Extract and decode field "pcKey" from an urlencoded body.
 * Return false if the field is missing or too long. */
static bool bGetFormField(const char *pcBody, const char *pcKey, char *pcOut, size_t u32OutLen)
{
  size_t u32KeyLen = strlen(pcKey);
  const char *p = pcBody;

  while (p && *p) {
    if ((strncmp(p, pcKey, u32KeyLen) == 0) && (p[u32KeyLen] == '=')) {
      const char *pcVal = p + u32KeyLen + 1;
      const char *pcEnd = strchr(pcVal, '&');
      size_t u32Len = pcEnd ? (size_t)(pcEnd - pcVal) : strlen(pcVal);
      /* encoded value can be up to 3x longer than decoded one */
      char acTmp[3 * WIFIPROV_PASS_MAX_LEN];
      if (u32Len >= sizeof(acTmp)) {
        return false;
      }
      memcpy(acTmp, pcVal, u32Len);
      acTmp[u32Len] = '\0';
      vidUrlDecode(acTmp);
      if (strlen(acTmp) >= u32OutLen) {
        return false;
      }
      strcpy(pcOut, acTmp);
      return true;
    }
    p = strchr(p, '&');
    if (p) {
      p++;
    }
  }
  return false;
}

/* Accept "host" or "host:port" where host only contains letters, digits, '.' and '-' */
static bool bIsValidMqttServer(const char *pcServer)
{
  const char *pcColon = strchr(pcServer, ':');
  size_t u32HostLen = pcColon ? (size_t)(pcColon - pcServer) : strlen(pcServer);

  if (u32HostLen == 0) {
    return false;
  }
  for (size_t i = 0; i < u32HostLen; i++) {
    char c = pcServer[i];
    if (!isalnum((unsigned char)c) && (c != '.') && (c != '-')) {
      return false;
    }
  }
  if (pcColon != NULL) {
    const char *pcPort = pcColon + 1;
    if ((*pcPort == '\0') || (strlen(pcPort) > 5)) {
      return false;
    }
    for (const char *p = pcPort; *p; p++) {
      if (!isdigit((unsigned char)*p)) {
        return false;
      }
    }
    long s32Port = strtol(pcPort, NULL, 10);
    if ((s32Port < 1) || (s32Port > 65535)) {
      return false;
    }
  }
  return true;
}

static esp_err_t enuSendErrorPage(httpd_req_t *req, const char *pcMsg)
{
  httpd_resp_set_type(req, "text/html");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlHead);
  httpd_resp_sendstr_chunk(req, "<h1>Error</h1><p>");
  httpd_resp_sendstr_chunk(req, pcMsg);
  httpd_resp_sendstr_chunk(req, "</p><p><a href='/'>Back</a></p>");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlTail);
  return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t enuRootGetHandler(httpd_req_t *req)
{
  char acLine[6 * WIFIPROV_MQTT_MAX_LEN + 64];
  char acEsc[6 * WIFIPROV_MQTT_MAX_LEN];
  tstrWifiProv_Config strCfg;

  /* Pre-fill the form with the current configuration (password excepted) */
  WifiProv_bLoadConfig(&strCfg);

  httpd_resp_set_type(req, "text/html");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlHead);
  httpd_resp_sendstr_chunk(req,
    "<h1>OpenEnergy WiFi setup</h1>"
    "<form method='POST' action='/save'>"
    "<label for='s'>WiFi network (SSID)</label>"
    "<input id='s' name='ssid' list='nets' maxlength='32' required autocomplete='off' value=\"");
  vidHtmlEscape(strCfg.acSsid, acEsc, sizeof(acEsc));
  /* No SSID on first boot: an empty chunk would mark the end of the HTTP
   * response and the browser would ignore the rest of the page */
  if (acEsc[0] != '\0') {
    httpd_resp_sendstr_chunk(req, acEsc);
  }
  httpd_resp_sendstr_chunk(req, "\"><datalist id='nets'>");

  /* Networks found by vidScanTask(). Never scan from here: the radio leaves the
   * AP channel during a scan, which cuts the client off in the middle of the page */
  xSemaphoreTake(LOC_hScanMutex, portMAX_DELAY);
  int s32Count = LOC_s32ScanCount;
  xSemaphoreGive(LOC_hScanMutex);
  for (int i = 0; i < s32Count; i++) {
    tstrScanEntry strEntry;
    xSemaphoreTake(LOC_hScanMutex, portMAX_DELAY);
    strEntry = LOC_astrScan[i];
    xSemaphoreGive(LOC_hScanMutex);
    vidHtmlEscape(strEntry.acSsid, acEsc, sizeof(acEsc));
    snprintf(acLine, sizeof(acLine), "<option value=\"%s\">%d dBm</option>",
             acEsc, strEntry.s8Rssi);
    httpd_resp_sendstr_chunk(req, acLine);
  }

  httpd_resp_sendstr_chunk(req,
    "</datalist>"
    "<label for='p'>Password</label>"
    "<input id='p' name='pass' type='password' maxlength='64'>"
    "<label><input type='checkbox' style='width:auto' "
    "onclick=\"var p=document.getElementById('p');p.type=this.checked?'text':'password'\">"
    " Show password</label>"
    "<label for='m'>MQTT server IP</label>"
    "<input id='m' name='mqtt' maxlength='63' required placeholder='192.168.1.2' value=\"");
  vidHtmlEscape(strCfg.acMqttServer, acEsc, sizeof(acEsc));
  httpd_resp_sendstr_chunk(req, acEsc);
  httpd_resp_sendstr_chunk(req,
    "\"><small>IP address or host name, optionally followed by :port (default port 1883)</small>"
    "<button type='submit'>Save and reboot</button>"
    "</form>"
    "<p><small>Click in the SSID field to pick a detected network. "
    "<a href='/rescan'>Rescan</a></small></p>");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlTail);
  esp_err_t err = httpd_resp_sendstr_chunk(req, NULL);
  ESP_LOGI(TAG, "Setup page sent (%d networks): %s", s32Count, esp_err_to_name(err));
  return err;
}

/* Answer first, then let the scan task work: the browser reloads the form by
 * itself once the scan is over */
static esp_err_t enuRescanGetHandler(httpd_req_t *req)
{
  httpd_resp_set_type(req, "text/html");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_hdr(req, "Refresh", "6;url=/");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlHead);
  httpd_resp_sendstr_chunk(req, "<h1>Scanning...</h1><p>The form will be back in a few seconds. "
                                "If not, check that you are still connected to the setup network, "
                                "then <a href='/'>go back to the form</a>.</p>");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlTail);
  esp_err_t err = httpd_resp_sendstr_chunk(req, NULL);
  if (LOC_hScanTask != NULL) {
    xTaskNotifyGive(LOC_hScanTask);
  }
  return err;
}

/* Scan the surrounding networks once at startup, then on request */
static void vidScanTask(void *pvParameters)
{
  for (;;) {
    wifi_scan_config_t strScanCfg = {0};
    esp_err_t err = esp_wifi_scan_start(&strScanCfg, true);
    if (err == ESP_OK) {
      uint16_t u16Num = PROV_MAX_SCAN_RESULTS;
      wifi_ap_record_t *pstrRecords = calloc(PROV_MAX_SCAN_RESULTS, sizeof(wifi_ap_record_t));
      if (pstrRecords == NULL) {
        esp_wifi_clear_ap_list();
      } else {
        if (esp_wifi_scan_get_ap_records(&u16Num, pstrRecords) == ESP_OK) {
          int s32Count = 0;
          xSemaphoreTake(LOC_hScanMutex, portMAX_DELAY);
          for (int i = 0; i < u16Num; i++) {
            if (pstrRecords[i].ssid[0] == '\0') {
              continue; /* hidden network */
            }
            strlcpy(LOC_astrScan[s32Count].acSsid, (const char *)pstrRecords[i].ssid,
                    sizeof(LOC_astrScan[s32Count].acSsid));
            LOC_astrScan[s32Count].s8Rssi = pstrRecords[i].rssi;
            s32Count++;
          }
          LOC_s32ScanCount = s32Count;
          xSemaphoreGive(LOC_hScanMutex);
          ESP_LOGI(TAG, "WiFi scan done: %d networks", s32Count);
        }
        free(pstrRecords);
      }
    } else {
      ESP_LOGW(TAG, "WiFi scan failed: %s", esp_err_to_name(err));
    }

    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDelay(pdMS_TO_TICKS(PROV_RESCAN_DELAY_MS));
  }
}

static esp_err_t enuSavePostHandler(httpd_req_t *req)
{
  char acBody[PROV_MAX_POST_LEN + 1];
  tstrWifiProv_Config strCfg;
  char acEsc[6 * WIFIPROV_SSID_MAX_LEN];

  memset(&strCfg, 0, sizeof(strCfg));

  if (req->content_len > PROV_MAX_POST_LEN) {
    return enuSendErrorPage(req, "Request too long.");
  }

  size_t u32Received = 0;
  while (u32Received < req->content_len) {
    int s32Ret = httpd_req_recv(req, &acBody[u32Received], req->content_len - u32Received);
    if (s32Ret == HTTPD_SOCK_ERR_TIMEOUT) {
      continue;
    }
    if (s32Ret <= 0) {
      return ESP_FAIL;
    }
    u32Received += (size_t)s32Ret;
  }
  acBody[u32Received] = '\0';

  if (!bGetFormField(acBody, "ssid", strCfg.acSsid, sizeof(strCfg.acSsid)) ||
      (strCfg.acSsid[0] == '\0')) {
    return enuSendErrorPage(req, "Invalid SSID (1 to 32 characters).");
  }
  if (!bGetFormField(acBody, "pass", strCfg.acPass, sizeof(strCfg.acPass))) {
    strCfg.acPass[0] = '\0';
  }
  size_t u32PassLen = strlen(strCfg.acPass);
  if ((u32PassLen != 0) && (u32PassLen < 8)) {
    return enuSendErrorPage(req, "Password must be empty (open network) or 8 to 64 characters.");
  }
  if (!bGetFormField(acBody, "mqtt", strCfg.acMqttServer, sizeof(strCfg.acMqttServer)) ||
      !bIsValidMqttServer(strCfg.acMqttServer)) {
    return enuSendErrorPage(req, "Invalid MQTT server: expected an IP address or host name "
                                 "(e.g. 192.168.1.2 or 192.168.1.2:1883).");
  }

  if (!WifiProv_bSaveConfig(&strCfg)) {
    return enuSendErrorPage(req, "Unable to save the configuration.");
  }

  vidHtmlEscape(strCfg.acSsid, acEsc, sizeof(acEsc));
  httpd_resp_set_type(req, "text/html");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlHead);
  httpd_resp_sendstr_chunk(req, "<h1>Saved</h1><p>The device will now reboot and connect to <b>");
  httpd_resp_sendstr_chunk(req, acEsc);
  httpd_resp_sendstr_chunk(req, "</b>.</p><p><small>If the connection fails, the setup "
                                "network will be available again.</small></p>");
  httpd_resp_sendstr_chunk(req, LOC_sHtmlTail);
  httpd_resp_sendstr_chunk(req, NULL);

  /* Leave time for the response to reach the browser */
  vidScheduleReboot(2000);
  return ESP_OK;
}

static esp_err_t enuNotFoundHandler(httpd_req_t *req, httpd_err_code_t err)
{
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
  httpd_resp_send(req, "Redirect", HTTPD_RESP_USE_STRLEN);
  return ESP_OK;
}

/* Minimal DNS server answering every A query with the AP IP address.
 * This makes phones and computers display the setup page automatically
 * ("captive portal"). */
static void vidDnsServerTask(void *pvParameters)
{
  uint8_t au8Buf[512];
  struct sockaddr_in strAddr = {0};

  esp_netif_ip_info_t strIpInfo;
  esp_netif_t *pstrApNetif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if ((pstrApNetif == NULL) || (esp_netif_get_ip_info(pstrApNetif, &strIpInfo) != ESP_OK)) {
    ESP_LOGE(TAG, "DNS: AP netif not found");
    vTaskDelete(NULL);
    return;
  }

  int s32Sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s32Sock < 0) {
    ESP_LOGE(TAG, "DNS: socket error");
    vTaskDelete(NULL);
    return;
  }
  strAddr.sin_family = AF_INET;
  strAddr.sin_port = htons(PROV_DNS_PORT);
  strAddr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(s32Sock, (struct sockaddr *)&strAddr, sizeof(strAddr)) < 0) {
    ESP_LOGE(TAG, "DNS: bind error");
    close(s32Sock);
    vTaskDelete(NULL);
    return;
  }

  for (;;) {
    struct sockaddr_in strClient;
    socklen_t u32ClientLen = sizeof(strClient);
    int s32Len = recvfrom(s32Sock, au8Buf, sizeof(au8Buf) - 16, 0,
                          (struct sockaddr *)&strClient, &u32ClientLen);
    /* 12 bytes header minimum, only standard queries (QR=0, OPCODE=0) */
    if ((s32Len < 12) || ((au8Buf[2] & 0xF8) != 0)) {
      continue;
    }
    uint16_t u16QdCount = (uint16_t)((au8Buf[4] << 8) | au8Buf[5]);
    if (u16QdCount != 1) {
      continue;
    }

    /* Walk the question name to find its end */
    int s32Pos = 12;
    while ((s32Pos < s32Len) && (au8Buf[s32Pos] != 0)) {
      s32Pos += au8Buf[s32Pos] + 1;
    }
    s32Pos += 1; /* terminating zero */
    if (s32Pos + 4 > s32Len) {
      continue;
    }
    uint16_t u16QType = (uint16_t)((au8Buf[s32Pos] << 8) | au8Buf[s32Pos + 1]);
    s32Pos += 4; /* QTYPE + QCLASS */

    /* Header: response, authoritative, recursion available, no error */
    au8Buf[2] = 0x84 | (au8Buf[2] & 0x01);
    au8Buf[3] = 0x80;
    au8Buf[8] = 0; au8Buf[9] = 0;   /* NSCOUNT */
    au8Buf[10] = 0; au8Buf[11] = 0; /* ARCOUNT */

    if (u16QType == 1 /* A */) {
      au8Buf[6] = 0; au8Buf[7] = 1; /* ANCOUNT = 1 */
      uint8_t au8Answer[16] = {
        0xC0, 0x0C,             /* pointer to the question name */
        0x00, 0x01,             /* type A */
        0x00, 0x01,             /* class IN */
        0x00, 0x00, 0x00, 0x3C, /* TTL 60s */
        0x00, 0x04,             /* data length */
      };
      memcpy(&au8Answer[12], &strIpInfo.ip.addr, 4);
      memcpy(&au8Buf[s32Pos], au8Answer, sizeof(au8Answer));
      s32Pos += sizeof(au8Answer);
    } else {
      au8Buf[6] = 0; au8Buf[7] = 0; /* no answer for other types */
    }

    sendto(s32Sock, au8Buf, s32Pos, 0, (struct sockaddr *)&strClient, u32ClientLen);
  }
}
