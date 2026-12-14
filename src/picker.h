#pragma once

#include <cstdint>
#include <cubays/cubays.h>

namespace custom::picker {

struct Instance {
    void* vc = nullptr;           // Pickers::ViewController*
    void* model = nullptr;        // Pickers::HSVModel* (our ref held until rowDestroyed / CubaysModExit)
    void* view = nullptr;         // UView* created from picker content template
    bool  vcOwnedByUs = false;    // true only if view tree did not addRef vc
    bool  modelOwnedByUs = false; // true while we hold an FObject reference on model+0x08
};

// Resolves all Cubase picker symbols and RTTI vtable guards.
// Returns true iff every required symbol and vtable resolved.
bool init(const CuHost* host);

// Clears cached symbol pointers on mod exit.
void shutdown();

// Returns the resolved Pickers::ViewController primary vtable (for controller identification).
void* viewControllerVtable();

// Constructs Pickers::HSVModel + Pickers::ViewController seeded with startArgb,
// installs the no-op window placeholder at vc+0x40, and retains our refs to vc and model in out.
bool createController(uint32_t startArgb, Instance& out);

// Instantiates templateName against out.vc+0x10 via UIWizard::createView.
// On success transfers ownership of out.vc to the view tree when the tree addRef'd it
// (our model reference stays held until releaseModel). On failure releases both and clears out.
bool createView(Instance& inst, const char* templateName);

// Reads model tag 8 (now ARGB) and tags 4/5/6 (H/S/V).
bool readState(void* model, uint32_t& outTag8, int outHsv[3]);

// Writes an exact ARGB to the picker model (H/S/V for hue bar & SV square, exact R/G/B and now,
// with vc+0x40 cleared during updates to avoid integer-HSV recompute, then one model changed(1)).
bool writeExactArgb(void* vc, void* model, uint32_t argb, uint32_t& outTag8);

// Resets the picker model to a new baseline colour (updates Current Color / tag 7 "was",
// New Color / tag 8 "now", H/S/V, exact R/G/B, and H/S active flags, then one model changed(1)).
bool resetToArgb(void* vc, void* model, uint32_t argb, uint32_t& outTag8, int outHsv[3]);

// Clears the placeholder pointer at vc+0x40 (used during mod exit if a popup is still alive).
void clearWindowPlaceholder(void* vc);

// Releases an FObject reference (vslot 2).
void releaseObject(void* obj);

// Releases our held FObject reference on Pickers::HSVModel (model+0x08, vslot 2).
// If outRemaining is non-null, writes the refcount returned by release().
bool releaseModel(void* model, uint32_t* outRemaining = nullptr);

} // namespace custom::picker
