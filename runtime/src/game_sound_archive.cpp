#include "game_sound_archive.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace GameSoundArchive {
namespace {

// Bounds-checked big-endian reads. Archive data comes from a file the user supplied, so every
// offset is checked and a bad one becomes an ArchiveError instead of a crash.
uint8_t U8(const std::vector<uint8_t>& d, uint64_t o) {
    if (o >= d.size()) {
        throw ArchiveError("sound archive data is truncated");
    }
    return d[static_cast<size_t>(o)];
}

uint16_t U16(const std::vector<uint8_t>& d, uint64_t o) {
    return static_cast<uint16_t>((U8(d, o) << 8) | U8(d, o + 1));
}

uint32_t U32(const std::vector<uint8_t>& d, uint64_t o) {
    return (static_cast<uint32_t>(U16(d, o)) << 16) | U16(d, o + 2);
}

int32_t S32(const std::vector<uint8_t>& d, uint64_t o) {
    return static_cast<int32_t>(U32(d, o));
}

int16_t S16(const std::vector<uint8_t>& d, uint64_t o) {
    return static_cast<int16_t>(U16(d, o));
}

void ExpectMagic(const std::vector<uint8_t>& d, uint64_t o, const char (&magic)[5], const char* what) {
    for (int i = 0; i < 4; ++i) {
        if (U8(d, o + i) != static_cast<uint8_t>(magic[i])) {
            throw ArchiveError(std::string(what) + ": expected " + magic + " block");
        }
    }
}

// NW4R data reference: u8 kind (1 = offset), u8 data type, u16 pad, u32 value.
struct Ref {
    bool present = false;
    uint8_t dataType = 0;
    uint32_t offset = 0;
};

Ref ReadRef(const std::vector<uint8_t>& d, uint64_t o) {
    const uint8_t kind = U8(d, o);
    const uint32_t value = U32(d, o + 4);
    if (kind == 1) {
        return {true, U8(d, o + 1), value};
    }
    if (kind == 0 && value == 0) {
        return {};
    }
    throw ArchiveError("sound archive uses an unsupported reference type");
}

// A table: u32 count, then `count` references, all offsets relative to `base`.
std::vector<uint32_t> RefTable(const std::vector<uint8_t>& d, uint64_t base, const Ref& table) {
    std::vector<uint32_t> out;
    if (!table.present) {
        return out;
    }
    const uint64_t o = base + table.offset;
    const uint32_t count = U32(d, o);
    if (count > 100000) {
        throw ArchiveError("sound archive table is implausibly large");
    }
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const Ref entry = ReadRef(d, o + 4 + 8ull * i);
        out.push_back(entry.present ? entry.offset : 0xFFFFFFFFu);
    }
    return out;
}

constexpr uint8_t kSoundTypeSequence = 1;

struct WaveInfo {
    uint8_t format = 0; // 0 PCM8, 1 PCM16, 2 DSP-ADPCM
    uint32_t rate = 0;
    uint32_t sampleCount = 0;
    uint64_t dataStart = 0;    // where channel 0's samples start in the RWAV's bytes
    uint64_t channelInfo = 0;  // channel 0's info block
    uint64_t waveInfo = 0;
};

Wave Normalize(std::vector<float> samples, uint32_t rate) {
    float peak = 0.0f;
    for (float s : samples) {
        peak = std::max(peak, std::fabs(s));
    }
    if (peak > 0.0f) {
        for (float& s : samples) {
            s /= peak;
        }
    }
    return {std::move(samples), static_cast<int>(rate)};
}

uint32_t ReadVarLen(const std::vector<uint8_t>& code, uint64_t& p) {
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
        const uint8_t b = U8(code, p++);
        value = (value << 7) | (b & 0x7F);
        if (b < 0x80) {
            return value;
        }
    }
    throw ArchiveError("sequence has a malformed length");
}

} // namespace

namespace Detail {

uint32_t NibblesToSamples(uint32_t nibbles) noexcept {
    const uint32_t whole = nibbles / 16;
    const uint32_t rem = nibbles % 16;
    return whole * 14 + (rem > 2 ? rem - 2 : 0);
}

std::vector<int16_t> DecodeDspAdpcm(const uint8_t* data, size_t size, uint32_t sampleCount,
                                    const int16_t (&coefficients)[16], int16_t history1, int16_t history2) {
    std::vector<int16_t> out;
    out.reserve(sampleCount);
    int32_t h1 = history1;
    int32_t h2 = history2;
    size_t p = 0;
    while (out.size() < sampleCount) {
        if (p + 8 > size) {
            throw ArchiveError("ADPCM data is shorter than its sample count");
        }
        const uint8_t header = data[p];
        const int predictor = header >> 4;
        const int32_t scale = 1 << (header & 0x0F);
        if (predictor > 7) {
            throw ArchiveError("ADPCM data has an invalid predictor");
        }
        const int32_t c1 = coefficients[predictor * 2];
        const int32_t c2 = coefficients[predictor * 2 + 1];
        for (int k = 0; k < 14 && out.size() < sampleCount; ++k) {
            const uint8_t byte = data[p + 1 + (k >> 1)];
            int32_t nibble = (k & 1) == 0 ? (byte >> 4) : (byte & 0x0F);
            if (nibble >= 8) {
                nibble -= 16;
            }
            int32_t sample = ((nibble * scale) << 11) + 1024 + c1 * h1 + c2 * h2;
            sample >>= 11;
            sample = std::clamp(sample, -32768, 32767);
            out.push_back(static_cast<int16_t>(sample));
            h2 = h1;
            h1 = sample;
        }
        p += 8;
    }
    return out;
}

std::vector<std::pair<uint32_t, uint32_t>> SequenceNotes(const std::vector<uint8_t>& code, uint32_t start) {
    std::set<std::pair<uint32_t, uint32_t>> found;
    std::set<std::pair<uint64_t, uint32_t>> seen;
    std::vector<std::pair<uint64_t, uint32_t>> pending{{start, 0}};
    constexpr int kStepLimit = 4000;
    while (!pending.empty()) {
        auto [pc, program] = pending.back();
        pending.pop_back();
        for (int steps = 0; steps < kStepLimit && pc < code.size(); ++steps) {
            if (!seen.insert({pc, program}).second) {
                break;
            }
            uint64_t p = pc;
            uint8_t op = U8(code, p++);
            const uint8_t prefix = (op >= 0xA0 && op <= 0xA5) ? op : 0;
            if (prefix != 0) {
                op = U8(code, p++);
            }
            // 0xA0 replaces the last argument with an s16 range, 0xA1 with a variable index.
            const int replacedArg = prefix == 0xA0 ? 4 : prefix == 0xA1 ? 1 : 0;
            // 0xA3 to 0xA5 keep the argument and add a ramp time after it: s16, s16 range, or a
            // variable index.
            const uint64_t timeArg = prefix == 0xA3 ? 2 : prefix == 0xA4 ? 4 : prefix == 0xA5 ? 1 : 0;
            bool stop = false;
            if (op < 0x80) { // note: key, velocity, length
                found.insert({program, op});
                p += 1;
                if (replacedArg != 0) {
                    p += static_cast<uint64_t>(replacedArg);
                } else {
                    ReadVarLen(code, p);
                }
                p += timeArg;
            } else if (op == 0x80) { // wait
                ReadVarLen(code, p);
            } else if (op == 0x81) { // program change
                if (replacedArg != 0) {
                    p += static_cast<uint64_t>(replacedArg);
                } else {
                    program = ReadVarLen(code, p);
                }
                p += timeArg;
            } else if (op == 0x88) { // open track: u8 track, u24 offset
                pending.push_back({(static_cast<uint64_t>(U8(code, p + 1)) << 16) | U16(code, p + 2), program});
                p += 4;
            } else if (op == 0x89) { // jump, or a conditional jump that may fall through
                const uint64_t target = (static_cast<uint64_t>(U8(code, p)) << 16) | U16(code, p + 1);
                if (prefix != 0xA2) {
                    pc = target;
                    continue;
                }
                pending.push_back({target, program});
                p += 3;
            } else if (op == 0x8A) { // call
                pending.push_back({(static_cast<uint64_t>(U8(code, p)) << 16) | U16(code, p + 1), program});
                p += 3;
            } else if (op >= 0xB0 && op <= 0xBF) { // variable ops: u8 variable, s16 value
                p += 3;
            } else if (op >= 0xC0 && op <= 0xDF) { // one-byte parameters (pan, volume, ...)
                p += (replacedArg != 0 ? static_cast<uint64_t>(replacedArg) : 1) + timeArg;
            } else if (op == 0xE0 || op == 0xE1 || op == 0xE3) { // two-byte parameters
                p += (replacedArg != 0 ? static_cast<uint64_t>(replacedArg) : 2) + timeArg;
            } else if (op == 0xF0 && U8(code, p) >= 0x80 && U8(code, p) <= 0x9F) { // extended variable ops
                p += 4;
            } else if (op == 0xFE) { // allocate tracks
                p += 2;
            } else if (op == 0xFB || op == 0xFC) { // envelope reset, loop end
            } else { // 0xFD return, 0xFF end, or a command this scan does not follow
                stop = true;
            }
            if (stop) {
                break;
            }
            pc = p;
        }
    }
    return {found.begin(), found.end()};
}

int BankWaveIndex(const std::vector<uint8_t>& bank, uint32_t program, uint32_t key) {
    ExpectMagic(bank, 0, "RBNK", "bank file");
    const uint64_t data = U32(bank, 0x10);
    ExpectMagic(bank, data, "DATA", "bank data");
    const uint64_t base = data + 8;
    if (program >= U32(bank, base)) {
        return -1;
    }
    uint64_t o = base + 4 + 8ull * program;
    for (int depth = 0; depth < 4; ++depth) { // range and index tables can nest
        const Ref ref = ReadRef(bank, o);
        if (!ref.present) {
            return -1;
        }
        const uint64_t t = base + ref.offset;
        if (ref.dataType == 1) { // instrument parameters: wave index first
            return S32(bank, t);
        }
        if (ref.dataType == 2) { // range table: u8 count, upper keys, then aligned references
            const uint8_t count = U8(bank, t);
            if (count == 0) {
                return -1;
            }
            uint8_t slot = static_cast<uint8_t>(count - 1);
            for (uint8_t i = 0; i < count; ++i) {
                if (key <= U8(bank, t + 1 + i)) {
                    slot = i;
                    break;
                }
            }
            o = ((t + 1 + count + 3) & ~uint64_t{3}) + 8ull * slot;
        } else if (ref.dataType == 3) { // index table: u8 min, u8 max, pad, references
            const uint32_t lo = U8(bank, t);
            const uint32_t hi = U8(bank, t + 1);
            if (hi < lo) {
                return -1;
            }
            o = t + 4 + 8ull * (std::clamp(key, lo, hi) - lo);
        } else {
            return -1;
        }
    }
    return -1;
}

Wave DecodeWaveArchiveEntry(const std::vector<uint8_t>& rwar, int index) {
    ExpectMagic(rwar, 0, "RWAR", "wave archive");
    const uint64_t table = U32(rwar, 0x10);
    const uint64_t data = U32(rwar, 0x18);
    ExpectMagic(rwar, table, "TABL", "wave archive table");
    if (index < 0 || static_cast<uint32_t>(index) >= U32(rwar, table + 8)) {
        throw ArchiveError("wave index is outside the bank's wave archive");
    }
    const uint64_t rwav = data + U32(rwar, table + 0xC + 0xCull * static_cast<uint32_t>(index) + 4);
    ExpectMagic(rwar, rwav, "RWAV", "wave file");
    const uint64_t info = rwav + U32(rwar, rwav + 0x10);
    const uint64_t rdata = rwav + U32(rwar, rwav + 0x18);
    ExpectMagic(rwar, rdata, "DATA", "wave data");

    WaveInfo w;
    w.waveInfo = info + 8;
    w.format = U8(rwar, w.waveInfo);
    w.rate = (static_cast<uint32_t>(U8(rwar, w.waveInfo + 3)) << 16) | U16(rwar, w.waveInfo + 4);
    const uint32_t loopEnd = U32(rwar, w.waveInfo + 0xC);
    w.sampleCount = w.format == 2 ? Detail::NibblesToSamples(loopEnd + 1) : loopEnd + 1;
    // An RWAV's own dataLocation points at its DATA header; the samples follow it.
    w.dataStart = rdata + 8;
    const uint64_t channelTable = w.waveInfo + U32(rwar, w.waveInfo + 0x10);
    w.channelInfo = w.waveInfo + U32(rwar, channelTable); // channel 0 only: haptics are mono
    if (w.rate == 0 || w.rate > 96000 || w.sampleCount == 0 || w.sampleCount > 48000u * 120u) {
        throw ArchiveError("wave has an implausible rate or length");
    }
    const uint64_t samples = w.dataStart + U32(rwar, w.channelInfo);

    std::vector<float> out;
    out.reserve(w.sampleCount);
    if (w.format == 2) {
        const uint64_t adpcm = w.waveInfo + U32(rwar, w.channelInfo + 4);
        int16_t coefficients[16];
        for (int i = 0; i < 16; ++i) {
            coefficients[i] = S16(rwar, adpcm + 2ull * i);
        }
        if (samples >= rwar.size()) {
            throw ArchiveError("wave data starts past the end of its archive");
        }
        const std::vector<int16_t> pcm = DecodeDspAdpcm(rwar.data() + samples, rwar.size() - samples, w.sampleCount,
                                                        coefficients, S16(rwar, adpcm + 0x24), S16(rwar, adpcm + 0x26));
        for (int16_t s : pcm) {
            out.push_back(static_cast<float>(s) / 32768.0f);
        }
    } else if (w.format == 1) {
        for (uint32_t i = 0; i < w.sampleCount; ++i) {
            out.push_back(static_cast<float>(S16(rwar, samples + 2ull * i)) / 32768.0f);
        }
    } else if (w.format == 0) {
        for (uint32_t i = 0; i < w.sampleCount; ++i) {
            out.push_back(static_cast<float>(static_cast<int8_t>(U8(rwar, samples + i))) / 128.0f);
        }
    } else {
        throw ArchiveError("wave has an unknown sample format");
    }
    return Normalize(std::move(out), w.rate);
}

} // namespace Detail

std::vector<uint8_t> Archive::ReadOrThrow(uint64_t offset, size_t size, const char* what) const {
    std::vector<uint8_t> out;
    if (!m_read || !m_read(offset, size, out) || out.size() != size) {
        throw ArchiveError(std::string("could not read the sound archive's ") + what);
    }
    return out;
}

Archive Archive::Open(ReadRange read) {
    Archive archive;
    archive.m_read = std::move(read);
    const std::vector<uint8_t> header = archive.ReadOrThrow(0, 0x28, "header");
    ExpectMagic(header, 0, "RSAR", "sound archive header");
    const uint32_t symbOffset = U32(header, 0x10);
    const uint32_t symbSize = U32(header, 0x14);
    const uint32_t infoOffset = U32(header, 0x18);
    const uint32_t infoSize = U32(header, 0x1C);
    constexpr uint32_t kMaxSection = 16u << 20;
    if (symbSize < 16 || symbSize > kMaxSection || infoSize < 0x38 || infoSize > kMaxSection) {
        throw ArchiveError("sound archive sections have implausible sizes");
    }

    const std::vector<uint8_t> symb = archive.ReadOrThrow(symbOffset, symbSize, "symbol section");
    ExpectMagic(symb, 0, "SYMB", "symbol section");
    const uint64_t stringTable = 8ull + U32(symb, 8);
    const uint32_t stringCount = U32(symb, stringTable);
    if (stringCount > 200000) {
        throw ArchiveError("sound archive has an implausible number of names");
    }
    archive.m_names.reserve(stringCount);
    for (uint32_t i = 0; i < stringCount; ++i) {
        uint64_t p = 8ull + U32(symb, stringTable + 4 + 4ull * i);
        std::string name;
        for (uint8_t c = U8(symb, p); c != 0; c = U8(symb, ++p)) {
            name.push_back(static_cast<char>(c));
        }
        archive.m_names.push_back(std::move(name));
    }

    archive.m_info = archive.ReadOrThrow(infoOffset, infoSize, "info section");
    ExpectMagic(archive.m_info, 0, "INFO", "info section");
    const std::vector<uint8_t>& info = archive.m_info;
    constexpr uint64_t kBase = 8;
    archive.m_sounds = RefTable(info, kBase, ReadRef(info, kBase + 0x00));
    archive.m_banks = RefTable(info, kBase, ReadRef(info, kBase + 0x08));
    archive.m_files = RefTable(info, kBase, ReadRef(info, kBase + 0x18));
    archive.m_groups = RefTable(info, kBase, ReadRef(info, kBase + 0x20));
    return archive;
}

int Archive::FindSound(std::string_view name) const {
    for (size_t i = 0; i < m_sounds.size(); ++i) {
        if (m_sounds[i] == 0xFFFFFFFFu) {
            continue;
        }
        const uint32_t stringId = U32(m_info, 8ull + m_sounds[i]);
        if (stringId < m_names.size() && m_names[stringId] == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool Archive::HasSound(std::string_view name) const {
    return FindSound(name) >= 0;
}

std::string Archive::SoundName(uint32_t id) const {
    if (id >= m_sounds.size() || m_sounds[id] == 0xFFFFFFFFu) {
        return {};
    }
    const uint32_t stringId = U32(m_info, 8ull + m_sounds[id]);
    return stringId < m_names.size() ? m_names[stringId] : std::string{};
}

Archive::Location Archive::FileLocation(uint32_t fileId) const {
    constexpr uint64_t kBase = 8;
    if (fileId >= m_files.size() || m_files[fileId] == 0xFFFFFFFFu) {
        throw ArchiveError("sound refers to a missing file");
    }
    const uint64_t file = kBase + m_files[fileId];
    const std::vector<uint32_t> positions = RefTable(m_info, kBase, ReadRef(m_info, file + 0x14));
    for (uint32_t position : positions) {
        const uint64_t pos = kBase + position;
        const uint32_t group = U32(m_info, pos);
        const uint32_t index = U32(m_info, pos + 4);
        if (group >= m_groups.size()) {
            continue;
        }
        const uint64_t g = kBase + m_groups[group];
        const std::vector<uint32_t> items = RefTable(m_info, kBase, ReadRef(m_info, g + 0x20));
        if (index >= items.size()) {
            continue;
        }
        const uint64_t item = kBase + items[index];
        if (U32(m_info, item) != fileId) {
            throw ArchiveError("sound archive group does not hold the file it claims to");
        }
        Location location;
        location.mainOffset = static_cast<uint64_t>(U32(m_info, g + 0x10)) + U32(m_info, item + 4);
        location.mainSize = U32(m_info, item + 8);
        location.waveOffset = static_cast<uint64_t>(U32(m_info, g + 0x18)) + U32(m_info, item + 0xC);
        location.waveSize = U32(m_info, item + 0x10);
        return location;
    }
    throw ArchiveError("sound's file is not in any group of the archive");
}

Wave Archive::Decode(std::string_view name) const {
    const int index = FindSound(name);
    if (index < 0) {
        throw ArchiveError("the sound archive has no sound named " + std::string(name));
    }
    constexpr uint64_t kBase = 8;
    const uint64_t sound = kBase + m_sounds[static_cast<size_t>(index)];
    if (U8(m_info, sound + 0x16) != kSoundTypeSequence) {
        throw ArchiveError(std::string(name) + " is not a sequence sound; only sequence sounds are supported");
    }
    const uint32_t fileId = U32(m_info, sound + 4);
    const Ref detailRef = ReadRef(m_info, sound + 0x18);
    if (!detailRef.present) {
        throw ArchiveError(std::string(name) + " has no sequence details");
    }
    const uint64_t detail = kBase + detailRef.offset;
    const uint32_t sequenceStart = U32(m_info, detail);
    const uint32_t bankId = U32(m_info, detail + 4);
    if (bankId >= m_banks.size() || m_banks[bankId] == 0xFFFFFFFFu) {
        throw ArchiveError(std::string(name) + " refers to a missing bank");
    }
    const uint32_t bankFileId = U32(m_info, kBase + m_banks[bankId] + 4);

    constexpr uint32_t kMaxFile = 32u << 20;
    const Location seqLocation = FileLocation(fileId);
    const Location bankLocation = FileLocation(bankFileId);
    if (seqLocation.mainSize == 0 || seqLocation.mainSize > kMaxFile || bankLocation.mainSize == 0 ||
        bankLocation.mainSize > kMaxFile || bankLocation.waveSize == 0 || bankLocation.waveSize > kMaxFile) {
        throw ArchiveError(std::string(name) + " has implausible file sizes");
    }

    const std::vector<uint8_t> rseq = ReadOrThrow(seqLocation.mainOffset, seqLocation.mainSize, "sequence");
    ExpectMagic(rseq, 0, "RSEQ", "sequence file");
    const uint64_t seqData = U32(rseq, 0x10);
    ExpectMagic(rseq, seqData, "DATA", "sequence data");
    const uint64_t codeStart = seqData + U32(rseq, seqData + 8);
    if (codeStart >= rseq.size()) {
        throw ArchiveError("sequence code starts past the end of its file");
    }
    const std::vector<uint8_t> code(rseq.begin() + static_cast<std::ptrdiff_t>(codeStart), rseq.end());
    const auto notes = Detail::SequenceNotes(code, sequenceStart);

    const std::vector<uint8_t> rbnk = ReadOrThrow(bankLocation.mainOffset, bankLocation.mainSize, "bank");
    // The lowest wave index the sequence can play: the same pick as the ripping tool the
    // defaults were tuned with.
    int wave = -1;
    for (const auto& [program, key] : notes) {
        const int candidate = Detail::BankWaveIndex(rbnk, program, key);
        if (candidate >= 0 && (wave < 0 || candidate < wave)) {
            wave = candidate;
        }
    }
    if (wave < 0) {
        throw ArchiveError(std::string(name) + " plays no wave this reader can find");
    }
    const std::vector<uint8_t> rwar = ReadOrThrow(bankLocation.waveOffset, bankLocation.waveSize, "wave archive");
    return Detail::DecodeWaveArchiveEntry(rwar, wave);
}

} // namespace GameSoundArchive
