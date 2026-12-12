// Modified by ByteBoard contributors, 2024: log free heap and PSRAM after each update
// Modified by ByteBoard contributors, 2026: restart instead of halting if WiFi setup fails; read settings from NVS instead of build flags
// Modified by ByteBoard contributors, 2026: apply the brightness the server asks for
// Modified by ByteBoard contributors, 2026: splash drawn in code instead of the bundled image

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include <webp/demux.h>

#include "config.h"
#include "display.h"
#include "flash.h"
#include "gfx.h"
#include "remote.h"
#include "sdkconfig.h"
#include "wifi.h"

static const char* TAG = "main";

// Static: the URL is used for the lifetime of the device.
static struct device_config s_config;

void app_main(void) {
  ESP_LOGI(TAG, "Hello world!");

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

  // Setup the display.
  if (gfx_initialize()) {
    ESP_LOGE(TAG, "failed to initialize gfx");
    return;
  }
  esp_register_shutdown_handler(&display_shutdown);

  // Load settings. Until they're complete, the splash keeps playing while we wait
  // for them to be set over USB (tools/configure.py), which reboots.
  if (config_load(&s_config)) {
    ESP_LOGE(TAG, "failed to read settings");
  }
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
  if (!wifi_get_mac(mac)) {
    ESP_LOGI(TAG, "WiFi MAC: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1],
             mac[2], mac[3], mac[4], mac[5]);
  }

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
      ESP_LOGI(TAG, "Available heap : %d bytes | psram : %d bytes ", esp_get_free_heap_size(), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      gfx_update(webp, len);
      free(webp);
    }

    vTaskDelay(pdMS_TO_TICKS(10000));
  }
}
