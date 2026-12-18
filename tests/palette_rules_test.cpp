#include "check.h"
#include "palette_rules.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace custom::logic;

void testPaletteNamesEqual()
{
    CHECK(paletteNamesEqual("#22CC88", "#22CC88"));
    CHECK(paletteNamesEqual("#22cc88", "#22CC88"));    // case-insensitive both ways
    CHECK(paletteNamesEqual("#22CC88", "#22cc88"));
    CHECK(!paletteNamesEqual("#22CC89", "#22CC88"));
    CHECK(!paletteNamesEqual("#22CC8", "#22CC88"));    // shorter
    CHECK(!paletteNamesEqual("#22CC888", "#22CC88"));  // longer
    CHECK(!paletteNamesEqual("", "#22CC88"));
    CHECK(paletteNamesEqual("", ""));
    CHECK(!paletteNamesEqual("Red", "#FF0000"));
    CHECK(!paletteNamesEqual("\xE7\xBA\xA2\xE8\x89\xB2", "#FF0000"));   // a Chinese preset name (UTF-8)
    // C-string semantics as _stricmp: an embedded NUL ends the name (kept from the old inline scan).
    CHECK(paletteNamesEqual(std::string("#22CC88\0tail", 12), "#22CC88"));
    CHECK(!paletteNamesEqual(std::string("\0#22CC88", 8), "#22CC88"));
}

void testFindSlotByName()
{
    std::vector<std::string> names = { "Red", "#112233", "Blue", "#22cc88", "", "#22CC88" };
    int calls = 0;
    auto at = [&](int32_t i, std::string& out) {
        ++calls;
        if (i < 0 || static_cast<size_t>(i) >= names.size()) return false;
        out = names[static_cast<size_t>(i)];
        return true;
    };

    CHECK(findSlotByName(6, "#112233", at) == 1);
    CHECK(findSlotByName(6, "#22CC88", at) == 3);            // first of two (case differs): the earlier slot wins
    calls = 0;
    CHECK(findSlotByName(6, "#22CC88", at) == 3 && calls == 4);   // the scan stops at the first match
    CHECK(findSlotByName(6, "#NOPE", at) == -1);

    // The count bounds the scan: a name at slot == count is not looked at.
    CHECK(findSlotByName(3, "#22CC88", at) == -1);
    CHECK(findSlotByName(4, "#22CC88", at) == 3);            // count == match + 1: found
    CHECK(findSlotByName(1, "Red", at) == 0);
    CHECK(findSlotByName(0, "Red", at) == -1);
    CHECK(findSlotByName(-1, "Red", at) == -1);
    calls = 0;
    CHECK(findSlotByName(0, "Red", at) == -1 && calls == 0);

    // An empty target never matches, not even an empty name, and nothing is read.
    calls = 0;
    CHECK(findSlotByName(6, "", at) == -1 && calls == 0);

    // A slot whose name cannot be read is skipped.
    std::map<int32_t, std::string> sparse = { { 2, "#AABBCC" } };
    auto sparseAt = [&](int32_t i, std::string& out) {
        auto it = sparse.find(i);
        if (it == sparse.end()) return false;
        out = it->second;
        return true;
    };
    CHECK(findSlotByName(10, "#AABBCC", sparseAt) == 2);
}

void testFindSlotByNameScanCap()
{
    // At most kMaxNameScanSlots slots are read, whatever the count says.
    CHECK(kMaxNameScanSlots == 4096);
    int calls = 0;
    auto matchAt = [&](int32_t target) {
        return [&calls, target](int32_t i, std::string& out) {
            ++calls;
            out = (i == target) ? "#010203" : "x";
            return true;
        };
    };
    CHECK(findSlotByName(5000, "#010203", matchAt(4094)) == 4094);
    CHECK(findSlotByName(5000, "#010203", matchAt(4095)) == 4095);    // the last slot scanned
    calls = 0;
    CHECK(findSlotByName(5000, "#010203", matchAt(4096)) == -1);       // one past the cap: not found
    CHECK(calls == 4096);
    calls = 0;
    CHECK(findSlotByName(INT32_MAX, "#010203", matchAt(-5)) == -1 && calls == 4096);
    calls = 0;
    CHECK(findSlotByName(4096, "#010203", matchAt(4095)) == 4095 && calls == 4096);
    CHECK(findSlotByName(4095, "#010203", matchAt(4095)) == -1);       // count below the slot
}

void testResolvePaletteSlot()
{
    int byArgbCalls = 0, byNameCalls = 0, reachCalls = 0;
    auto run = [&](int32_t byArgb, int32_t byName, bool reach) {
        byArgbCalls = byNameCalls = reachCalls = 0;
        return resolvePaletteSlot([&] { ++byArgbCalls; return byArgb; },
                                  [&] { ++byNameCalls; return byName; },
                                  [&] { ++reachCalls; return reach; });
    };

    // Exact colour found: the name lookup and the Settings page are not asked, and an unreachable page does not matter.
    PaletteSlotDecision d = run(5, 12, false);
    CHECK(d.action == PaletteSlotAction::ReuseByArgb && d.slotIndex == 5);
    CHECK(byArgbCalls == 1 && byNameCalls == 0 && reachCalls == 0);
    d = run(0, -1, false);                                   // slot 0 is a match (>= 0)
    CHECK(d.action == PaletteSlotAction::ReuseByArgb && d.slotIndex == 0 && byNameCalls == 0 && reachCalls == 0);

    // Not found by colour (-1, or the -2 error code): the name decides, the page is still not asked.
    d = run(-1, 128, false);
    CHECK(d.action == PaletteSlotAction::ReuseByName && d.slotIndex == 128);
    CHECK(byArgbCalls == 1 && byNameCalls == 1 && reachCalls == 0);
    d = run(-2, 0, false);
    CHECK(d.action == PaletteSlotAction::ReuseByName && d.slotIndex == 0 && reachCalls == 0);

    // Neither: append when the Settings page is reachable, else refuse.
    d = run(-1, -1, true);
    CHECK(d.action == PaletteSlotAction::Append && d.slotIndex == -1);
    CHECK(byArgbCalls == 1 && byNameCalls == 1 && reachCalls == 1);
    d = run(-2, -1, false);
    CHECK(d.action == PaletteSlotAction::RefuseSettingsUnreachable && d.slotIndex == -1 && reachCalls == 1);
    // Any negative name result is "not found", not only -1.
    d = run(-1, -2, false);
    CHECK(d.action == PaletteSlotAction::RefuseSettingsUnreachable && d.slotIndex == -1);
    CHECK(byArgbCalls == 1 && byNameCalls == 1 && reachCalls == 1);
    d = run(-2, -2, true);
    CHECK(d.action == PaletteSlotAction::Append && d.slotIndex == -1);
    CHECK(byArgbCalls == 1 && byNameCalls == 1 && reachCalls == 1);
}

void testPopupPaletteMatchesActive()
{
    int a = 0, b = 0;
    CHECK(popupPaletteMatchesActive(&a, &a));
    CHECK(!popupPaletteMatchesActive(&a, &b));           // the popup's palette is not the project's: refused
    CHECK(popupPaletteMatchesActive(nullptr, &b));       // the popup reports none: the project's is used
    CHECK(popupPaletteMatchesActive(nullptr, nullptr));
    CHECK(!popupPaletteMatchesActive(&a, nullptr));      // the project has none (the caller refuses before this)
}

} // namespace

void runPaletteRulesTests()
{
    RUN_TEST(testPaletteNamesEqual);
    RUN_TEST(testFindSlotByName);
    RUN_TEST(testFindSlotByNameScanCap);
    RUN_TEST(testResolvePaletteSlot);
    RUN_TEST(testPopupPaletteMatchesActive);
}
