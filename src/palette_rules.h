#pragma once

#include <cstdint>
#include <string>

#include "custom_logic.h"

// Palette-slot matching and the rules for Delete / Replace on a user-added slot. Standard library only (plus
// the CRT's _stricmp, as the old inline name scan): no Cubase, no Windows header, no SDK. The palette itself
// is read through callables, so a lookup asks for a read only where the old inline code did.

namespace custom::logic {

// A palette name scan reads at most this many slots (Cubase's colour sets hold far fewer).
inline constexpr int32_t kMaxNameScanSlots = 4096;

// The name comparison the scan uses: case-insensitive like _stricmp, on C strings, so an embedded NUL ends a
// name early.
bool paletteNamesEqual(const std::string& name, const std::string& target);

// First slot in [0, min(count, kMaxNameScanSlots)) whose name equals `target`, or -1. nameAt(i, out) fills the
// slot's name as UTF-8 and returns false when the slot's name cannot be read (the slot is skipped). An empty
// target never matches.
template <class NameAt>
int32_t findSlotByName(int32_t count, const std::string& target, NameAt&& nameAt)
{
    if (target.empty()) return -1;
    for (int32_t i = 0; i < count && i < kMaxNameScanSlots; ++i) {
        std::string name;
        if (!nameAt(i, name)) continue;
        if (paletteNamesEqual(name, target)) return i;
    }
    return -1;
}

// Resolves an OK apply to a palette slot. The name lookup runs only when the exact-colour lookup found nothing
// (negative), and the Settings-page reachability check only when both found nothing; with a match the page is
// not asked and counts as reachable. The three results feed decidePaletteSlotAction.
template <class IndexByArgb, class IndexByName, class SettingsReachable>
PaletteSlotDecision resolvePaletteSlot(IndexByArgb&& indexByArgb, IndexByName&& indexByName,
                                       SettingsReachable&& settingsReachable)
{
    const int32_t byArgb = indexByArgb();
    const int32_t byName = (byArgb < 0) ? indexByName() : -1;
    const bool settingsOk = (byArgb < 0 && byName < 0) ? settingsReachable() : true;
    return decidePaletteSlotAction(byArgb, byName, settingsOk);
}

// Delete / Replace act on the project's own palette. A popup that reports another palette (null = it reports
// none, accepted) is refused.
bool popupPaletteMatchesActive(const void* popupPalette, const void* activePalette);

} // namespace custom::logic
