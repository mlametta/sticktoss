// Fix for short sound blips (menu scroll sound, effects during play).
//
// The game asks XMAIsOutputBufferValid when a decoder's read and write positions are equal:
// 1 = the buffer is empty, 0 = it is full. The SDK's XmaContext::Work() clears that flag whenever
// the two positions are equal, also when the decoder was started right after a reset, had no input
// yet and wrote nothing. The game then takes the empty 6144-byte buffer as full and plays it:
// about 35 ms left over from whatever sound used that decoder before.
//
// Only the "nothing decoded since the reset" case is corrected here: both positions 0, first input
// buffer, input position still at the 32-bit packet header. A buffer that is really full, or a
// stream that has ended, keeps the SDK's answer. rexglue-sdk PR 738 changes the same line in a
// broader way; its open issue 771 reports a hang in another title, so that change is not copied.
//
// On by default. NHL_XMA_BLIP_FIX=0 turns it off.

#include "xma_blip_fix.h"

#include <cstdint>
#include <cstdlib>

#include <intrin.h>

#include "generated/default/nhllegacy_init.h"

namespace nhl {

std::atomic<bool> g_xma_blip_fix{[] {
  const char* e = std::getenv("NHL_XMA_BLIP_FIX");
  return !(e && e[0] == '0');
}()};

}  // namespace nhl

// BOOL XMAIsOutputBufferValid(XMA_CONTEXT_DATA*)
extern "C" REX_FUNC(__imp__XMAIsOutputBufferValid) {
  const uint32_t c = ctx.r3.u32;
  uint32_t valid = REX_LOAD_U32(c + 4) >> 31;
  if (!valid && nhl::g_xma_blip_fix.load(std::memory_order_relaxed)) {
    const uint32_t write = REX_LOAD_U32(c) >> 27;
    const uint32_t read = REX_LOAD_U32(c + 36) & 31;
    const uint32_t input_pos = REX_LOAD_U32(c + 8) & 0x3FFFFFF;
    const uint32_t input_buffer = REX_LOAD_U32(c + 16) >> 31;
    if (write == 0 && read == 0 && input_buffer == 0 && input_pos <= 32) {
      // Set only the flag (big-endian bit 31), so a decoder write to the same word is not undone.
      auto* word = reinterpret_cast<volatile long*>(base + c + 4 + REX_PHYS_HOST_OFFSET(c + 4));
      _InterlockedOr(word, 0x80);
      valid = 1;
    }
  }
  ctx.r3.u64 = valid;
}
