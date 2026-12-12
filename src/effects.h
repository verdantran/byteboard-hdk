#pragma once

// Procedural visuals: the boot splash and the transitions between images.
// All frames are RGB, DISPLAY_WIDTH x DISPLAY_HEIGHT, 3 bytes per pixel.

#include <stdint.h>

#include "display.h"

#define EFFECTS_FRAME_BYTES (DISPLAY_WIDTH * DISPLAY_HEIGHT * 3)

// Renders the splash animation (a slowly shifting colour plasma) at time
// t_ms since it started.
void effects_splash(uint8_t *out, uint32_t t_ms);

enum effects_transition {
  EFFECTS_CROSSFADE,
  EFFECTS_PUSH_LEFT,
  EFFECTS_SLIDE_UP,
  EFFECTS_DISSOLVE,
  EFFECTS_TRANSITION_COUNT,
};

// Picks a transition at random.
enum effects_transition effects_random_transition(void);

const char *effects_transition_name(enum effects_transition kind);

// Renders a transition from `from` to `to` at progress t (0 = all `from`,
// 1 = all `to`). Easing is applied here, so callers can step t linearly.
void effects_transition(enum effects_transition kind, const uint8_t *from,
                        const uint8_t *to, float t, uint8_t *out);
