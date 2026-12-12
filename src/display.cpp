// Modified by ByteBoard contributors, 2024: remapped HUB75 pins and driver config for Adafruit MatrixPortal S3; added init logging
// Modified by ByteBoard contributors, 2026: fade brightness changes; lock the panel between drawing and brightness; use panel size constants; 1% maps to the dimmest visible level

#include "display.h"

#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>

#define R1 42
#define G1 41
#define BL1 40
#define R2 38
#define G2 39
#define BL2 37
#define CH_A 45
#define CH_B 36
#define CH_C 48
#define CH_D 35
#define CH_E -1 // assign to any available pin if using panels with 1/32 scan
#define CLK 2
#define LAT 47
#define OE 14

static const char* TAG = "display";

static MatrixPanel_I2S_DMA *_matrix;

// Brightness changes rewrite the same DMA buffers that drawing writes, from
// another task, so both happen under _lock.
static SemaphoreHandle_t _lock;
static TaskHandle_t _fadeTask;
static volatile int _target = DISPLAY_DEFAULT_BRIGHTNESS;  // 0-255 scale
static int _level = DISPLAY_DEFAULT_BRIGHTNESS;

static void apply_brightness(int level) {
  xSemaphoreTake(_lock, portMAX_DELAY);
  _matrix->setBrightness8((uint8_t)level);
  xSemaphoreGive(_lock);
}

// Our eyes see LED brightness on a curve, so fade evenly in perceived
// brightness (gamma 2, close to the usual 2.2 and much cheaper) with an ease
// in and out, rather than in raw PWM steps, which would rush through the dim
// end.
static float perceived(int level) { return sqrtf(level / 255.0f); }
static int from_perceived(float p) { return (int)(255.0f * p * p + 0.5f); }

static void fade_loop(void *arg) {
  const TickType_t step = pdMS_TO_TICKS(20);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // sleep until asked to fade
    int to = _target;
    if (to == _level) continue;
    float p0 = perceived(_level), p1 = perceived(to);
    TickType_t start = xTaskGetTickCount();
    const TickType_t span = pdMS_TO_TICKS(DISPLAY_FADE_MS);
    for (;;) {
      if (_target != to) {  // retargeted mid-fade: carry on from here
        to = _target;
        p0 = perceived(_level), p1 = perceived(to);
        start = xTaskGetTickCount();
      }
      float t = (float)(xTaskGetTickCount() - start) / span;
      if (t >= 1) break;
      float e = t * t * (3 - 2 * t);  // smoothstep
      int level = from_perceived(p0 + (p1 - p0) * e);
      if (level != _level) {
        apply_brightness(level);
        _level = level;
      }
      vTaskDelay(step);
    }
    if (_level != to) {
      apply_brightness(to);
      _level = to;
    }
  }
}

void display_set_brightness(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  // 1% is the dimmest level that still lights the panel, not level 1 (off).
  int level = pct == 0 ? 0
                       : DISPLAY_MIN_BRIGHTNESS +
                             ((pct - 1) * (DISPLAY_MAX_BRIGHTNESS - DISPLAY_MIN_BRIGHTNESS) + 49) / 99;
  if (level == _target) return;
  ESP_LOGI(TAG, "brightness %d%% (level %d)", pct, level);
  _target = level;
  if (_fadeTask) xTaskNotifyGive(_fadeTask);
}

int display_initialize() {
  _lock = xSemaphoreCreateMutex();
  if (_lock == NULL) {
    ESP_LOGE(TAG, "couldn't create display lock");
    return 1;
  }

  // Initialize the panel.
  HUB75_I2S_CFG::i2s_pins pins = {R1,   G1,   BL1,  R2,   G2,  BL2, CH_A,
                                  CH_B, CH_C, CH_D, CH_E, LAT, OE,  CLK};
  HUB75_I2S_CFG mxconfig(DISPLAY_WIDTH,           // width
                         DISPLAY_HEIGHT,          // height
                         1,                       // chain length
                         pins,                    // pin mapping
                         HUB75_I2S_CFG::ICN2038S,  // driver chip
                         true,                    // double-buffering
                         HUB75_I2S_CFG::HZ_10M);

  mxconfig.latch_blanking = 4;
  mxconfig.clkphase = false;
  

  _matrix = new MatrixPanel_I2S_DMA(mxconfig);


  // Set brightness and clear the screen.
  
  if (!_matrix->begin()) {
    ESP_LOGE(TAG, "matrix begin failed");
    return 1;
  }
  _matrix->setBrightness8(DISPLAY_DEFAULT_BRIGHTNESS);
  _matrix->fillScreenRGB888(0, 0, 0);

  if (xTaskCreate(fade_loop, "fade", 2048, NULL, 2, &_fadeTask) != pdPASS) {
    ESP_LOGE(TAG, "couldn't start brightness fading");
    return 1;
  }

  ESP_LOGI(TAG, "matrix begin completed");
  return 0;
}

void display_shutdown() {
  display_clear();
  _matrix->stopDMAoutput();
}

void display_draw(const uint8_t *pix, int width, int height,
		  int channels, int ixR, int ixG, int ixB) {
  xSemaphoreTake(_lock, portMAX_DELAY);
  for (unsigned int i = 0; i < height; i++) {
    for (unsigned int j = 0; j < width; j++) {
      const uint8_t *p = &pix[(i * width + j) * channels];
      uint8_t r = p[ixR];
      uint8_t g = p[ixG];
      uint8_t b = p[ixB];

      _matrix->drawPixelRGB888(j, i, r, g, b);
    }
  }
  _matrix->flipDMABuffer();
  xSemaphoreGive(_lock);
}

void display_clear() {
  xSemaphoreTake(_lock, portMAX_DELAY);
  _matrix->fillScreenRGB888(0, 0, 0);
  xSemaphoreGive(_lock);
}
