#include "picker_plan.h"

namespace custom::logic {

PickerModelPlan planPickerModelWrite(uint32_t argb, int h, int s, int v, bool updateWas)
{
    PickerModelPlan plan;
    const uint32_t opaque = argb | 0xFF000000u;
    auto add = [&plan](int tag, int32_t value) {
        plan.writes[plan.count].tag = tag;
        plan.writes[plan.count].value = value;
        ++plan.count;
    };
    add(4, h);
    add(5, s);
    add(6, v);
    add(1, static_cast<int32_t>((opaque >> 16) & 0xFFu));
    add(2, static_cast<int32_t>((opaque >> 8) & 0xFFu));
    add(3, static_cast<int32_t>(opaque & 0xFFu));
    if (updateWas) {
        add(7, static_cast<int32_t>(opaque));
    }
    add(8, static_cast<int32_t>(opaque));
    plan.hueActive = s != 0 && v != 0;
    plan.satActive = v != 0;
    return plan;
}

bool viewTreeTookReference(int32_t refsBefore, int32_t refsAfter)
{
    return refsAfter > refsBefore;
}

} // namespace custom::logic
