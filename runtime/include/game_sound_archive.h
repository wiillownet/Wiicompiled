#pragma once

// Reads sound effects out of the game's own sound archive (files/sound/revo_kart.brsar, an
// NW4R BRSAR) so DualSense HD haptics can play them. Works on the user's extracted disc at
// runtime; nothing decoded here is ever written to disk.
//
// Only the archive's symbol and info sections are kept in memory. A sound is decoded by
// reading just the files it needs (its sequence, its bank and the bank's wave archive)
// through a range reader, so the 100 MB archive is never loaded whole.
//
// Supported: sequence sounds (RSEQ + RBNK + RWAR), which is how every kart and item effect is
// stored, with DSP-ADPCM, PCM16 or PCM8 waves.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace GameSoundArchive {

class ArchiveError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Mono samples, peak-normalized to 1.0.
struct Wave {
    std::vector<float> samples;
    int sampleRate = 0;
};

// Reads `size` bytes at `offset` of the archive into `out`. Returns false on a short read.
using ReadRange = std::function<bool(uint64_t offset, size_t size, std::vector<uint8_t>& out)>;

class Archive {
public:
    // Reads and checks the header, symbol and info sections. Throws ArchiveError.
    static Archive Open(ReadRange read);

    bool HasSound(std::string_view name) const;
    // The name of sound `id` (its index in the archive, as the game's sound calls use), or
    // empty if there is none.
    std::string SoundName(uint32_t id) const;
    // The id of sound `name`, or -1.
    int SoundId(std::string_view name) const { return FindSound(name); }
    // Decodes the first wave a sequence sound plays. Throws ArchiveError.
    Wave Decode(std::string_view name) const;

private:
    struct Location {
        uint64_t mainOffset = 0;
        uint32_t mainSize = 0;
        uint64_t waveOffset = 0;
        uint32_t waveSize = 0;
    };

    int FindSound(std::string_view name) const;
    Location FileLocation(uint32_t fileId) const;
    std::vector<uint8_t> ReadOrThrow(uint64_t offset, size_t size, const char* what) const;

    ReadRange m_read;
    std::vector<uint8_t> m_info;      // the INFO section, offsets relative to its data
    std::vector<std::string> m_names; // the symbol string table
    std::vector<uint32_t> m_sounds, m_banks, m_files, m_groups;
};

namespace Detail {
// Exposed for unit tests.
uint32_t NibblesToSamples(uint32_t nibbles) noexcept;
std::vector<int16_t> DecodeDspAdpcm(const uint8_t* data, size_t size, uint32_t sampleCount,
                                    const int16_t (&coefficients)[16], int16_t history1, int16_t history2);
// (program, key) pairs a sequence can play from byte `start` of its bytecode.
std::vector<std::pair<uint32_t, uint32_t>> SequenceNotes(const std::vector<uint8_t>& code, uint32_t start);
// Wave index the bank (an RBNK file) plays for a program and key, or -1.
int BankWaveIndex(const std::vector<uint8_t>& bank, uint32_t program, uint32_t key);
// Decodes wave `index` of a wave archive (an RWAR file).
Wave DecodeWaveArchiveEntry(const std::vector<uint8_t>& rwar, int index);
} // namespace Detail

} // namespace GameSoundArchive
