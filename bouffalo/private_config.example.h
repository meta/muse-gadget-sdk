#pragma once
// Leave Wi-Fi empty to provision from the Muse App.
#define MUSE_WIFI_SSID ""
#define MUSE_WIFI_PASSWORD ""
#define MUSE_SDK_TOKEN ""
// Optional IPv4 DNS override; empty uses the DHCP-provided DNS server.
#define MUSE_DNS_SERVER ""
// Optional separate push-to-talk switch on an unused GPIO. BOOT is for pairing.
// #define MUSE_PTT_GPIO <pin>
// #define MUSE_PTT_ACTIVE_LOW 1
// Optional media-tts profile only. Empty disables the default TTS endpoint.
#define MUSE_TTS_URL ""
// Enable only for a product with a Muse-issued Home Link device token.
// #define MUSE_HOME_LINK_PRODUCT
