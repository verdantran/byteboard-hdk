// Modified by ByteBoard contributors, 2026: brightness fading; panel size constants; 1% is the dimmest visible level

#pragma once

#include <stddef.h>
#include <stdint.h>

// Panel size in pixels.
#define DISPLAY_WIDTH 64
#define DISPLAY_HEIGHT 32

// Brightness levels are the HUB75 library's 0-255 scale. The library turns a
// level into how many pixel clocks each row is lit for, per colour bit; on
// this 64-wide panel (colour depth 7, latch blanking 4) levels 1-2 light
// nothing and 3-4 miss a bit, so 5 is the dimmest that shows every colour.
#define DISPLAY_MAX_BRIGHTNESS 100
#define DISPLAY_MIN_BRIGHTNESS 5
#define DISPLAY_DEFAULT_BRIGHTNESS 30

// How long a brightness change takes to fade in.
#define DISPLAY_FADE_MS 2000

#ifdef __cplusplus
extern "C" {
#endif

int display_initialize();

void display_shutdown();

void display_draw(const uint8_t *pix, int width, int height, int channels,
                  int ixR, int ixG, int ixB);

void display_clear();

// Fades the panel to pct percent (0-100) over DISPLAY_FADE_MS. 1-100 spread
// evenly from DISPLAY_MIN_BRIGHTNESS to DISPLAY_MAX_BRIGHTNESS; 0 turns the
// panel off. Safe to call from any task.
void display_set_brightness(int pct);

#ifdef __cplusplus
}
#endif
