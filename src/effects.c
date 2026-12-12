#include "effects.h"

#include <esp_random.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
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

static float clampf(float v, float lo, float hi);
static uint8_t sat8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

// Fades in from black over the first 0.8 s: 0-256.
static int splash_fade(uint32_t t_ms) {
  return t_ms >= 800 ? 256 : (int)(t_ms * 256 / 800);
}

static void splash_plasma(uint8_t *out, uint32_t t_ms, bool grey) {
  // Four overlapping waves moving at different speeds make the plasma; the
  // palette also drifts slowly so the colours keep changing.
  int t1 = t_ms / 16, t2 = t_ms / 23, t3 = t_ms / 31, t4 = t_ms / 13;
  int hue = t_ms / 40;
  int fade = splash_fade(t_ms);

  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      int i = y * W + x;
      int v = s_sin[(x * 4 + t1) & 255] + s_sin[(y * 7 + t2) & 255] +
              s_sin[((x + y) * 3 + t3) & 255] +
              s_sin[(s_dist[i] * 3 - t4) & 255];  // -508..508
      int idx = ((v >> 2) + hue) & 255;
      uint8_t *p = &out[i * 3];
      if (grey) {
        // Two bands of light per cycle, with soft dark troughs.
        int l = 128 + s_sin[(idx * 2) & 255];
        l = (l * l) >> 8;
        p[0] = p[1] = p[2] = (uint8_t)((l * fade) >> 8);
      } else {
        p[0] = (uint8_t)(((128 + s_sin[idx]) * fade) >> 8);
        p[1] = (uint8_t)(((128 + s_sin[(idx + 85) & 255]) * fade) >> 8);
        p[2] = (uint8_t)(((128 + s_sin[(idx + 170) & 255]) * fade) >> 8);
      }
    }
  }
}

// A small integer hash, for placing things "randomly" but repeatably.
static uint32_t hash32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352d;
  x ^= x >> 15;
  x *= 0x846ca68b;
  x ^= x >> 16;
  return x;
}

#define RIPPLE_EVERY_MS 420  // a new drop this often
#define RIPPLE_LIFE_MS 2400

static void splash_ripples(uint8_t *out, uint32_t t_ms) {
  int fade = splash_fade(t_ms);
  // Drops are numbered by when they land, so each one's place is fixed.
  int newest = t_ms / RIPPLE_EVERY_MS;
  int count = RIPPLE_LIFE_MS / RIPPLE_EVERY_MS + 1;
  float dx_[8], dy_[8], age_[8];
  int n = 0;
  for (int k = newest; k > newest - count && k >= 0 && n < 8; k--) {
    uint32_t h = hash32(k * 2654435761u + 17);
    dx_[n] = 4 + (h & 0xff) % (W - 8);
    dy_[n] = 3 + ((h >> 8) & 0xff) % (H - 6);
    age_[n] = (t_ms - (uint32_t)k * RIPPLE_EVERY_MS) / 1000.0f;
    n++;
  }
  float slow = t_ms / 1000.0f;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      // The pool: deep blue, with a slow shimmer.
      float shimmer = 0.5f + 0.5f * sinf(x * 0.21f + slow * 0.7f) * sinf(y * 0.33f - slow * 0.5f);
      float hgt = 0;
      for (int j = 0; j < n; j++) {
        float d = sqrtf((x - dx_[j]) * (x - dx_[j]) + (y - dy_[j]) * (y - dy_[j]));
        float front = age_[j] * 16.0f;  // ring speed, pixels a second
        float off = d - front;
        if (off > 1.5f || off < -9.0f) continue;
        float life = 1 - age_[j] / (RIPPLE_LIFE_MS / 1000.0f);
        hgt += sinf(off * 1.4f) * expf(off * 0.35f) * life;
      }
      float hl = clampf(hgt, -1, 1);
      int r = (int)(6 + 10 * shimmer + 140 * (hl > 0 ? hl : 0));
      int g = (int)(30 + 35 * shimmer + 170 * (hl > 0 ? hl : 0) + 25 * hl);
      int b = (int)(70 + 60 * shimmer + 185 * (hl > 0 ? hl : 0) + 40 * hl);
      uint8_t *p = &out[(y * W + x) * 3];
      p[0] = (uint8_t)((sat8(r) * fade) >> 8);
      p[1] = (uint8_t)((sat8(g) * fade) >> 8);
      p[2] = (uint8_t)((sat8(b) * fade) >> 8);
    }
  }
}

#define STARS 70

static void splash_starfield(uint8_t *out, uint32_t t_ms) {
  int fade = splash_fade(t_ms);
  // A faint violet haze in the middle, then stars streaming out of it.
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      float d = s_dist[y * W + x] / 2.0f;
      int v = (int)(22 * clampf(1 - d / 40, 0, 1));
      uint8_t *p = &out[(y * W + x) * 3];
      p[0] = (uint8_t)((v * fade) >> 8);
      p[1] = 0;
      p[2] = (uint8_t)(((v * 3 / 2) * fade) >> 8);
    }
  }
  float cx = (W - 1) / 2.0f, cy = (H - 1) / 2.0f;
  for (int i = 0; i < STARS; i++) {
    uint32_t h = hash32(i * 747796405u + 1);
    float angle = (h & 0xffff) / 65536.0f * 2 * (float)M_PI;
    float speed = 0.25f + ((h >> 16) & 0xff) / 255.0f * 0.45f;  // cycles a second
    float phase = ((h >> 24) & 0xff) / 255.0f;
    float p = t_ms / 1000.0f * speed + phase;
    p -= floorf(p);
    // Accelerating outwards, as if flying towards them.
    float rad = p * p * 42.0f;
    float ca = cosf(angle), sa = sinf(angle) * 0.6f;
    int bright = (int)(255 * clampf(p * 1.6f, 0, 1));
    int tint = (h >> 5) & 3;  // a few are bluish or warm
    for (int trail = 0; trail < 3; trail++) {
      float r = rad - trail * (0.6f + p * 2.5f);
      if (r < 0) break;
      int x = (int)lrintf(cx + ca * r), y = (int)lrintf(cy + sa * r);
      if (x < 0 || x >= W || y < 0 || y >= H) continue;
      int b = bright >> trail;
      uint8_t *px = &out[(y * W + x) * 3];
      px[0] = (uint8_t)((sat8(px[0] + (tint == 1 ? b * 3 / 4 : b)) * fade) >> 8);
      px[1] = (uint8_t)((sat8(px[1] + (tint == 2 ? b * 3 / 4 : b)) * fade) >> 8);
      px[2] = (uint8_t)((sat8(px[2] + (tint == 2 ? b * 2 / 3 : b)) * fade) >> 8);
    }
  }
}

// Smooth value noise in 0..1, from a hashed lattice.
static float noise2(float x, float y) {
  int xi = (int)floorf(x), yi = (int)floorf(y);
  float fx = x - xi, fy = y - yi;
  fx = fx * fx * (3 - 2 * fx);
  fy = fy * fy * (3 - 2 * fy);
#define LAT(a, b) ((hash32((uint32_t)(a) * 73856093u ^ (uint32_t)(b) * 19349663u) & 0xffff) / 65535.0f)
  float v00 = LAT(xi, yi), v10 = LAT(xi + 1, yi);
  float v01 = LAT(xi, yi + 1), v11 = LAT(xi + 1, yi + 1);
#undef LAT
  float a = v00 + (v10 - v00) * fx, b = v01 + (v11 - v01) * fx;
  return a + (b - a) * fy;
}

static void splash_fire(uint8_t *out, uint32_t t_ms) {
  int fade = splash_fade(t_ms);
  float t = t_ms / 1000.0f;
  for (int y = 0; y < H; y++) {
    // 0 at the top, 1 at the bottom: the fire burns upwards.
    float up = (float)y / (H - 1);
    for (int x = 0; x < W; x++) {
      // Two layers of noise scrolling upwards at different speeds.
      float n = 0.65f * noise2(x / 5.0f, y / 4.0f + t * 2.2f) +
                0.35f * noise2(x / 2.5f + 31, y / 2.0f + t * 4.0f);
      float heat = powf(up, 1.3f) * 1.05f + (n - 0.5f) * 1.2f - 0.15f;
      heat = clampf(heat, 0, 1);
      // Black, red, orange, yellow, and white only at the hottest.
      int r = (int)(255 * clampf(heat * 1.8f, 0, 1));
      int g = (int)(255 * clampf((heat - 0.35f) * 1.9f, 0, 1));
      int b = (int)(255 * clampf((heat - 0.8f) * 4.0f, 0, 1));
      uint8_t *p = &out[(y * W + x) * 3];
      p[0] = (uint8_t)((r * fade) >> 8);
      p[1] = (uint8_t)((g * fade) >> 8);
      p[2] = (uint8_t)((b * fade) >> 8);
    }
  }
}

static const char *const s_splash_names[EFFECTS_SPLASH_COUNT] = {
    "plasma", "greyscale", "ripples", "starfield", "fire",
};

int effects_splash_from_name(const char *name) {
  for (int i = 0; name != NULL && i < EFFECTS_SPLASH_COUNT; i++) {
    if (strcmp(name, s_splash_names[i]) == 0) return i;
  }
  return -1;
}

const char *effects_splash_name(enum effects_splash kind) {
  return kind >= 0 && kind < EFFECTS_SPLASH_COUNT ? s_splash_names[kind] : "?";
}

void effects_splash(enum effects_splash kind, uint8_t *out, uint32_t t_ms) {
  init_tables();
  switch (kind) {
    case EFFECTS_SPLASH_GREYSCALE:
      splash_plasma(out, t_ms, true);
      break;
    case EFFECTS_SPLASH_RIPPLES:
      splash_ripples(out, t_ms);
      break;
    case EFFECTS_SPLASH_STARFIELD:
      splash_starfield(out, t_ms);
      break;
    case EFFECTS_SPLASH_FIRE:
      splash_fire(out, t_ms);
      break;
    case EFFECTS_SPLASH_PLASMA:
    default:
      splash_plasma(out, t_ms, false);
  }
}

// --- padlock
//
// The lock is made of the plasma itself: the colours beneath it, lifted and
// lit like glass, with an outline and a shadow so it stands proud of the
// surface. Once the device knows how it's connected, the lock rises up
// through the plasma; its shackle and keyhole show whether it's secure.

// 11 x 13 pixels: rows 0-5 are the shackle, 6-12 the body.
#define LOCK_W 11
#define LOCK_H 13
#define LOCK_X ((W - LOCK_W) / 2)
#define LOCK_Y ((H - LOCK_H) / 2)
#define LOCK_BODY_TOP 6
#define LOCK_OPEN_LIFT 3  // how far the open shackle rises

// Timeline, from when the outcome is known.
#define LOCK_RISE_MS 700     // rises into place, shackle open
#define LOCK_SNAP_MS 180     // secure: the shackle snaps shut
#define LOCK_WAVE_MS 750     // secure: a green pulse runs out through the plasma
#define LOCK_SHAKE_MS 360    // insecure: a little shake instead
#define LOCK_REST_MS 300     // a moment to see it before the first image

enum { M_NONE, M_SHACKLE, M_BODY, M_KEYHOLE };

static float clampf(float v, float lo, float hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

// What part of the lock (lock-local coordinates) a pixel is.
static int lock_mask(int x, int y, int lift) {
  if (x < 0 || x >= LOCK_W) return M_NONE;
  if (y >= LOCK_BODY_TOP && y < LOCK_H) {
    bool corner = (x == 0 || x == LOCK_W - 1) &&
                  (y == LOCK_BODY_TOP || y == LOCK_H - 1);
    if (corner) return M_NONE;
    int kx = LOCK_W / 2, ky = LOCK_BODY_TOP + 2;
    if ((y == ky && x >= kx - 1 && x <= kx + 1) ||
        (x == kx && (y == ky + 1 || y == ky + 2))) {
      return M_KEYHOLE;
    }
    return M_BODY;
  }
  int top = -lift;
  if (y < top || y >= LOCK_BODY_TOP) return M_NONE;
  if (y == top) return x >= 3 && x <= 7 ? M_SHACKLE : M_NONE;
  if (x == 2) return M_SHACKLE;                    // the hinge leg reaches the body
  if (x == 8 && y <= top + 5) return M_SHACKLE;    // the free leg; a gap when open
  if (y == top + 1 && (x == 3 || x == 7)) return M_SHACKLE;  // rounded top
  return M_NONE;
}

static uint8_t to8(float v) { return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)v; }

// Mixes the pixel toward white by w and scales it by k.
static void lift_px(uint8_t *p, float w, float k) {
  for (int c = 0; c < 3; c++) p[c] = to8((p[c] + (255 - p[c]) * w) * k);
}

static void scale_px(uint8_t *p, float k) {
  for (int c = 0; c < 3; c++) p[c] = to8(p[c] * k);
}

uint32_t effects_lock_duration(enum effects_lock state) {
  switch (state) {
    case EFFECTS_LOCK_SECURE:
      return LOCK_RISE_MS + LOCK_SNAP_MS + LOCK_WAVE_MS + LOCK_REST_MS;
    case EFFECTS_LOCK_INSECURE:
      return LOCK_RISE_MS + LOCK_SHAKE_MS + LOCK_REST_MS;
    default:
      return 0;
  }
}

// Which part of the lock is at screen pixel (x, y), for a lock centred on
// (cx, cy) and drawn at scale sc.
static int lock_at(int x, int y, float cx, float cy, float sc, int lift) {
  // Lock-local centre: the middle of the body and closed shackle.
  float lx = (LOCK_W - 1) / 2.0f + (x - cx) / sc;
  float ly = (LOCK_H - 1) / 2.0f + (y - cy) / sc;
  return lock_mask((int)floorf(lx + 0.5f), (int)floorf(ly + 0.5f), lift);
}

void effects_lock(uint8_t *out, enum effects_lock state, uint32_t t_ms) {
  if (state == EFFECTS_LOCK_NONE) return;
  float t = (float)t_ms;

  // Surfacing: up from beneath the plasma towards the viewer. It grows
  // (overshooting a little, as if bobbing up out of liquid), solidifies and
  // casts a lengthening shadow.
  float r = clampf(t / LOCK_RISE_MS, 0, 1);
  float c1 = 1.70158f, c3 = c1 + 1;  // ease-out-back
  float grow = 1 + c3 * powf(r - 1, 3) + c1 * powf(r - 1, 2);
  float sc = 0.35f + 0.65f * grow;
  float solid = clampf(r * 1.6f, 0, 1);  // 0 = still under the surface
  int shadow = (int)lrintf(2 * clampf(r * 1.3f, 0, 1));

  // After surfacing: secure snaps shut, flashes and sends a green pulse
  // through the plasma; insecure shakes, still open.
  float after = t - LOCK_RISE_MS;
  int lift = LOCK_OPEN_LIFT;
  float flash = 0, keyhole_green = 0;
  float ox = 0;
  if (state == EFFECTS_LOCK_SECURE && after > 0) {
    float closing = clampf(after / LOCK_SNAP_MS, 0, 1);
    lift = (int)lrintf(LOCK_OPEN_LIFT * (1 - closing * closing));
    flash = after >= LOCK_SNAP_MS ? clampf(1 - (after - LOCK_SNAP_MS) / 220.0f, 0, 1) : 0;
    keyhole_green = clampf(after / 250.0f, 0, 1);
  } else if (state == EFFECTS_LOCK_INSECURE && after > 0 && after < LOCK_SHAKE_MS) {
    ox = sinf(after * 2 * (float)M_PI / 120.0f) * 1.4f * (1 - after / LOCK_SHAKE_MS);
  }

  // On whole pixels, so at full size the lock maps 1:1 onto the panel.
  float cx = LOCK_X + (LOCK_W - 1) / 2 + lrintf(ox);
  float cy = LOCK_Y + (LOCK_H - 1) / 2;

  // Ripples spreading from where it breaks the surface.
  if (t < LOCK_RISE_MS + 400) {
    for (int k = 0; k < 2; k++) {
      float p = (t - k * 180.0f) / (LOCK_RISE_MS + 200.0f);
      if (p <= 0 || p >= 1) continue;
      float radius = 3 + p * 30;
      float strength = 0.45f * (1 - p);
      for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
          float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy) * 1.6f);
          float band = 1 - fabsf(d - radius) / 1.8f;
          if (band > 0) lift_px(&out[(y * W + x) * 3], band * strength, 1);
        }
      }
    }
  }

  // Secure: a green pulse.
  if (state == EFFECTS_LOCK_SECURE && after >= LOCK_SNAP_MS &&
      after < LOCK_SNAP_MS + LOCK_WAVE_MS) {
    float p = (after - LOCK_SNAP_MS) / LOCK_WAVE_MS;
    float radius = 4 + (1 - (1 - p) * (1 - p)) * 34;
    float strength = 1 - p;
    for (int y = 0; y < H; y++) {
      for (int x = 0; x < W; x++) {
        float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
        float band = 1 - fabsf(d - radius) / 2.5f;
        if (band <= 0) continue;
        uint8_t *px = &out[(y * W + x) * 3];
        float g = band * strength;
        px[0] = to8(px[0] + (30 - px[0]) * g);
        px[1] = to8(px[1] + (255 - px[1]) * g);
        px[2] = to8(px[2] + (110 - px[2]) * g);
      }
    }
  }

  // Dim the plasma a little around the lock, so it reads against busy colour.
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
      float k = 1 - solid * 0.45f * clampf(1 - (d - 5 * sc) / 7, 0, 1);
      if (k < 1) scale_px(&out[(y * W + x) * 3], k);
    }
  }

  // Keyhole: amber until it locks, then green.
  float key[3] = {255 + (40 - 255) * keyhole_green, 150 + (255 - 150) * keyhole_green,
                  120 * keyhole_green};

  // Once the result is in, the whole lock fills with its colour (green
  // glass when secure, red when not) so it stands out from the plasma, and
  // the keyhole goes dark.
  const float green[3] = {40, 230, 110}, red[3] = {255, 35, 30};
  const float *tint = state == EFFECTS_LOCK_SECURE ? green : red;
  float fill = after > 0 ? 0.85f * clampf(after / 250.0f, 0, 1) : 0;

  int x0 = (int)(cx - 8), x1 = (int)(cx + 9), y0 = (int)(cy - 11), y1 = (int)(cy + 10);
  for (int y = y0; y <= y1; y++) {
    if (y < 0 || y >= H) continue;
    for (int x = x0; x <= x1; x++) {
      if (x < 0 || x >= W) continue;
      uint8_t *p = &out[(y * W + x) * 3];
      int m = lock_at(x, y, cx, cy, sc, lift);
      // Under the surface it's only a faint lightening of the plasma.
      if (m == M_BODY) {
        float ly = (LOCK_H - 1) / 2.0f + (y - cy) / sc;
        float k = ly < LOCK_BODY_TOP + 0.5f ? 1.25f : 1.05f - 0.06f * (ly - LOCK_BODY_TOP);
        lift_px(p, (0.35f + 0.5f * flash) * solid, 1 + (k - 1) * solid);
        for (int c = 0; c < 3; c++) {
          float v = tint[c] * k;
          v = v + (255 - v) * flash * 0.8f;
          p[c] = to8(p[c] + (v - p[c]) * fill);
        }
      } else if (m == M_SHACKLE) {
        lift_px(p, (0.6f + 0.4f * flash) * solid, 1 + 0.1f * solid);
        for (int c = 0; c < 3; c++) {
          float v = tint[c] + (255 - tint[c]) * (0.45f + 0.5f * flash);
          p[c] = to8(p[c] + (v - p[c]) * fill);
        }
      } else if (m == M_KEYHOLE) {
        for (int c = 0; c < 3; c++) {
          float v = key[c] + (255 - key[c]) * flash;
          v = v + (14 - v) * fill / 0.85f;  // dark once the lock is filled
          p[c] = to8(p[c] + (v - p[c]) * solid);
        }
      } else {
        bool edge = false;
        for (int dy = -1; dy <= 1 && !edge; dy++) {
          for (int dx = -1; dx <= 1; dx++) {
            if (lock_at(x + dx, y + dy, cx, cy, sc, lift) != M_NONE) { edge = true; break; }
          }
        }
        if (edge) {
          scale_px(p, 1 - 0.75f * solid);  // outline
        } else if (shadow > 0 &&
                   lock_at(x - shadow, y - shadow, cx, cy, sc, lift) != M_NONE) {
          scale_px(p, 1 - 0.45f * solid);  // drop shadow, down and right
        }
      }
    }
  }
}

// --- pairing

// 3x5 hex digits, one string per row.
static const char *const s_hex3[16][5] = {
    {"###", "#.#", "#.#", "#.#", "###"}, {".#.", "##.", ".#.", ".#.", "###"},
    {"###", "..#", "###", "#..", "###"}, {"###", "..#", ".##", "..#", "###"},
    {"#.#", "#.#", "###", "..#", "..#"}, {"###", "#..", "###", "..#", "###"},
    {"###", "#..", "###", "#.#", "###"}, {"###", "..#", ".#.", ".#.", ".#."},
    {"###", "#.#", "###", "#.#", "###"}, {"###", "#.#", "###", "..#", "###"},
    {".#.", "#.#", "###", "#.#", "#.#"}, {"##.", "#.#", "##.", "#.#", "##."},
    {".##", "#..", "#..", "#..", ".##"}, {"##.", "#.#", "#.#", "#.#", "##."},
    {"###", "#..", "##.", "#..", "###"}, {"###", "#..", "##.", "#..", "#.."},
};

// "PAIRED" in 5x7 letters.
static const char *const s_paired5[6][7] = {
    {"####.", "#...#", "#...#", "####.", "#....", "#....", "#...."},  // P
    {".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"},  // A
    {".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."},  // I
    {"####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"},  // R
    {"#####", "#....", "#....", "####.", "#....", "#....", "#####"},  // E
    {"####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."},  // D
};

// 16 columns of 4 pixels and 4 rows of 7 hold all 64 digits of a SHA-256.
#define PAIR_COLS 16
#define PAIR_ROWS 4
#define PAIR_CELL_W 4
#define PAIR_CELL_H 7
#define PAIR_TOP 3

// Timeline, from when the server accepts the device.
#define PAIR_SETTLE_MS 1500    // the last column settles
#define PAIR_HOLD_MS 2500      // the fingerprint stays up, green
#define PAIR_DISSOLVE_MS 700   // then dissolves into the padlock
#define PAIR_REST_MS 900       // a moment to see it before the first image

static const uint8_t s_amber[3] = {255, 176, 32};
static const uint8_t s_mint[3] = {61, 220, 151};
static const uint8_t s_white[3] = {232, 232, 234};

uint32_t effects_pairing_duration(void) {
  return PAIR_HOLD_MS + PAIR_DISSOLVE_MS + PAIR_REST_MS;
}

static void put_px(uint8_t *out, int x, int y, const uint8_t *rgb, int k256) {
  if (x < 0 || x >= W || y < 0 || y >= H) return;
  uint8_t *p = &out[(y * W + x) * 3];
  for (int c = 0; c < 3; c++) p[c] = (uint8_t)((rgb[c] * k256) >> 8);
}

// The padlock and "PAIRED" the animation ends on.
static void pairing_end(uint8_t *out) {
  memset(out, 0, PIXELS * 3);
  // Shackle: the top half of a ring, then its two legs.
  for (int j = -5; j <= 0; j++) {
    for (int i = -5; i <= 5; i++) {
      float d = sqrtf((float)(i * i + j * j));
      if (d <= 5.3f && d > 2.8f) put_px(out, 14 + i, 13 + j, s_mint, 256);
    }
  }
  for (int y = 13; y < 16; y++) {
    for (int x = 0; x < 2; x++) {
      put_px(out, 9 + x, y, s_mint, 256);
      put_px(out, 18 + x, y, s_mint, 256);
    }
  }
  // Body, with a keyhole.
  static const uint8_t hole[3] = {29, 29, 33};
  for (int y = 16; y < 26; y++) {
    for (int x = 7; x < 22; x++) {
      bool keyhole = x >= 13 && x < 16 && y >= 19 && y < 22;
      put_px(out, x, y, keyhole ? hole : s_mint, 256);
    }
  }
  for (int n = 0; n < 6; n++) {
    for (int y = 0; y < 7; y++) {
      for (int x = 0; x < 5; x++) {
        if (s_paired5[n][y][x] == '#') {
          put_px(out, 26 + n * 6 + x, 14 + y, s_white, 256);
        }
      }
    }
  }
}

void effects_pairing(uint8_t *out, const uint8_t fp[32], uint32_t t_ms,
                     int32_t paired_ms) {
  init_tables();
  if (paired_ms >= PAIR_HOLD_MS + PAIR_DISSOLVE_MS) {
    pairing_end(out);
    return;
  }
  memset(out, 0, PIXELS * 3);
  int fade = splash_fade(t_ms);
  // A brighter band crosses left to right every 2.6 s; in 1/16ths of a column.
  int sweep = (int)((t_ms % 2600) * ((PAIR_COLS + 6) * 16) / 2600) - 3 * 16;

  for (int row = 0; row < PAIR_ROWS; row++) {
    for (int col = 0; col < PAIR_COLS; col++) {
      int i = row * PAIR_COLS + col;
      // Columns settle left to right, each row a beat after the one above.
      int32_t settle_at =
          col * (PAIR_SETTLE_MS - 240) / (PAIR_COLS - 1) + row * 60;
      int digit, level;
      const uint8_t *rgb;
      if (paired_ms >= settle_at) {
        uint8_t byte = fp[i / 2];
        digit = i % 2 == 0 ? byte >> 4 : byte & 15;
        int32_t age = paired_ms - settle_at;
        rgb = age < 140 ? s_white : s_mint;
        level = age < 400 ? 256 : 210;
      } else {
        // Each digit changes at its own pace, faster when it's about to
        // settle, and is brightest just after it changes.
        bool near = paired_ms >= 0 && settle_at - paired_ms < 320;
        uint32_t h = hash32((uint32_t)i + 1);
        uint32_t period = near ? 70 : 240 + h % 520;
        uint32_t t = t_ms + (h >> 8) % period;
        digit = (int)(hash32((uint32_t)i * 7919u + t / period) & 15);
        int since = (int)(t % period);
        int heat = since >= 500 ? 0 : 256 - since * 256 / 500;
        int away = abs(col * 16 + 8 - sweep);
        int band = away >= 40 ? 0 : 256 - away * 256 / 40;
        level = 56 + (heat * 140 >> 8) + (band * 90 >> 8) + (near ? 76 : 0);
        if (level > 256) level = 256;
        rgb = s_amber;
      }
      level = (level * fade) >> 8;
      for (int y = 0; y < 5; y++) {
        for (int x = 0; x < 3; x++) {
          if (s_hex3[digit][y][x] == '#') {
            put_px(out, col * PAIR_CELL_W + x, PAIR_TOP + row * PAIR_CELL_H + y,
                   rgb, level);
          }
        }
      }
    }
  }
  if (paired_ms < PAIR_HOLD_MS) return;

  // Dissolve pixel by pixel into the padlock.
  static uint8_t end[PIXELS * 3];
  pairing_end(end);
  int threshold = (paired_ms - PAIR_HOLD_MS) * 256 / PAIR_DISSOLVE_MS;
  for (int p = 0; p < PIXELS; p++) {
    if (s_noise[p] < threshold) memcpy(&out[p * 3], &end[p * 3], 3);
  }
}

// --- transitions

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
