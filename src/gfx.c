// Modified by ByteBoard contributors, 2024: interrupt in-progress animation when a new one arrives
// Modified by ByteBoard contributors, 2026: free decoder on errors, back off after failed draws, check allocations
// Modified by ByteBoard contributors, 2026: boot splash, transitions, finish a full loop before switching, skip unchanged images
// Modified by ByteBoard contributors, 2026: playback options from the server, readiness for the next image, show-now
// Modified by ByteBoard contributors, 2026: splash styles and a padlock finale; log late frames
// Modified by ByteBoard contributors, 2026: pairing animation in place of the splash on the first start after pairing

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <webp/demux.h>

#include "display.h"
#include "effects.h"
#include "gfx.h"

static const char *TAG = "gfx";

#define GFX_TASK_CORE 1
#define GFX_TASK_PRIO 2
#define GFX_TASK_STACK_SIZE 6144

// How long to wait before retrying after an image fails to decode or draw.
#define GFX_ERROR_BACKOFF_MS 1000


// How long a still image counts as one "loop".
#define GFX_STILL_IMAGE_MS 1000

// A frame shown this much later than its animation asked for counts as late.
#define GFX_LATE_MS 15

#define GFX_SPLASH_FRAME_MS 33      // ~30 fps
#define GFX_TRANSITION_FRAME_MS 20  // ~50 fps

#define W DISPLAY_WIDTH
#define H DISPLAY_HEIGHT

struct gfx_state {
  TaskHandle_t task;
  SemaphoreHandle_t mutex;
  void *buf;  // latest image received; NULL until the first one
  size_t len;
  // Bumped whenever a different image arrives. Read without the mutex while
  // playing, to notice a new image, so it must be volatile.
  volatile int counter;
  // The newest image should replace the current one at once, without
  // waiting for it to finish a loop.
  volatile bool immediate;
};

static struct gfx_state *_state = NULL;

// Playback options; plain ints, written by gfx_set_options from another task.
static volatile int s_max_hold_ms = GFX_DEFAULT_MAX_HOLD_MS;
static volatile int s_transition = GFX_TRANSITION_RANDOM;
static volatile int s_transition_ms = GFX_DEFAULT_TRANSITION_MS;

// The splash's padlock (enum effects_lock) and when it entered that state.
static volatile int s_lock_state = EFFECTS_LOCK_NONE;
static volatile TickType_t s_lock_since = 0;

// The splash style (enum effects_splash).
static volatile int s_splash = EFFECTS_SPLASH_PLASMA;

// The pairing animation replaces the splash (gfx_set_pairing): the pinned
// certificate's fingerprint, which the digits settle into.
static volatile bool s_pairing = false;
static uint8_t s_pair_fp[32];

// A replay of the splash finale requested over USB (gfx_demo_lock), or of
// the pairing animation (gfx_demo_pairing).
static volatile int s_demo_state = EFFECTS_LOCK_NONE;
static volatile bool s_demo_pairing = false;
static uint8_t s_demo_fp[32];
static volatile bool s_demo_pending = false;

// What's on the panel, for gfx_ready_for_next. Guarded by s_play_lock.
static portMUX_TYPE s_play_lock = portMUX_INITIALIZER_UNLOCKED;
static int s_play_counter = 0;
static int s_play_loops = 0;
static TickType_t s_play_started = 0;

// Frames (RGB) used only by the graphics task.
static uint8_t s_shown[EFFECTS_FRAME_BYTES];  // what's on the panel now
static uint8_t s_frame[EFFECTS_FRAME_BYTES];  // next frame to show
static uint8_t s_mix[EFFECTS_FRAME_BYTES];    // transition output

// What's playing, for deciding when a new image may take over.
struct playback {
  int counter;         // _state->counter of the image being played
  int loops;           // complete loops played so far
  TickType_t started;  // when it started showing
};

static void gfx_loop(void *arg);
static void show(const uint8_t *rgb);

int gfx_initialize(void) {
  // Only initialize once
  if (_state) {
    ESP_LOGE(TAG, "Already initialized");
    return 1;
  }

  _state = calloc(1, sizeof(struct gfx_state));
  if (_state == NULL) {
    ESP_LOGE(TAG, "Could not allocate gfx state");
    return 1;
  }

  _state->mutex = xSemaphoreCreateMutex();
  if (_state->mutex == NULL) {
    ESP_LOGE(TAG, "Could not create gfx mutex");
    return 1;
  }

  // Initialize the display
  if (display_initialize()) {
    return 1;
  }

  // Launch the graphics loop in separate task
  BaseType_t ret = xTaskCreatePinnedToCore(gfx_loop,             // pvTaskCode
                                           "gfx_loop",           // pcName
                                           GFX_TASK_STACK_SIZE,  // usStackDepth
                                           NULL,                 // pvParameters
                                           GFX_TASK_PRIO,        // uxPriority
                                           &_state->task,  // pxCreatedTask
                                           GFX_TASK_CORE   // xCoreID
  );
  if (ret != pdPASS) {
    ESP_LOGE(TAG, "Could not create gfx task");
    return 1;
  }

  return 0;
}

void gfx_set_lock(int state) {
  if (state == s_lock_state) return;
  s_lock_since = xTaskGetTickCount();
  s_lock_state = state;
}

// While the padlock's animation plays, the splash stays up.
static bool lock_holds_splash(void) {
  int state = s_lock_state;
  if (state == EFFECTS_LOCK_NONE) return false;
  uint32_t ms = s_pairing ? effects_pairing_duration()
                          : effects_lock_duration((enum effects_lock)state);
  return xTaskGetTickCount() - s_lock_since < pdMS_TO_TICKS(ms);
}

void gfx_set_pairing(const unsigned char fp[32]) {
  memcpy(s_pair_fp, fp, sizeof(s_pair_fp));
  s_pairing = true;
}

void gfx_set_splash(int kind) {
  if (kind >= 0 && kind < EFFECTS_SPLASH_COUNT) s_splash = kind;
}

void gfx_demo_lock(int state) {
  s_demo_state = state;
  s_demo_pairing = false;
  s_demo_pending = true;
}

void gfx_demo_pairing(const unsigned char fp[32]) {
  memcpy(s_demo_fp, fp, sizeof(s_demo_fp));
  s_demo_pairing = true;
  s_demo_pending = true;
}

// Plays the pairing animation once: the digits churn for a while, as while
// connecting, then settle as if the server had just accepted the device.
static void play_demo_pairing(void) {
  ESP_LOGI(TAG, "Demo: pairing animation");
  const uint32_t before = 2500;
  uint32_t total = before + effects_pairing_duration();
  TickType_t start = xTaskGetTickCount(), tick = start;
  for (;;) {
    uint32_t ms = (xTaskGetTickCount() - start) * portTICK_PERIOD_MS;
    if (ms >= total || s_demo_pending) break;
    effects_pairing(s_frame, s_demo_fp, ms,
                    ms >= before ? (int32_t)(ms - before) : -1);
    show(s_frame);
    xTaskDelayUntil(&tick, pdMS_TO_TICKS(GFX_SPLASH_FRAME_MS));
  }
}

// Plays the splash and its padlock finale once, then returns.
static void play_demo(void) {
  int state = s_demo_state;
  s_demo_pending = false;
  if (s_demo_pairing) {
    play_demo_pairing();
    return;
  }
  ESP_LOGI(TAG, "Demo: %s splash with %s padlock",
           effects_splash_name((enum effects_splash)s_splash),
           state == EFFECTS_LOCK_SECURE ? "secure" : "insecure");
  const uint32_t before = 1500;  // some plain splash first, as while connecting
  uint32_t total = before + effects_lock_duration((enum effects_lock)state);
  TickType_t start = xTaskGetTickCount(), tick = start;
  for (;;) {
    uint32_t ms = (xTaskGetTickCount() - start) * portTICK_PERIOD_MS;
    if (ms >= total || s_demo_pending) break;
    effects_splash((enum effects_splash)s_splash, s_frame, ms + 800);  // no fade-in
    if (ms >= before) {
      effects_lock(s_frame, (enum effects_lock)state, ms - before);
    }
    show(s_frame);
    xTaskDelayUntil(&tick, pdMS_TO_TICKS(GFX_SPLASH_FRAME_MS));
  }
}

void gfx_set_options(int max_hold_ms, int transition, int transition_ms) {
  s_max_hold_ms = max_hold_ms;
  s_transition = transition;
  s_transition_ms = transition_ms;
}

bool gfx_ready_for_next(int dwell_ms) {
  if (_state == NULL) {
    return false;
  }
  portENTER_CRITICAL(&s_play_lock);
  int counter = s_play_counter, loops = s_play_loops;
  TickType_t started = s_play_started;
  portEXIT_CRITICAL(&s_play_lock);

  if (counter == 0) {
    return true;  // nothing received yet
  }
  if (_state->counter != counter) {
    return false;  // the last image is still waiting to go on
  }
  TickType_t shown = xTaskGetTickCount() - started;
  if (shown < pdMS_TO_TICKS(dwell_ms)) {
    return false;
  }
  return loops >= 1 || shown >= pdMS_TO_TICKS(s_max_hold_ms);
}

static void set_playing(int counter, int loops, TickType_t started) {
  portENTER_CRITICAL(&s_play_lock);
  s_play_counter = counter;
  s_play_loops = loops;
  s_play_started = started;
  portEXIT_CRITICAL(&s_play_lock);
}

int gfx_update_now(const void *webp, size_t len) {
  return gfx_update_ex(webp, len, true);
}

int gfx_update(const void *webp, size_t len) {
  return gfx_update_ex(webp, len, false);
}

int gfx_update_ex(const void *webp, size_t len, bool immediate) {
  if (pdTRUE != xSemaphoreTake(_state->mutex, portMAX_DELAY)) {
    ESP_LOGE(TAG, "Could not take gfx mutex");
    return 1;
  }

  // The same image is usually fetched again and again; ignore it so the
  // animation isn't restarted (or transitioned to itself).
  if (_state->buf != NULL && len == _state->len &&
      memcmp(_state->buf, webp, len) == 0) {
    xSemaphoreGive(_state->mutex);
    return 0;
  }

  // Allocate before freeing so a failed allocation keeps the current image.
  if (_state->buf == NULL || len > _state->len) {
    void *buf = malloc(len);
    if (buf == NULL) {
      ESP_LOGE(TAG, "Could not allocate gfx buffer (%d bytes)", len);
      xSemaphoreGive(_state->mutex);
      return 1;
    }
    free(_state->buf);
    _state->buf = buf;
  }
  memcpy(_state->buf, webp, len);
  _state->len = len;
  _state->immediate = immediate;
  _state->counter++;
  ESP_LOGI(TAG, "New image (%d bytes)%s", len, immediate ? ", showing now" : "");

  xSemaphoreGive(_state->mutex);
  return 0;
}

void gfx_shutdown() { display_shutdown(); }

static void show(const uint8_t *rgb) {
  display_draw(rgb, W, H, 3, 0, 1, 2);
  if (rgb != s_shown) {
    memcpy(s_shown, rgb, EFFECTS_FRAME_BYTES);
  }
}

// Converts a decoded RGBA canvas to a panel-sized RGB frame, cropping or
// padding with black if the image isn't exactly the panel's size.
static void to_panel(const uint8_t *rgba, int cw, int ch, uint8_t *out) {
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      uint8_t *o = &out[(y * W + x) * 3];
      if (x < cw && y < ch) {
        const uint8_t *p = &rgba[(y * cw + x) * 4];
        o[0] = p[0];
        o[1] = p[1];
        o[2] = p[2];
      } else {
        o[0] = o[1] = o[2] = 0;
      }
    }
  }
}

// Animates from what's on the panel now (s_shown) to `to`.
static void transition_to(const uint8_t *to) {
  int choice = s_transition;
  int ms = s_transition_ms;
  if (choice == GFX_TRANSITION_NONE || ms <= 0) {
    return;
  }
  enum effects_transition kind = choice == GFX_TRANSITION_RANDOM
                                     ? effects_random_transition()
                                     : (enum effects_transition)choice;
  ESP_LOGI(TAG, "Transition: %s", effects_transition_name(kind));

  const TickType_t span = pdMS_TO_TICKS(ms);
  TickType_t start = xTaskGetTickCount();
  TickType_t tick = start;
  for (;;) {
    TickType_t elapsed = xTaskGetTickCount() - start;
    if (elapsed >= span) break;
    effects_transition(kind, s_shown, to, (float)elapsed / span, s_mix);
    display_draw(s_mix, W, H, 3, 0, 1, 2);  // s_shown stays the "from" image
    xTaskDelayUntil(&tick, pdMS_TO_TICKS(GFX_TRANSITION_FRAME_MS));
  }
}

static bool may_switch(const struct playback *pb) {
  if (_state->counter == pb->counter) {
    return false;  // nothing new
  }
  if (pb->loops >= 1 || _state->immediate) {
    return true;
  }
  return xTaskGetTickCount() - pb->started >= pdMS_TO_TICKS(s_max_hold_ms);
}

// Plays one loop of the image. Returns 1 if the loop completed, 0 if it was
// cut short for a newer image, -1 on error.
static int play_webp(const uint8_t *buf, size_t len,
                     const struct playback *pb, bool transition) {
  WebPData webpData;
  WebPDataInit(&webpData);
  webpData.bytes = buf;
  webpData.size = len;

  WebPAnimDecoderOptions decoderOptions;
  WebPAnimDecoderOptionsInit(&decoderOptions);
  decoderOptions.color_mode = MODE_RGBA;

  WebPAnimDecoder *decoder = WebPAnimDecoderNew(&webpData, &decoderOptions);
  if (decoder == NULL) {
    ESP_LOGE(TAG, "Could not create WebP decoder");
    return -1;
  }

  WebPAnimInfo animation;
  if (!WebPAnimDecoderGetInfo(decoder, &animation)) {
    ESP_LOGE(TAG, "Could not get WebP animation");
    WebPAnimDecoderDelete(decoder);
    return -1;
  }

  int lastTimestamp = 0;
  int delay = 0;
  TickType_t frameTick = xTaskGetTickCount();
  // Frames shown later than the animation asked for, to spot stutter.
  int late = 0;
  TickType_t worst = 0;

  for (int j = 0; j < animation.frame_count; j++) {
    // Don't check right after switching: the new image's first frame comes
    // in through the transition.
    if (s_demo_pending || (!(j == 0 && transition) && may_switch(pb))) {
      WebPAnimDecoderDelete(decoder);
      return 0;
    }

    uint8_t *pix;
    int timestamp;
    if (!WebPAnimDecoderGetNext(decoder, &pix, &timestamp)) {
      ESP_LOGE(TAG, "Could not decode WebP frame %d", j);
      WebPAnimDecoderDelete(decoder);
      return -1;
    }
    to_panel(pix, animation.canvas_width, animation.canvas_height, s_frame);

    if (delay > 0) {
      TickType_t due = frameTick + pdMS_TO_TICKS(delay);
      if (xTaskDelayUntil(&frameTick, pdMS_TO_TICKS(delay)) == pdFALSE) {
        TickType_t behind = xTaskGetTickCount() - due;
        if (behind > pdMS_TO_TICKS(GFX_LATE_MS)) {
          late++;
          if (behind > worst) worst = behind;
        }
      }
    }
    if (j == 0 && transition) {
      transition_to(s_frame);
    }
    frameTick = xTaskGetTickCount();
    show(s_frame);
    delay = timestamp - lastTimestamp;
    lastTimestamp = timestamp;
  }
  if (delay > 0) {
    xTaskDelayUntil(&frameTick, pdMS_TO_TICKS(delay));
  }
  if (animation.frame_count == 1) {
    xTaskDelayUntil(&frameTick, pdMS_TO_TICKS(GFX_STILL_IMAGE_MS));
  }
  if (late > 0) {
    ESP_LOGW(TAG, "%d of %d frames late, worst by %d ms", late,
             animation.frame_count, (int)(worst * portTICK_PERIOD_MS));
  }

  WebPAnimDecoderDelete(decoder);
  return 1;
}

static void gfx_loop(void *arg) {
  void *webp = NULL;
  size_t len = 0;
  size_t capacity = 0;
  struct playback pb = {.counter = 0, .loops = 0, .started = 0};
  bool transition = false;

  TickType_t splashStart = xTaskGetTickCount();
  TickType_t splashTick = splashStart;

  ESP_LOGI(TAG, "Graphics loop running on core %d", xPortGetCoreID());

  for (;;) {
    // We're between loops here, so a newer image (if any) may take over.
    if (_state->counter != pb.counter && !(webp == NULL && lock_holds_splash())) {
      if (pdTRUE != xSemaphoreTake(_state->mutex, portMAX_DELAY)) {
        ESP_LOGE(TAG, "Could not take gfx mutex");
        vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
        continue;
      }
      bool ok = true;
      if (_state->len > capacity) {
        void *buf = malloc(_state->len);
        if (buf == NULL) {
          ESP_LOGE(TAG, "Could not allocate local gfx buffer (%d bytes)",
                   _state->len);
          ok = false;  // keep what we have; retry next time round
        } else {
          free(webp);
          webp = buf;
          capacity = _state->len;
        }
      }
      if (ok) {
        memcpy(webp, _state->buf, _state->len);
        len = _state->len;
        if (pb.counter != 0 || pb.loops > 0) {
          ESP_LOGI(TAG, "Switching image after %d loop(s)", pb.loops);
        }
        pb.counter = _state->counter;
        pb.loops = 0;
        pb.started = xTaskGetTickCount();
        _state->immediate = false;
        set_playing(pb.counter, pb.loops, pb.started);
        transition = true;
      }
      xSemaphoreGive(_state->mutex);
      if (!ok && webp == NULL) {
        vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
      }
    }

    if (s_demo_pending) {
      play_demo();
      transition = true;  // back into the image
      continue;
    }

    // Nothing received yet: show the splash, one frame per pass.
    if (webp == NULL) {
      TickType_t now = xTaskGetTickCount();
      uint32_t ms = (now - splashStart) * portTICK_PERIOD_MS;
      if (s_pairing) {
        // The digits settle once the server has accepted the device.
        int32_t paired_ms =
            s_lock_state == EFFECTS_LOCK_SECURE
                ? (int32_t)((now - s_lock_since) * portTICK_PERIOD_MS)
                : -1;
        effects_pairing(s_frame, s_pair_fp, ms, paired_ms);
      } else {
        effects_splash((enum effects_splash)s_splash, s_frame, ms);
        effects_lock(s_frame, (enum effects_lock)s_lock_state,
                     (now - s_lock_since) * portTICK_PERIOD_MS);
      }
      show(s_frame);
      xTaskDelayUntil(&splashTick, pdMS_TO_TICKS(GFX_SPLASH_FRAME_MS));
      continue;
    }

    int r = play_webp(webp, len, &pb, transition);
    transition = false;
    if (r == 1) {
      pb.loops++;
      set_playing(pb.counter, pb.loops, pb.started);
    } else if (r < 0) {
      // E.g. the data isn't a valid WebP. Wait before retrying so this task
      // doesn't spin and flood the log.
      ESP_LOGE(TAG, "Could not draw webp");
      pb.loops++;  // let a newer image replace a broken one straight away
      set_playing(pb.counter, pb.loops, pb.started);
      vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
    }
  }
}
