#include "check.h"
#include "picker_plan.h"

#include <cstdint>

namespace {

using namespace custom::logic;

bool writeIs(const PickerModelPlan& p, int i, int tag, int32_t value)
{
    return i >= 0 && i < p.count && p.writes[i].tag == tag && p.writes[i].value == value;
}

void testPlanPickerModelWrite()
{
    // An unused write slot is zero.
    const PickerTagWrite blank;
    CHECK(blank.tag == 0 && blank.value == 0);

    // 0xFF123456 with H / S / V given by Cubase: H, S, V, then exact R, G, B, then "now"; no "was".
    PickerModelPlan p = planPickerModelWrite(0xFF123456u, 210, 78, 34, false);
    CHECK(p.count == 7);
    CHECK(writeIs(p, 0, 4, 210) && writeIs(p, 1, 5, 78) && writeIs(p, 2, 6, 34));
    CHECK(writeIs(p, 3, 1, 0x12) && writeIs(p, 4, 2, 0x34) && writeIs(p, 5, 3, 0x56));
    CHECK(writeIs(p, 6, 8, static_cast<int32_t>(0xFF123456u)));
    CHECK(p.writes[6].value == -15584170);       // "now" is the opaque ARGB as a signed 32-bit value
    CHECK(p.hueActive && p.satActive);
    CHECK(p.writes[7].tag == 0 && p.writes[7].value == 0);      // the eighth write is only used with "was"

    // With "was" (reset to a followed colour): tag 7 sits between B and "now", with the same value.
    p = planPickerModelWrite(0xFF123456u, 210, 78, 34, true);
    CHECK(p.count == 8);
    CHECK(writeIs(p, 5, 3, 0x56) && writeIs(p, 6, 7, -15584170) && writeIs(p, 7, 8, -15584170));

    // The alpha byte is forced opaque in "was" and "now" (and ignored in R / G / B).
    p = planPickerModelWrite(0x00ABCDEFu, 1, 2, 3, true);
    CHECK(writeIs(p, 3, 1, 0xAB) && writeIs(p, 4, 2, 0xCD) && writeIs(p, 5, 3, 0xEF));
    CHECK(writeIs(p, 6, 7, static_cast<int32_t>(0xFFABCDEFu)) && writeIs(p, 7, 8, static_cast<int32_t>(0xFFABCDEFu)));
    p = planPickerModelWrite(0x80ABCDEFu, 1, 2, 3, false);
    CHECK(writeIs(p, 6, 8, static_cast<int32_t>(0xFFABCDEFu)));

    // Black and white, channel extremes.
    p = planPickerModelWrite(0xFF000000u, 0, 0, 0, false);
    CHECK(writeIs(p, 3, 1, 0) && writeIs(p, 4, 2, 0) && writeIs(p, 5, 3, 0) && writeIs(p, 6, 8, -16777216));
    p = planPickerModelWrite(0xFFFFFFFFu, 0, 0, 100, false);
    CHECK(writeIs(p, 3, 1, 255) && writeIs(p, 4, 2, 255) && writeIs(p, 5, 3, 255) && writeIs(p, 6, 8, -1));
    p = planPickerModelWrite(0xFF010080u, 0, 0, 0, false);       // single channel bits, no cross-talk
    CHECK(writeIs(p, 3, 1, 0x01) && writeIs(p, 4, 2, 0x00) && writeIs(p, 5, 3, 0x80));

    // The H / S / V values are written as given (negative or large ones too).
    p = planPickerModelWrite(0xFF123456u, -1, 361, 101, false);
    CHECK(writeIs(p, 0, 4, -1) && writeIs(p, 1, 5, 361) && writeIs(p, 2, 6, 101));

    // Active flags: hue needs saturation and value, saturation needs value.
    p = planPickerModelWrite(0xFF000000u, 0, 0, 0, false);
    CHECK(!p.hueActive && !p.satActive);
    p = planPickerModelWrite(0xFF000000u, 0, 0, 1, false);       // value only
    CHECK(!p.hueActive && p.satActive);
    p = planPickerModelWrite(0xFF000000u, 0, 1, 0, false);       // saturation only
    CHECK(!p.hueActive && !p.satActive);
    p = planPickerModelWrite(0xFF000000u, 0, 1, 1, false);
    CHECK(p.hueActive && p.satActive);
    p = planPickerModelWrite(0xFF000000u, 0, 100, 100, true);
    CHECK(p.hueActive && p.satActive);
    p = planPickerModelWrite(0xFF000000u, 0, -1, 0, false);      // negative saturation counts as non-zero
    CHECK(!p.hueActive && !p.satActive);
    p = planPickerModelWrite(0xFF000000u, 0, -1, -1, false);
    CHECK(p.hueActive && p.satActive);

    // A plan never exceeds its capacity.
    CHECK(PickerModelPlan::kMaxWrites == 8);
    p = planPickerModelWrite(0xFFFFFFFFu, 1, 1, 1, true);
    CHECK(p.count == PickerModelPlan::kMaxWrites);
}

void testViewTreeTookReference()
{
    CHECK(viewTreeTookReference(1, 2));          // the tree added a reference
    CHECK(!viewTreeTookReference(1, 1));         // at: unchanged
    CHECK(!viewTreeTookReference(2, 1));         // below
    CHECK(viewTreeTookReference(0, 1));
    CHECK(viewTreeTookReference(5, 7));
    CHECK(!viewTreeTookReference(-1, -1));       // both reads failed
    CHECK(viewTreeTookReference(-1, 0));         // a failed "before" read looks like a rise (kept from the old code)
    CHECK(!viewTreeTookReference(3, -1));        // a failed "after" read does not
    CHECK(viewTreeTookReference(INT32_MAX - 1, INT32_MAX));
    CHECK(!viewTreeTookReference(INT32_MAX, INT32_MAX));
}

} // namespace

void runPickerPlanTests()
{
    RUN_TEST(testPlanPickerModelWrite);
    RUN_TEST(testViewTreeTookReference);
}
