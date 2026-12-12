// Modified by ByteBoard contributors, 2024: interrupt in-progress animation when a new one arrives
// Modified by ByteBoard contributors, 2026: free decoder on errors, back off after failed draws, check allocations

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <webp/demux.h>

#include "display.h"

static const char *TAG = "gfx";

#define GFX_TASK_CORE 1
#define GFX_TASK_PRIO 2
#define GFX_TASK_STACK_SIZE 4092

// How long to wait before retrying after an image fails to decode or draw.
#define GFX_ERROR_BACKOFF_MS 1000

struct gfx_state {
  TaskHandle_t task;
  SemaphoreHandle_t mutex;
  void *buf;
  size_t len;
  // Bumped on every update. Read without the mutex by draw_webp to interrupt
  // the current animation, so it must be volatile.
  volatile int counter;
};

static struct gfx_state *_state = NULL;

static void gfx_loop(void *arg);
static int draw_webp(uint8_t *webp, size_t len);

int gfx_initialize(const void *webp, size_t len) {
  // Only initialize once
  if (_state) {
    ESP_LOGE(TAG, "Already initialized");
    return 1;
  }

  // Initialize state
  _state = calloc(1, sizeof(struct gfx_state));
  if (_state == NULL) {
    ESP_LOGE(TAG, "Could not allocate gfx state");
    return 1;
  }
  _state->buf = malloc(len);
  if (_state->buf == NULL) {
    ESP_LOGE(TAG, "Could not allocate gfx buffer (%d bytes)", len);
    return 1;
  }
  memcpy(_state->buf, webp, len);
  _state->len = len;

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
  // Take mutex
  if (pdTRUE != xSemaphoreTake(_state->mutex, portMAX_DELAY)) {
    ESP_LOGE(TAG, "Could not take gfx mutex");
    return 1;
  }

  // Update state. Allocate before freeing so a failed allocation keeps the
  // current image instead of leaving a NULL buffer.
  if (len > _state->len) {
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

  // Give mutex
  if (pdTRUE != xSemaphoreGive(_state->mutex)) {
    ESP_LOGE(TAG, "Could not give gfx mutex");
    return 1;
  }

  return 0;
}

void gfx_shutdown() { display_shutdown(); }

static void gfx_loop(void *arg) {
  void *webp = NULL;
  size_t len = 0;
  int counter = -1;

  ESP_LOGI(TAG, "Graphics loop running on core %d", xPortGetCoreID());

  for (;;) {
    // Take mutex
    if (pdTRUE != xSemaphoreTake(_state->mutex, portMAX_DELAY)) {
      ESP_LOGE(TAG, "Could not take gfx mutex");
      break;
    }

    // If there's new data, copy it to local buffer
    bool allocFailed = false;
    if (counter != _state->counter) {
      if (_state->len > len) {
        void *buf = malloc(_state->len);
        if (buf == NULL) {
          allocFailed = true;
        } else {
          free(webp);
          webp = buf;
        }
      }
      if (!allocFailed) {
        len = _state->len;
        counter = _state->counter;
        memcpy(webp, _state->buf, _state->len);
      }
    }

    // Give mutex
    if (pdTRUE != xSemaphoreGive(_state->mutex)) {
      ESP_LOGE(TAG, "Could not give gfx mutex");
      continue;
    }

    if (allocFailed) {
      ESP_LOGE(TAG, "Could not allocate local gfx buffer (%d bytes)",
               _state->len);
      if (webp == NULL) {
        // Nothing to show yet; wait and retry.
        vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
        continue;
      }
      // Otherwise keep showing the previous image and retry next loop.
    }

    // Draw it. On failure (e.g. the data isn't a valid WebP), wait before
    // retrying so this task doesn't spin and flood the log.
    if (draw_webp(webp, len)) {
      ESP_LOGE(TAG, "Could not draw webp");
      vTaskDelay(pdMS_TO_TICKS(GFX_ERROR_BACKOFF_MS));
    }
  }
}

static int draw_webp(uint8_t *buf, size_t len) {
  // Set up WebP decoder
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
    return 1;
  }

  WebPAnimInfo animation;
  if (!WebPAnimDecoderGetInfo(decoder, &animation)) {
    ESP_LOGE(TAG, "Could not get WebP animation");
    WebPAnimDecoderDelete(decoder);
    return 1;
  }

  int lastTimestamp = 0;
  int delay = 0;
  TickType_t drawStartTick = xTaskGetTickCount();

  int counter = _state->counter;

  // Draw each frame, and sleep for the delay
  for (int j = 0; j < animation.frame_count; j++) {

    if (counter != _state->counter) {
      // they've changed something- bomb out and start the process of loading in the next anim
      delay = 0;
      break;
    }

    uint8_t *pix;
    int timestamp;
    if (!WebPAnimDecoderGetNext(decoder, &pix, &timestamp)) {
      ESP_LOGE(TAG, "Could not decode WebP frame %d", j);
      WebPAnimDecoderDelete(decoder);
      return 1;
    }
    if (delay > 0)
      xTaskDelayUntil(&drawStartTick, pdMS_TO_TICKS(delay));
    drawStartTick = xTaskGetTickCount();
    display_draw(pix, animation.canvas_width, animation.canvas_height, 4, 0, 1,
                 2);
    delay = timestamp - lastTimestamp;
    lastTimestamp = timestamp;
  }
  if (delay > 0)
    xTaskDelayUntil(&drawStartTick, pdMS_TO_TICKS(delay));

  // In case of a single frame, sleep for 1s
  if (animation.frame_count == 1) {
    xTaskDelayUntil(&drawStartTick, pdMS_TO_TICKS(1000));
  }

  WebPAnimDecoderDelete(decoder);
  return 0;
}
