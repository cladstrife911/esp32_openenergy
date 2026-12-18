> **Vendored copy** of https://github.com/TaraHoleInIt/tarablessd1306
> (commit 8547199, MIT license), patched to build with ESP-IDF 5:
> `REQUIRES driver` added to `CMakeLists.txt`, `esp_panic.h` include removed
> from `ssd1306_err.h`.

<!---
 Copyright (c) 2017 Tara Keeling
 
 This software is released under the MIT License.
 https://opensource.org/licenses/MIT
-->

# SSD1306 Component for the ESP32 and ESP-IDF SDK

## About:  
This is a simple component for the SSD1306 display.  
It supports multiple display sizes on both i2c and spi interfaces.  
  
Check out the wiki where most of the relevant information is.

***Examples:*** https://github.com/TaraHoleInIt/tarablessd1306_examples
