#pragma once

#include <stdbool.h>

// Device settings, stored in NVS so they survive reflashing and never need to
// be compiled into the firmware.

#define CONFIG_SSID_MAX_LEN 32      // 802.11 limit
#define CONFIG_PASSWORD_MAX_LEN 64  // WPA2: 8-63 chars, or 64 hex digits
#define CONFIG_URL_MAX_LEN 511

struct device_config {
  char ssid[CONFIG_SSID_MAX_LEN + 1];
  char password[CONFIG_PASSWORD_MAX_LEN + 1];
  char url[CONFIG_URL_MAX_LEN + 1];
};

// Loads settings from NVS. Missing values are left as empty strings. Returns
// 0 on success (even if values are missing), 1 on a storage error.
// flash_initialize() must have been called first.
int config_load(struct device_config *cfg);

// True if every setting the device needs to run has been provided.
bool config_is_complete(const struct device_config *cfg);

// Starts a background task that accepts setup commands over the USB serial
// port. Type "help" for the list of commands.
int config_console_start(void);
