#include "popup_rules.h"

#include <cstring>

namespace custom::logic {

EntryKind classifyEntryByVtable(const void* vtable, const void* applyVt, const void* trackVt,
                                const void* eventVt, const void* selectVt)
{
    if (!vtable) return EntryKind::None;
    if (vtable == applyVt) return EntryKind::Apply;
    if (vtable == trackVt) return EntryKind::Track;
    if (vtable == eventVt) return EntryKind::Event;
    if (vtable == selectVt) return EntryKind::Select;
    return EntryKind::None;
}

bool entrySupportsLivePreview(EntryKind entry)
{
    return entry == EntryKind::Apply || entry == EntryKind::Track || entry == EntryKind::Event;
}

bool entryHasWhiteFrame(EntryKind entry)
{
    return entry != EntryKind::Apply;
}

EditRowState initialEditRowState(EntryKind entry, int32_t targetSlot)
{
    EditRowState row;
    row.entryHasWhiteFrame = entryHasWhiteFrame(entry);
    row.targetSlot = row.entryHasWhiteFrame ? targetSlot : -1;
    row.enabled = true;
    return row;
}

bool syncEditRowObservation(EditRowState& row, int32_t& lastPaletteCount, int32_t observedSlot,
                            int32_t paletteCount, bool undoAndRemapReady)
{
    if (paletteCount >= 0) lastPaletteCount = paletteCount;
    return updateEditRowState(row, observedSlot, paletteCount >= 0 ? paletteCount : 0, undoAndRemapReady);
}

HexCommitAction decideHexCommit(HexInputResult result, bool enterDown, bool pressOnSwatchOrDefault)
{
    if (result == HexInputResult::Invalid) return HexCommitAction::Ignore;
    if (result == HexInputResult::Unchanged) {
        return enterDown ? HexCommitAction::CloseUntouched : HexCommitAction::Ignore;
    }
    if (enterDown) return HexCommitAction::ApplyAndClose;
    if (pressOnSwatchOrDefault) return HexCommitAction::HoldNoPreview;
    return HexCommitAction::UpdatePreview;
}

RowButton rowButtonOfTag(int tag)
{
    if (tag == kTagOk) return RowButton::Ok;
    if (tag == kTagReplace) return RowButton::Replace;
    if (tag == kTagDelete) return RowButton::Delete;
    return RowButton::Cancel;
}

RowButtonOutcome rowButtonOutcome(RowButton button, bool editRowEnabled, bool hasEdit)
{
    switch (button) {
    case RowButton::Ok:
        return RowButtonOutcome::ActAndClose;
    case RowButton::Replace:
        if (!editRowEnabled) return RowButtonOutcome::KeepOpen;
        return hasEdit ? RowButtonOutcome::ActAndClose : RowButtonOutcome::CloseOnly;
    case RowButton::Delete:
        return editRowEnabled ? RowButtonOutcome::ActAndClose : RowButtonOutcome::KeepOpen;
    case RowButton::Cancel:
        break;
    }
    return RowButtonOutcome::CloseOnly;
}

PopupPressDecision decidePopupPress(const PopupHitResult& hit)
{
    PopupPressDecision d;
    d.disarmRestoreEcho = hit.kind == PopupHitKind::ColorCell || hit.kind == PopupHitKind::UseDefault;
    if (hit.kind == PopupHitKind::ColorCell && hit.slot >= 0) {
        d.restoreForSwatch = true;
        d.swatchSlot = hit.slot;
    } else if (hit.kind == PopupHitKind::UseDefault) {
        d.defaultPressed = true;
    }
    d.pressOnSwatchOrDefault = d.swatchSlot >= 0 || d.defaultPressed;
    return d;
}

bool swatchPressNeedsManualFollow(bool hasWatchedIndex, int32_t indexBefore, int32_t indexAfter)
{
    return !hasWatchedIndex || indexAfter == indexBefore;
}

ApplyPath applyPathOfEntry(EntryKind entry)
{
    switch (entry) {
    case EntryKind::Apply:
        return ApplyPath::ApplyIndex;
    case EntryKind::Track:
    case EntryKind::Event:
        return ApplyPath::SetIndexRaisingMax;
    case EntryKind::Select:
        return ApplyPath::SetIndex;
    case EntryKind::None:
        break;
    }
    return ApplyPath::None;
}

bool shouldRaiseIndexMax(bool wasAppended, int32_t slotIndex, int32_t currentMax)
{
    return wasAppended || slotIndex > currentMax;
}

int32_t raisedIndexMax(int32_t slotIndex, int32_t paletteCount)
{
    return (paletteCount > slotIndex) ? (paletteCount - 1) : slotIndex;
}

bool shouldRaiseMaxOnOpen(int32_t paletteCount, int32_t currentMax)
{
    return paletteCount > 0 && paletteCount - 1 > currentMax;
}

bool deleteResetsEntryIndex(EntryKind entry)
{
    return entry == EntryKind::Select;
}

bool editSlotReady(const EditSlotPrereqs& p)
{
    return p.undoPush && p.undoGroupBegin && p.undoGroupEnd && p.undoGroupAbort && p.undoInProgress &&
           p.removeAt && p.setColor && p.setName && p.traversalCtor && p.preparerCtor && p.preparerDtor &&
           p.preparerCommit && p.colorSetPageRefresh;
}

bool previewReady(const PreviewPrereqs& p)
{
    return p.colorCmdCreate && p.vtMColorCommand && p.vtMMacroCommand && p.setDirectColor && p.getDirectColor &&
           p.cmdExecute && p.markListDirty && p.updateColorSpec && p.viewGetBounds && p.vtCmdColorCell &&
           p.vtValColorCell;
}

bool isSupportedCubaseVersion(const char* hostVersion)
{
    return hostVersion && std::strncmp(hostVersion, "16.0.5.", 7) == 0;
}

} // namespace custom::logic
