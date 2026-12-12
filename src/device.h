#pragma once

#include "config.h"

// Runs a paired device: keeps the event channel to the server open and
// fetches images as they're due. Never returns. WiFi must be started, and
// cfg must stay valid.
void device_run(const struct device_config *cfg);
