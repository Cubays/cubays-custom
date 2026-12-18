#pragma once

#include <cstddef>
#include <cstdint>

#include "custom_logic.h"

// Decisions about the colour popup itself: which popup kind is open and what each kind allows, what the
// Hex field, the OK / Cancel / Delete / Replace buttons and a swatch press do, how a followed colour-index
// change is filtered, and which features the resolved Cubase symbols switch on. Standard library only: no
// Cubase, no Windows header, no SDK. Cubase reads are passed in as values or as lazy callables, so a rule
// asks for a read only where the old inline code did.

namespace custom::logic {

// ---------------------------------------------------------------- Popup kinds
// Supported ColorSelectorPopupPanel controller classes (PLEColorMenuController and unknown are declined).
enum class EntryKind {
    None   = 0,
    Apply  = 1, // ApplyColorFromColorSetPopupController (Project > Colorize, toolbar colour button)
    Track  = 2, // MTrackEventColorController (track header / Channel Settings / Inspector / MixConsole)
    Event  = 3, // MEventColorController (Color tool modifier-click on an event)
    Select = 4, // SelectColorFromColorSetPopupController (Add Track dialog & helper callers)
};

// Maps a controller's primary vtable pointer to its popup kind. A null vtable, or one that is none of the four
// given (a null one never matches: its symbol did not resolve), is None: the popup is declined.
EntryKind classifyEntryByVtable(const void* vtable, const void* applyVt, const void* trackVt,
                                const void* eventVt, const void* selectVt);

// Live colour preview runs on Colorize, track and event popups (not on Add Track).
bool entrySupportsLivePreview(EntryKind entry);

// Entries 2-4 draw Cubase's white frame on the current slot's swatch; Entry 1 (Colorize) never does.
bool entryHasWhiteFrame(EntryKind entry);

// State of the Delete / Replace row when a popup is registered: native buttons start active, and the target
// slot is only tracked where a white frame shows one.
EditRowState initialEditRowState(EntryKind entry, int32_t targetSlot);

// One observation of a popup's current slot and palette count. Remembers a readable count in lastPaletteCount;
// an unreadable count (negative) is treated as an empty palette, so Delete / Replace switch off. Returns true
// iff the row's enabled state changed (see updateEditRowState).
bool syncEditRowObservation(EditRowState& row, int32_t& lastPaletteCount, int32_t observedSlot,
                            int32_t paletteCount, bool undoAndRemapReady);

// ---------------------------------------------------------------- Hex field and buttons
// What a committed Hex field text does, given how onHexInput judged it. `enterDown`: Enter is held (it
// committed the text); `pressOnSwatchOrDefault`: the commit is the focus loss caused by a swatch / Default press.
enum class HexCommitAction {
    Ignore,         // invalid text, or an unchanged start colour without Enter: nothing to do
    CloseUntouched, // Enter on the unchanged start colour: restore any preview and close, apply nothing
    ApplyAndClose,  // Enter on a valid colour: restore the preview, apply the colour, close
    HoldNoPreview,  // valid colour committed by a swatch / Default press: no preview starts under that press
    UpdatePreview,  // valid colour: start or update the live preview
};
HexCommitAction decideHexCommit(HexInputResult result, bool enterDown, bool pressOnSwatchOrDefault);

// Value tags of the row controller (OK / Cancel / Delete / Replace buttons and the Hex text).
enum RowTag {
    kTagHex     = 1,
    kTagOk      = 2,
    kTagCancel  = 3,
    kTagDelete  = 4,
    kTagReplace = 5,
};

enum class RowButton {
    Ok,
    Cancel,
    Delete,
    Replace,
};

// Any tag other than OK / Delete / Replace acts as Cancel (the Hex tag is handled before this).
RowButton rowButtonOfTag(int tag);

enum class RowButtonOutcome {
    KeepOpen,   // nothing happens and the popup stays open (Delete / Replace pressed while disabled)
    CloseOnly,  // the popup closes without changing anything (Cancel, Replace without an edit)
    ActAndClose // the button's action runs, then the popup closes (OK, Replace with an edit, Delete)
};

// `editRowEnabled`: the Delete / Replace row after it was refreshed from the popup; `hasEdit`: the picker or Hex
// holds an edit to apply (PickerEditState::resolveApplyColor).
RowButtonOutcome rowButtonOutcome(RowButton button, bool editRowEnabled, bool hasEdit);

// ---------------------------------------------------------------- Swatch / Default press
enum class PopupHitKind {
    None = 0,
    ColorCell = 1,
    UseDefault = 2,
};

struct PopupHitResult {
    PopupHitKind kind = PopupHitKind::None;
    int32_t      slot = -1;
};

struct PopupPressDecision {
    bool    disarmRestoreEcho = false;     // a swatch / Default press: Cubase's colour change is never an echo of a restore
    bool    restoreForSwatch = false;      // restore the preview before Cubase applies the pressed swatch
    int32_t swatchSlot = -1;               // the pressed swatch's slot, -1 when none
    bool    defaultPressed = false;        // Default is pressed; its release restores the preview before Cubase applies it
    bool    pressOnSwatchOrDefault = false;
};
PopupPressDecision decidePopupPress(const PopupHitResult& hit);

// After a swatch press: Binding::IntValue::setInt suppresses changed(1) for the swatch that is already current,
// so the colour-index watcher never fires. True when the picker and Delete / Replace row must be followed by hand:
// no watcher, or the index did not change across Cubase's handling of the press.
bool swatchPressNeedsManualFollow(bool hasWatchedIndex, int32_t indexBefore, int32_t indexAfter);

// ---------------------------------------------------------------- Applying a slot
enum class ApplyPath {
    None,               // declined popup: nothing to apply
    ApplyIndex,         // Entry 1: Cubase's ApplyColorPopup::applyIndex
    SetIndexRaisingMax, // Entries 2-3: raise the index max when needed, then set the index
    SetIndex,           // Entry 4: set the index (its max already equals the palette count)
};
ApplyPath applyPathOfEntry(EntryKind entry);

// Entries 2-3 clamp a slot above the index max: raise it first for a slot appended in this popup or above max.
bool shouldRaiseIndexMax(bool wasAppended, int32_t slotIndex, int32_t currentMax);

// The raised max: the last palette slot, or the slot itself when the palette count is not above it.
int32_t raisedIndexMax(int32_t slotIndex, int32_t paletteCount);

// Entry 1's cached tag-1 max is the palette count at open: raise it to count - 1 before watching, so clicking
// slots appended later is not clamped. True when the palette is non-empty and its last slot exceeds the max.
bool shouldRaiseMaxOnOpen(int32_t paletteCount, int32_t currentMax);

// Add Track keeps its own colour index outside the project: after a delete it is reset to Default.
bool deleteResetsEntryIndex(EntryKind entry);

// ---------------------------------------------------------------- Followed colour-index change
struct ColorIndexUpdate {
    bool     follow = false; // the picker, Hex field and Delete / Replace row follow the new colour
    int32_t  index = 0;      // the observed slot (valid when follow)
    uint32_t argb = 0;       // the colour that slot or Default shows (valid when follow)
};

// A deferred colorIndex change of an open popup. It is ignored (no follow) while a live preview runs (Cubase
// syncs 'Colr' -> colorIndex), as the one-shot echo of raising Entry 1's max, and as the echo of a preview
// restore. readIndex() reads the observed slot, resolveColor(index) the colour it shows; each runs only when the
// rules before it did not already ignore the change, in that order.
template <class ReadIndex, class ResolveColor>
ColorIndexUpdate decideColorIndexUpdate(bool previewActive, bool& suppressMaxEcho, int32_t maxEchoVal,
                                        RestoreEchoGuard& restoreEcho, ReadIndex&& readIndex,
                                        ResolveColor&& resolveColor)
{
    ColorIndexUpdate update;
    if (previewActive) return update;
    const int32_t idx = readIndex();
    if (shouldIgnoreDeferredMaxEcho(suppressMaxEcho, maxEchoVal, idx)) return update;
    const uint32_t argb = resolveColor(idx);
    if (restoreEcho.consume(idx, argb)) return update;
    update.follow = true;
    update.index = idx;
    update.argb = argb;
    return update;
}

// ---------------------------------------------------------------- Feature gates
// Everything Delete / Replace needs: the Edit History API, the palette edit symbols, the Settings page refresh.
struct EditSlotPrereqs {
    bool undoPush = false;
    bool undoGroupBegin = false;
    bool undoGroupEnd = false;
    bool undoGroupAbort = false;
    bool undoInProgress = false;
    bool removeAt = false;
    bool setColor = false;
    bool setName = false;
    bool traversalCtor = false;
    bool preparerCtor = false;
    bool preparerDtor = false;
    bool preparerCommit = false;
    bool colorSetPageRefresh = false;
};
bool editSlotReady(const EditSlotPrereqs& p);

// Everything the live preview needs; one missing symbol switches the whole preview off.
struct PreviewPrereqs {
    bool colorCmdCreate = false;
    bool vtMColorCommand = false;
    bool vtMMacroCommand = false;
    bool setDirectColor = false;
    bool getDirectColor = false;
    bool cmdExecute = false;
    bool markListDirty = false;
    bool updateColorSpec = false;
    bool viewGetBounds = false;  // restore before swatch / Default clicks needs the hit-test symbols
    bool vtCmdColorCell = false;
    bool vtValColorCell = false;
};
bool previewReady(const PreviewPrereqs& p);

// Custom runs on Cubase 16.0.5 only: the host version must start with "16.0.5." (the build number follows).
bool isSupportedCubaseVersion(const char* hostVersion);

} // namespace custom::logic
