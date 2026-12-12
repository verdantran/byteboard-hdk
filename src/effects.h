#pragma once

// Procedural visuals: the boot splash and the transitions between images.
// All frames are RGB, DISPLAY_WIDTH x DISPLAY_HEIGHT, 3 bytes per pixel.

#include <stdint.h>

#include "display.h"

#define EFFECTS_FRAME_BYTES (DISPLAY_WIDTH * DISPLAY_HEIGHT * 3)

// Boot splash styles. All are drawn from the time alone (no state kept),
// fading in from black over the first 0.8 s.
enum effects_splash {
  EFFECTS_SPLASH_PLASMA,     // slowly shifting colour plasma
  EFFECTS_SPLASH_GREYSCALE,  // the same plasma in monochrome
  EFFECTS_SPLASH_RIPPLES,    // raindrops on a dark pool
  EFFECTS_SPLASH_STARFIELD,  // flying through stars
  EFFECTS_SPLASH_FIRE,       // flickering flames
  EFFECTS_SPLASH_COUNT,
};

// The style for a name ("plasma", "greyscale", "ripples", "starfield",
// "fire"), or -1 if it isn't one. "random" is the caller's to handle.
int effects_splash_from_name(const char *name);
const char *effects_splash_name(enum effects_splash kind);

// Renders a splash style at time t_ms since it started.
void effects_splash(enum effects_splash kind, uint8_t *out, uint32_t t_ms);

enum effects_transition {
  EFFECTS_CROSSFADE,
  EFFECTS_PUSH_LEFT,
  EFFECTS_SLIDE_UP,
  EFFECTS_DISSOLVE,
  EFFECTS_TRANSITION_COUNT,
};

// The padlock that ends the splash once the device knows how it's
// connected: it rises up through the plasma and, if the connection is
// secure, snaps shut.
enum effects_lock {
  EFFECTS_LOCK_NONE,      // not known yet: no lock
  EFFECTS_LOCK_SECURE,    // TLS verified (pinned server or public CA)
  EFFECTS_LOCK_INSECURE,  // plain HTTP
};

// How long the animation for a state takes; the splash stays up until then.
uint32_t effects_lock_duration(enum effects_lock state);

// Draws the padlock over a splash frame, t_ms after it entered this state.
void effects_lock(uint8_t *out, enum effects_lock state, uint32_t t_ms);

// The pairing animation, shown in place of the splash on the first start
// after the device is paired, and drawn from the time alone like the splash.
// Hex digits churn across the panel while the device connects. Once the
// server has accepted the device's token over the pinned certificate, they
// settle column by column into that certificate's SHA-256 fingerprint, then
// dissolve into a padlock and "PAIRED". The dashboard's pairing dialog shows
// the same sequence (web/src/lib/pairing.js in ByteBoardAPI).
//
// fp is the fingerprint (32 bytes). t_ms is the time since the animation
// started; paired_ms is the time since the server accepted the device, or
// negative while it hasn't yet.
void effects_pairing(uint8_t *out, const uint8_t fp[32], uint32_t t_ms,
                     int32_t paired_ms);

// How long the animation runs after the server accepts the device; the first
// image waits for it.
uint32_t effects_pairing_duration(void);

// Picks a transition at random.
enum effects_transition effects_random_transition(void);

const char *effects_transition_name(enum effects_transition kind);

// Renders a transition from `from` to `to` at progress t (0 = all `from`,
// 1 = all `to`). Easing is applied here, so callers can step t linearly.
void effects_transition(enum effects_transition kind, const uint8_t *from,
                        const uint8_t *to, float t, uint8_t *out);
