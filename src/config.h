#pragma once

#include <stdbool.h>

// Device settings, stored in NVS so they survive reflashing and never need to
// be compiled into the firmware.
//
// The device runs in one of two modes:
//  - paired: server, token and cert are all set. It talks to the server's
//    device endpoints over HTTPS, trusting only that one certificate.
//  - legacy: url is set. It polls that URL for images, as before.

#define CONFIG_SSID_MAX_LEN 32      // 802.11 limit
#define CONFIG_PASSWORD_MAX_LEN 64  // WPA2: 8-63 chars, or 64 hex digits
#define CONFIG_URL_MAX_LEN 511
#define CONFIG_SERVER_MAX_LEN 200
#define CONFIG_TOKEN_LEN 52         // "bbd_" + 48 hex digits
#define CONFIG_CERT_MAX_LEN 2047    // PEM
#define CONFIG_CERT_DER_MAX 1024
#define CONFIG_SPLASH_MAX_LEN 15

struct device_config {
  char ssid[CONFIG_SSID_MAX_LEN + 1];
  char password[CONFIG_PASSWORD_MAX_LEN + 1];
  char url[CONFIG_URL_MAX_LEN + 1];
  char server[CONFIG_SERVER_MAX_LEN + 1];  // e.g. https://192.0.2.10:3443
  char token[CONFIG_TOKEN_LEN + 1];
  char cert[CONFIG_CERT_MAX_LEN + 1];      // the server's certificate, PEM
  char splash[CONFIG_SPLASH_MAX_LEN + 1];  // boot splash style; "" = default
};

// Loads settings from NVS. Missing values are left as empty strings. Returns
// 0 on success (even if values are missing), 1 on a storage error.
// flash_initialize() must have been called first.
int config_load(struct device_config *cfg);

// True if the device is paired with a server (server, token and cert set).
bool config_is_paired(const struct device_config *cfg);

// True if every setting the device needs to run has been provided.
bool config_is_complete(const struct device_config *cfg);

// Saves the boot splash style (a name from effects, or "random"). A paired
// server sets it; it's kept so the next boot shows it before connecting.
int config_save_splash(const char *name);

// Whether the server has accepted this device since it was last paired.
// False on the first start after pairing (and after a firmware update from a
// version that didn't record it), which is when the pairing animation plays.
bool config_pairing_confirmed(void);

// Records that the server accepted the device. Setting the server, token or
// certificate again clears it.
int config_confirm_pairing(void);

// The SHA-256 of a PEM certificate, as 32 bytes. Returns 0 on success.
int config_cert_fingerprint(const char *pem, unsigned char out[32]);

// Starts a background task that accepts setup commands over the USB serial
// port. Type "help" for the list of commands.
int config_console_start(void);
