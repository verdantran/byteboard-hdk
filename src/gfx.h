// Modified by ByteBoard contributors, 2026: no splash image argument (the splash is drawn in code); gfx_update returns int
// Modified by ByteBoard contributors, 2026: playback options, readiness for the next image, show-now; splash styles and padlock
// Modified by ByteBoard contributors, 2026: pairing animation in place of the splash

#pragma once

#include <stdbool.h>
#include <stddef.h>

// gfx_set_options transition values besides an effects_transition.
#define GFX_TRANSITION_RANDOM (-1)
#define GFX_TRANSITION_NONE (-2)

#define GFX_DEFAULT_MAX_HOLD_MS 60000
#define GFX_DEFAULT_TRANSITION_MS 500

// Starts the display and the graphics task, which shows an animated splash
// until the first image arrives.
int gfx_initialize(void);

// Queues an image to show. It replaces the current one once that has played
// through at least once, with a transition. Identical images are ignored.
int gfx_update(const void* webp, size_t len);

// Like gfx_update, but the image replaces the current one straight away.
int gfx_update_now(const void* webp, size_t len);

int gfx_update_ex(const void* webp, size_t len, bool immediate);

// max_hold_ms: an image still on its first loop after this long gives way
// to a newer one anyway. transition: an effects_transition,
// GFX_TRANSITION_RANDOM or GFX_TRANSITION_NONE.
void gfx_set_options(int max_hold_ms, int transition, int transition_ms);

// True when the image on the panel has had its turn: no newer image is
// waiting, it has shown for at least dwell_ms, and it has played through
// once (or hit the max hold). Also true before any image has arrived.
bool gfx_ready_for_next(int dwell_ms);

// Plays the padlock at the end of the splash (an enum effects_lock), once
// it's known whether the connection is secure. The first image waits for
// the animation to finish.
void gfx_set_lock(int state);

// Sets the splash style (an enum effects_splash).
void gfx_set_splash(int kind);

// Replays the splash with the padlock finale for state, then returns to the
// current image. For seeing both versions without changing settings.
void gfx_demo_lock(int state);

// Shows the pairing animation in place of the splash, for the first start
// after pairing. fp is the pinned certificate's SHA-256 (32 bytes). The
// digits churn until gfx_set_lock(EFFECTS_LOCK_SECURE), then settle into it.
// Call before gfx_initialize.
void gfx_set_pairing(const unsigned char fp[32]);

// Replays the pairing animation, then returns to the current image.
void gfx_demo_pairing(const unsigned char fp[32]);

void gfx_shutdown();
