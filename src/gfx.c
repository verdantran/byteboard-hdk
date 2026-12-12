// Modified by ByteBoard contributors, 2024: interrupt in-progress animation when a new one arrives
// Modified by ByteBoard contributors, 2026: free decoder on errors, back off after failed draws, check allocations
// Modified by ByteBoard contributors, 2026: boot splash, transitions, finish a full loop before switching, skip unchanged images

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

static const char *TAG = "gfx";

#define GFX_TASK_CORE 1
#define GFX_TASK_PRIO 2
#define GFX_TASK_STACK_SIZE 6144

// How long to wait before retrying after an image fails to decode or draw.
#define GFX_ERROR_BACKOFF_MS 1000

// An image plays through at least once before a newer one replaces it, unless
// it has already been showing this long (so one very long animation can't
// hold the display indefinitely).
#define GFX_MAX_HOLD_MS 60000

// How long a still image counts as one "loop".
#define GFX_STILL_IMAGE_MS 1000

#define GFX_SPLASH_FRAME_MS 33      // ~30 fps
#define GFX_TRANSITION_MS 500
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
};

static struct gfx_state *_state = NULL;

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

int gfx_update(const void *webp, size_t len) {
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
  _state->counter++;
  ESP_LOGI(TAG, "New image (%d bytes)", len);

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
  enum effects_transition kind = effects_random_transition();
  ESP_LOGI(TAG, "Transition: %s", effects_transition_name(kind));

  const TickType_t span = pdMS_TO_TICKS(GFX_TRANSITION_MS);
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
  if (pb->loops >= 1) {
    return true;
  }
  return xTaskGetTickCount() - pb->started >= pdMS_TO_TICKS(GFX_MAX_HOLD_MS);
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

  for (int j = 0; j < animation.frame_count; j++) {
    // Don't check right after switching: the new image's first frame comes
    // in through the transition.
    if (!(j == 0 && transition) && may_switch(pb)) {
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
      xTaskDelayUntil(&frameTick, pdMS_TO_TICKS(delay));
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
    if (_state->counter != pb.counter) {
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
        transition = true;
      }
      xSemaphoreGive(_state->mutex);
      if (!ok && webp == NULL) {
        vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
      }
    }

    // Nothing received yet: show the splash, one frame per pass.
    if (webp == NULL) {
      uint32_t ms = (xTaskGetTickCount() - splashStart) * portTICK_PERIOD_MS;
      effects_splash(s_frame, ms);
      show(s_frame);
      xTaskDelayUntil(&splashTick, pdMS_TO_TICKS(GFX_SPLASH_FRAME_MS));
      continue;
    }

    int r = play_webp(webp, len, &pb, transition);
    transition = false;
    if (r == 1) {
      pb.loops++;
    } else if (r < 0) {
      // E.g. the data isn't a valid WebP. Wait before retrying so this task
      // doesn't spin and flood the log.
      ESP_LOGE(TAG, "Could not draw webp");
      pb.loops++;  // let a newer image replace a broken one straight away
      vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
    }
  }
}
