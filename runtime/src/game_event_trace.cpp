#include "game_event_trace.h"

#include "abi_bridge.h"
#include "game_signals.h"
#include "game_sound_archive.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <SDL3/SDL_timer.h>

namespace GameEventTrace {

namespace {

const bool g_enabled = [] {
    const char* value = std::getenv("MKW_EVENT_TRACE");
    return value != nullptr && *value != '\0' && std::string_view(value) != "0";
}();

// The sound id being started on this thread, so speaker routing set up inside the start is
// tied to it.
thread_local int64_t t_startingSound = -1;

std::array<uint32_t, Detail::kChainDepth> Chain(const CpuContext* ctx) {
    return Detail::CallerChain(ctx->lr, ctx->gpr[1], [](uint32_t address, uint32_t& value) {
        return Memory::Contains(address, 4) && Memory::TryRead32(address, value);
    });
}

std::string Hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "%08X", value);
    return text;
}

// Heap-allocated and never destroyed, so a guest thread logging during exit is safe. Every
// row is flushed, so nothing is lost when the process ends.
class Writer {
public:
    static Writer& Get() {
        static Writer* writer = new Writer;
        return *writer;
    }

    void Row(const char* kind, int64_t id, const std::string& a, const std::string& b, const std::string& c,
             const std::array<uint32_t, Detail::kChainDepth>& chain) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!Open()) {
            return;
        }
        // Sound rows carry a sound id; rumble rows carry a pattern number instead.
        std::string name;
        if (id >= 0 && m_archive && std::string_view(kind).rfind("rumble", 0) != 0) {
            name = m_archive->SoundName(static_cast<uint32_t>(id));
        }
        m_file << ++m_sequence << ',' << SDL_GetTicks() << ',' << kind << ',' << (id >= 0 ? std::to_string(id) : "")
               << ',' << name << ',' << a << ',' << b << ',' << c << ',' << Hex(chain[0]) << ',' << Hex(chain[1])
               << ',' << Hex(chain[2]) << '\n';
        m_file.flush();
    }

    // Returns true when `sound` was not already known as `id`.
    bool RememberSound(uint32_t sound, uint32_t id) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_soundIds.size() > 8192) {
            m_soundIds.clear();
        }
        const auto [it, inserted] = m_soundIds.try_emplace(sound, id);
        if (!inserted && it->second == id) {
            return false;
        }
        it->second = id;
        return true;
    }

    int64_t SoundId(uint32_t sound) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_soundIds.find(sound);
        return it == m_soundIds.end() ? -1 : it->second;
    }

private:
    bool Open() {
        if (m_tried) {
            return m_file.is_open();
        }
        m_tried = true;
        std::error_code ec;
        const std::filesystem::path dir = RuntimeConfigFile::ApplicationDataDirectory() / "EventTrace";
        std::filesystem::create_directories(dir, ec);
        const std::time_t now = std::time(nullptr);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&now));
        const std::filesystem::path path = dir / (std::string("trace_") + stamp + ".csv");
        m_file.open(path, std::ios::binary);
        if (!m_file) {
            RT_LOGF(RT_TAG_HAPTICS, "event trace: cannot write %s\n", RuntimeConfigFile::PathToUtf8(path).c_str());
            return false;
        }
        m_file << "seq,time_ms,kind,id,name,a,b,c,caller0,caller1,caller2\n";
        RT_LOGF(RT_TAG_HAPTICS, "event trace: writing %s\n", RuntimeConfigFile::PathToUtf8(path).c_str());
        OpenArchive();
        return true;
    }

    // Sound names come from the user's own archive; the trace still works without them.
    void OpenArchive() {
        const std::filesystem::path root = RuntimeConfigFile::ResolvedDvdRoot();
        if (root.empty()) {
            RT_LOGF(RT_TAG_HAPTICS, "event trace: no game data folder, sound names left out\n");
            return;
        }
        auto file = std::make_shared<std::ifstream>(root / "files" / "sound" / "revo_kart.brsar", std::ios::binary);
        try {
            if (!*file) {
                throw GameSoundArchive::ArchiveError("cannot open files/sound/revo_kart.brsar");
            }
            m_archive = std::make_unique<GameSoundArchive::Archive>(GameSoundArchive::Archive::Open(
                [file](uint64_t offset, size_t size, std::vector<uint8_t>& out) {
                    out.resize(size);
                    file->clear();
                    file->seekg(static_cast<std::streamoff>(offset));
                    file->read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
                    return static_cast<size_t>(file->gcount()) == size;
                }));
        } catch (const std::exception& e) {
            RT_LOGF(RT_TAG_HAPTICS, "event trace: sound names left out: %s\n", e.what());
        }
    }

    std::mutex m_mutex;
    std::ofstream m_file;
    bool m_tried = false;
    uint64_t m_sequence = 0;
    std::unique_ptr<GameSoundArchive::Archive> m_archive;
    std::unordered_map<uint32_t, uint32_t> m_soundIds;
};

std::string Float(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.4g", value);
    return text;
}

} // namespace

bool Enabled() noexcept {
    return g_enabled;
}

} // namespace GameEventTrace

using GameEventTrace::Writer;

// nw4r::snd::SoundStartable::detail_StartSound(SoundHandle* r4, u32 soundId r5, StartInfo* r6).
// Every sound the game plays starts here.
extern "C" void EventTrace_StartSound_800a3e80(CpuContext* ctx) {
    if (!GameEventTrace::g_enabled) {
        MKW_GUEST_NEXT(800A3E80)(ctx);
        return;
    }
    const uint32_t handle = ctx->gpr[4];
    const uint32_t id = ctx->gpr[5];
    const auto chain = GameEventTrace::Chain(ctx);
    const int64_t outer = GameEventTrace::t_startingSound;
    GameEventTrace::t_startingSound = id;
    MKW_GUEST_NEXT(800A3E80)(ctx);
    GameEventTrace::t_startingSound = outer;
    const uint32_t result = ctx->gpr[3];
    // A SoundHandle's first word points at the sound it holds (0 if the start failed).
    uint32_t sound = 0;
    if (handle != 0 && Memory::Contains(handle, 4)) {
        Memory::TryRead32(handle, sound);
    }
    if (sound != 0) {
        Writer::Get().RememberSound(sound, id);
    }
    Writer::Get().Row("sound_start", id, std::to_string(result), GameEventTrace::Hex(sound), "", chain);
}
REGISTER_NATIVE_WRAPPER_AS(0x800A3E80, EventTrace_StartSound_800a3e80, "EventTrace_StartSound_800a3e80");

// nw4r::snd::SoundStartable::detail_HoldSound(SoundHandle* r4, u32 soundId r5, StartInfo* r6).
// Called every frame for as long as a held sound should keep playing (warnings, loops), so a
// row is written only when the handle starts holding a new sound.
extern "C" void EventTrace_HoldSound_800a3f90(CpuContext* ctx) {
    GameSignals::PushHeldSound(ctx->gpr[5]); // HD haptics: warnings held this frame
    if (!GameEventTrace::g_enabled) {
        MKW_GUEST_NEXT(800A3F90)(ctx);
        return;
    }
    const uint32_t handle = ctx->gpr[4];
    const uint32_t id = ctx->gpr[5];
    const auto chain = GameEventTrace::Chain(ctx);
    const bool readable = handle != 0 && Memory::Contains(handle, 4);
    uint32_t before = 0;
    if (readable) {
        Memory::TryRead32(handle, before);
    }
    const int64_t outer = GameEventTrace::t_startingSound;
    GameEventTrace::t_startingSound = id;
    MKW_GUEST_NEXT(800A3F90)(ctx);
    GameEventTrace::t_startingSound = outer;
    const uint32_t result = ctx->gpr[3];
    uint32_t sound = 0;
    if (readable) {
        Memory::TryRead32(handle, sound);
    }
    const bool remembered = sound != 0 && Writer::Get().RememberSound(sound, id);
    if (sound != 0 && (sound != before || remembered)) {
        Writer::Get().Row("sound_hold", id, std::to_string(result), GameEventTrace::Hex(sound), "", chain);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x800A3F90, EventTrace_HoldSound_800a3f90, "EventTrace_HoldSound_800a3f90");

namespace {
int64_t TracedSoundId(uint32_t sound) {
    const int64_t starting = GameEventTrace::t_startingSound;
    return starting >= 0 ? starting : Writer::Get().SoundId(sound);
}
} // namespace

// nw4r::snd::detail::BasicSound::SetOutputLine(this r3, u32 lineFlags r4): which outputs
// (TV, each Wii Remote speaker) a sound plays on.
extern "C" void EventTrace_SetOutputLine_8008f640(CpuContext* ctx) {
    if (GameEventTrace::g_enabled) {
        const uint32_t sound = ctx->gpr[3];
        Writer::Get().Row("output_line", TracedSoundId(sound), GameEventTrace::Hex(ctx->gpr[4]),
                          GameEventTrace::Hex(sound), "", GameEventTrace::Chain(ctx));
    }
    MKW_GUEST_NEXT(8008F640)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8008F640, EventTrace_SetOutputLine_8008f640, "EventTrace_SetOutputLine_8008f640");

// nw4r::snd::detail::BasicSound::SetRemoteOutVolume(this r3, int remote r4, float volume f1).
extern "C" void EventTrace_SetRemoteOutVolume_8008f650(CpuContext* ctx) {
    if (GameEventTrace::g_enabled) {
        const uint32_t sound = ctx->gpr[3];
        Writer::Get().Row("remote_volume", TracedSoundId(sound), std::to_string(ctx->gpr[4]),
                          GameEventTrace::Float(ctx->fpr[1].d), GameEventTrace::Hex(sound), GameEventTrace::Chain(ctx));
    }
    MKW_GUEST_NEXT(8008F650)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8008F650, EventTrace_SetRemoteOutVolume_8008f650, "EventTrace_SetRemoteOutVolume_8008f650");

// Input::ControllerHolder::RequestRumble (3 args): every kart, object and item rumble.
// r4 looks like the rumble pattern; r5 and f1 are logged raw.
extern "C" void EventTrace_RequestRumble_80521a34(CpuContext* ctx) {
    GameSignals::PushRumble(ctx->gpr[4]);
    if (GameEventTrace::g_enabled) {
        Writer::Get().Row("rumble", ctx->gpr[4], std::to_string(ctx->gpr[5]), GameEventTrace::Float(ctx->fpr[1].d),
                          GameEventTrace::Hex(ctx->gpr[3]), GameEventTrace::Chain(ctx));
    }
    MKW_GUEST_NEXT(80521A34)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80521A34, EventTrace_RequestRumble_80521a34, "EventTrace_RequestRumble_80521a34");

// Input::ControllerHolder::RequestRumbleByDuration: timed rumbles (menus use these).
extern "C" void EventTrace_RequestRumbleByDuration_80521ed0(CpuContext* ctx) {
    GameSignals::PushMenuRumble(ctx->gpr[4]);
    if (GameEventTrace::g_enabled) {
        Writer::Get().Row("rumble_duration", ctx->gpr[4], std::to_string(ctx->gpr[5]),
                          GameEventTrace::Float(ctx->fpr[1].d), GameEventTrace::Hex(ctx->gpr[3]),
                          GameEventTrace::Chain(ctx));
    }
    MKW_GUEST_NEXT(80521ED0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80521ED0, EventTrace_RequestRumbleByDuration_80521ed0,
                           "EventTrace_RequestRumbleByDuration_80521ed0");

// Input::ControllerHolder::RequestRumbleByDurationNoFaderCheck.
extern "C" void EventTrace_RequestRumbleNoFader_80521f8c(CpuContext* ctx) {
    if (GameEventTrace::g_enabled) {
        Writer::Get().Row("rumble_duration_nofader", ctx->gpr[4], std::to_string(ctx->gpr[5]),
                          GameEventTrace::Float(ctx->fpr[1].d), GameEventTrace::Hex(ctx->gpr[3]),
                          GameEventTrace::Chain(ctx));
    }
    MKW_GUEST_NEXT(80521F8C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80521F8C, EventTrace_RequestRumbleNoFader_80521f8c,
                           "EventTrace_RequestRumbleNoFader_80521f8c");
