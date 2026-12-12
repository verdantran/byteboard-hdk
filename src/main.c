// Modified by ByteBoard contributors, 2024: log free heap and PSRAM after each update
// Modified by ByteBoard contributors, 2026: restart instead of halting if WiFi setup fails; read settings from NVS instead of build flags
// Modified by ByteBoard contributors, 2026: apply the brightness the server asks for
// Modified by ByteBoard contributors, 2026: splash drawn in code instead of the bundled image
// Modified by ByteBoard contributors, 2026: run as a paired device when paired; splash style and padlock finale
// Modified by ByteBoard contributors, 2026: pairing animation on the first start after pairing

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_system.h>
#include <stdio.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include <webp/demux.h>

#include "config.h"
#include "device.h"
#include "display.h"
#include "effects.h"
#include "flash.h"
#include "gfx.h"
#include "remote.h"
#include "sdkconfig.h"
#include "version.h"
#include "wifi.h"

static const char* TAG = "main";

// Static: the settings are used for the lifetime of the device.
static struct device_config s_config;

void app_main(void) {
  ESP_LOGI(TAG, "ByteBoard firmware %s", BYTEBOARD_VERSION);

  // Setup the device flash storage.
  if (flash_initialize()) {
    ESP_LOGE(TAG, "failed to initialize flash");
    return;
  }
  esp_register_shutdown_handler(&flash_shutdown);

  // Accept setup commands over USB from here on, so a device with missing or
  // wrong settings can always be fixed without reflashing.
  if (config_console_start()) {
    ESP_LOGE(TAG, "failed to start config console");
  }

  // Load settings first: they include the splash style.
  if (config_load(&s_config)) {
    ESP_LOGE(TAG, "failed to read settings");
  }
  int splash = strcmp(s_config.splash, "random") == 0
                   ? (int)(esp_random() % EFFECTS_SPLASH_COUNT)
                   : effects_splash_from_name(s_config.splash);
  gfx_set_splash(splash >= 0 ? splash : EFFECTS_SPLASH_PLASMA);

  // The first start after pairing shows the pairing animation instead, until
  // the server has accepted the device.
  if (config_is_paired(&s_config) && !config_pairing_confirmed()) {
    unsigned char fp[32];
    if (!config_cert_fingerprint(s_config.cert, fp)) {
      gfx_set_pairing(fp);
    }
  }

  // Setup the display.
  if (gfx_initialize()) {
    ESP_LOGE(TAG, "failed to initialize gfx");
    return;
  }
  esp_register_shutdown_handler(&display_shutdown);

  // Until settings are complete, the splash keeps playing while we wait for
  // them to be set over USB (tools/configure.py), which reboots.
  while (!config_is_complete(&s_config)) {
    ESP_LOGW(TAG,
             "Device not configured. Run tools/configure.py, or type 'help' "
             "in a serial monitor.");
    vTaskDelay(pdMS_TO_TICKS(30000));
  }

  // Setup WiFi.
  // Only fails on setup errors; if the network just isn't reachable yet it
  // keeps reconnecting in the background. A setup error is unlikely to fix
  // itself, so restart rather than sit with no network forever.
  if (wifi_initialize(s_config.ssid, s_config.password)) {
    ESP_LOGE(TAG, "failed to initialize WiFi, restarting in 5 s");
    vTaskDelay(pdMS_TO_TICKS(5000));
    esp_restart();
  }
  esp_register_shutdown_handler(&wifi_shutdown);

  uint8_t mac[6];
  char mac_str[18] = "";
  if (!wifi_get_mac(mac)) {
    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    ESP_LOGI(TAG, "WiFi MAC: %s", mac_str);
  }
  remote_set_identity(BYTEBOARD_VERSION, mac_str);

  if (config_is_paired(&s_config)) {
    device_run(&s_config);  // never returns
  }

  // Not paired: poll the image URL.

  for (;;) {
    uint8_t* webp;
    size_t len;
    int brightness;
    int failed = remote_get(s_config.url, &webp, &len, &brightness);
    if (brightness >= 0) {
      display_set_brightness(brightness);  // fades; applies even with no new image
    }
    if (failed) {
      ESP_LOGE(TAG, "Failed to get webp");
    } else {
      ESP_LOGI(TAG, "Downloaded webp (%d bytes)", len);
      // End the splash with the padlock: shut for a verified https:// URL,
      // open for plain http://.
      gfx_set_lock(strncmp(s_config.url, "https://", 8) == 0
                       ? EFFECTS_LOCK_SECURE
                       : EFFECTS_LOCK_INSECURE);
      ESP_LOGI(TAG, "Available heap : %d bytes | psram : %d bytes ", esp_get_free_heap_size(), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      gfx_update(webp, len);
      free(webp);
    }

    vTaskDelay(pdMS_TO_TICKS(10000));
  }
}
