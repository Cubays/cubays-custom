#pragma once

#include <cstdint>

// The values written to Cubase's picker model for an exact colour, and two ownership / state rules of the picker
// glue (picker.cpp). Standard library only: no Cubase, no Windows header, no SDK. H / S / V come from Cubase's
// own rgbToHsv (integer HSV), so they are passed in.

namespace custom::logic {

struct PickerTagWrite {
    int     tag = 0;
    int32_t value = 0;
};

// One exact-colour write, in the order the picker glue performs it. Tags of the model's value container:
// 1 / 2 / 3 = R / G / B, 4 / 5 / 6 = H / S / V, 7 = "was" (Current Color), 8 = "now" (New Color).
struct PickerModelPlan {
    static constexpr int kMaxWrites = 8;
    PickerTagWrite writes[kMaxWrites]{};
    int            count = 0;
    bool           hueActive = false; // tag 4 active flag (HSVModel::init / recompute rule)
    bool           satActive = false; // tag 5 active flag
};

// H / S / V first (hue bar and SV square), then the exact R / G / B, "was" only when `updateWas`, then "now";
// "was" and "now" carry the opaque ARGB reinterpreted as a signed 32-bit value. Hue is active while saturation
// and value are non-zero, saturation while value is non-zero.
PickerModelPlan planPickerModelWrite(uint32_t argb, int h, int s, int v, bool updateWas);

// createView: the view tree took its own reference on the view controller when the reference count rose across
// the call; the creation reference is then dropped. (A failed read gives -1 on either side.)
bool viewTreeTookReference(int32_t refsBefore, int32_t refsAfter);

} // namespace custom::logic
