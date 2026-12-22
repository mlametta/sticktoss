#pragma once

#include <atomic>

namespace nhl {

// Corrects the SDK's "decoder buffer full" answer for a buffer nothing was written to
// (xma_blip_fix.cpp). On unless NHL_XMA_BLIP_FIX=0; tests may switch it while the game runs.
extern std::atomic<bool> g_xma_blip_fix;

}  // namespace nhl
