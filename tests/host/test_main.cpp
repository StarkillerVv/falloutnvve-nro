// Host acceptance tests for the FNV-NX save editor core (src/fnv_save.h).
//
// The fixture path is argv[1]: a real raw savegame.dat, read read-only.
// Every test works on in-memory copies; nothing is ever written back to
// the fixture, and no temp files are needed.
//
// Expected values are normative, from docs/PORT-SPEC.md section 8 and
// docs/INVENTORY.md. In particular the XP float is asserted by exact bit
// pattern: on this fixture it decodes to an implausible value because
// the XP field overlaps the numeric karma field, and byte-identical
// decode with the verified C# harness is the requirement.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "fnv_save.h"

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_failures++;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                 \
    } while (0)

#define CHECK_MSG(cond, msg)                                              \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_failures++;                                                 \
            std::printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__,      \
                        #cond, std::string(msg).c_str());                 \
        }                                                                 \
    } while (0)

namespace {

constexpr size_t kFixtureSize = 1802529;
constexpr size_t kCapsRecordOffset = 447636;
constexpr size_t kCapsQtyOffset = 447641;  // record offset + 5
constexpr uint32_t kCapsFid = 0x0000000Fu;
constexpr int32_t kCapsQty = 9999999;

std::vector<uint8_t> slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
}

uint32_t floatBits(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

bool floatEq(float a, float b) { return floatBits(a) == floatBits(b); }

// Indices at which a and b differ. Callers guarantee equal sizes; if the
// sizes differ that is itself a test failure recorded by the caller, and
// only the common prefix is compared here.
std::vector<size_t> diffOffsets(const std::vector<uint8_t>& a,
                                const std::vector<uint8_t>& b) {
    std::vector<size_t> out;
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) out.push_back(i);
    return out;
}

bool containsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.size() > haystack.size()) return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); i++) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); j++) {
            if (std::tolower((unsigned char)haystack[i + j]) !=
                std::tolower((unsigned char)needle[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

// Loads bytes into ed, recording a failed check (with the error string)
// when the load does not succeed. Returns the load result.
bool loadOk(fnv::SaveEditor& ed, const std::vector<uint8_t>& bytes) {
    std::string err;
    const bool ok = ed.load(bytes, err);
    CHECK_MSG(ok, err);
    return ok;
}

const fnv::InvItem* findItem(const fnv::SaveEditor& ed, uint32_t fid) {
    for (const fnv::InvItem& item : ed.inventory())
        if (item.fid == fid) return &item;
    return nullptr;
}

size_t findItemIndex(const fnv::SaveEditor& ed, uint32_t fid, bool& found) {
    for (size_t i = 0; i < ed.inventory().size(); i++) {
        if (ed.inventory()[i].fid == fid) {
            found = true;
            return i;
        }
    }
    found = false;
    return 0;
}

// ---------------------------------------------------------------- test 1

void testMagic(const std::vector<uint8_t>& fixture) {
    // The fixture itself starts with the raw magic.
    CHECK(fnv::hasRawMagic(fixture.data(), fixture.size()));
    // Exactly the 11 magic bytes are enough.
    CHECK(fnv::hasRawMagic(fixture.data(), 11));

    // An STFS container header is not a raw save.
    std::vector<uint8_t> stfs(128, 0);
    std::memcpy(stfs.data(), "CON ", 4);
    CHECK(!fnv::hasRawMagic(stfs.data(), stfs.size()));

    // Plain text is not a raw save.
    const char* text = "this is not a Fallout NV save file at all";
    CHECK(!fnv::hasRawMagic((const uint8_t*)text, std::strlen(text)));

    // Empty buffers, including a null pointer, are not raw saves.
    CHECK(!fnv::hasRawMagic(nullptr, 0));
    const std::vector<uint8_t> empty;
    CHECK(!fnv::hasRawMagic(empty.data(), empty.size()));

    // A truncated 5-byte prefix of the real magic is not enough.
    CHECK(!fnv::hasRawMagic(fixture.data(), 5));
}

// ------------------------------------------------------- name tables

void testNameTables() {
    for (int i = 0; i < 7; i++) {
        CHECK(fnv::kSpecialNames[i] != nullptr);
        if (fnv::kSpecialNames[i]) CHECK(fnv::kSpecialNames[i][0] != '\0');
    }
    CHECK(std::string(fnv::kSpecialNames[0]) == "Strength");
    CHECK(std::string(fnv::kSpecialNames[6]) == "Luck");
    for (int i = 0; i < 13; i++) {
        CHECK(fnv::kSkillNames[i] != nullptr);
        if (fnv::kSkillNames[i]) CHECK(fnv::kSkillNames[i][0] != '\0');
    }
    // skills[3] is Guns in the API contract, so the name table agrees.
    CHECK(std::string(fnv::kSkillNames[3]) == "Guns");
}

// ---------------------------------------------------------------- test 2

void testFixtureDecode(const std::vector<uint8_t>& fixture) {
    fnv::SaveEditor ed;
    if (!loadOk(ed, fixture)) return;

    CHECK(ed.name == "Truth MerKs");
    CHECK(ed.location == "Goodsprings Home");
    CHECK(ed.karma == "Drifter");
    CHECK(ed.playtime == "000.17.36");
    CHECK(ed.level == 1);
    for (int i = 0; i < 7; i++) CHECK(ed.special[i] == 10);
    CHECK(!ed.specialLocked());

    // The known anomaly: assert the exact bit pattern, not plausibility.
    CHECK(floatBits(ed.xp) == 0xE8007C00u);

    // A load with no edits exposes the input bytes unchanged.
    CHECK(ed.bytes() == fixture);
}

// ---------------------------------------------------------------- test 3

void testPaddingEquivalence(const std::vector<uint8_t>& fixture) {
    fnv::SaveEditor base;
    if (!loadOk(base, fixture)) return;

    std::vector<uint8_t> padded = fixture;
    const size_t paddedSize = (fixture.size() + 0xFFFu) & ~size_t(0xFFFu);
    CHECK(paddedSize == 1806336u);
    padded.resize(paddedSize, 0);

    fnv::SaveEditor ed;
    if (!loadOk(ed, padded)) return;

    CHECK(ed.name == base.name);
    CHECK(ed.location == base.location);
    CHECK(ed.karma == base.karma);
    CHECK(ed.playtime == base.playtime);
    CHECK(ed.level == base.level);
    for (int i = 0; i < 7; i++) CHECK(ed.special[i] == base.special[i]);
    CHECK(ed.specialLocked() == base.specialLocked());
    for (int i = 0; i < 13; i++) CHECK(floatEq(ed.skills[i], base.skills[i]));
    CHECK(floatEq(ed.xp, base.xp));
    CHECK(floatEq(ed.carryWeight, base.carryWeight));
    CHECK(floatEq(ed.health, base.health));
    CHECK(floatEq(ed.actionPoints, base.actionPoints));
    CHECK(floatEq(ed.damageResist, base.damageResist));
    CHECK(floatEq(ed.radResist, base.radResist));
    CHECK(floatEq(ed.karmaValue, base.karmaValue));
    CHECK(floatEq(ed.crit, base.crit));
    CHECK(floatEq(ed.speed, base.speed));
    CHECK(floatEq(ed.reload, base.reload));
    CHECK(floatEq(ed.throwDist, base.throwDist));
    CHECK(floatEq(ed.playerSize, base.playerSize));
    CHECK(floatEq(ed.h2o, base.h2o));
    CHECK(floatEq(ed.sleep, base.sleep));
    CHECK(floatEq(ed.damageTol, base.damageTol));

    CHECK(ed.inventoryOk() == base.inventoryOk());
    CHECK(ed.inventory().size() == base.inventory().size());
    const fnv::InvItem* baseCaps = findItem(base, kCapsFid);
    const fnv::InvItem* padCaps = findItem(ed, kCapsFid);
    CHECK(baseCaps != nullptr);
    CHECK(padCaps != nullptr);
    if (baseCaps && padCaps) {
        CHECK(padCaps->qty == baseCaps->qty);
        CHECK(padCaps->recordOffset == baseCaps->recordOffset);
    }
}

// ---------------------------------------------------------------- test 4

void testStatsRoundTrip(const std::vector<uint8_t>& fixture) {
    fnv::SaveEditor ed;
    if (!loadOk(ed, fixture)) return;

    const float gunsBefore = ed.skills[3];  // Guns
    ed.special[0] = 7;                      // Strength 10 -> 7
    ed.skills[3] = gunsBefore + 25.0f;
    ed.applyEdits();

    CHECK(ed.bytes().size() == fixture.size());

    // The diff is confined to the SPECIAL 7-byte region (only the
    // Strength byte actually changes value) and the Guns float's 4
    // bytes: at most 1 + 4 differing bytes, in at most two contiguous
    // runs, the longest run being the 4-byte float.
    const std::vector<size_t> diffs = diffOffsets(fixture, ed.bytes());
    CHECK(diffs.size() <= 1 + 4);
    size_t runs = 0;
    size_t longestRun = 0;
    for (size_t i = 0; i < diffs.size();) {
        size_t j = i;
        while (j + 1 < diffs.size() && diffs[j + 1] == diffs[j] + 1) j++;
        longestRun = std::max(longestRun, j - i + 1);
        runs++;
        i = j + 1;
    }
    CHECK(runs <= 2);
    CHECK(longestRun <= 4);

    // A fresh decode of the edited bytes reports exactly the edits.
    fnv::SaveEditor re;
    if (!loadOk(re, ed.bytes())) return;
    CHECK(re.special[0] == 7);
    for (int i = 1; i < 7; i++) CHECK(re.special[i] == 10);
    CHECK(floatEq(re.skills[3], gunsBefore + 25.0f));
    CHECK(re.name == "Truth MerKs");
}

// ---------------------------------------------------------------- test 5

void testInventory(const std::vector<uint8_t>& fixture) {
    fnv::SaveEditor ed;
    if (!loadOk(ed, fixture)) return;

    CHECK_MSG(ed.inventoryOk(), ed.inventoryError());
    CHECK(ed.inventory().size() == 25);

    // Exactly one caps record, with the normative offset and quantity.
    size_t capsCount = 0;
    for (const fnv::InvItem& item : ed.inventory())
        if (item.fid == kCapsFid) capsCount++;
    CHECK(capsCount == 1);

    bool found = false;
    const size_t capsIndex = findItemIndex(ed, kCapsFid, found);
    CHECK(found);
    if (!found) return;
    const fnv::InvItem& caps = ed.inventory()[capsIndex];
    CHECK(caps.qty == kCapsQty);
    CHECK(caps.recordOffset == kCapsRecordOffset);
    CHECK(!caps.hasCondition);  // the 11-byte caps record has no marker

    // The name table is an optional embed: a missing name is a warning,
    // not a failure. A present name for caps must mention caps.
    const char* capsName = fnv::itemName(kCapsFid);
    if (capsName == nullptr) {
        std::printf("NAME TABLE EMPTY: itemName(0x0000000F) returned nullptr; "
                    "item names are not embedded in this build\n");
    } else {
        CHECK(containsCaseInsensitive(capsName, "Cap"));
    }

    // Quantity edit: setItemQty, then applyEdits so the test passes
    // whether the setter writes immediately or applyEdits flushes it.
    ed.setItemQty(capsIndex, 12345);
    ed.applyEdits();

    CHECK(ed.bytes().size() == fixture.size());
    const std::vector<size_t> diffs = diffOffsets(fixture, ed.bytes());
    CHECK(!diffs.empty());
    CHECK(diffs.size() <= 4);
    for (size_t off : diffs) CHECK(off >= kCapsQtyOffset && off <= kCapsQtyOffset + 3);

    fnv::SaveEditor re;
    if (!loadOk(re, ed.bytes())) return;
    const fnv::InvItem* reCaps = findItem(re, kCapsFid);
    CHECK(reCaps != nullptr);
    if (reCaps) {
        CHECK(reCaps->qty == 12345);
        CHECK(reCaps->recordOffset == kCapsRecordOffset);
    }
    CHECK(re.inventory().size() == 25);
}

// ---------------------------------------------------------------- test 6

void testCondition(const std::vector<uint8_t>& fixture) {
    fnv::SaveEditor ed;
    if (!loadOk(ed, fixture)) return;
    CHECK_MSG(ed.inventoryOk(), ed.inventoryError());

    size_t condCount = 0;
    size_t firstCond = 0;
    bool haveCond = false;
    for (size_t i = 0; i < ed.inventory().size(); i++) {
        if (ed.inventory()[i].hasCondition) {
            if (!haveCond) {
                firstCond = i;
                haveCond = true;
            }
            condCount++;
        }
    }
    CHECK(haveCond);
    CHECK(condCount == 2);  // INVENTORY.md: 2 of the 25 records
    if (!haveCond) return;

    const size_t condOffset = ed.inventory()[firstCond].conditionOffset;
    CHECK(condOffset + 4 <= fixture.size());

    ed.setItemCondition(firstCond, 55.5f);
    ed.applyEdits();  // see test 5: harmless under either write design

    CHECK(ed.bytes().size() == fixture.size());
    const std::vector<size_t> diffs = diffOffsets(fixture, ed.bytes());
    CHECK(!diffs.empty());
    CHECK(diffs.size() <= 4);
    for (size_t off : diffs) CHECK(off >= condOffset && off < condOffset + 4);

    fnv::SaveEditor re;
    if (!loadOk(re, ed.bytes())) return;
    CHECK(re.inventory().size() == ed.inventory().size());
    if (firstCond < re.inventory().size()) {
        CHECK(re.inventory()[firstCond].hasCondition);
        CHECK(floatEq(re.inventory()[firstCond].condition, 55.5f));
    }
}

// ---------------------------------------------------------------- test 7

void expectReject(const std::vector<uint8_t>& bytes, const char* what) {
    fnv::SaveEditor ed;
    std::string err;
    const bool ok = ed.load(bytes, err);
    CHECK_MSG(!ok, what);
    CHECK_MSG(!err.empty(), what);
}

void testRejection(const std::vector<uint8_t>& fixture) {
    // Truncated fixture: the scan runs off the end and must fail.
    expectReject(std::vector<uint8_t>(fixture.begin(), fixture.begin() + 1000),
                 "truncated fixture");

    // STFS magic in place of the raw magic.
    {
        std::vector<uint8_t> stfs = fixture;
        std::memcpy(stfs.data(), "CON ", 4);
        std::memset(stfs.data() + 4, 0, 8);
        expectReject(stfs, "STFS magic");
        CHECK(!fnv::hasRawMagic(stfs.data(), stfs.size()));
    }

    // Correct magic and nothing else: the offset scan must fail cleanly.
    {
        std::vector<uint8_t> bare(2000, 0);
        std::memcpy(bare.data(), "FO3SAVEGAME", 11);
        CHECK(fnv::hasRawMagic(bare.data(), bare.size()));
        expectReject(bare, "magic only");
    }

    // Empty buffer.
    expectReject({}, "empty buffer");
}

// ---------------------------------------------------------------- test 8

void testNoWriteOnFailure(const std::vector<uint8_t>& fixture) {
    // The header docs promise that after a failed load the object is
    // unusable and callers must not call applyEdits() or rely on
    // bytes(). This test therefore never calls applyEdits() on a failed
    // editor. The one observable it does assert: the internal buffer is
    // in a sane documented state, either empty (nothing committed) or
    // exactly an input buffer (the rejected input, or the previously
    // loaded save the spec says a failed load keeps untouched), never
    // a partially edited mixture.
    const std::vector<uint8_t> truncated(fixture.begin(), fixture.begin() + 1000);

    {
        fnv::SaveEditor ed;
        std::string err;
        CHECK(!ed.load(truncated, err));
        CHECK(ed.bytes().empty() || ed.bytes() == truncated);
    }
    {
        fnv::SaveEditor ed;
        if (!loadOk(ed, fixture)) return;
        std::string err;
        CHECK(!ed.load(truncated, err));
        CHECK(ed.bytes().empty() || ed.bytes() == truncated || ed.bytes() == fixture);
    }
}

// ---------------------------------------------------------------- test 9

void testFormidSizeOverflow(const std::vector<uint8_t>& fixture) {
    // Regression test for the signed-overflow bypass found by the safety
    // audit: the FormID-size field (fixture offset 442601, the unique
    // little-endian occurrence of the table offset 1772420) is read from
    // the file and used as an offset. Values 0x7FFFFFFC..0x7FFFFFFF made
    // the 32-bit check (formidSize + 4 > H) wrap negative, passing the
    // check and reading about 2 GiB out of bounds (SEGV under ASan with
    // the pre-fix code). The fixed check compares in 64-bit and must
    // reject cleanly.
    const size_t kFormidSizeField = 442601;
    const uint32_t kBadValues[] = {0x7FFFFFFFu, 0x7FFFFFFCu, 0x7FFFFFFEu};
    for (uint32_t bad : kBadValues) {
        std::vector<uint8_t> mutated = fixture;
        std::memcpy(mutated.data() + kFormidSizeField, &bad, 4);
        fnv::SaveEditor ed;
        std::string err;
        CHECK_MSG(!ed.load(mutated, err), "overflow formidSize must be rejected");
        CHECK_MSG(!err.empty(), "rejection must carry an error message");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <fixture savegame.dat>\n", argv[0]);
        return 2;
    }

    const std::vector<uint8_t> fixture = slurp(argv[1]);
    if (fixture.size() != kFixtureSize) {
        std::printf("FAIL fixture size: got %zu bytes, expected %zu (%s); "
                    "wrong fixture file, refusing to run\n",
                    fixture.size(), kFixtureSize, argv[1]);
        return 1;
    }

    testMagic(fixture);
    testNameTables();
    testFixtureDecode(fixture);
    testPaddingEquivalence(fixture);
    testStatsRoundTrip(fixture);
    testInventory(fixture);
    testCondition(fixture);
    testRejection(fixture);
    testNoWriteOnFailure(fixture);
    testFormidSizeOverflow(fixture);

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
