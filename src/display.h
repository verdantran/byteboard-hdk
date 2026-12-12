// Modified by ByteBoard contributors, 2026: brightness fading; panel size constants

#pragma once

#include <stddef.h>
#include <stdint.h>

// Panel size in pixels.
#define DISPLAY_WIDTH 64
#define DISPLAY_HEIGHT 32

#define DISPLAY_MAX_BRIGHTNESS 100
#define DISPLAY_MIN_BRIGHTNESS 1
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

// Fades the panel to pct percent (0-100) of DISPLAY_MAX_BRIGHTNESS over
// DISPLAY_FADE_MS. 0 turns the panel off. Safe to call from any task.
void display_set_brightness(int pct);

#ifdef __cplusplus
}
#endif
