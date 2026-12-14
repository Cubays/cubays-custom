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

size_t copyUtf16Truncated(std::u16string_view src, char16_t* dst, size_t cap)
{
    if (!dst || cap == 0) return 0;
    size_t n = std::min<size_t>(src.size(), cap - 1);
    if (n > 0 && n < src.size() && src[n - 1] >= 0xD800u && src[n - 1] <= 0xDBFFu) {
        --n;
    }
    if (n > 0) std::memcpy(dst, src.data(), n * sizeof(char16_t));
    dst[n] = u'\0';
    return n;
}

bool slotMatchesExpected(uint32_t currentArgb, std::u16string_view currentName,
                         uint32_t expectedArgb, std::u16string_view expectedName)
{
    return (currentArgb | 0xFF000000u) == (expectedArgb | 0xFF000000u) &&
           currentName == expectedName;
}

bool canEditPaletteSlot(int32_t targetSlot, int32_t paletteCount, bool undoAndRemapReady)
{
    return undoAndRemapReady && targetSlot >= kPresetSlotCount && targetSlot < paletteCount;
}

bool canEnableEditRowForEntry(bool entryHasWhiteFrame, int32_t targetSlot, int32_t paletteCount, bool undoAndRemapReady)
{
    return entryHasWhiteFrame && canEditPaletteSlot(targetSlot, paletteCount, undoAndRemapReady);
}

int32_t remapIndexAfterDelete(int32_t oldIdx, int32_t deletedSlot)
{
    if (deletedSlot < 0 || oldIdx < 0) return oldIdx;
    if (oldIdx == deletedSlot) return -1;
    if (oldIdx > deletedSlot) return oldIdx - 1;
    return oldIdx;
}

int32_t insertIndexForUndoDelete(int32_t savedSlotIdx, int32_t currentPaletteCount)
{
    if (currentPaletteCount < 0) return -1;
    return (savedSlotIdx >= 0 && savedSlotIdx <= currentPaletteCount) ? savedSlotIdx : -1;
}

bool canRemoveSlotAt(int32_t slotIdx, int32_t currentPaletteCount)
{
    return slotIdx >= 0 && slotIdx < currentPaletteCount;
}

bool canReplaceSlotAt(int32_t slotIdx, int32_t currentPaletteCount)
{
    return slotIdx >= 0 && slotIdx < currentPaletteCount;
}

} // namespace custom::logic
