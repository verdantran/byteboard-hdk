// A paired device: talks to the server's device endpoints over HTTPS,
// trusting only the certificate set at pairing.
//
// Two tasks:
//  - events: keeps one request open to /api/device/events. The server
//    answers when anything changes (brightness, playback settings, a skip or
//    show in the dashboard) or after ~25 s with nothing new.
//  - fetch (the caller of device_run): asks /api/device/next for an image
//    whenever the one on the panel has had its turn, or at once when the
//    server says so.

#include "device.h"

#include <cJSON.h>
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "effects.h"
#include "gfx.h"
#include "remote.h"

static const char *TAG = "device";

#define EVENTS_TIMEOUT_MS 40000   // the server holds a request up to 25 s
#define EVENTS_MAX_LEN 4096
#define EVENTS_TASK_STACK 8192
// Network work (TLS handshakes especially) stays on core 0, below the
// graphics task, so it never steals time from animations on core 1.
#define EVENTS_TASK_PRIO 1
#define EVENTS_TASK_CORE 0
#define RETRY_MIN_MS 2000
#define RETRY_MAX_MS 60000
#define REJECTED_RETRY_MS 60000   // token revoked or wrong: try now and then
#define READY_CHECK_MS 250

#define DEFAULT_DWELL_MS 10000

#define BIT_ADVANCE BIT0
#define BIT_FIRST_STATE BIT1  // the first events attempt has finished
#define FIRST_STATE_WAIT_MS 20000

static const struct device_config *s_cfg;
static EventGroupHandle_t s_events;
static char s_url_events[CONFIG_SERVER_MAX_LEN + 64];
static char s_url_next[CONFIG_SERVER_MAX_LEN + 32];

// True from the first start after pairing until the server accepts this
// device's token. The pairing animation is on the panel meanwhile.
static volatile bool s_fresh;

// The first response from the server proves TLS against the pinned
// certificate worked: close the padlock on the splash. A freshly paired
// device waits for more than that: see accepted().
static void secured(void) {
  if (!s_fresh) gfx_set_lock(EFFECTS_LOCK_SECURE);
}

// The server answered a request made with this device's token, so the
// pairing works end to end. On a freshly paired device this is what lets the
// pairing animation finish, and it's remembered so later starts show the
// usual splash.
static void accepted(void) {
  gfx_set_lock(EFFECTS_LOCK_SECURE);
  if (!s_fresh) return;
  s_fresh = false;
  ESP_LOGI(TAG, "The server accepted this device: paired");
  if (config_confirm_pairing()) {
    ESP_LOGE(TAG, "Could not record that pairing succeeded");
  }
}

// The splash style the server last asked for ("" until it says).
static char s_splash[CONFIG_SPLASH_MAX_LEN + 1];

// Saves a new splash style from the server and, unless this is the first
// state after boot (when the splash has only just played), previews it.
static void apply_splash(const char *name, bool preview) {
  if (name == NULL || strcmp(name, s_splash) == 0) return;
  bool is_random = strcmp(name, "random") == 0;
  int kind = is_random ? (int)(esp_random() % EFFECTS_SPLASH_COUNT)
                       : effects_splash_from_name(name);
  if (kind < 0) {
    ESP_LOGW(TAG, "Unknown splash '%s'", name);
    return;
  }
  bool stored = strcmp(name, s_cfg->splash) == 0;
  snprintf(s_splash, sizeof(s_splash), "%s", name);
  if (stored && !preview) return;  // already what this boot showed
  if (config_save_splash(name)) {
    ESP_LOGE(TAG, "Could not save the splash style");
  }
  ESP_LOGI(TAG, "Splash style: %s", name);
  gfx_set_splash(kind);
  if (preview) gfx_demo_lock(EFFECTS_LOCK_SECURE);
}

// Set from the events task, read by the fetch loop.
static volatile int s_dwell_ms = DEFAULT_DWELL_MS;

static int transition_from_name(const char *name) {
  if (name == NULL || strcmp(name, "random") == 0) return GFX_TRANSITION_RANDOM;
  if (strcmp(name, "none") == 0) return GFX_TRANSITION_NONE;
  if (strcmp(name, "crossfade") == 0) return EFFECTS_CROSSFADE;
  if (strcmp(name, "push") == 0) return EFFECTS_PUSH_LEFT;
  if (strcmp(name, "slide") == 0) return EFFECTS_SLIDE_UP;
  if (strcmp(name, "dissolve") == 0) return EFFECTS_DISSOLVE;
  ESP_LOGW(TAG, "Unknown transition '%s', using random", name);
  return GFX_TRANSITION_RANDOM;
}

static int json_int(const cJSON *obj, const char *key, int fallback, int lo,
                    int hi) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
  if (!cJSON_IsNumber(v)) return fallback;
  double d = v->valuedouble;
  if (d < lo) return lo;
  if (d > hi) return hi;
  return (int)d;
}

// Applies a state from the server. Returns 0 on success.
static int apply_state(const char *body, size_t len, double *version,
                       double *advance, bool *have_advance) {
  cJSON *root = cJSON_ParseWithLength(body, len);
  if (root == NULL) {
    ESP_LOGE(TAG, "Server sent invalid JSON");
    return 1;
  }
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "version");
  if (!cJSON_IsNumber(v)) {
    ESP_LOGE(TAG, "Server state has no version");
    cJSON_Delete(root);
    return 1;
  }
  bool first = *version < 0;  // the first state since boot
  bool changed = v->valuedouble != *version;
  *version = v->valuedouble;

  if (changed) {
    int brightness = json_int(root, "brightness", -1, 0, 100);
    if (brightness >= 0) {
      display_set_brightness(brightness);
    }
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(root, "display");
    if (cJSON_IsObject(d)) {
      s_dwell_ms = json_int(d, "dwellSeconds", 10, 1, 3600) * 1000;
      int hold_ms = json_int(d, "maxHoldSeconds", 60, 1, 3600) * 1000;
      const cJSON *t = cJSON_GetObjectItemCaseSensitive(d, "transition");
      int transition =
          transition_from_name(cJSON_IsString(t) ? t->valuestring : NULL);
      int transition_ms = json_int(d, "transitionMs", 500, 0, 5000);
      gfx_set_options(hold_ms, transition, transition_ms);
      const cJSON *sp = cJSON_GetObjectItemCaseSensitive(d, "splash");
      if (cJSON_IsString(sp)) {
        apply_splash(sp->valuestring, !first);
      }
      ESP_LOGI(TAG,
               "Settings v%.0f: brightness %d%%, %d s per app, hold %d s, "
               "transition %s %d ms",
               *version, brightness, s_dwell_ms / 1000, hold_ms / 1000,
               cJSON_IsString(t) ? t->valuestring : "random", transition_ms);
    }
  }

  // A change in "advance" means fetch the next image now. The first value
  // seen is just a baseline.
  const cJSON *a = cJSON_GetObjectItemCaseSensitive(root, "advance");
  if (cJSON_IsNumber(a)) {
    if (*have_advance && a->valuedouble != *advance) {
      ESP_LOGI(TAG, "Server asked for the next image now");
      xEventGroupSetBits(s_events, BIT_ADVANCE);
    }
    *advance = a->valuedouble;
    *have_advance = true;
  }
  cJSON_Delete(root);
  return 0;
}

static void events_task(void *arg) {
  struct remote_session *session = remote_session_new();
  double version = -1, advance = 0;
  bool have_advance = false;
  int retry_ms = RETRY_MIN_MS;

  for (;;) {
    if (version < 0) {
      snprintf(s_url_events, sizeof(s_url_events), "%s/api/device/events",
               s_cfg->server);
    } else {
      snprintf(s_url_events, sizeof(s_url_events),
               "%s/api/device/events?v=%.0f", s_cfg->server, version);
    }
    struct remote_request req = {
        .url = s_url_events,
        .cert_pem = s_cfg->cert,
        .token = s_cfg->token,
        .timeout_ms = EVENTS_TIMEOUT_MS,
        .max_len = EVENTS_MAX_LEN,
    };
    struct remote_response resp;
    int failed = session ? remote_session_request(session, &req, &resp)
                         : remote_request(&req, &resp);
    if (!failed) secured();

    int wait_ms = 0;
    if (failed) {
      wait_ms = retry_ms;
    } else if (resp.status == 200 && resp.body != NULL) {
      if (apply_state((const char *)resp.body, resp.len, &version, &advance,
                      &have_advance)) {
        wait_ms = retry_ms;
      } else {
        accepted();
        retry_ms = RETRY_MIN_MS;
      }
    } else if (resp.status == 401) {
      ESP_LOGE(TAG,
               "The server doesn't recognise this device's token (removed in "
               "the dashboard?). Pair it again with tools/configure.py.");
      wait_ms = REJECTED_RETRY_MS;
    } else {
      ESP_LOGE(TAG, "Events: unexpected HTTP status %d", resp.status);
      wait_ms = retry_ms;
    }
    free(resp.body);
    xEventGroupSetBits(s_events, BIT_FIRST_STATE);

    if (wait_ms > 0) {
      vTaskDelay(pdMS_TO_TICKS(wait_ms));
      if (retry_ms < RETRY_MAX_MS) retry_ms *= 2;
      if (retry_ms > RETRY_MAX_MS) retry_ms = RETRY_MAX_MS;
    }
  }
}

// Fetches the next image. Returns how long to wait before the next fetch
// may happen, in ms.
static struct remote_session *s_next_session;

static int fetch_next(bool now) {
  struct remote_request req = {
      .url = s_url_next,
      .cert_pem = s_cfg->cert,
      .token = s_cfg->token,
  };
  struct remote_response resp;
  int failed = s_next_session ? remote_session_request(s_next_session, &req, &resp)
                              : remote_request(&req, &resp);
  if (failed) {
    return RETRY_MIN_MS * 2;
  }
  secured();
  if (resp.brightness >= 0) {
    display_set_brightness(resp.brightness);
  }
  int wait = s_dwell_ms;
  switch (resp.status) {
    case 200:
      accepted();
      ESP_LOGI(TAG, "Downloaded webp (%d bytes)", resp.len);
      ESP_LOGI(TAG, "Available heap : %d bytes | psram : %d bytes ",
               esp_get_free_heap_size(),
               heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      gfx_update_ex(resp.body, resp.len, now);
      break;
    case 204:
      accepted();
      ESP_LOGW(TAG, "The server has no apps to show");
      break;
    case 401:
      ESP_LOGE(TAG, "Token rejected; pair this device again");
      wait = REJECTED_RETRY_MS;
      break;
    default:
      ESP_LOGE(TAG, "Next: unexpected HTTP status %d", resp.status);
      wait = RETRY_MIN_MS * 2;
  }
  free(resp.body);
  return wait;
}

void device_run(const struct device_config *cfg) {
  s_cfg = cfg;
  s_fresh = !config_pairing_confirmed();
  snprintf(s_url_next, sizeof(s_url_next), "%s/api/device/next", cfg->server);
  ESP_LOGI(TAG, "Paired with %s", cfg->server);

  s_next_session = remote_session_new();

  // Settings come first: the first image waits for them, so even the first
  // transition is the server's, and the two TLS handshakes (CPU-heavy)
  // don't run at the same time at boot.
  s_events = xEventGroupCreate();
  if (s_events == NULL ||
      xTaskCreatePinnedToCore(events_task, "device_events", EVENTS_TASK_STACK,
                              NULL, EVENTS_TASK_PRIO, NULL,
                              EVENTS_TASK_CORE) != pdPASS) {
    ESP_LOGE(TAG, "Could not start the events task; fetching on a timer only");
  }

  if (s_events != NULL) {
    xEventGroupWaitBits(s_events, BIT_FIRST_STATE, pdFALSE, pdTRUE,
                        pdMS_TO_TICKS(FIRST_STATE_WAIT_MS));
  }

  TickType_t last = 0;
  int wait_ms = 0;
  for (;;) {
    bool now = false;
    if (s_events != NULL) {
      EventBits_t bits = xEventGroupWaitBits(s_events, BIT_ADVANCE, pdTRUE,
                                             pdFALSE,
                                             pdMS_TO_TICKS(READY_CHECK_MS));
      now = bits & BIT_ADVANCE;
    } else {
      vTaskDelay(pdMS_TO_TICKS(READY_CHECK_MS));
    }

    // Normally: once the panel's image has had its turn, and not more often
    // than the server's pace (an unchanged image doesn't restart its turn).
    bool due = xTaskGetTickCount() - last >= pdMS_TO_TICKS(wait_ms) &&
               gfx_ready_for_next(s_dwell_ms);
    if (!now && !due) {
      continue;
    }
    wait_ms = fetch_next(now);
    last = xTaskGetTickCount();

  }
}
