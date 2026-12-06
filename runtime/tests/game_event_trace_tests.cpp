#include "game_event_trace.h"

#include <cstdio>
#include <map>
#include <string>

using GameEventTrace::Detail::CallerChain;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("  FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

// A fake guest stack: frames at 0x1000 -> 0x1100 -> 0x1200, each frame's +4 holding the
// return address saved by the function below it.
std::map<uint32_t, uint32_t> Stack() {
    return {
        {0x1000, 0x1100}, {0x1104, 0x80001234},
        {0x1100, 0x1200}, {0x1204, 0x80005678},
        {0x1200, 0x0000},
    };
}

GameEventTrace::Detail::ReadWord Reader(const std::map<uint32_t, uint32_t>& memory) {
    return [&memory](uint32_t address, uint32_t& value) {
        const auto it = memory.find(address);
        if (it == memory.end()) return false;
        value = it->second;
        return true;
    };
}

void TestChain() {
    const auto memory = Stack();
    const auto chain = CallerChain(0x80000010, 0x1000, Reader(memory));
    Check(chain[0] == 0x80000010, "first level is the link register");
    Check(chain[1] == 0x80001234, "second level comes from the back chain");
    Check(chain[2] == 0x80005678, "third level follows the chain further");
}

void TestBrokenChain() {
    std::map<uint32_t, uint32_t> memory = {{0x1000, 0x0F00}}; // points down the stack
    const auto chain = CallerChain(0x80000010, 0x1000, Reader(memory));
    Check(chain[0] == 0x80000010 && chain[1] == 0 && chain[2] == 0, "a back chain that does not go up stops");

    const std::map<uint32_t, uint32_t> empty;
    const auto unreadable = CallerChain(0x80000010, 0x1000, Reader(empty));
    Check(unreadable[1] == 0, "an unreadable stack leaves the upper levels empty");
}

} // namespace

int main() {
    TestChain();
    TestBrokenChain();
    if (g_failures != 0) {
        std::printf("game_event_trace_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("game_event_trace_tests: all passed\n");
    return 0;
}
