// Development aid, not in the shipped binary: a stage started with GCRT_GAME_ARGS="-f river_0" makes a test party of
// four with GBAs. FFCC_TEST_PARTY=RACE (the character table's row, 0 to 7) starts it in Single-Player Mode instead, with
// a new character in slot 0. It runs while the game reads the stage's script, and does the new-game reset that would
// follow itself.
#include "test_party.hpp"

#include "gcrt/recomp.h"
#include "gcrt/runtime.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

#include <cerrno>

#include <linux/perf_event.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

extern "C" {
__attribute__((visibility("default"), used)) std::uint32_t* gc_block_log = nullptr;
}

namespace {

// With GCRT_BLOCK_LIST=blocks.txt (frontend.cpp), FFCC_BLOCKS=FILE[,SECONDS] counts the blocks run from that second on,
// in one field of four, for gekko-recomp's tools/layout.py. Its first line has to be that of blocks.txt.
struct BlockLog {
    std::uint32_t* start = nullptr;
    std::unordered_map<std::uint64_t, std::uint64_t> steps; // from << 32 | to
    std::string path;
    std::uint64_t from = 0;

    BlockLog() {
        const char* file = std::getenv("FFCC_BLOCKS");
        if (!file) return;
        void* p = mmap(nullptr, std::size_t{1} << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) std::abort();
        gc_block_log = start = static_cast<std::uint32_t*>(p);
        const char* comma = std::strchr(file, ',');
        path = comma ? std::string(file, comma) : file;
        from = comma ? std::strtoull(comma + 1, nullptr, 10) * 60 : 0;
    }
    void field(std::uint64_t field) {
        if (!start) return;
        const std::size_t used = static_cast<std::size_t>(gc_block_log - start);
        if (field >= from && field % 4 == 0)
            for (std::size_t i = 1; i < used; ++i) ++steps[std::uint64_t{start[i - 1]} << 32 | start[i]];
        if (used > (std::size_t{8} << 20)) madvise(start, used * 4, MADV_DONTNEED);
        gc_block_log = start;
        if (field < from || field % 600) return;
        std::FILE* f = std::fopen(path.c_str(), "w");
        if (!f) return;
        for (const auto& [step, count] : steps)
            std::fprintf(f, "%x %x %llu\n", static_cast<unsigned>(step >> 32), static_cast<unsigned>(step),
                         static_cast<unsigned long long>(count));
        std::fclose(f);
        std::printf("blocks: %zu steps, %zu in the last field\n", steps.size(), used), std::fflush(stdout);
    }
} block_log;

// FFCC_PMU=1: Cortex-A35 counters of the guest thread, per thousand instructions, every five seconds. Four at a time.
void counters(std::uint64_t field) {
    static const bool on = std::getenv("FFCC_PMU") != nullptr;
    if (!on) return;
    struct Event { const char* name; std::uint32_t code; };
    static const Event sets[][4] = {
        {{"L1I miss", 0x01}, {"ITLB miss", 0x02}, {"L1D miss", 0x03}, {"DTLB miss", 0x05}},
        {{"L2 miss", 0x17}, {"L2 access", 0x16}, {"branch miss", 0x10}, {"branches", 0x12}},
        {{"stall IC empty", 0xE1}, {"stall ITLB", 0xE2}, {"stall load miss", 0xE7}, {"stall store", 0xE8}},
        {{"stall predecode", 0xE3}, {"stall interlock", 0xE4}, {"stall AGU", 0xE5}, {"stall FP", 0xE6}},
    };
    static int fds[6] = {-1, -1, -1, -1, -1, -1};
    static unsigned set = 0;
    static auto open = [](std::uint32_t type, std::uint64_t config, int group) {
        perf_event_attr a{};
        a.size = sizeof a, a.type = type, a.config = config, a.exclude_kernel = 1, a.exclude_hv = 1;
        return static_cast<int>(syscall(SYS_perf_event_open, &a, 0, -1, group, 0));
    };
    if (field % 300) return;
    if (fds[0] >= 0) {
        std::uint64_t v[6] = {};
        for (int i = 0; i < 6; ++i)
            if (fds[i] >= 0 && read(fds[i], &v[i], 8) != 8) v[i] = 0;
        std::printf("pmu: %llu cycles %.0fM, IPC %.2f", static_cast<unsigned long long>(field), v[0] / 1e6, double(v[1]) / double(v[0] ? v[0] : 1));
        for (int i = 0; i < 4; ++i) std::printf("; %s %.2f/k (%.1f%% of cycles)", sets[set][i].name, 1e3 * double(v[2 + i]) / double(v[1] ? v[1] : 1), 100.0 * double(v[2 + i]) / double(v[0] ? v[0] : 1));
        std::printf("\n"), std::fflush(stdout);
        for (int& fd : fds) if (fd >= 0) close(fd), fd = -1;
        set = (set + 1) % 4;
    }
    fds[0] = open(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES, -1);
    fds[1] = open(PERF_TYPE_RAW, 0x08, fds[0]);
    for (int i = 0; i < 4; ++i) fds[2 + i] = open(PERF_TYPE_RAW, sets[set][i].code, fds[0]);
    if (fds[0] < 0) std::printf("pmu: not available (%d)\n", errno);
}

constexpr std::uint32_t game = 0x8021DE80; // Offsets: FFCC-Decomp, include/ffcc/game.h.
constexpr std::uint32_t party_slots = game + 0x08 + 0x18;
constexpr std::uint32_t caravan = game + 0x13F0, character_table = game + 0xC5A0, bonus_table = game + 0xC7E4;
constexpr std::uint32_t script_name = game + 0xCB30, script_pending = game + 0xCB28, new_game = game + 0xCB2C;
constexpr std::uint32_t single_player = game + 0x08, character_row = 0x1D0;
constexpr std::uint32_t init_new_game = 0x80015368, init_caravan_work = 0x800A2084, add_item = 0x800A17F4, change_equipment = 0x800A19DC;

std::uint32_t call(std::uint32_t function, std::uint32_t a, std::uint32_t b = 0, std::uint32_t c = 0,
                   std::uint32_t d = 0) {
    gc_ctx copy = *gcrt::current_context();
    copy.r[1] = (copy.r[1] - 0x800) & ~31u;
    copy.r[3] = a, copy.r[4] = b, copy.r[5] = c, copy.r[6] = d;
    gc_call(&copy, function);
    return copy.r[3];
}

float read_float(std::uint32_t at) {
    const std::uint32_t bits = gcrt::read32(at);
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}
void write_float(std::uint32_t at, float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    gcrt::write32(at, bits);
}

// FFCC_TEST_FOES=N[,SECONDS]: from that second on (default 34), the N monsters nearest to the player are brought to
// them, and the player's life stays full.
void test_foes(std::uint64_t field) {
    static const char* wanted = std::getenv("FFCC_TEST_FOES");
    if (!wanted || field % 60) return;
    static const char* comma = std::strchr(wanted, ',');
    static const std::uint64_t from = comma ? std::strtoull(comma + 1, nullptr, 10) * 60 : 34 * 60;
    if (field < from) return;
    constexpr std::uint32_t flat = 0x80298F20, first = 0x8006C1B4, next = 0x8006C110, party_object = 0x80014168;
    constexpr std::uint32_t position = 0x15C, work = 0x58, life = 0x1C;
    const std::uint32_t player = call(party_object, game, 0);
    if (!player) return;
    static unsigned full = 0;
    const std::uint32_t own = gcrt::read32(player + work);
    if (!full) full = gcrt::read32(own + life) >> 16;
    gcrt::write32(own + life, (full << 16) | (gcrt::read32(own + life) & 0xffff));
    const float x = read_float(player + position), y = read_float(player + position + 4), z = read_float(player + position + 8);
    struct Foe { std::uint32_t object; float distance; } foes[64];
    unsigned count = 0;
    for (std::uint32_t o = call(first, flat); o && count < 64; o = call(next, flat, o)) {
        const float dx = read_float(o + position) - x, dz = read_float(o + position + 8) - z;
        foes[count++] = {o, std::sqrt(dx * dx + dz * dz)};
    }
    std::sort(foes, foes + count, [](const Foe& a, const Foe& b) { return a.distance < b.distance; });
    std::printf("test foes: %llu player %.0f %.0f %.0f, %u monsters:", static_cast<unsigned long long>(field), x, y, z, count);
    for (unsigned i = 0; i < count && i < 8; ++i)
        std::printf(" %08x %.0f hp %u", foes[i].object, foes[i].distance, gcrt::read32(gcrt::read32(foes[i].object + work) + life) >> 16);
    std::printf("\n"), std::fflush(stdout);
    for (unsigned i = 0; i < count && i < static_cast<unsigned>(std::atoi(wanted)); ++i) {
        if (foes[i].distance < 120) continue;
        const float angle = 0.8f * static_cast<float>(i);
        write_float(foes[i].object + position, x + 40 * std::sin(angle));
        write_float(foes[i].object + position + 4, y + 5);
        write_float(foes[i].object + position + 8, z - 40 * std::cos(angle));
    }
}

} // namespace

// Between frames: a retrace may come while the game changes its lists of objects.
static std::uint64_t last_field = 0;
void test_frame() {
    static std::uint64_t seen = 0;
    for (seen = std::max(seen, last_field > 8 ? last_field - 8 : 0); seen < last_field;) test_foes(++seen);
}

void test_party(std::uint64_t field) {
    block_log.field(field);
    counters(field);
    last_field = field;
    static const char* race = std::getenv("FFCC_TEST_PARTY");
    static bool done = false;
    if (!race || done || gcrt::read32(script_pending) || !gcrt::read32(new_game) || !gcrt::read32(character_table) || !gcrt::read32(bonus_table))
        return;
    char name[32] = {};
    for (unsigned i = 0; i < sizeof name - 1; ++i) name[i] = static_cast<char>(gcrt::read8(script_name + i));
    if (!name[0] || !std::strcmp(name, "ffcc_0")) return;
    done = true;
    call(init_new_game, game);
    gcrt::write32(new_game, 0);
    gcrt::write8(single_player, 1);
    const std::uint32_t row = static_cast<std::uint32_t>(std::atoi(race));
    call(init_caravan_work, caravan, row, gcrt::read32(character_table) + row * character_row, 0);
    const std::uint32_t scratch = (gcrt::current_context()->r[1] - 0x100) & ~31u;
    for (const std::uint32_t item : {1u}) {
        const std::uint32_t added = call(add_item, caravan, item, scratch);
        std::printf("test party: item %u added %u at %d\n", item, added, static_cast<int>(gcrt::read32(scratch)));
        call(change_equipment, caravan, 0, gcrt::read32(scratch));
    }
    gcrt::write32(party_slots, 0);
    std::printf("test party: row %u in stage %s, hp %u\n", row, name, gcrt::read32(caravan + 0x18) >> 16);
    std::fflush(stdout);
}
