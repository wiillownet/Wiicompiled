#include "game_signals.h"

#include <cstdio>
#include <string>

using namespace GameSignals;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("  FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

void TestInactive() {
    SetActive(false);
    PushRumble(3);
    PushMenuRumble(3);
    Check(Drain().empty(), "nothing is collected while inactive");
}

void TestQueue() {
    SetActive(true);
    PushRumble(5);
    PushMenuRumble(3);
    const auto signals = Drain();
    Check(signals.size() == 2 && signals[0].kind == Kind::Rumble && signals[0].value == 5 &&
              signals[1].kind == Kind::MenuRumble && signals[1].value == 3,
          "signals come out oldest first");
    Check(Drain().empty(), "a drain empties the queue");

    for (uint32_t i = 0; i < kCapacity + 10; ++i) {
        PushRumble(i);
    }
    const auto full = Drain();
    Check(full.size() == kCapacity && full.front().value == 10, "a full queue drops the oldest");
    SetActive(false);
}

void TestHeldSounds() {
    SetActive(true);
    PushHeldSound(42);
    Check(Drain().empty(), "unwatched held sounds are ignored");
    const int32_t ids[kMaxWatched] = {42, 7, -1, -1};
    const uint32_t roles[kMaxWatched] = {1, 2, 0, 0};
    Watch(ids, roles);
    PushHeldSound(7);
    PushHeldSound(42);
    PushHeldSound(99);
    const auto signals = Drain();
    Check(signals.size() == 2 && signals[0].kind == Kind::HeldSound && signals[0].value == 2 &&
              signals[1].value == 1,
          "watched held sounds report their role");
    SetActive(false);
    SetActive(true);
    PushHeldSound(42);
    Check(Drain().empty(), "turning collection off clears the watch list");
    SetActive(false);
}

} // namespace

int main() {
    TestInactive();
    TestQueue();
    TestHeldSounds();
    if (g_failures != 0) {
        std::printf("game_signals_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("game_signals_tests: all passed\n");
    return 0;
}
