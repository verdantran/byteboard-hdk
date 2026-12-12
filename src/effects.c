#include "effects.h"

#include <esp_random.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

#define W DISPLAY_WIDTH
#define H DISPLAY_HEIGHT
#define PIXELS (W * H)

// Lookup tables, filled on first use. The splash runs every frame, so it
// avoids calling sinf/sqrtf per pixel.
static int8_t s_sin[256];        // sin over one full turn, scaled to +-127
static uint8_t s_dist[PIXELS];   // distance from the panel centre
static uint8_t s_noise[PIXELS];  // random per-pixel order for dissolve
static bool s_ready = false;

static void init_tables(void) {
  if (s_ready) return;
  for (int i = 0; i < 256; i++) {
    s_sin[i] = (int8_t)lrintf(127.0f * sinf(i * 2.0f * (float)M_PI / 256.0f));
  }
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      float dx = x - (W - 1) / 2.0f, dy = (y - (H - 1) / 2.0f) * 2.0f;
      s_dist[y * W + x] = (uint8_t)lrintf(sqrtf(dx * dx + dy * dy) * 2.0f);
    }
  }
  for (int i = 0; i < PIXELS; i++) {
    s_noise[i] = (uint8_t)esp_random();
  }
  s_ready = true;
}

void effects_splash(uint8_t *out, uint32_t t_ms) {
  init_tables();

  // Four overlapping waves moving at different speeds make the plasma; the
  // palette also drifts slowly so the colours keep changing.
  int t1 = t_ms / 16, t2 = t_ms / 23, t3 = t_ms / 31, t4 = t_ms / 13;
  int hue = t_ms / 40;

  // Fade in from black over the first 0.8 s.
  int fade = t_ms >= 800 ? 256 : (int)(t_ms * 256 / 800);

  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      int i = y * W + x;
      int v = s_sin[(x * 4 + t1) & 255] + s_sin[(y * 7 + t2) & 255] +
              s_sin[((x + y) * 3 + t3) & 255] +
              s_sin[(s_dist[i] * 3 - t4) & 255];  // -508..508
      int idx = ((v >> 2) + hue) & 255;
      uint8_t *p = &out[i * 3];
      p[0] = (uint8_t)(((128 + s_sin[idx]) * fade) >> 8);
      p[1] = (uint8_t)(((128 + s_sin[(idx + 85) & 255]) * fade) >> 8);
      p[2] = (uint8_t)(((128 + s_sin[(idx + 170) & 255]) * fade) >> 8);
    }
  }
}

enum effects_transition effects_random_transition(void) {
  return (enum effects_transition)(esp_random() % EFFECTS_TRANSITION_COUNT);
}

const char *effects_transition_name(enum effects_transition kind) {
  switch (kind) {
    case EFFECTS_CROSSFADE:
      return "crossfade";
    case EFFECTS_PUSH_LEFT:
      return "push left";
    case EFFECTS_SLIDE_UP:
      return "slide up";
    case EFFECTS_DISSOLVE:
      return "dissolve";
    default:
      return "?";
  }
}

void effects_transition(enum effects_transition kind, const uint8_t *from,
                        const uint8_t *to, float t, uint8_t *out) {
  init_tables();
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  float e = t * t * (3 - 2 * t);  // smoothstep: ease in and out

  switch (kind) {
    case EFFECTS_PUSH_LEFT: {
      // The new image pushes the old one off to the left.
      int offset = (int)lrintf(e * W);
      for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
          int sx = x + offset;
          const uint8_t *src = sx < W ? &from[(y * W + sx) * 3]
                                      : &to[(y * W + sx - W) * 3];
          memcpy(&out[(y * W + x) * 3], src, 3);
        }
      }
      break;
    }

    case EFFECTS_SLIDE_UP: {
      // The new image slides up from the bottom, over the old one.
      int top = (int)lrintf((1 - e) * H);
      for (int y = 0; y < H; y++) {
        const uint8_t *src =
            y >= top ? &to[(y - top) * W * 3] : &from[y * W * 3];
        memcpy(&out[y * W * 3], src, W * 3);
      }
      break;
    }

    case EFFECTS_DISSOLVE: {
      // Pixels switch over in a random order.
      int threshold = (int)lrintf(e * 256);
      for (int i = 0; i < PIXELS; i++) {
        memcpy(&out[i * 3], s_noise[i] < threshold ? &to[i * 3] : &from[i * 3],
               3);
      }
      break;
    }

    case EFFECTS_CROSSFADE:
    default: {
      int a = (int)lrintf(e * 256);
      for (int i = 0; i < PIXELS * 3; i++) {
        out[i] = (uint8_t)(from[i] + (((to[i] - from[i]) * a) >> 8));
      }
      break;
    }
  }
}
