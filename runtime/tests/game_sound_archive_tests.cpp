#include "game_sound_archive.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using namespace GameSoundArchive;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("  FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

bool Near(float a, float b) {
    return std::fabs(a - b) < 1e-4f;
}

// Big-endian byte builder for a synthetic archive. Nothing here is game data.
struct Bytes {
    std::vector<uint8_t> b;
    size_t Size() const { return b.size(); }
    void U8(uint32_t v) { b.push_back(static_cast<uint8_t>(v)); }
    void U16(uint32_t v) { U8(v >> 8); U8(v); }
    void U32(uint32_t v) { U16(v >> 16); U16(v); }
    void Magic(const char* m) { for (int i = 0; i < 4; ++i) U8(static_cast<uint8_t>(m[i])); }
    void Ref(uint32_t offset, uint8_t type = 1) { U8(1); U8(type); U16(0); U32(offset); }
    void NullRef() { U32(0); U32(0); }
    void Align(size_t n) { while (b.size() % n != 0) U8(0); }
    void Put32(size_t at, uint32_t v) {
        b[at] = static_cast<uint8_t>(v >> 24); b[at + 1] = static_cast<uint8_t>(v >> 16);
        b[at + 2] = static_cast<uint8_t>(v >> 8); b[at + 3] = static_cast<uint8_t>(v);
    }
    void Append(const Bytes& other) { b.insert(b.end(), other.b.begin(), other.b.end()); }
};

// Sequence: program 5, note 60, end. Played sound starts at code offset 0.
Bytes MakeRseq() {
    Bytes f;
    f.Magic("RSEQ"); f.U16(0xFEFF); f.U16(0x0100); f.U32(0); f.U16(0x20); f.U16(1);
    f.U32(0x20); f.U32(0); f.U32(0); f.U32(0);
    f.Magic("DATA"); f.U32(0); f.U32(0x0C);
    const uint8_t code[] = {0x81, 0x05, 0x3C, 0x7F, 0x00, 0xFF};
    for (uint8_t c : code) f.U8(c);
    f.Align(4);
    f.Put32(8, static_cast<uint32_t>(f.Size()));
    return f;
}

// Bank: program 5 is a range table, keys up to 50 play wave 0, up to 127 play wave 1.
Bytes MakeRbnk() {
    Bytes f;
    f.Magic("RBNK"); f.U16(0xFEFF); f.U16(0x0102); f.U32(0); f.U16(0x20); f.U16(1);
    f.U32(0x20); f.U32(0); f.U32(0); f.U32(0);
    f.Magic("DATA"); f.U32(0);
    const size_t base = f.Size();
    f.U32(6);
    const size_t refs = f.Size();
    for (int i = 0; i < 6; ++i) f.NullRef();
    const size_t range = f.Size() - base;
    f.U8(2); f.U8(50); f.U8(127); f.Align(4);
    const size_t rangeRefs = f.Size();
    f.NullRef(); f.NullRef();
    const size_t inst0 = f.Size() - base; f.U32(0); f.U32(0);
    const size_t inst1 = f.Size() - base; f.U32(1); f.U32(0);
    // Patch program 5 -> range table, range slots -> instruments.
    f.b[refs + 8 * 5] = 1; f.b[refs + 8 * 5 + 1] = 2; f.Put32(refs + 8 * 5 + 4, static_cast<uint32_t>(range));
    f.b[rangeRefs] = 1; f.b[rangeRefs + 1] = 1; f.Put32(rangeRefs + 4, static_cast<uint32_t>(inst0));
    f.b[rangeRefs + 8] = 1; f.b[rangeRefs + 9] = 1; f.Put32(rangeRefs + 12, static_cast<uint32_t>(inst1));
    f.Put32(8, static_cast<uint32_t>(f.Size()));
    return f;
}

// One RWAV holding PCM16 samples at `rate`.
Bytes MakeRwav(uint32_t rate, const std::vector<int16_t>& samples) {
    Bytes f;
    f.Magic("RWAV"); f.U16(0xFEFF); f.U16(0x0102); f.U32(0); f.U16(0x20); f.U16(2);
    f.U32(0x20); f.U32(0); f.U32(0); f.U32(0);
    const size_t info = f.Size();
    f.Magic("INFO"); f.U32(0);
    const size_t wi = f.Size();
    f.U8(1); f.U8(0); f.U8(1); f.U8(rate >> 16); f.U16(rate & 0xFFFF); f.U8(0); f.U8(0);
    f.U32(0); f.U32(static_cast<uint32_t>(samples.size() - 1));
    f.U32(0x1C); f.U32(0); f.U32(0);
    f.U32(0x20);                       // channel table -> channel info at wi + 0x20
    f.U32(0); f.U32(0); f.U32(0); f.U32(0); f.U32(0); f.U32(0); f.U32(0);
    (void)wi;
    f.Align(32);
    const size_t data = f.Size();
    f.Put32(0x18, static_cast<uint32_t>(data));
    f.Put32(info + 4, static_cast<uint32_t>(data - info));
    f.Magic("DATA"); f.U32(0);
    for (int16_t s : samples) f.U16(static_cast<uint16_t>(s));
    f.Align(4);
    f.Put32(data + 4, static_cast<uint32_t>(f.Size() - data));
    f.Put32(8, static_cast<uint32_t>(f.Size()));
    return f;
}

Bytes MakeRwar() {
    const Bytes wave0 = MakeRwav(22050, {100, -100});
    const Bytes wave1 = MakeRwav(32000, {0, 16384, -8192, 4096});
    Bytes f;
    f.Magic("RWAR"); f.U16(0xFEFF); f.U16(0x0100); f.U32(0); f.U16(0x20); f.U16(2);
    f.U32(0x20); f.U32(0); f.U32(0); f.U32(0);
    f.Magic("TABL"); f.U32(0x20); f.U32(2);
    const size_t entries = f.Size();
    f.U32(0); f.U32(0); f.U32(0); f.U32(0); f.U32(0); f.U32(0);
    f.Align(32);
    const size_t data = f.Size();
    f.Put32(0x18, static_cast<uint32_t>(data));
    f.Magic("DATA"); f.U32(0); f.Align(32);
    f.Put32(entries + 4, static_cast<uint32_t>(f.Size() - data));
    f.Put32(entries + 8, static_cast<uint32_t>(wave0.Size()));
    f.Append(wave0); f.Align(32);
    f.Put32(entries + 12 + 4, static_cast<uint32_t>(f.Size() - data));
    f.Put32(entries + 12 + 8, static_cast<uint32_t>(wave1.Size()));
    f.Append(wave1);
    f.Put32(8, static_cast<uint32_t>(f.Size()));
    return f;
}

// Archive with sound 0 "SE_TEST_SEQ" (a sequence) and sound 1 "SE_TEST_WAVE" (a wave sound).
std::vector<uint8_t> MakeArchive() {
    const Bytes rseq = MakeRseq(), rbnk = MakeRbnk(), rwar = MakeRwar();

    Bytes symb;
    symb.Magic("SYMB"); symb.U32(0);
    symb.U32(0x14); symb.U32(0); symb.U32(0); symb.U32(0); symb.U32(0); // string table at +8+0x14
    symb.U32(2);
    const size_t offsets = symb.Size();
    symb.U32(0); symb.U32(0);
    symb.Put32(offsets, static_cast<uint32_t>(symb.Size() - 8));
    for (char c : std::string("SE_TEST_SEQ")) symb.U8(static_cast<uint8_t>(c));
    symb.U8(0);
    symb.Put32(offsets + 4, static_cast<uint32_t>(symb.Size() - 8));
    for (char c : std::string("SE_TEST_WAVE")) symb.U8(static_cast<uint8_t>(c));
    symb.U8(0);
    symb.Align(32);
    symb.Put32(4, static_cast<uint32_t>(symb.Size()));

    const uint32_t fileStart = 0x40 + static_cast<uint32_t>(symb.Size()) + 0x400; // INFO fits in 0x400
    const uint32_t groupOffset = fileStart + 0x20;
    const uint32_t rbnkOffset = static_cast<uint32_t>(rseq.Size());
    const uint32_t groupSize = rbnkOffset + static_cast<uint32_t>(rbnk.Size());
    const uint32_t waveOffset = groupOffset + groupSize;

    Bytes info;
    info.Magic("INFO"); info.U32(0x400);
    // Offsets below are relative to info + 8.
    auto rel = [&info]() { return static_cast<uint32_t>(info.Size() - 8); };
    const size_t header = info.Size();
    for (int i = 0; i < 6; ++i) info.NullRef();
    auto patchRef = [&info](size_t at, uint32_t offset) {
        info.b[at] = 1; info.b[at + 1] = 0; info.Put32(at + 4, offset);
    };
    // Sound table.
    patchRef(header + 0x00, rel());
    info.U32(2);
    const size_t soundRefs = info.Size();
    info.NullRef(); info.NullRef();
    for (uint32_t s = 0; s < 2; ++s) {
        patchRef(soundRefs + 8 * s, rel());
        info.U32(s); info.U32(0); info.U32(0); info.NullRef();
        info.U8(100); info.U8(64); info.U8(s == 0 ? 1 : 3); info.U8(0);
        const size_t detailRef = info.Size();
        info.NullRef(); info.U32(0); info.U32(0); info.U32(0);
        patchRef(detailRef, rel());
        info.U32(0); info.U32(0); info.U32(1); info.U32(0); // seq start 0, bank 0
    }
    // Bank table: bank 0 is file 1.
    patchRef(header + 0x08, rel());
    info.U32(1);
    const size_t bankRef = info.Size();
    info.NullRef();
    patchRef(bankRef, rel());
    info.U32(0); info.U32(1); info.U32(0);
    // File table: file 0 = RSEQ (group item 0), file 1 = RBNK + RWAR (group item 1).
    patchRef(header + 0x18, rel());
    info.U32(2);
    const size_t fileRefs = info.Size();
    info.NullRef(); info.NullRef();
    for (uint32_t file = 0; file < 2; ++file) {
        patchRef(fileRefs + 8 * file, rel());
        info.U32(0); info.U32(0); info.U32(0xFFFFFFFF); info.NullRef();
        const size_t posRef = info.Size();
        info.NullRef();
        patchRef(posRef, rel());
        info.U32(1);
        const size_t posEntry = info.Size();
        info.NullRef();
        patchRef(posEntry, rel());
        info.U32(0); info.U32(file);
    }
    // Group table: one group holding both files.
    patchRef(header + 0x20, rel());
    info.U32(1);
    const size_t groupRef = info.Size();
    info.NullRef();
    patchRef(groupRef, rel());
    info.U32(0); info.U32(0); info.NullRef();
    info.U32(groupOffset); info.U32(groupSize); info.U32(waveOffset); info.U32(static_cast<uint32_t>(rwar.Size()));
    const size_t itemTableRef = info.Size();
    info.NullRef();
    patchRef(itemTableRef, rel());
    info.U32(2);
    const size_t itemRefs = info.Size();
    info.NullRef(); info.NullRef();
    patchRef(itemRefs, rel());
    info.U32(0); info.U32(0); info.U32(static_cast<uint32_t>(rseq.Size())); info.U32(0); info.U32(0); info.NullRef();
    patchRef(itemRefs + 8, rel());
    info.U32(1); info.U32(rbnkOffset); info.U32(static_cast<uint32_t>(rbnk.Size())); info.U32(0);
    info.U32(static_cast<uint32_t>(rwar.Size())); info.NullRef();
    while (info.Size() < 0x400) info.U8(0);

    Bytes archive;
    archive.Magic("RSAR"); archive.U16(0xFEFF); archive.U16(0x0104); archive.U32(0); archive.U16(0x40); archive.U16(3);
    archive.U32(0x40); archive.U32(static_cast<uint32_t>(symb.Size()));
    archive.U32(0x40 + static_cast<uint32_t>(symb.Size())); archive.U32(0x400);
    archive.U32(fileStart); archive.U32(0);
    archive.Align(0x40);
    archive.Append(symb);
    archive.Append(info);
    archive.Magic("FILE"); archive.U32(0); archive.Align(0x20);
    archive.Append(rseq); archive.Append(rbnk); archive.Append(rwar);
    return archive.b;
}

ReadRange MemoryReader(const std::vector<uint8_t>& data) {
    return [&data](uint64_t offset, size_t size, std::vector<uint8_t>& out) {
        if (offset > data.size() || size > data.size() - offset) {
            return false;
        }
        out.assign(data.begin() + static_cast<std::ptrdiff_t>(offset),
                   data.begin() + static_cast<std::ptrdiff_t>(offset + size));
        return true;
    };
}

void TestNibbles() {
    Check(Detail::NibblesToSamples(16) == 14, "a full ADPCM frame is 14 samples");
    Check(Detail::NibblesToSamples(18) == 14, "the header nibbles hold no samples");
    Check(Detail::NibblesToSamples(19) == 15, "a partial frame counts its sample nibbles");
    Check(Detail::NibblesToSamples(32) == 28, "two frames are 28 samples");
}

void TestAdpcm() {
    // Predictor 0 with coefficient 1.0 (2048) on the previous sample: each sample adds its
    // nibble times the scale to the last one.
    int16_t coefficients[16] = {2048};
    const uint8_t frame[8] = {0x00, 0x12, 0xF0, 0, 0, 0, 0, 0};
    auto pcm = Detail::DecodeDspAdpcm(frame, sizeof frame, 4, coefficients, 0, 0);
    Check(pcm.size() == 4 && pcm[0] == 1 && pcm[1] == 3 && pcm[2] == 2 && pcm[3] == 2, "ADPCM accumulates nibbles");
    const uint8_t scaled[8] = {0x02, 0x10, 0, 0, 0, 0, 0, 0};
    pcm = Detail::DecodeDspAdpcm(scaled, sizeof scaled, 2, coefficients, 10, 0);
    Check(pcm.size() == 2 && pcm[0] == 14 && pcm[1] == 14, "ADPCM scale and starting history");
    bool threw = false;
    try {
        Detail::DecodeDspAdpcm(frame, 4, 4, coefficients, 0, 0);
    } catch (const ArchiveError&) {
        threw = true;
    }
    Check(threw, "short ADPCM data is an error");
    const uint8_t badPredictor[8] = {0x80, 0, 0, 0, 0, 0, 0, 0};
    threw = false;
    try {
        Detail::DecodeDspAdpcm(badPredictor, 8, 1, coefficients, 0, 0);
    } catch (const ArchiveError&) {
        threw = true;
    }
    Check(threw, "an ADPCM predictor above 7 is an error");
}

void TestSequenceNotes() {
    const std::vector<uint8_t> code = {
        0x88, 0x01, 0x00, 0x00, 0x14, // 0: open track 1 at 20
        0x81, 0x03,                   // 5: program 3
        0xA2, 0x89, 0x00, 0x00, 0x10, // 7: if: jump to 16, else fall through to 12
        0x2D, 0x7F, 0x00, 0xFF,       // 12: note 45, end
        0x37, 0x7F, 0x00, 0xFF,       // 16: note 55, end
        0x81, 0x07, 0x32, 0x7F, 0x00, 0xFF, // 20: program 7, note 50, end
    };
    const auto notes = Detail::SequenceNotes(code, 0);
    auto has = [&notes](uint32_t program, uint32_t key) {
        for (const auto& note : notes) {
            if (note.first == program && note.second == key) return true;
        }
        return false;
    };
    Check(notes.size() == 3, "finds exactly the three notes");
    Check(has(3, 45), "falls through a conditional jump");
    Check(has(3, 55), "follows a conditional jump with the program set before it");
    Check(has(7, 50), "follows an opened track");

    // A volume ramp: 0xA3 adds an s16 time after the volume byte.
    const std::vector<uint8_t> timed = {
        0x81, 0x02,                   // program 2
        0xA3, 0xC1, 0x5A, 0x00, 0x64, // volume 90 over 100 ticks
        0x30, 0x7F, 0x00, 0xFF,       // note 48, end
    };
    const auto timedNotes = Detail::SequenceNotes(timed, 0);
    Check(timedNotes.size() == 1 && timedNotes[0].first == 2 && timedNotes[0].second == 48,
          "skips the ramp time after a 0xA3 command");
}

void TestSyntheticArchive() {
    const std::vector<uint8_t> data = MakeArchive();
    try {
        const Archive archive = Archive::Open(MemoryReader(data));
        Check(archive.HasSound("SE_TEST_SEQ"), "finds the sequence sound by name");
        Check(!archive.HasSound("SE_MISSING"), "an unknown name is not found");
        Check(archive.SoundName(0) == "SE_TEST_SEQ" && archive.SoundName(1) == "SE_TEST_WAVE",
              "sound ids map to names");
        Check(archive.SoundName(2).empty(), "an id past the table has no name");
        const Wave wave = archive.Decode("SE_TEST_SEQ");
        Check(wave.sampleRate == 32000, "decoded the wave note 60 plays (wave 1, 32 kHz)");
        Check(wave.samples.size() == 4 && Near(wave.samples[1], 1.0f) && Near(wave.samples[2], -0.5f) &&
                  Near(wave.samples[3], 0.25f),
              "PCM16 samples are decoded and peak-normalized");
        bool threw = false;
        try {
            archive.Decode("SE_TEST_WAVE");
        } catch (const ArchiveError&) {
            threw = true;
        }
        Check(threw, "a wave sound is reported as unsupported");
        threw = false;
        try {
            archive.Decode("SE_MISSING");
        } catch (const ArchiveError&) {
            threw = true;
        }
        Check(threw, "decoding an unknown sound is an error");
    } catch (const ArchiveError& e) {
        Check(false, std::string("synthetic archive: ") + e.what());
    }

    std::vector<uint8_t> broken = data;
    broken[0] = 'X';
    bool threw = false;
    try {
        Archive::Open(MemoryReader(broken));
    } catch (const ArchiveError&) {
        threw = true;
    }
    Check(threw, "a file that is not a sound archive is rejected");
    std::vector<uint8_t> truncated(data.begin(), data.begin() + 0x80);
    threw = false;
    try {
        Archive::Open(MemoryReader(truncated));
    } catch (const ArchiveError&) {
        threw = true;
    }
    Check(threw, "a truncated archive is rejected");
}

// Optional: MKW_TEST_BRSAR=<path to the user's own revo_kart.brsar>. Skipped when unset, so
// no game data is needed to run the suite.
void TestRealArchive() {
    const char* path = std::getenv("MKW_TEST_BRSAR");
    if (path == nullptr || path[0] == '\0') {
        std::printf("  (skipping the real-archive check: MKW_TEST_BRSAR is not set)\n");
        return;
    }
    std::ifstream file(path, std::ios::binary);
    const ReadRange read = [&file](uint64_t offset, size_t size, std::vector<uint8_t>& out) {
        out.resize(size);
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset));
        file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
        return static_cast<size_t>(file.gcount()) == size;
    };
    try {
        const Archive archive = Archive::Open(read);
        const struct { const char* name; int rate; float seconds; } expected[] = {
            {"SE_VCL_DASH", 28000, 1.79f},
            {"SE_VCL_CAR_KART_LOOP", 22050, 1.01f},
            {"SE_VCL_DRIFT_HIBANA_BLUE", 11025, 0.90f},
            {"SE_VCL_COL_CONCRETE", 44100, 0.35f},
        };
        for (const auto& e : expected) {
            const Wave wave = archive.Decode(e.name);
            const float seconds = static_cast<float>(wave.samples.size()) / static_cast<float>(wave.sampleRate);
            Check(wave.sampleRate == e.rate && std::fabs(seconds - e.seconds) < 0.01f,
                  std::string("real archive: ") + e.name + " rate and length");
        }
    } catch (const ArchiveError& e) {
        Check(false, std::string("real archive: ") + e.what());
    }
}

} // namespace

int main() {
    TestNibbles();
    TestAdpcm();
    TestSequenceNotes();
    TestSyntheticArchive();
    TestRealArchive();
    if (g_failures != 0) {
        std::printf("game_sound_archive_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("game_sound_archive_tests: all passed\n");
    return 0;
}
