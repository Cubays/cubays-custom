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

    // Resets the baseline to a newly followed swatch or Default colour while the popup stays open:
    // clears any prior Picker/Hex edit state so untouched OK / Replace acts as Cancel until edited again.
    void resetFromSwatch(uint32_t modelArgb, int h, int s, int v);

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

// Live state of the Delete / Replace row while a colour popup remains open.
struct EditRowState {
    bool    entryHasWhiteFrame = false;
    int32_t targetSlot = -1;
    bool    enabled = false;
};

// Recomputes targetSlot and enabled from a newly observed white-framed slot index and palette count.
// Returns true iff `state.enabled` changed (so callers know when to toggle the native buttons).
// When `entryHasWhiteFrame` is false (Entry 1), targetSlot always stays -1 and enabled stays false.
bool updateEditRowState(EditRowState& state, int32_t observedSlot, int32_t paletteCount, bool undoAndRemapReady);

// Consumes the one-shot deferred changed(1) echo produced when raising Entry 1's cached tag-1 max on open.
// Returns true iff this notification is the expected echo and should be ignored.
bool shouldIgnoreDeferredMaxEcho(bool& suppressOnce, int32_t expectedVal, int32_t observedVal);

// Tracks the last observed palette count for an open popup so Delete / Replace can refresh when the
// palette count changes while colorIndex does not (e.g. Undo while the popup stays open).
// Returns true iff a valid count differs from a previously recorded valid count.
bool paletteCountChanged(int32_t& lastCount, int32_t currentCount);

// Decides whether a deferred kChanged (message 1) on Cubase's useDefault Binding::Value represents
// a real Default click. PushSwitch::handleMouseRelease sets 1 then 0 synchronously before idle
// delivery, so observedVal is 0 when the update arrives; active-flag flips come from IValue::setActive
// (e.g. Entry 1 selection changes) and are ignored.
bool shouldTriggerUseDefaultReset(bool& wasActive, bool isActiveNow, int32_t observedVal);

struct DipRect {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};

// Intersects two DIP rectangles; returns an empty rect (right <= left || bottom <= top) if disjoint.
DipRect intersectRect(const DipRect& a, const DipRect& b);

// Returns true iff (x, y) lies inside the half-open rect [left, right) x [top, bottom).
bool rectContains(const DipRect& r, int32_t x, int32_t y);

// Converts Win32 client pixel coordinates into UWindow DIP coordinates using client and UView sizes.
// Returns false if any dimension is non-positive.
bool clientPxToDip(int32_t pxX, int32_t pxY, int32_t clientW, int32_t clientH,
                   int32_t winDipW, int32_t winDipH, int32_t& outDipX, int32_t& outDipY);

// Computes a UI::View node's clipped viewport rectangle and child coordinate origin in window DIPs,
// matching UView::localToWindow (0x35CEB20: adds frame[0..1] + bounds[0..1] per level).
// Works identically for nodes with or without an owning UView, including scrolled containers whose
// bounds[0..1] carry a negative scroll offset.
DipRect computeNodeViewport(int32_t parentOrigX, int32_t parentOrigY,
                            const int32_t frame[4], const int32_t bounds[4],
                            const DipRect& parentClip,
                            int32_t& outChildOrigX, int32_t& outChildOrigY);

// Live colour preview state machine (direct per-target 'Colr' ARGB without Edit History).
enum class PreviewAction {
    None,          // no preview work needed
    Begin,         // capture target commands, switch leaves to 'Colr', execute without UndoManager, full notify
    TickFull,      // write 'Colr' + track controllers + list notifies (immediate arrange + header repaint)
    TickFastOnly,  // write 'Colr' + track controllers only; defer expensive list notifies on many targets
    FlushDeferred, // run deferred list notifies once drag pauses or throttle window elapses
    Restore,       // undo captured commands in reverse order, restore colorIndex, notify track controllers
};

struct PreviewPolicy {
    size_t   manyTargetThreshold = 4;   // >= 4 targets throttles expensive MListNode notifies during drag
    uint64_t listNotifyIntervalMs = 90; // ~11 Hz arrange repaint while header bands stay at ~30 Hz
};

struct PreviewState {
    bool     active = false;
    bool     listNotifyPending = false;
    uint32_t currentArgb = 0;
    size_t   targetCount = 0;
    uint64_t lastListNotifyMs = 0;
    uint64_t totalTicks = 0;
    uint64_t fullNotifyTicks = 0;
    uint64_t fastOnlyTicks = 0;

    static bool supportsEntry(bool entrySupportsPreview, bool previewSymsReady);

    // Processes a colour edit (picker drag or valid Hex input).
    // Returns Begin on first edit, TickFull / TickFastOnly on subsequent changes, or None if
    // unsupported / unchanged ARGB.
    PreviewAction onColorEdited(bool entrySupportsPreview, bool previewSymsReady,
                                uint32_t argb, uint64_t nowMs,
                                const PreviewPolicy& policy = {});

    // Finalizes Begin after Cubase commands were constructed and executed (or aborted with 0 targets).
    void onBeginResult(bool succeeded, size_t leafCount, uint32_t argb, uint64_t nowMs);

    // Called on poll ticks where the picker colour did not change: flushes pending list notifies so
    // arrange parts always settle on the exact final dragged colour.
    PreviewAction onIdlePoll(uint64_t nowMs, const PreviewPolicy& policy = {});

    // Records that deferred list notifies just ran.
    void markListNotified(uint64_t nowMs);

    // Ends active preview (Cancel, Esc, click outside, OK before apply, Delete/Replace before edit,
    // swatch/Default click before Cubase handles it, selection change, mod error, hot reload / unload).
    // Returns Restore once if active and clears state; subsequent calls return None (idempotent).
    PreviewAction requestRestore();

    // True while preview is active so colorIndex IDependent notifications caused by Cubase syncing
    // 'Colr' -> colorIndex (-1) or notifyColorChanged do not reset the picker or disable Delete/Replace.
    bool shouldIgnoreColorIndexDep() const;
};

// Input retrieved on the UI thread while a preview-capable popup is open (WH_GETMESSAGE hook).
enum class PreviewInputKind {
    Other,      // not a key or button press: never ends the preview
    KeyDown,    // WM_KEYDOWN / WM_SYSKEYDOWN
    ButtonDown, // client or non-client mouse button press
};

// Classifies a Win32 message number (custom.cpp checks these numbers against <windows.h>).
constexpr PreviewInputKind previewInputKindOfMessage(uint32_t msg)
{
    switch (msg) {
    case 0x0100: case 0x0104:                               // WM_KEYDOWN, WM_SYSKEYDOWN
        return PreviewInputKind::KeyDown;
    case 0x0201: case 0x0203: case 0x0204: case 0x0206:     // WM_L/RBUTTONDOWN, WM_L/RBUTTONDBLCLK
    case 0x0207: case 0x0209: case 0x020B: case 0x020D:     // WM_M/XBUTTONDOWN, WM_M/XBUTTONDBLCLK
    case 0x00A1: case 0x00A3: case 0x00A4: case 0x00A6:     // WM_NCL/NCRBUTTONDOWN, ...DBLCLK
    case 0x00A7: case 0x00A9: case 0x00AB: case 0x00AD:     // WM_NCM/NCXBUTTONDOWN, ...DBLCLK
        return PreviewInputKind::ButtonDown;
    default:
        return PreviewInputKind::Other;
    }
}

// Shift / Ctrl / Alt / Win virtual keys (generic and left/right), pressed on their own.
constexpr bool isModifierVirtualKey(uint32_t vk)
{
    return vk == 0x10 || vk == 0x11 || vk == 0x12 ||   // VK_SHIFT, VK_CONTROL, VK_MENU
           (vk >= 0xA0 && vk <= 0xA5) ||               // VK_LSHIFT .. VK_RMENU
           vk == 0x5B || vk == 0x5C;                   // VK_LWIN, VK_RWIN
}

// Decides whether this input must restore the preview before Cubase handles it, so a key command
// (Ctrl+S, Ctrl+Z, ...) or a click elsewhere (menu bar, arrange) never acts on preview colours.
//   popupKnown:        the preview popup's native window is known
//   targetInPopup:     the message targets that window or a window inside it (child or owned)
//   targetIsChild:     the message targets a window inside it, not the popup itself (e.g. a text edit field)
//   isModifierKey:     Shift / Ctrl / Alt / Win pressed on its own
//   ctrlOrAltDown:     Ctrl or Alt is held (or the message is WM_SYSKEYDOWN)
// Plain typing into a text field of the popup keeps the preview; any other key press does not.
// A button press inside the popup keeps it; one outside (or with the popup unknown) ends it only
// when the popup is known, so picker drags never end their own preview.
bool previewInputEndsPreview(PreviewInputKind kind, bool popupKnown, bool targetInPopup,
                             bool targetIsChild, bool isModifierKey, bool ctrlOrAltDown);

// Live-preview invariant: a preview shows only while the popup is where the user works. `engaged` is
// set when the popup window becomes known (it opens under the user's action) and by every key / button
// press inside it; it is cleared by any input that ends previews (click outside, key command) and by the
// popup or Cubase losing activation. While it is clear, no value change (picker poll, Hex / H / S / V
// commit on focus loss) starts or updates a preview, and a showing preview is restored.
struct PreviewEngagement {
    bool engaged = false;

    void onPopupShown() { engaged = true; }
    void onInput(PreviewInputKind kind, bool targetInPopup, bool isModifierKey, bool endsPreview);
    void onDeactivated() { engaged = false; }
    // cubaseForeground: the foreground window belongs to Cubase.
    bool allowsPreview(bool cubaseForeground) const { return engaged && cubaseForeground; }
};

// Filters the deferred colorIndex change notifications that a preview restore itself produces (Entry 2/3:
// the silent colorIndex restore plus the track-controller notify), so a restore that leaves the popup open
// does not reset the picker, Hex field and edit state to the target's colour.
// arm(): after a restore that put back `value` with the target showing `argb`. consume(): true when this
// notification shows exactly that state again (an echo, ignored). Anything else (a swatch, Default, Undo
// applied by Cubase) disarms the guard and is handled normally. No time window: the guard also disarms on
// the next preview begin and on a swatch / Default press in the popup.
struct RestoreEchoGuard {
    bool     armed = false;
    int32_t  value = 0;
    uint32_t argb = 0;

    void arm(int32_t restoredValue, uint32_t restoredArgb);
    void disarm() { armed = false; }
    bool consume(int32_t observedValue, uint32_t observedArgb);
};

// Parses a space-separated byte pattern ("48 8B ? 05", '?' = any byte) into bytes + mask (mask 0 = any).
// Returns the byte count (at most `cap`), 0 when the pattern is empty or a byte is not two hex digits.
size_t parseBytePattern(const char* pattern, uint8_t* bytes, uint8_t* mask, size_t cap);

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
