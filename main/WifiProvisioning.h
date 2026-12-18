#ifndef _WIFI_PROVISIONING_H
#define _WIFI_PROVISIONING_H

#include <stdbool.h>
#include <stddef.h>

/* Max sizes (including the terminating '\0') imposed by wifi_sta_config_t */
#define WIFIPROV_SSID_MAX_LEN (33)
#define WIFIPROV_PASS_MAX_LEN (65)
/* MQTT broker IP address or host name, optionally followed by ":port" */
#define WIFIPROV_MQTT_MAX_LEN (64)

/* Default MQTT broker proposed in the configuration page */
#define WIFIPROV_MQTT_DEFAULT "192.168.1.2"

typedef struct
{
  char acSsid[WIFIPROV_SSID_MAX_LEN];
  char acPass[WIFIPROV_PASS_MAX_LEN];
  char acMqttServer[WIFIPROV_MQTT_MAX_LEN];
}tstrWifiProv_Config;

/* Read the configuration (WiFi credentials, MQTT server) stored in NVS.
 * Return true if a SSID was found, false otherwise (first boot).
 * acMqttServer is set to WIFIPROV_MQTT_DEFAULT if not stored. */
extern bool WifiProv_bLoadConfig(tstrWifiProv_Config *pstrCfg);

/* Store the configuration in NVS. Return true on success. */
extern bool WifiProv_bSaveConfig(const tstrWifiProv_Config *pstrCfg);

/* Erase the configuration stored in NVS. */
extern void WifiProv_vidEraseCredentials(void);

/* Monitor the BOOT button (GPIO0): when held 5 seconds, the stored
 * configuration is erased and the ESP32 reboots in configuration mode. */
extern void WifiProv_vidStartResetButtonMonitor(void);

/* Start the configuration portal:
 *  - an access point "OpenEnergy-XXXXXX" (see WifiProvisioning.c)
 *  - a web page on http://192.168.4.1 to enter SSID, password and MQTT server
 *  - a captive DNS so that phones/PCs open the page automatically
 * esp_netif, the default event loop and esp_wifi must already be initialized
 * (with both default STA and AP netifs created).
 * Once the form is submitted they are saved in NVS and the ESP32 reboots.
 * If u32TimeoutSec != 0, the ESP32 reboots after this delay when nothing was
 * submitted (useful to retry the stored network after a router outage). */
extern void WifiProv_vidStartPortal(unsigned int u32TimeoutSec);

/* Return true if the configuration portal is running. */
extern bool WifiProv_bIsPortalRunning(void);

#endif
