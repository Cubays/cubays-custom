#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace custom::logic {

// Cubase's preset colour set holds 128 slots (indices 0..127); slots at >= 128 are user-added.
inline constexpr int32_t kPresetSlotCount = 128;

enum class EditSource {
    None,
    Picker,
    Hex,
};

enum class HexInputResult {
    Invalid,   // rejected; field text and picker stay untouched
    Unchanged, // valid hex matching the untouched start colour; stays untouched (OK acts as Cancel)
    Updated,   // valid hex accepted as the active edit source
};

// Pure state machine for two-way picker <-> hex synchronization, echo suppression,
// last-edit-source tracking, and untouched-OK = cancel semantics.
struct PickerEditState {
    EditSource lastEdit = EditSource::None;
    uint32_t   hexArgb = 0;
    uint32_t   lastModelArgb = 0;
    int        lastModelHsv[3] = { -1, -1, -1 };
    bool       ownWritePending = false;
    uint32_t   ownWriteArgb = 0;

    // Initializes the baseline from the picker model right after popup construction.
    void seed(uint32_t modelArgb, int h, int s, int v);

    // Handles committed text from the Hex field.
    // - Invalid: leaves state untouched.
    // - Unchanged: text equals the current start colour while untouched (no model write, stays untouched).
    // - Updated: sets outWriteArgb (and outNeedsModelWrite = false when model already holds that ARGB).
    HexInputResult onHexInput(std::string_view text, uint32_t& outWriteArgb, bool& outNeedsModelWrite);

    // Records the model's post-write tag 8 value so the next poll recognises our own write as an echo.
    void markOwnModelWrite(uint32_t writtenTag8);

    // Handles a polled snapshot from the picker model.
    // Returns true and writes formatted "#RRGGBB" to outHexText when the user changed the picker.
    // Returns false when nothing changed or when the change is the echo of our own hex write.
    bool onModelPolled(uint32_t modelArgb, int h, int s, int v, std::string& outHexText);

    // Resolves the ARGB to apply on OK (or Replace).
    // Returns false when untouched, or when Picker is the edit source and modelValid is false.
    bool resolveApplyColor(bool modelValid, uint32_t currentModelArgb, uint32_t& outArgb) const;
};

enum class PaletteSlotAction {
    ReuseByArgb,
    ReuseByName,
    Append,
    RefuseSettingsUnreachable,
};

struct PaletteSlotDecision {
    PaletteSlotAction action = PaletteSlotAction::RefuseSettingsUnreachable;
    int32_t           slotIndex = -1;
};

// Decides whether OK apply should reuse an existing slot (by exact ARGB, then by "#RRGGBB" name),
// append a new slot, or refuse appending when Settings' project colour-set controller is unreachable.
PaletteSlotDecision decidePaletteSlotAction(int32_t indexByArgb, int32_t indexByName,
                                            bool settingsPageReachable);

// Copies up to cap - 1 UTF-16 code units from src into dst with a trailing NUL,
// avoiding splitting a trailing UTF-16 surrogate pair. Returns code units written (excluding NUL).
size_t copyUtf16Truncated(std::u16string_view src, char16_t* dst, size_t cap);

// Checks whether a palette slot's current (argb, name) matches the expected state recorded for undo/redo.
bool slotMatchesExpected(uint32_t currentArgb, std::u16string_view currentName,
                         uint32_t expectedArgb, std::u16string_view expectedName);

// Returns true iff the Delete / Replace buttons may be enabled for the popup's current target slot.
// Only enabled for slots added after the 128 presets (>= 128, within palette bounds) when undo + remap are available.
bool canEditPaletteSlot(int32_t targetSlot, int32_t paletteCount, bool undoAndRemapReady);

// The Delete / Replace row is always present below OK / Cancel, and its buttons are enabled only when
// the white-framed swatch is a user-added slot (>= 128). Entry 1 (Colorize) never draws a white frame
// on any swatch, so entryHasWhiteFrame is false for Entry 1 and both buttons stay disabled there.
bool canEnableEditRowForEntry(bool entryHasWhiteFrame, int32_t targetSlot, int32_t paletteCount, bool undoAndRemapReady);

// Computes the remapped colour index for a track/event when palette slot `deletedSlot` is removed:
//   oldIdx == deletedSlot -> -1 (default colour)
//   oldIdx >  deletedSlot -> oldIdx - 1
//   oldIdx <  deletedSlot -> oldIdx (unchanged; negative indices stay unchanged)
int32_t remapIndexAfterDelete(int32_t oldIdx, int32_t deletedSlot);

// Computes the insertion index for Undo of a palette delete given the current palette count.
// Returns savedSlotIdx if in [0, currentPaletteCount], else -1 (append).
int32_t insertIndexForUndoDelete(int32_t savedSlotIdx, int32_t currentPaletteCount);

// Bounds checks for Redo of palette delete and Undo/Redo of in-place palette replace.
bool canRemoveSlotAt(int32_t slotIdx, int32_t currentPaletteCount);
bool canReplaceSlotAt(int32_t slotIdx, int32_t currentPaletteCount);

} // namespace custom::logic
