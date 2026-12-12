// Modified by ByteBoard contributors, 2024: log free heap and PSRAM after each update
// Modified by ByteBoard contributors, 2026: restart instead of halting if WiFi setup fails

#include <assets.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include <webp/demux.h>

#include "display.h"
#include "flash.h"
#include "gfx.h"
#include "remote.h"
#include "sdkconfig.h"
#include "wifi.h"

static const char* TAG = "main";

void app_main(void) {
  ESP_LOGI(TAG, "Hello world!");

  // Setup the device flash storage.
  if (flash_initialize()) {
    ESP_LOGE(TAG, "failed to initialize flash");
    return;
  }
  esp_register_shutdown_handler(&flash_shutdown);

  // Setup the display.
  if (gfx_initialize(ASSET_NOAPPS_WEBP, ASSET_NOAPPS_WEBP_LEN)) {
    ESP_LOGE(TAG, "failed to initialize gfx");
    return;
  }
  esp_register_shutdown_handler(&display_shutdown);

  // Setup WiFi.
  // Only fails on setup errors; if the network just isn't reachable yet it
  // keeps reconnecting in the background. A setup error is unlikely to fix
  // itself, so restart rather than sit with no network forever.
  if (wifi_initialize(TIDBYT_WIFI_SSID, TIDBYT_WIFI_PASSWORD)) {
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
    if (remote_get(TIDBYT_REMOTE_URL, &webp, &len)) {
      ESP_LOGE(TAG, "Failed to get webp");
    } else {
      ESP_LOGI(TAG, "Updated webp (%d bytes)", len);
      ESP_LOGI(TAG, "Available heap : %d bytes | psram : %d bytes ", esp_get_free_heap_size(), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      gfx_update(webp, len);
      free(webp);
    }

    vTaskDelay(pdMS_TO_TICKS(10000));
  }
}
