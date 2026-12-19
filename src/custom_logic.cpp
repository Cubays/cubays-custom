#include "custom_logic.h"

#include "hex.h"

#include <algorithm>
#include <cstring>

namespace custom::logic {

void PickerEditState::seed(uint32_t modelArgb, int h, int s, int v)
{
    lastEdit = EditSource::None;
    hexArgb = 0;
    lastModelArgb = modelArgb;
    lastModelHsv[0] = h;
    lastModelHsv[1] = s;
    lastModelHsv[2] = v;
    ownWritePending = false;
    ownWriteArgb = 0;
}

void PickerEditState::resetFromSwatch(uint32_t modelArgb, int h, int s, int v)
{
    seed(modelArgb, h, s, v);
}

HexInputResult PickerEditState::onHexInput(std::string_view text, uint32_t& outWriteArgb, bool& outNeedsModelWrite)
{
    outNeedsModelWrite = false;
    uint32_t argb = 0;
    if (!hex::parseArgb(text, argb)) return HexInputResult::Invalid;

    const uint32_t curOpaque = lastModelArgb | 0xFF000000u;
    if (lastEdit == EditSource::None && argb == curOpaque) {
        return HexInputResult::Unchanged;
    }

    lastEdit = EditSource::Hex;
    hexArgb = argb;
    outWriteArgb = argb;
    if (argb != curOpaque) {
        outNeedsModelWrite = true;
        ownWritePending = true;
        ownWriteArgb = argb;
    } else {
        ownWritePending = false;
    }
    return HexInputResult::Updated;
}

void PickerEditState::markOwnModelWrite(uint32_t writtenTag8)
{
    ownWriteArgb = writtenTag8;
    ownWritePending = true;
}

bool PickerEditState::onModelPolled(uint32_t modelArgb, int h, int s, int v, std::string& outHexText)
{
    const bool hsvChanged = (h != lastModelHsv[0] || s != lastModelHsv[1] || v != lastModelHsv[2]);
    if (modelArgb == lastModelArgb && !hsvChanged) return false;

    const bool isEcho = ownWritePending && modelArgb == ownWriteArgb;
    lastModelArgb = modelArgb;
    lastModelHsv[0] = h;
    lastModelHsv[1] = s;
    lastModelHsv[2] = v;
    ownWritePending = false;

    if (isEcho) return false;

    lastEdit = EditSource::Picker;
    outHexText = hex::formatRgb(modelArgb);
    return true;
}

bool PickerEditState::resolveApplyColor(bool modelValid, uint32_t currentModelArgb, uint32_t& outArgb) const
{
    switch (lastEdit) {
    case EditSource::None:
        return false;
    case EditSource::Hex:
        outArgb = hexArgb | 0xFF000000u;
        return true;
    case EditSource::Picker:
        if (!modelValid) return false;
        outArgb = currentModelArgb | 0xFF000000u;
        return true;
    }
    return false;
}

PaletteSlotDecision decidePaletteSlotAction(int32_t indexByArgb, int32_t indexByName, bool settingsPageReachable)
{
    if (indexByArgb >= 0) return { PaletteSlotAction::ReuseByArgb, indexByArgb };
    if (indexByName >= 0) return { PaletteSlotAction::ReuseByName, indexByName };
    if (settingsPageReachable) return { PaletteSlotAction::Append, -1 };
    return { PaletteSlotAction::RefuseSettingsUnreachable, -1 };
}

bool canEditPaletteSlot(int32_t targetSlot, int32_t paletteCount, bool undoAndRemapReady)
{
    return undoAndRemapReady && targetSlot >= kPresetSlotCount && targetSlot < paletteCount;
}

bool canEnableEditRowForEntry(bool entryHasWhiteFrame, int32_t targetSlot, int32_t paletteCount, bool undoAndRemapReady)
{
    return entryHasWhiteFrame && canEditPaletteSlot(targetSlot, paletteCount, undoAndRemapReady);
}

bool updateEditRowState(EditRowState& state, int32_t observedSlot, int32_t paletteCount, bool undoAndRemapReady)
{
    const bool prevEnabled = state.enabled;
    if (!state.entryHasWhiteFrame) {
        state.targetSlot = -1;
        state.enabled = false;
        return state.enabled != prevEnabled;
    }
    state.targetSlot = (observedSlot >= 0) ? observedSlot : -1;
    state.enabled = canEnableEditRowForEntry(true, state.targetSlot, paletteCount, undoAndRemapReady);
    return state.enabled != prevEnabled;
}

bool shouldIgnoreDeferredMaxEcho(bool& suppressOnce, int32_t expectedVal, int32_t observedVal)
{
    if (!suppressOnce) return false;
    suppressOnce = false;
    return observedVal == expectedVal;
}

bool paletteCountChanged(int32_t& lastCount, int32_t currentCount)
{
    if (currentCount < 0) return false;
    const bool changed = (lastCount >= 0 && lastCount != currentCount);
    lastCount = currentCount;
    return changed;
}

bool shouldTriggerUseDefaultReset(bool& wasActive, bool isActiveNow, int32_t observedVal)
{
    const bool activeFlipped = (isActiveNow != wasActive);
    wasActive = isActiveNow;
    if (observedVal != 0) return true;
    if (activeFlipped || !isActiveNow) return false;
    return true;
}

bool PreviewState::supportsEntry(bool entrySupportsPreview, bool previewSymsReady)
{
    return entrySupportsPreview && previewSymsReady;
}

PreviewAction PreviewState::onColorEdited(bool entrySupportsPreview, bool previewSymsReady,
                                          uint32_t argb, uint64_t nowMs,
                                          const PreviewPolicy& policy)
{
    if (!supportsEntry(entrySupportsPreview, previewSymsReady)) return PreviewAction::None;
    const uint32_t opaque = argb | 0xFF000000u;
    if (!active) {
        return PreviewAction::Begin;
    }
    if (opaque == currentArgb) {
        return PreviewAction::None;
    }

    currentArgb = opaque;
    ++totalTicks;
    const bool manyTargets = (targetCount >= policy.manyTargetThreshold);
    const bool intervalElapsed = (nowMs >= lastListNotifyMs) &&
                                 (nowMs - lastListNotifyMs >= policy.listNotifyIntervalMs);
    if (!manyTargets || intervalElapsed) {
        listNotifyPending = false;
        lastListNotifyMs = nowMs;
        ++fullNotifyTicks;
        return PreviewAction::TickFull;
    }

    listNotifyPending = true;
    ++fastOnlyTicks;
    return PreviewAction::TickFastOnly;
}

void PreviewState::onBeginResult(bool succeeded, size_t leafCount, uint32_t argb, uint64_t nowMs)
{
    if (!succeeded || leafCount == 0) {
        active = false;
        listNotifyPending = false;
        currentArgb = 0;
        targetCount = 0;
        lastListNotifyMs = 0;
        return;
    }
    active = true;
    listNotifyPending = false;
    currentArgb = argb | 0xFF000000u;
    targetCount = leafCount;
    lastListNotifyMs = nowMs;
    totalTicks = 0;
    fullNotifyTicks = 0;
    fastOnlyTicks = 0;
}

PreviewAction PreviewState::onIdlePoll(uint64_t nowMs, const PreviewPolicy&)
{
    if (!active || !listNotifyPending) return PreviewAction::None;
    (void)nowMs;
    return PreviewAction::FlushDeferred;
}

void PreviewState::markListNotified(uint64_t nowMs)
{
    listNotifyPending = false;
    lastListNotifyMs = nowMs;
}

PreviewAction PreviewState::requestRestore()
{
    if (!active) return PreviewAction::None;
    active = false;
    listNotifyPending = false;
    currentArgb = 0;
    targetCount = 0;
    lastListNotifyMs = 0;
    return PreviewAction::Restore;
}

bool PreviewState::shouldIgnoreColorIndexDep() const
{
    return active;
}

void RestoreEchoGuard::arm(int32_t restoredValue, uint32_t restoredArgb)
{
    armed = true;
    value = restoredValue;
    argb = restoredArgb;
}

bool RestoreEchoGuard::consume(int32_t observedValue, uint32_t observedArgb)
{
    if (!armed) return false;
    if (observedValue != value || observedArgb != argb) {
        armed = false;
        return false;
    }
    return true;
}

void PreviewEngagement::onInput(PreviewInputKind kind, bool targetInPopup, bool isModifierKey, bool endsPreview)
{
    if (kind == PreviewInputKind::Other) return;
    if (kind == PreviewInputKind::KeyDown && isModifierKey) return;
    if (endsPreview) {
        engaged = false;
    } else if (targetInPopup) {
        engaged = true;
    }
}

bool previewInputEndsPreview(PreviewInputKind kind, bool popupKnown, bool targetInPopup,
                             bool targetIsChild, bool isModifierKey, bool ctrlOrAltDown)
{
    switch (kind) {
    case PreviewInputKind::KeyDown:
        if (isModifierKey) return false;
        if (ctrlOrAltDown) return true;
        if (popupKnown && targetInPopup && targetIsChild) return false;
        return true;
    case PreviewInputKind::ButtonDown:
        return popupKnown && !targetInPopup;
    default:
        return false;
    }
}

} // namespace custom::logic
