# ESP32 EmonCMS Supplier

This application is based on following esp32 examples:
* examples\wifi\getting_started\station
* examples\protocols\esp_http_client

## How to use example

UART TX pin if GPIO 4
UART RX pin if GPIO 5
baudrate: 115200
### Configure the project

```
idf.py menuconfig
```

* Set serial port under Serial Flasher Options.

### WiFi and MQTT configuration (first boot)

WiFi credentials and the MQTT server are no longer hard-coded: they are entered
from a web page served by the ESP32 and stored in NVS.

1. On first boot (nothing stored), the ESP32 creates its own WiFi network
   `OpenEnergy-XXXXXX` (open, `XXXXXX` = end of the MAC address, also shown in the logs).
2. Connect a phone or computer to it. The configuration page should open
   automatically (captive portal), otherwise browse to http://192.168.4.1
3. Choose the WiFi network (detected networks are proposed), enter its password
   and the MQTT server IP (`192.168.1.2` by default, `host:port` is accepted),
   then click *Save and reboot*.
4. The ESP32 reboots and connects to the selected network and MQTT broker.

If the stored network cannot be reached (10 failed attempts), the configuration
network is started again so the settings can be corrected. Without action it
reboots after 5 minutes to retry the stored network (e.g. after a router outage).

To erase the stored configuration, hold the BOOT button (GPIO0) for 5 seconds
while the application is running: the ESP32 reboots in configuration mode.
(Do not hold it during reset/power on: the ESP32 would enter download mode.)

The access point name/password, the reset GPIO and the default MQTT server can be
changed in `main/WifiProvisioning.c` / `main/WifiProvisioning.h`.

![Configuration page](docs/config_page_preview.png)

### OLED screen

With `USE_OLED_SCREEN` set to 1 in `main/MainApplication_cfg.h`, the 128x32 screen
shows the history of the last 6 hours (1 bar = 4 min 30 s average, fixed scale from
0 to 8 kVA), the current apparent power (VA), the max / min of these 6 hours, HP/HC
and a small WiFi logo. The time span and the scale are set by `HISTORY_DURATION_S`
and `GRAPH_FULL_SCALE` in `main/ScreenManager.c`. The history is lost on restart.

![OLED screen simulation](docs/oled_simulation.png)

### Build and Flash

Build the project and flash it to the board, then run monitor tool to view serial output:

```
idf.py -p PORT flash monitor
```

(To exit the serial monitor, type ``Ctrl-]``.)

## Example Output

There is the console output for station connects to ap successfully:
```
I (727) wifi station: ESP_WIFI_MODE_STA
I (727) wifi: wifi driver task: 3ffc0c68, prio:23, stack:3584, core=0
I (727) wifi: wifi firmware version: 19b3110
I (727) wifi: config NVS flash: enabled
I (727) wifi: config nano formating: disabled
I (737) system_api: Base MAC address is not set, read default base MAC address from BLK0 of EFUSE
I (747) system_api: Base MAC address is not set, read default base MAC address from BLK0 of EFUSE
I (777) wifi: Init dynamic tx buffer num: 32
I (777) wifi: Init data frame dynamic rx buffer num: 32
I (777) wifi: Init management frame dynamic rx buffer num: 32
I (777) wifi: Init static rx buffer size: 1600
I (787) wifi: Init static rx buffer num: 10
I (787) wifi: Init dynamic rx buffer num: 32
I (907) phy: phy_version: 3960, 5211945, Jul 18 2018, 10:40:07, 0, 0
I (907) wifi: mode : sta (30:ae:a4:80:45:68)
I (907) wifi station: wifi_init_sta finished.
I (907) wifi station: connect to ap SSID:myssid password:mypassword
I (1027) wifi: n:6 0, o:1 0, ap:255 255, sta:6 0, prof:1
I (2017) wifi: state: init -> auth (b0)
I (2017) wifi: state: auth -> assoc (0)
I (2027) wifi: state: assoc -> run (10)
I (2067) wifi: connected with myssid, channel 6
I (2067) wifi: pm start, type: 1

I (3227) event: sta ip: 172.20.10.7, mask: 255.255.255.240, gw: 172.20.10.1
I (3227) wifi station: got ip:172.20.10.7
```
