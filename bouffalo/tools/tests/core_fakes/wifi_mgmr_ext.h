#pragma once
void wifi_mgmr_sta_ssid_get(char *ssid);
int wifi_mgmr_sta_autoconnect_enable(void);
int wifi_mgmr_sta_autoconnect_disable(void);
int wifi_sta_disconnect(void);
int wifi_mgmr_sta_state_get(void);
