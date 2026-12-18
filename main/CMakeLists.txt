idf_component_register(SRCS "MainApplication.c"
                       SRCS "TicHandler.c"
                       SRCS "EmonClient.c"
                       SRCS "MqttSub.c"
                       SRCS "ScreenManager.c"
                       SRCS "WifiProvisioning.c"
                    INCLUDE_DIRS "." 
                    INCLUDE_DIRS "../components/tarablessd1306"
                    REQUIRES esp_wifi esp_netif mqtt esp_http_client driver nvs_flash esp_http_server)
