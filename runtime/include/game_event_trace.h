#pragma once

// Event trace for haptics research: logs every sound the game starts, every Wii Remote
// speaker routing and every rumble request, each with the guest call stack, to a CSV in the
// user data folder (EventTrace\trace_<time>.csv). Off unless the MKW_EVENT_TRACE environment
// variable is set to something other than 0. The wrappers only read; see docs/decisions.md
// (2026-12-06, trace-only exception) and docs/haptics-testing.md for how to use it.
// The rumble and held-sound wrappers also feed GameSignals for HD haptics (game_signals.h).

#include <array>
#include <cstdint>
#include <functional>

namespace GameEventTrace {

bool Enabled() noexcept;

namespace Detail {
// Reads a guest word; false if the address is not readable.
using ReadWord = std::function<bool(uint32_t address, uint32_t& value)>;

inline constexpr size_t kChainDepth = 3;

// Return addresses at a function's entry: `lr` (into the caller), then the callers above it
// from the PowerPC stack back chain starting at `sp` (r1). Missing levels are 0.
inline std::array<uint32_t, kChainDepth> CallerChain(uint32_t lr, uint32_t sp, const ReadWord& read) {
    std::array<uint32_t, kChainDepth> chain{};
    chain[0] = lr;
    // At entry r1 is the caller's frame. Its back chain word points at the frame above, whose
    // LR save slot (+4) holds where the caller returns to.
    uint32_t frame = sp;
    for (size_t level = 1; level < kChainDepth; ++level) {
        uint32_t next = 0;
        uint32_t returnAddress = 0;
        if (!read(frame, next) || next <= frame || !read(next + 4, returnAddress)) {
            break;
        }
        chain[level] = returnAddress;
        frame = next;
    }
    return chain;
}
} // namespace Detail

} // namespace GameEventTrace
