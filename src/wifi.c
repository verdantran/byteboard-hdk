// Modified by ByteBoard contributors, 2026: reconnect indefinitely with backoff; stop logging the WiFi password

#include <esp_event.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include <lwip/err.h>
#include <lwip/sys.h>
#include <nvs_flash.h>
#include <stdbool.h>
#include <string.h>

/* The event group allows multiple bits for each event, but we only care about
 * two events:
 * - we are connected to the AP with an IP
 * - the initial quick retries ran out (we keep retrying in the background) */
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

// Number of immediate reconnect attempts before slowing down.
#define WIFI_FAST_RETRIES 10
// Delay between reconnect attempts once the fast retries are used up.
#define WIFI_RETRY_INTERVAL_MS 10000

static const char* TAG = "wifi station";

static int s_retry_num = 0;

static EventGroupHandle_t s_wifi_event_group;
static TimerHandle_t s_retry_timer;
static bool s_shutting_down = false;

static void _retryTimerCallback(TimerHandle_t timer) {
  if (!s_shutting_down) {
    esp_wifi_connect();
  }
}

static void _wifiHandler(void* arg, esp_event_base_t event_base,
                         int32_t event_id, void* event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    if (s_shutting_down) {
      return;
    }
    if (s_retry_num < WIFI_FAST_RETRIES) {
      s_retry_num++;
      ESP_LOGI(TAG, "disconnected, retrying (%d/%d)", s_retry_num,
               WIFI_FAST_RETRIES);
      esp_wifi_connect();
    } else {
      // Never give up, but slow down. A timer is used because blocking here
      // would stall the system event loop.
      xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
      ESP_LOGW(TAG, "disconnected, retrying in %d s",
               WIFI_RETRY_INTERVAL_MS / 1000);
      xTimerStart(s_retry_timer, 0);
    }
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t* event = (ip_event_got_ip_t*)event_data;
    ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
    s_retry_num = 0;
    xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
  }
}

int wifi_initialize(const char* ssid, const char* password) {
  s_wifi_event_group = xEventGroupCreate();
  if (s_wifi_event_group == NULL) {
    ESP_LOGE(TAG, "Could not create event group");
    return 1;
  }

  s_retry_timer = xTimerCreate("wifi_retry",
                               pdMS_TO_TICKS(WIFI_RETRY_INTERVAL_MS),
                               pdFALSE,  // one-shot
                               NULL, _retryTimerCallback);
  if (s_retry_timer == NULL) {
    ESP_LOGE(TAG, "Could not create retry timer");
    return 1;
  }

  esp_err_t err = esp_netif_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Netif init failed: %s", esp_err_to_name(err));
    return 1;
  }

  err = esp_event_loop_create_default();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Event loop init failed: %s", esp_err_to_name(err));
    return 1;
  }
  esp_netif_create_default_wifi_sta();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  err = esp_wifi_init(&cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(err));
    return 1;
  }

  esp_event_handler_instance_t instance_any_id;
  err = esp_event_handler_instance_register(
      WIFI_EVENT, ESP_EVENT_ANY_ID, &_wifiHandler, NULL, &instance_any_id);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Event handler init failed: %s", esp_err_to_name(err));
    return 1;
  }

  esp_event_handler_instance_t instance_got_ip;
  err = esp_event_handler_instance_register(
      IP_EVENT, IP_EVENT_STA_GOT_IP, &_wifiHandler, NULL, &instance_got_ip);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Event handler registration failed: %s",
             esp_err_to_name(err));
    return 1;
  }

  wifi_config_t wifi_config = {0};
  strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
  strncpy((char*)wifi_config.sta.password, password,
          sizeof(wifi_config.sta.password));
  err = esp_wifi_set_mode(WIFI_MODE_STA);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Set mode failed: %s", esp_err_to_name(err));
    return 1;
  }
  err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Set config failed: %s", esp_err_to_name(err));
    return 1;
  }
  err = esp_wifi_start();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Start failed: %s", esp_err_to_name(err));
    return 1;
  }

  /* Wait until either the connection is established (WIFI_CONNECTED_BIT) or
   * the fast retries are used up (WIFI_FAIL_BIT). The bits are set by
   * _wifiHandler() (see above). */
  EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                         WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                         pdFALSE, pdFALSE, portMAX_DELAY);

  /* xEventGroupWaitBits() returns the bits before the call returned, hence we
   * can test which event actually happened. */
  if (bits & WIFI_CONNECTED_BIT) {
    ESP_LOGI(TAG, "connected to SSID: %s", ssid);
    return 0;
  } else if (bits & WIFI_FAIL_BIT) {
    // Not fatal: reconnection continues in the background, and callers retry
    // their network requests.
    ESP_LOGW(TAG, "could not connect to SSID: %s yet, will keep retrying",
             ssid);
    return 0;
  } else {
    ESP_LOGE(TAG, "Unexpected event");
    return 1;
  }
}

void wifi_shutdown() {
  s_shutting_down = true;
  if (s_retry_timer != NULL) {
    xTimerStop(s_retry_timer, 0);
  }
  esp_wifi_stop();
  esp_wifi_deinit();
}

int wifi_get_mac(uint8_t mac[6]) {
  esp_err_t err = esp_wifi_get_mac(WIFI_IF_STA, mac);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to get MAC address: %s", esp_err_to_name(err));
    return 1;
  }
  return 0;
}
