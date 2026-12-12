// Modified by ByteBoard contributors, 2026: no splash image argument (the splash is drawn in code); gfx_update returns int

#pragma once

#include <stddef.h>

// Starts the display and the graphics task, which shows an animated splash
// until the first image arrives.
int gfx_initialize(void);

// Queues an image to show. It replaces the current one once that has played
// through at least once, with a transition. Identical images are ignored.
int gfx_update(const void* webp, size_t len);

void gfx_shutdown();
