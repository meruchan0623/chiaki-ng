#pragma once

#include <libplacebo/shaders/custom.h>

// The strength must remain valid for the synchronous render call using the hook.
struct pl_hook makeShadowBoostHook(int &percent);
