#ifndef _MAIN_APPLICATION_CFG_H
#define _MAIN_APPLICATION_CFG_H

/* Each option can also be overridden from the compiler command line */
#ifndef USE_EMON_CMS
#define USE_EMON_CMS (0)
#endif
#ifndef USE_MQTT_CLIENT
#define USE_MQTT_CLIENT (1)
#endif
#ifndef USE_OLED_SCREEN
#define USE_OLED_SCREEN (1)
#endif

#endif
