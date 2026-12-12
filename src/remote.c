// Modified by ByteBoard contributors, 2024: more detailed logging on response buffer allocation failure
// Modified by ByteBoard contributors, 2026: fix double free on oversized responses; reject non-200 responses
// Modified by ByteBoard contributors, 2026: parse the X-Brightness header

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_tls.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char* TAG = "remote";

struct remote_state {
  void* buf;
  size_t len;
  size_t size;
  size_t max;
  bool failed;  // set once the buffer is dropped; later data is ignored
  int brightness;  // from X-Brightness, or -1
};

#define HTTP_BUFFER_SIZE_MAX (512 * 1024)
#define HTTP_BUFFER_SIZE_DEFAULT (32 * 1024)

#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#define MIN(a, b) (((a) < (b)) ? (a) : (b))

static esp_err_t _httpCallback(esp_http_client_event_t* event) {
  esp_err_t err = ESP_OK;

  switch (event->event_id) {
    case HTTP_EVENT_ERROR:
      ESP_LOGE(TAG, "HTTP_EVENT_ERROR");
      break;

    case HTTP_EVENT_ON_CONNECTED:
      ESP_LOGD(TAG, "HTTP_EVENT_ON_CONNECTED");
      break;

    case HTTP_EVENT_HEADER_SENT:
      ESP_LOGD(TAG, "HTTP_EVENT_HEADER_SENT");
      break;

    case HTTP_EVENT_ON_HEADER:
      ESP_LOGD(TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", event->header_key,
               event->header_value);
      if (event->user_data != NULL &&
          strcasecmp(event->header_key, "X-Brightness") == 0) {
        char* end;
        long v = strtol(event->header_value, &end, 10);
        if (end != event->header_value && *end == '\0' && v >= 0 && v <= 100) {
          ((struct remote_state*)event->user_data)->brightness = (int)v;
        } else {
          ESP_LOGW(TAG, "ignoring invalid X-Brightness: %s", event->header_value);
        }
      }
      break;

    case HTTP_EVENT_ON_DATA:
      ESP_LOGD(TAG, "HTTP_EVENT_ON_DATA, len=%d", event->data_len);

      if (event->user_data == NULL) {
        ESP_LOGW(TAG, "Discarding HTTP response due to missing state");
        break;
      }

      struct remote_state* state = (struct remote_state*)event->user_data;

      // The HTTP client ignores our return value and keeps delivering data,
      // so once we've given up on this response, drop the rest of it.
      if (state->failed) {
        break;
      }

      // If needed, resize the buffer to fit the new data
      if (event->data_len + state->len > state->size) {
        // Determine new size
        state->size =
            MAX(MIN(state->size * 2, state->max), state->len + event->data_len);
        if (state->size > state->max) {
          ESP_LOGE(TAG, "Response size exceeds allowed max (%d bytes)",
                   state->max);
          free(state->buf);
          state->buf = NULL;
          state->failed = true;
          err = ESP_ERR_NO_MEM;
          break;
        }

        // And reallocate
        void* new = realloc(state->buf, state->size);
        if (new == NULL) {
          ESP_LOGE(TAG, "Resizing response buffer failed (%d bytes)", state->size);
          ESP_LOGI(TAG, "Available heap : %d bytes", esp_get_free_heap_size());
          free(state->buf);
          state->buf = NULL;
          state->failed = true;
          err = ESP_ERR_NO_MEM;
          break;
        }
        state->buf = new;
      }

      // Copy over the new data
      memcpy((uint8_t*)state->buf + state->len, event->data, event->data_len);
      state->len += event->data_len;
      break;

    case HTTP_EVENT_ON_FINISH:
      ESP_LOGD(TAG, "HTTP_EVENT_ON_FINISH");
      break;

    case HTTP_EVENT_DISCONNECTED:
      ESP_LOGD(TAG, "HTTP_EVENT_DISCONNECTED");

      int mbedtlsErr = 0;
      esp_err_t tlsErr =
          esp_tls_get_and_clear_last_error(event->data, &mbedtlsErr, NULL);
      if (tlsErr != ESP_OK) {
        ESP_LOGE(TAG, "HTTP error - %s (mbedtls: 0x%x)",
                 esp_err_to_name(tlsErr), mbedtlsErr);
      }
      break;
  }

  return err;
}

int remote_get(const char* url, uint8_t** buf, size_t* len, int* brightness) {
  *brightness = -1;

  // State for processing the response
  struct remote_state state = {
      .buf = malloc(HTTP_BUFFER_SIZE_DEFAULT),
      .len = 0,
      .size = HTTP_BUFFER_SIZE_DEFAULT,
      .max = HTTP_BUFFER_SIZE_MAX,
      .failed = false,
      .brightness = -1,
  };

  if (state.buf == NULL) {
    ESP_LOGE(TAG, "couldn't allocate HTTP receive buffer");
    return 1;
  }

  // Set up http client
  esp_http_client_config_t config = {
      .url = url,
      .event_handler = _httpCallback,
      .user_data = &state,
      .timeout_ms = 10e3,
      .crt_bundle_attach = esp_crt_bundle_attach,
  };

  esp_http_client_handle_t http = esp_http_client_init(&config);
  if (http == NULL) {
    ESP_LOGE(TAG, "couldn't initialize HTTP client");
    free(state.buf);
    return 1;
  }

  // Do the request
  esp_err_t err = esp_http_client_perform(http);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "couldn't reach %s: %s", url, esp_err_to_name(err));
    free(state.buf);  // NULL if the callback already freed it
    esp_http_client_cleanup(http);
    return 1;
  }

  *brightness = state.brightness;

  // The response was too large or we ran out of memory part way through.
  if (state.failed) {
    esp_http_client_cleanup(http);
    return 1;
  }

  // Anything other than 200 is not an image (e.g. a 404 or 500 error page).
  int status = esp_http_client_get_status_code(http);
  if (status != 200) {
    ESP_LOGE(TAG, "unexpected HTTP status %d from %s", status, url);
    free(state.buf);
    esp_http_client_cleanup(http);
    return 1;
  }

  if (state.len == 0) {
    ESP_LOGE(TAG, "empty response from %s", url);
    free(state.buf);
    esp_http_client_cleanup(http);
    return 1;
  }

  // Write back the results.
  *buf = state.buf;
  *len = state.len;

  esp_http_client_cleanup(http);

  return 0;
}
