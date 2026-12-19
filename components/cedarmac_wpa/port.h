// SPDX-License-Identifier: MIT
#pragma once

#include "eloop.h"

// Resolve a unique whole-second timer at registration, before its
// deadline can change. A missing or ambiguous match returns NULL.
eloop_timeout_handler cedar_timer_handler(void *owner, unsigned seconds);
