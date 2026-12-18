#ifndef _SCREEN_MANAGER_H
#define _SCREEN_MANAGER_H

#include <stdbool.h>

extern void ScreenMgr_vidInit(void);
extern void ScreenMgr_vidTest(void);
/* WiFi status, displayed as a small logo (crossed when disconnected) */
extern void ScreenMgr_vidPrintNetworkStatus(bool bNetworkStatus);
/* IP address, displayed during 10 seconds */
extern void ScreenMgr_vidPrintNetworkIP(char *ipAddr);
extern void ScreenMgr_vidPrintHPHC(bool bIsHp);
/* Current apparent power (VA), -1 when no TIC data. Also feeds the 1 hour
 * history graph and the min/max values. */
extern void ScreenMgr_vidPrintNumber(int number);
/* Configuration portal running: display the access point to connect to */
extern void ScreenMgr_vidPrintSetupInfo(const char *pcApSsid);

#endif
