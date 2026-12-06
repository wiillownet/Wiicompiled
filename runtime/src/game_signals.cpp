#include "game_signals.h"

#include <atomic>
#include <deque>
#include <mutex>

namespace GameSignals {
namespace {

std::atomic<bool> g_active{false};
std::mutex g_mutex;
std::deque<Signal> g_queue;
int32_t g_watchedIds[kMaxWatched] = {-1, -1, -1, -1};
uint32_t g_watchedRoles[kMaxWatched] = {};

void Push(Kind kind, uint32_t value) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_queue.size() >= kCapacity) {
        g_queue.pop_front();
    }
    g_queue.push_back({kind, value});
}

} // namespace

void SetActive(bool active) noexcept {
    if (g_active.exchange(active, std::memory_order_relaxed) == active || active) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_queue.clear();
    for (int32_t& id : g_watchedIds) {
        id = -1;
    }
}

bool Active() noexcept {
    return g_active.load(std::memory_order_relaxed);
}

void Watch(const int32_t (&ids)[kMaxWatched], const uint32_t (&roles)[kMaxWatched]) noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (size_t i = 0; i < kMaxWatched; ++i) {
        g_watchedIds[i] = ids[i];
        g_watchedRoles[i] = roles[i];
    }
}

void PushRumble(uint32_t pattern) noexcept {
    if (Active()) {
        Push(Kind::Rumble, pattern);
    }
}

void PushMenuRumble(uint32_t pattern) noexcept {
    if (Active()) {
        Push(Kind::MenuRumble, pattern);
    }
}

void PushHeldSound(uint32_t soundId) noexcept {
    if (!Active()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    for (size_t i = 0; i < kMaxWatched; ++i) {
        if (g_watchedIds[i] >= 0 && static_cast<uint32_t>(g_watchedIds[i]) == soundId) {
            if (g_queue.size() >= kCapacity) {
                g_queue.pop_front();
            }
            g_queue.push_back({Kind::HeldSound, g_watchedRoles[i]});
            return;
        }
    }
}

std::vector<Signal> Drain() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<Signal> out(g_queue.begin(), g_queue.end());
    g_queue.clear();
    return out;
}

} // namespace GameSignals
