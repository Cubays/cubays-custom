#include "check.h"
#include "custom_logic.h"
#include "hex.h"

#include <cstdio>
#include <string>

// The other test files of custom-selftest (one per Cubase-free unit); main() below runs them.
void runPopupRulesTests();
void runPaletteRulesTests();
void runStartColorTests();
void runPreviewRulesTests();
void runPickerPlanTests();

namespace {

void testHexParser()
{
    using namespace custom::hex;

    uint32_t rgb = 0xDEADBEEFu;
    CHECK(parseRgb("#123456", rgb) && rgb == 0x123456u);
    CHECK(parseRgb("123456", rgb) && rgb == 0x123456u);
    CHECK(parseRgb("#abcdef", rgb) && rgb == 0xABCDEFu);
    CHECK(parseRgb("#ABCDEF", rgb) && rgb == 0xABCDEFu);
    CHECK(parseRgb("aB12cD", rgb) && rgb == 0xAB12CDu);
    CHECK(parseRgb("000000", rgb) && rgb == 0x000000u);
    CHECK(parseRgb("#ffffff", rgb) && rgb == 0xFFFFFFu);
    CHECK(parseRgb("  #00aa55 \t\r\n", rgb) && rgb == 0x00AA55u);
    CHECK(parseRgb("\tff8800  ", rgb) && rgb == 0xFF8800u);

    uint32_t argb = 0;
    CHECK(parseArgb("#3366cc", argb) && argb == 0xFF3366CCu);
    CHECK(parseArgb(" 20c060 ", argb) && argb == 0xFF20C060u);

    // Rejections (must leave output untouched).
    rgb = 0x111111u;
    CHECK(!parseRgb("", rgb) && rgb == 0x111111u);
    CHECK(!parseRgb("   \t ", rgb) && rgb == 0x111111u);
    CHECK(!parseRgb("#", rgb) && rgb == 0x111111u);
    CHECK(!parseRgb("#FFF", rgb) && rgb == 0x111111u);        // #RGB rejected
    CHECK(!parseRgb("FFF", rgb) && rgb == 0x111111u);         // RGB rejected
    CHECK(!parseRgb("#1234", rgb) && rgb == 0x111111u);       // #RGBA rejected
    CHECK(!parseRgb("#12345", rgb) && rgb == 0x111111u);      // 5 digits rejected
    CHECK(!parseRgb("#1234567", rgb) && rgb == 0x111111u);    // 7 digits rejected
    CHECK(!parseRgb("#FF123456", rgb) && rgb == 0x111111u);   // #AARRGGBB rejected
    CHECK(!parseRgb("FF123456", rgb) && rgb == 0x111111u);    // AARRGGBB rejected
    CHECK(!parseRgb("##123456", rgb) && rgb == 0x111111u);    // double '#' rejected
    CHECK(!parseRgb("0x123456", rgb) && rgb == 0x111111u);    // 0x prefix rejected
    CHECK(!parseRgb("#12345G", rgb) && rgb == 0x111111u);     // non-hex rejected
    CHECK(!parseRgb("#12 3456", rgb) && rgb == 0x111111u);    // internal space rejected
    CHECK(!parseRgb("#123456!", rgb) && rgb == 0x111111u);    // trailing junk rejected

    // Formatting (always uppercase "#RRGGBB").
    CHECK(formatRgb(0xFF00AA55u) == "#00AA55");
    CHECK(formatRgb(0x0012ab34u) == "#12AB34");
    CHECK(formatRgb(0xFF000000u) == "#000000");
    CHECK(formatRgb(0xFFFFFFFFu) == "#FFFFFF");
    CHECK(formatRgb16(0xFF7A3FD2u) == u"#7A3FD2");

    // GTK::Color 16-bit channel packing round-trip.
    const uint32_t samples[] = { 0xFF000000u, 0xFFFFFFFFu, 0xFF123456u, 0xFFAB00EFu, 0x803366CCu };
    for (uint32_t s : samples) {
        const uint64_t g = argbToGtkColor(s);
        CHECK(gtkColorToArgb(g) == s);
    }
    // Check explicit channel layout: R at bits 8..15, G at 24..31, B at 40..47, A at 56..63.
    const uint64_t g = argbToGtkColor(0xFF123456u);
    CHECK(((g >> 0) & 0xFFFFu) == 0x1200u);
    CHECK(((g >> 16) & 0xFFFFu) == 0x3400u);
    CHECK(((g >> 32) & 0xFFFFu) == 0x5600u);
    CHECK(((g >> 48) & 0xFFFFu) == 0xFF00u);
}

void testEditSourceAndUntouchedCancel()
{
    using namespace custom::logic;

    // 1. Freshly seeded popup: untouched OK must act as Cancel (returns false).
    PickerEditState st;
    st.seed(0xFF909FB0u, 210, 18, 69);
    uint32_t out = 0;
    CHECK(!st.resolveApplyColor(true, 0xFF909FB0u, out));

    // Poll with no change: still untouched.
    std::string hexOut;
    CHECK(!st.onModelPolled(0xFF909FB0u, 210, 18, 69, hexOut));
    CHECK(!st.resolveApplyColor(true, 0xFF909FB0u, out));

    // Invalid hex while untouched: rejected, still untouched (OK still acts as Cancel).
    uint32_t writeArgb = 0;
    bool needsWrite = false;
    CHECK(st.onHexInput("#GGG", writeArgb, needsWrite) == HexInputResult::Invalid && !needsWrite);
    CHECK(st.onHexInput("#123", writeArgb, needsWrite) == HexInputResult::Invalid && !needsWrite);
    CHECK(!st.resolveApplyColor(true, 0xFF909FB0u, out));

    // Hex equal to current start colour while untouched (e.g. focus/blur or retyping current colour):
    // stays untouched so OK / Enter does not apply or push a no-op History step on entries 2/3.
    CHECK(st.onHexInput("#909FB0", writeArgb, needsWrite) == HexInputResult::Unchanged && !needsWrite);
    CHECK(st.lastEdit == EditSource::None);
    CHECK(!st.ownWritePending);
    CHECK(!st.resolveApplyColor(true, 0xFF909FB0u, out));
    CHECK(st.onHexInput(" 909fb0 ", writeArgb, needsWrite) == HexInputResult::Unchanged && !needsWrite);
    CHECK(st.lastEdit == EditSource::None);
    CHECK(!st.resolveApplyColor(true, 0xFF909FB0u, out));

    // 2. Valid hex typed -> exact ARGB becomes source; echo from model poll does not flip source back to Picker.
    CHECK(st.onHexInput("  #20c060 ", writeArgb, needsWrite) == HexInputResult::Updated &&
          writeArgb == 0xFF20C060u && needsWrite);
    st.markOwnModelWrite(0xFF20C060u);
    CHECK(st.lastEdit == EditSource::Hex);
    CHECK(!st.onModelPolled(0xFF20C060u, 144, 83, 75, hexOut)); // echo suppressed
    CHECK(st.lastEdit == EditSource::Hex);
    // Even if model tag 8 later differed slightly or model read failed, Hex source keeps exact hexArgb.
    CHECK(st.resolveApplyColor(true, 0xFF1EBF5Cu, out) && out == 0xFF20C060u);
    CHECK(st.resolveApplyColor(false, 0x00000000u, out) && out == 0xFF20C060u);

    // Invalid hex after valid hex: leaves Hex source and hexArgb intact.
    CHECK(st.onHexInput("not-a-hex", writeArgb, needsWrite) == HexInputResult::Invalid);
    CHECK(st.lastEdit == EditSource::Hex);
    CHECK(st.resolveApplyColor(true, 0xFF1EBF5Cu, out) && out == 0xFF20C060u);

    // Typing original start colour back AFTER editing to another colour updates the picker back.
    CHECK(st.onHexInput("#909FB0", writeArgb, needsWrite) == HexInputResult::Updated &&
          writeArgb == 0xFF909FB0u && needsWrite);
    st.markOwnModelWrite(0xFF909FB0u);
    CHECK(!st.onModelPolled(0xFF909FB0u, 210, 18, 69, hexOut));
    CHECK(st.lastEdit == EditSource::Hex);

    // 3. Picker drag after hex edit -> switches source to Picker and returns formatted hex for field sync.
    CHECK(st.onModelPolled(0xFFB090ADu, 306, 18, 69, hexOut));
    CHECK(hexOut == "#B090AD");
    CHECK(st.lastEdit == EditSource::Picker);
    CHECK(st.resolveApplyColor(true, 0xFFB090ADu, out) && out == 0xFFB090ADu);

    // Model readState failure with Picker source must act as Cancel (not apply 0xFF000000).
    out = 0xDEADBEEFu;
    CHECK(!st.resolveApplyColor(false, 0x00000000u, out) && out == 0xDEADBEEFu);

    // Invalid hex after picker drag: picker remains the source, OK applies picker colour.
    CHECK(st.onHexInput("#12345678", writeArgb, needsWrite) == HexInputResult::Invalid);
    CHECK(st.lastEdit == EditSource::Picker);
    CHECK(st.resolveApplyColor(true, 0xFFB090ADu, out) && out == 0xFFB090ADu);

    // Typing the same hex as the dragged picker colour switches source to Hex without redundant write or stuck echo flag.
    CHECK(st.onHexInput("#B090AD", writeArgb, needsWrite) == HexInputResult::Updated &&
          writeArgb == 0xFFB090ADu && !needsWrite);
    CHECK(st.lastEdit == EditSource::Hex);
    CHECK(!st.ownWritePending);

    // 4. HSV-only change (e.g. Hue moved while V=0 keeps RGB black): still registers as Picker edit.
    PickerEditState black;
    black.seed(0xFF000000u, 0, 0, 0);
    CHECK(black.onModelPolled(0xFF000000u, 180, 0, 0, hexOut));
    CHECK(hexOut == "#000000");
    CHECK(black.lastEdit == EditSource::Picker);
    CHECK(black.resolveApplyColor(true, 0xFF000000u, out) && out == 0xFF000000u);

    // 5. Model changed to a DIFFERENT colour while ownWritePending (user dragged before echo arrived): not treated as echo.
    PickerEditState race;
    race.seed(0xFF112233u, 210, 67, 20);
    CHECK(race.onHexInput("#3366CC", writeArgb, needsWrite) == HexInputResult::Updated && needsWrite);
    race.markOwnModelWrite(0xFF3366CCu);
    CHECK(race.onModelPolled(0xFFFF0000u, 0, 100, 100, hexOut));
    CHECK(hexOut == "#FF0000");
    CHECK(race.lastEdit == EditSource::Picker);
}

void testPaletteSlotDecision()
{
    using namespace custom::logic;

    // Exact ARGB match wins over name match and works even when Settings page is unreachable.
    auto d = decidePaletteSlotAction(5, 12, false);
    CHECK(d.action == PaletteSlotAction::ReuseByArgb && d.slotIndex == 5);
    d = decidePaletteSlotAction(0, -1, true);
    CHECK(d.action == PaletteSlotAction::ReuseByArgb && d.slotIndex == 0);

    // Name match wins when ARGB lookup missed (-1 or -2 error) and works when Settings page is unreachable.
    d = decidePaletteSlotAction(-1, 128, false);
    CHECK(d.action == PaletteSlotAction::ReuseByName && d.slotIndex == 128);
    d = decidePaletteSlotAction(-2, 0, false);
    CHECK(d.action == PaletteSlotAction::ReuseByName && d.slotIndex == 0);

    // Neither found: append only when Settings project colour-set controller is reachable.
    d = decidePaletteSlotAction(-1, -1, true);
    CHECK(d.action == PaletteSlotAction::Append && d.slotIndex == -1);
    d = decidePaletteSlotAction(-1, -1, false);
    CHECK(d.action == PaletteSlotAction::RefuseSettingsUnreachable && d.slotIndex == -1);
}

void testNameTruncationAndIdentityChecks()
{
    using namespace custom::logic;

    // Empty and short names.
    char16_t buf[128]{};
    CHECK(copyUtf16Truncated(u"", buf, 128) == 0 && buf[0] == u'\0');
    CHECK(copyUtf16Truncated(u"#22CC88", buf, 128) == 7 && std::u16string_view(buf) == u"#22CC88");

    // Exact cap - 1 length (127 code units) preserved completely.
    const std::u16string exact127(127, u'A');
    CHECK(copyUtf16Truncated(exact127, buf, 128) == 127 && std::u16string_view(buf) == exact127);

    // Over-length name (e.g. long custom slot name before Replace) truncated to 127 + NUL.
    const std::u16string over200 = std::u16string(127, u'B') + std::u16string(73, u'C');
    CHECK(copyUtf16Truncated(over200, buf, 128) == 127 && std::u16string_view(buf) == std::u16string(127, u'B'));

    // Tiny / zero buffer edge cases.
    char16_t tiny[1]{ u'X' };
    CHECK(copyUtf16Truncated(u"hello", tiny, 1) == 0 && tiny[0] == u'\0');
    CHECK(copyUtf16Truncated(u"hello", tiny, 0) == 0);
    CHECK(copyUtf16Truncated(u"hello", nullptr, 8) == 0);

    // Surrogate pair at truncation boundary (126 ASCII + surrogate pair U+1F3B5 = 0xD83C 0xDFB5):
    // must not leave an unpaired high surrogate at index 126.
    std::u16string withSurrogate(126, u'Z');
    withSurrogate.push_back(static_cast<char16_t>(0xD83Cu));
    withSurrogate.push_back(static_cast<char16_t>(0xDFB5u));
    CHECK(copyUtf16Truncated(withSurrogate, buf, 128) == 126 &&
          std::u16string_view(buf) == std::u16string(126, u'Z'));

    // Slot identity checks for undo/redo guards.
    CHECK(slotMatchesExpected(0xFF22CC88u, u"#22CC88", 0xFF22CC88u, u"#22CC88"));
    CHECK(slotMatchesExpected(0x0022CC88u, u"#22CC88", 0xFF22CC88u, u"#22CC88")); // alpha normalized
    CHECK(slotMatchesExpected(0xFF112233u, u"\u81EA\u5B9A\u4E49", 0xFF112233u, u"\u81EA\u5B9A\u4E49"));
    CHECK(!slotMatchesExpected(0xFF22CC89u, u"#22CC88", 0xFF22CC88u, u"#22CC88")); // colour changed
    CHECK(!slotMatchesExpected(0xFF22CC88u, u"#22cc88", 0xFF22CC88u, u"#22CC88")); // name case changed
    CHECK(!slotMatchesExpected(0xFF22CC88u, u"Renamed", 0xFF22CC88u, u"#22CC88")); // name changed
    CHECK(!slotMatchesExpected(0xFF22CC88u, u"", 0xFF22CC88u, u"#22CC88"));        // empty vs named
    CHECK(!slotMatchesExpected(0xFFAA0000u, u"#AA0000", 0xFF22CC88u, u"#22CC88")); // slot shifted externally
}

void testDeleteReplaceHelpers()
{
    using namespace custom::logic;

    // Decision 6 enabled-state: disabled for -1 and 0..127; enabled for >= 128 within bounds when undo/remap ready.
    CHECK(!canEditPaletteSlot(-1, 130, true));
    CHECK(!canEditPaletteSlot(0, 130, true));
    CHECK(!canEditPaletteSlot(127, 130, true));
    CHECK(canEditPaletteSlot(128, 129, true));
    CHECK(canEditPaletteSlot(129, 130, true));
    CHECK(!canEditPaletteSlot(128, 128, true));   // out of bounds
    CHECK(!canEditPaletteSlot(130, 130, true));   // out of bounds
    CHECK(!canEditPaletteSlot(128, 130, false));  // undo/remap unavailable -> fail closed

    // Entry white-frame gate: Entry 1 (Colorize) draws no white frame -> Delete / Replace always disabled.
    CHECK(!canEnableEditRowForEntry(false, -1, 130, true));
    CHECK(!canEnableEditRowForEntry(false, 0, 130, true));
    CHECK(!canEnableEditRowForEntry(false, 127, 130, true));
    CHECK(!canEnableEditRowForEntry(false, 128, 129, true));
    CHECK(!canEnableEditRowForEntry(false, 129, 135, true));
    // Entries 2-4 (white-framed slot): disabled on uncoloured (-1) and preset slots (< 128), enabled on user slots (>= 128).
    CHECK(!canEnableEditRowForEntry(true, -1, 130, true));
    CHECK(!canEnableEditRowForEntry(true, 0, 130, true));
    CHECK(!canEnableEditRowForEntry(true, 127, 130, true));
    CHECK(canEnableEditRowForEntry(true, 128, 129, true));
    CHECK(canEnableEditRowForEntry(true, 129, 135, true));
    CHECK(!canEnableEditRowForEntry(true, 128, 128, true));   // out of bounds
    CHECK(!canEnableEditRowForEntry(true, 128, 129, false));  // undo/remap unavailable

    // Delete remap: delIdx -> -1, k > delIdx -> k - 1, k < delIdx -> k, negative -> unchanged.
    CHECK(remapIndexAfterDelete(-1, 128) == -1);
    CHECK(remapIndexAfterDelete(0, 128) == 0);
    CHECK(remapIndexAfterDelete(127, 128) == 127);
    CHECK(remapIndexAfterDelete(128, 128) == -1);
    CHECK(remapIndexAfterDelete(129, 128) == 128);
    CHECK(remapIndexAfterDelete(135, 128) == 134);
    CHECK(remapIndexAfterDelete(5, -1) == 5);

    // Undo / Redo bounds helpers.
    CHECK(insertIndexForUndoDelete(128, 128) == 128);
    CHECK(insertIndexForUndoDelete(128, 130) == 128);
    CHECK(insertIndexForUndoDelete(135, 128) == -1); // palette shrank externally -> append
    CHECK(insertIndexForUndoDelete(-1, 128) == -1);
    CHECK(insertIndexForUndoDelete(128, -1) == -1);

    CHECK(canRemoveSlotAt(128, 129));
    CHECK(!canRemoveSlotAt(128, 128));
    CHECK(!canRemoveSlotAt(-1, 129));

    CHECK(canReplaceSlotAt(128, 129));
    CHECK(!canReplaceSlotAt(128, 128));
    CHECK(!canReplaceSlotAt(-1, 129));
}

void testEditRowFollowSelection()
{
    using namespace custom::logic;

    // 1. Entries 2-4: opens on preset slot 0 (disabled), then user clicks user slot 128 -> enabled, target=128.
    EditRowState st{ true, -1, false };
    CHECK(!updateEditRowState(st, 0, 130, true));
    CHECK(st.targetSlot == 0 && !st.enabled);

    // Preset -> another preset: target moves, enabled stays false (no redundant UI toggle).
    CHECK(!updateEditRowState(st, 127, 130, true));
    CHECK(st.targetSlot == 127 && !st.enabled);

    // Preset -> user slot 128: enabled flips false -> true, target becomes 128.
    CHECK(updateEditRowState(st, 128, 130, true));
    CHECK(st.targetSlot == 128 && st.enabled);

    // User slot 128 -> user slot 129: target MUST follow to 129, enabled stays true (returns false).
    CHECK(!updateEditRowState(st, 129, 130, true));
    CHECK(st.targetSlot == 129 && st.enabled);

    // User slot 129 -> preset slot 3: enabled flips true -> false, target becomes 3.
    CHECK(updateEditRowState(st, 3, 130, true));
    CHECK(st.targetSlot == 3 && !st.enabled);

    // Preset -> user slot 128 -> Default (-1): enabled flips true -> false, target becomes -1.
    CHECK(updateEditRowState(st, 128, 130, true));
    CHECK(st.targetSlot == 128 && st.enabled);
    CHECK(updateEditRowState(st, -1, 130, true));
    CHECK(st.targetSlot == -1 && !st.enabled);

    // Unreadable / negative sentinel normalizes to -1.
    CHECK(!updateEditRowState(st, INT32_MIN, 130, true));
    CHECK(st.targetSlot == -1 && !st.enabled);

    // 2. Opens on user slot 128 (enabled), then palette shrinks externally to 128 -> disables.
    EditRowState openUser{ true, -1, false };
    CHECK(updateEditRowState(openUser, 128, 129, true));
    CHECK(openUser.targetSlot == 128 && openUser.enabled);
    CHECK(updateEditRowState(openUser, 128, 128, true));
    CHECK(openUser.targetSlot == 128 && !openUser.enabled);

    // 3. Undo / remap unavailable: stays disabled even when selecting user slot >= 128, while tracking slot.
    EditRowState noUndo{ true, -1, false };
    CHECK(!updateEditRowState(noUndo, 128, 130, false));
    CHECK(noUndo.targetSlot == 128 && !noUndo.enabled);

    // 4. Entry 1 (Colorize, no white frame): stays disabled and targetSlot stays -1 regardless of observed slot.
    EditRowState entry1{ false, -1, false };
    CHECK(!updateEditRowState(entry1, 0, 130, true));
    CHECK(entry1.targetSlot == -1 && !entry1.enabled);
    CHECK(!updateEditRowState(entry1, 128, 130, true));
    CHECK(entry1.targetSlot == -1 && !entry1.enabled);
    CHECK(!updateEditRowState(entry1, 129, 130, true));
    CHECK(entry1.targetSlot == -1 && !entry1.enabled);
    // Defensive: if entry1 somehow started enabled, updateEditRowState forces it false and reports change.
    entry1.enabled = true;
    CHECK(updateEditRowState(entry1, 128, 130, true));
    CHECK(entry1.targetSlot == -1 && !entry1.enabled);
}

void testPickerFollowSwatchAndHelpers()
{
    using namespace custom::logic;

    // 1. resetFromSwatch after a Hex edit with pending echo clears edit state cleanly.
    PickerEditState st;
    st.seed(0xFF909FB0u, 210, 18, 69);
    uint32_t writeArgb = 0;
    bool needsWrite = false;
    CHECK(st.onHexInput("#FF3300", writeArgb, needsWrite) == HexInputResult::Updated && needsWrite);
    st.markOwnModelWrite(0xFFFF3300u);
    CHECK(st.lastEdit == EditSource::Hex && st.ownWritePending);

    // User clicks swatch #2BCF43 while popup stays open.
    st.resetFromSwatch(0xFF2BCF43u, 129, 79, 81);
    CHECK(st.lastEdit == EditSource::None);
    CHECK(!st.ownWritePending);
    CHECK(st.hexArgb == 0);
    uint32_t out = 0xDEADBEEFu;
    // Untouched OK / Replace acts as Cancel (no change, no Edit History step).
    CHECK(!st.resolveApplyColor(true, 0xFF2BCF43u, out) && out == 0xDEADBEEFu);

    // Next 30 ms poll of the followed swatch colour produces no change and keeps state untouched.
    std::string hexOut;
    CHECK(!st.onModelPolled(0xFF2BCF43u, 129, 79, 81, hexOut));
    CHECK(st.lastEdit == EditSource::None);

    // Focus/blur or retyping the newly followed swatch's hex stays untouched.
    CHECK(st.onHexInput("#2BCF43", writeArgb, needsWrite) == HexInputResult::Unchanged && !needsWrite);
    CHECK(st.lastEdit == EditSource::None);
    CHECK(!st.resolveApplyColor(true, 0xFF2BCF43u, out));

    // User now drags picker to adjust the followed swatch -> EditSource::Picker, ready for Replace/OK.
    CHECK(st.onModelPolled(0xFF2BCFCFu, 180, 79, 81, hexOut));
    CHECK(hexOut == "#2BCFCF" && st.lastEdit == EditSource::Picker);
    CHECK(st.resolveApplyColor(true, 0xFF2BCFCFu, out) && out == 0xFF2BCFCFu);

    // User clicks another swatch (or Default) -> resets back to untouched from the new colour.
    st.resetFromSwatch(0xFFD9A822u, 44, 84, 85);
    CHECK(st.lastEdit == EditSource::None);
    CHECK(!st.resolveApplyColor(true, 0xFFD9A822u, out));
    // Typing a different hex after following updates normally.
    CHECK(st.onHexInput("#112233", writeArgb, needsWrite) == HexInputResult::Updated &&
          writeArgb == 0xFF112233u && needsWrite);
    CHECK(st.resolveApplyColor(true, 0xFFD9A822u, out) && out == 0xFF112233u);

    // 2. Entry 1 ivSetMax deferred echo suppression.
    bool suppress = false;
    CHECK(!shouldIgnoreDeferredMaxEcho(suppress, 5, 5));
    CHECK(!suppress);

    suppress = true;
    CHECK(shouldIgnoreDeferredMaxEcho(suppress, 5, 5));   // expected echo swallowed once
    CHECK(!suppress);
    CHECK(!shouldIgnoreDeferredMaxEcho(suppress, 5, 5));  // subsequent notification not swallowed

    suppress = true;
    CHECK(!shouldIgnoreDeferredMaxEcho(suppress, 5, 129)); // real click to another slot before idle
    CHECK(!suppress);

    // 3. Palette count change tracker for Undo/Redo while popup stays open.
    int32_t lastCount = -1;
    CHECK(!paletteCountChanged(lastCount, -1) && lastCount == -1);
    CHECK(!paletteCountChanged(lastCount, 129) && lastCount == 129); // initial seed
    CHECK(!paletteCountChanged(lastCount, 129) && lastCount == 129); // unchanged
    CHECK(!paletteCountChanged(lastCount, -1) && lastCount == 129);  // transient read error ignored

    EditRowState row{ true, 128, true };
    CHECK(paletteCountChanged(lastCount, 128) && lastCount == 128);  // shrunk (e.g. Undo)
    CHECK(updateEditRowState(row, 128, lastCount, true));
    CHECK(!row.enabled);

    CHECK(paletteCountChanged(lastCount, 129) && lastCount == 129);  // grew back (e.g. Redo)
    CHECK(updateEditRowState(row, 128, lastCount, true));
    CHECK(row.enabled);

    // 4. useDefault deferred kChanged filter (PushSwitch sets 1 then 0 before idle delivery).
    bool wasActive = true;
    // Active button clicked -> deferred delivery arrives with val=0, active still true -> trigger!
    CHECK(shouldTriggerUseDefaultReset(wasActive, true, 0) && wasActive);
    // Repeated click while already default -> still triggers!
    CHECK(shouldTriggerUseDefaultReset(wasActive, true, 0) && wasActive);
    // Non-zero press value (if ever delivered before release) -> triggers and updates active.
    CHECK(shouldTriggerUseDefaultReset(wasActive, true, 1) && wasActive);
    // IValue::setActive(false) (e.g. Entry 1 empty selection) -> active flipped -> ignored!
    CHECK(!shouldTriggerUseDefaultReset(wasActive, false, 0) && !wasActive);
    // Stray notification while button is disabled -> ignored!
    CHECK(!shouldTriggerUseDefaultReset(wasActive, false, 0) && !wasActive);
    // IValue::setActive(true) (selection restored) -> active flipped -> ignored!
    CHECK(!shouldTriggerUseDefaultReset(wasActive, true, 0) && wasActive);
    // Next real click after re-enable -> triggers again!
    CHECK(shouldTriggerUseDefaultReset(wasActive, true, 0) && wasActive);

    // 5. DIP rect intersection, containment, and client-pixel -> DIP conversion for swatch hit-testing.
    const DipRect winRect{ 0, 0, 530, 591 };
    const DipRect cell0{ 12, 32, 37, 57 };
    const DipRect clipCell = intersectRect(winRect, cell0);
    CHECK(clipCell.left == 12 && clipCell.top == 32 && clipCell.right == 37 && clipCell.bottom == 57);
    CHECK(rectContains(clipCell, 12, 32));
    CHECK(rectContains(clipCell, 36, 56));
    CHECK(!rectContains(clipCell, 37, 32)); // half-open right edge
    CHECK(!rectContains(clipCell, 12, 57)); // half-open bottom edge
    CHECK(!rectContains(clipCell, 11, 32));

    // Scrolled-off cell clipped against scroll viewport produces empty rect and never matches.
    const DipRect viewport{ 10, 30, 210, 505 };
    const DipRect scrolledOut{ 10, -70, 210, -45 };
    const DipRect clippedOut = intersectRect(viewport, scrolledOut);
    CHECK(!rectContains(clippedOut, 50, -55));
    CHECK(!rectContains(clippedOut, 50, 35));

    // Partially scrolled cell matches only within visible intersection.
    const DipRect partial{ 10, 20, 210, 45 };
    const DipRect clippedPartial = intersectRect(viewport, partial);
    CHECK(clippedPartial.top == 30 && clippedPartial.bottom == 45);
    CHECK(!rectContains(clippedPartial, 50, 25));
    CHECK(rectContains(clippedPartial, 50, 35));

    // Client px -> DIP scaling (125% DPI example from live probe: 662x738 -> 530x591).
    int32_t dx = -1, dy = -1;
    CHECK(clientPxToDip(30, 55, 662, 738, 530, 591, dx, dy) && dx == 24 && dy == 44);
    CHECK(rectContains(clipCell, dx, dy));
    // Zero / invalid dimensions fail closed.
    CHECK(!clientPxToDip(30, 55, 0, 738, 530, 591, dx, dy));
    CHECK(!clientPxToDip(30, 55, 662, 0, 530, 591, dx, dy));
    CHECK(!clientPxToDip(30, 55, 662, 738, 0, 591, dx, dy));
    CHECK(!clientPxToDip(30, 55, 662, 738, 530, -1, dx, dy));
}

void testPreviewStateMachineAndNodeViewport()
{
    using namespace custom::logic;

    // 1. Entry 4 (Add Track) or missing preview symbols: always None, never active, restore is no-op.
    PreviewState entry4;
    CHECK(!PreviewState::supportsEntry(false, true));
    CHECK(!PreviewState::supportsEntry(true, false));
    CHECK(PreviewState::supportsEntry(true, true));
    CHECK(entry4.onColorEdited(false, true, 0xFFFF0000u, 1000) == PreviewAction::None);
    CHECK(!entry4.active);
    CHECK(!entry4.shouldIgnoreColorIndexDep());
    CHECK(entry4.onIdlePoll(1030) == PreviewAction::None);
    CHECK(entry4.requestRestore() == PreviewAction::None);

    PreviewState noSyms;
    CHECK(noSyms.onColorEdited(true, false, 0xFF00FF00u, 1000) == PreviewAction::None);
    CHECK(!noSyms.active);

    // 2. Single-target lifecycle (entries 1-3, < threshold): Begin -> TickFull -> dedup -> Restore (idempotent).
    PreviewState single;
    CHECK(single.onColorEdited(true, true, 0x00FF2200u, 1000) == PreviewAction::Begin);
    CHECK(!single.active); // not active until onBeginResult confirms success
    single.onBeginResult(true, 1, 0x00FF2200u, 1000);
    CHECK(single.active && single.currentArgb == 0xFFFF2200u && single.targetCount == 1);
    CHECK(single.shouldIgnoreColorIndexDep());

    // Duplicate ARGB (with or without alpha) is deduplicated.
    CHECK(single.onColorEdited(true, true, 0xFFFF2200u, 1030) == PreviewAction::None);
    CHECK(single.onColorEdited(true, true, 0x00FF2200u, 1060) == PreviewAction::None);
    CHECK(single.totalTicks == 0);

    // Subsequent edits on 1 target always use TickFull (no throttling below threshold).
    CHECK(single.onColorEdited(true, true, 0xFF112233u, 1030) == PreviewAction::TickFull);
    CHECK(single.onColorEdited(true, true, 0xFF445566u, 1045) == PreviewAction::TickFull);
    CHECK(single.totalTicks == 2 && single.fullNotifyTicks == 2 && single.fastOnlyTicks == 0);
    CHECK(!single.listNotifyPending);
    CHECK(single.onIdlePoll(1075) == PreviewAction::None);

    // Restore runs once and clears active/ignore flags; second restore (e.g. WM_NCDESTROY + rowDestroyed) is no-op.
    CHECK(single.requestRestore() == PreviewAction::Restore);
    CHECK(!single.active && !single.shouldIgnoreColorIndexDep() && single.targetCount == 0);
    CHECK(single.requestRestore() == PreviewAction::None);

    // Re-begin after swatch click or selection change works cleanly.
    CHECK(single.onColorEdited(true, true, 0xFFAA00BBu, 2000) == PreviewAction::Begin);
    single.onBeginResult(true, 2, 0xFFAA00BBu, 2000);
    CHECK(single.active && single.targetCount == 2 && single.totalTicks == 0);
    CHECK(single.requestRestore() == PreviewAction::Restore);

    // 3. Begin failure (e.g. Entry 1 with 0 selected tracks/events): stays inactive and retries next edit.
    PreviewState empty;
    CHECK(empty.onColorEdited(true, true, 0xFF123456u, 1000) == PreviewAction::Begin);
    empty.onBeginResult(false, 0, 0xFF123456u, 1000);
    CHECK(!empty.active && !empty.shouldIgnoreColorIndexDep());
    CHECK(empty.requestRestore() == PreviewAction::None);
    CHECK(empty.onColorEdited(true, true, 0xFF123456u, 1030) == PreviewAction::Begin);
    empty.onBeginResult(true, 0, 0xFF123456u, 1030); // leafCount == 0 also stays inactive
    CHECK(!empty.active);

    // 4. Many-target throttling (>= 4 targets, e.g. 7 tracks): fast controller notifies at 30 ms,
    //    expensive list notifies throttled to interval, and flushed immediately when drag settles.
    PreviewState many;
    const PreviewPolicy policy{ 4, 90 };
    CHECK(many.onColorEdited(true, true, 0xFF100000u, 1000, policy) == PreviewAction::Begin);
    many.onBeginResult(true, 7, 0xFF100000u, 1000);
    CHECK(many.active && many.targetCount == 7 && !many.listNotifyPending);

    CHECK(many.onColorEdited(true, true, 0xFF200000u, 1030, policy) == PreviewAction::TickFastOnly);
    CHECK(many.listNotifyPending);
    CHECK(many.onColorEdited(true, true, 0xFF300000u, 1060, policy) == PreviewAction::TickFastOnly);
    CHECK(many.listNotifyPending);

    CHECK(many.onColorEdited(true, true, 0xFF400000u, 1090, policy) == PreviewAction::TickFull);
    CHECK(!many.listNotifyPending && many.lastListNotifyMs == 1090);
    CHECK(many.onIdlePoll(1120, policy) == PreviewAction::None);

    // One more fast-only tick at 1120, then user pauses -> idle poll flushes deferred list notify once.
    CHECK(many.onColorEdited(true, true, 0xFF500000u, 1120, policy) == PreviewAction::TickFastOnly);
    CHECK(many.listNotifyPending);
    CHECK(many.onIdlePoll(1150, policy) == PreviewAction::FlushDeferred);
    many.markListNotified(1150);
    CHECK(!many.listNotifyPending && many.lastListNotifyMs == 1150);
    CHECK(many.onIdlePoll(1180, policy) == PreviewAction::None);
    CHECK(many.totalTicks == 4 && many.fullNotifyTicks == 1 && many.fastOnlyTicks == 3);

    // Restore while a list notify is still pending clears pending flag too.
    CHECK(many.onColorEdited(true, true, 0xFF600000u, 1180, policy) == PreviewAction::TickFastOnly);
    CHECK(many.listNotifyPending);
    CHECK(many.requestRestore() == PreviewAction::Restore);
    CHECK(!many.active && !many.listNotifyPending);
    CHECK(many.onIdlePoll(1210, policy) == PreviewAction::None);

    // 5. Node viewport calculation (matches UView::localToWindow 0x35CEB20 for owned & ownerless nodes,
    //    including scrolled ColorSelectorList where scrollview bounds[1] is negative).
    const DipRect rootClip{ 0, 0, 530, 591 };
    const int32_t scrollFrame[4] = { 10, 40, 210, 500 };  // 200x460 viewport at (10, 40)
    const int32_t scrollBounds[4] = { 0, -100, 200, 900 }; // scrolled down by 100 DIPs
    int32_t svOrigX = 0, svOrigY = 0;
    const DipRect svClip = computeNodeViewport(0, 0, scrollFrame, scrollBounds, rootClip, svOrigX, svOrigY);
    CHECK(svClip.left == 10 && svClip.top == 40 && svClip.right == 210 && svClip.bottom == 500);
    CHECK(svOrigX == 10 && svOrigY == -60);

    // Ownerless intermediate layout container inside scrollview (no offset, spans full content height).
    const int32_t colFrame[4] = { 0, 0, 200, 1000 };
    const int32_t colBounds[4] = { 0, 0, 200, 1000 };
    int32_t colOrigX = 0, colOrigY = 0;
    const DipRect colClip = computeNodeViewport(svOrigX, svOrigY, colFrame, colBounds, svClip, colOrigX, colOrigY);
    CHECK(colClip.left == 10 && colClip.top == 40 && colClip.right == 210 && colClip.bottom == 500);
    CHECK(colOrigX == 10 && colOrigY == -60);

    // Row 0 (y=0..24 in content) is scrolled above the viewport (-60..-36) -> clipped empty!
    const int32_t row0Frame[4] = { 0, 0, 200, 24 };
    const int32_t zeroBounds[4] = { 0, 0, 200, 24 };
    int32_t r0x = 0, r0y = 0;
    const DipRect row0Clip = computeNodeViewport(colOrigX, colOrigY, row0Frame, zeroBounds, colClip, r0x, r0y);
    CHECK(!rectContains(row0Clip, 50, 45));
    CHECK(!rectContains(row0Clip, 50, -50));

    // Row 4 (y=96..120 in content) lands at window y=36..60 -> clipped to 40..60!
    const int32_t row4Frame[4] = { 0, 96, 200, 120 };
    int32_t r4x = 0, r4y = 0;
    const DipRect row4Clip = computeNodeViewport(colOrigX, colOrigY, row4Frame, zeroBounds, colClip, r4x, r4y);
    CHECK(row4Clip.left == 10 && row4Clip.top == 40 && row4Clip.right == 210 && row4Clip.bottom == 60);
    CHECK(!rectContains(row4Clip, 50, 38)); // above scroll viewport
    CHECK(rectContains(row4Clip, 50, 45));  // visible lower portion of row 4
}

void testPreviewInputEndsPreview()
{
    using namespace custom::logic;
    const auto K = PreviewInputKind::KeyDown;
    const auto B = PreviewInputKind::ButtonDown;
    const auto O = PreviewInputKind::Other;

    // Key commands always restore first (Ctrl+S save, Ctrl+Z undo, Alt menu access), wherever focus is.
    CHECK(previewInputEndsPreview(K, true, true, false, false, true));
    CHECK(previewInputEndsPreview(K, true, true, true, false, true));
    CHECK(previewInputEndsPreview(K, true, false, false, false, true));
    CHECK(previewInputEndsPreview(K, false, false, false, false, true));
    // Modifier keys alone never restore (Ctrl down before S).
    CHECK(!previewInputEndsPreview(K, true, true, false, true, false));
    CHECK(!previewInputEndsPreview(K, true, false, false, true, true));
    // Plain typing into the popup's text field (native child) keeps the preview.
    CHECK(!previewInputEndsPreview(K, true, true, true, false, false));
    // Plain keys to the popup itself or elsewhere restore (Space, Delete, user key commands).
    CHECK(previewInputEndsPreview(K, true, true, false, false, false));
    CHECK(previewInputEndsPreview(K, true, false, false, false, false));
    CHECK(previewInputEndsPreview(K, false, false, false, false, false));
    // Clicks inside the popup (picker drag, buttons, title bar) keep it; outside (menu bar, arrange) restore.
    CHECK(!previewInputEndsPreview(B, true, true, false, false, false));
    CHECK(!previewInputEndsPreview(B, true, true, true, false, false));
    CHECK(previewInputEndsPreview(B, true, false, false, false, false));
    CHECK(previewInputEndsPreview(B, true, false, false, false, true));
    // Popup window unknown: a click cannot be placed, so it never ends the preview.
    CHECK(!previewInputEndsPreview(B, false, false, false, false, false));
    // Other messages never restore.
    CHECK(!previewInputEndsPreview(O, true, false, false, false, true));
    CHECK(!previewInputEndsPreview(O, false, false, false, false, false));
}

void testRestoreEchoGuardAndThrottleBoundaries()
{
    using namespace custom::logic;

    // Restore echo guard: only notifications showing exactly the restored state are ignored, with no time
    // window; anything else disarms it and is handled.
    RestoreEchoGuard g;
    CHECK(!g.consume(5, 0xFF102030u));             // not armed: everything passes
    g.arm(5, 0xFF102030u);
    CHECK(g.consume(5, 0xFF102030u));              // the echo of the restore is ignored
    CHECK(g.consume(5, 0xFF102030u));              // a second deferred echo too, however late it comes
    CHECK(!g.consume(7, 0xFF405060u));             // a swatch applied by Cubase: handled, guard disarmed
    CHECK(!g.armed);
    CHECK(!g.consume(5, 0xFF102030u));             // disarmed: the restored state now passes
    g.arm(-1, 0xFF00FF00u);
    CHECK(!g.consume(-1, 0xFF0000FFu));            // same index, other colour (Undo between direct colours): handled
    CHECK(!g.armed);
    g.arm(3, 0xFF333333u);
    g.disarm();                                    // swatch / Default press or a new preview
    CHECK(!g.consume(3, 0xFF333333u));

    // Throttle threshold boundary: 3 targets never throttle, 4 do.
    PreviewState three;
    three.onBeginResult(true, 3, 0xFF000001u, 1000);
    CHECK(three.onColorEdited(true, true, 0xFF000002u, 1001) == PreviewAction::TickFull);
    CHECK(three.onColorEdited(true, true, 0xFF000003u, 1002) == PreviewAction::TickFull);
    PreviewState four;
    four.onBeginResult(true, 4, 0xFF000001u, 1000);
    CHECK(four.onColorEdited(true, true, 0xFF000002u, 1001) == PreviewAction::TickFastOnly);
    CHECK(four.onColorEdited(true, true, 0xFF000003u, 1089) == PreviewAction::TickFastOnly);
    CHECK(four.onColorEdited(true, true, 0xFF000004u, 1090) == PreviewAction::TickFull);
    CHECK(four.lastListNotifyMs == 1090);
    // Clock going backwards (nowMs < lastListNotifyMs) never counts as an elapsed interval.
    CHECK(four.onColorEdited(true, true, 0xFF000005u, 500) == PreviewAction::TickFastOnly);
    CHECK(four.listNotifyPending);
    CHECK(four.onIdlePoll(501) == PreviewAction::FlushDeferred);
}

void testPreviewEngagementAndInputClassification()
{
    using namespace custom::logic;
    const auto K = PreviewInputKind::KeyDown;
    const auto B = PreviewInputKind::ButtonDown;
    const auto O = PreviewInputKind::Other;

    // Win32 message numbers (also static_asserted against <windows.h> in custom.cpp).
    CHECK(previewInputKindOfMessage(0x0100) == K);   // WM_KEYDOWN
    CHECK(previewInputKindOfMessage(0x0104) == K);   // WM_SYSKEYDOWN
    CHECK(previewInputKindOfMessage(0x0101) == O);   // WM_KEYUP
    CHECK(previewInputKindOfMessage(0x0102) == O);   // WM_CHAR
    CHECK(previewInputKindOfMessage(0x0201) == B);   // WM_LBUTTONDOWN
    CHECK(previewInputKindOfMessage(0x0202) == O);   // WM_LBUTTONUP
    CHECK(previewInputKindOfMessage(0x0203) == B);   // WM_LBUTTONDBLCLK
    CHECK(previewInputKindOfMessage(0x0204) == B);   // WM_RBUTTONDOWN
    CHECK(previewInputKindOfMessage(0x0205) == O);   // WM_RBUTTONUP
    CHECK(previewInputKindOfMessage(0x020B) == B);   // WM_XBUTTONDOWN
    CHECK(previewInputKindOfMessage(0x020A) == O);   // WM_MOUSEWHEEL
    CHECK(previewInputKindOfMessage(0x0200) == O);   // WM_MOUSEMOVE
    CHECK(previewInputKindOfMessage(0x00A1) == B);   // WM_NCLBUTTONDOWN
    CHECK(previewInputKindOfMessage(0x00A2) == O);   // WM_NCLBUTTONUP
    CHECK(previewInputKindOfMessage(0x00AD) == B);   // WM_NCXBUTTONDBLCLK
    CHECK(previewInputKindOfMessage(0x0113) == O);   // WM_TIMER
    CHECK(isModifierVirtualKey(0x10) && isModifierVirtualKey(0x11) && isModifierVirtualKey(0x12));
    CHECK(isModifierVirtualKey(0xA0) && isModifierVirtualKey(0xA5));
    CHECK(isModifierVirtualKey(0x5B) && isModifierVirtualKey(0x5C));
    CHECK(!isModifierVirtualKey(0x53));              // 'S'
    CHECK(!isModifierVirtualKey(0x20));              // Space
    CHECK(!isModifierVirtualKey(0x1B));              // Esc
    CHECK(!isModifierVirtualKey(0xA6));              // VK_BROWSER_BACK, just past VK_RMENU

    // Engagement: set when the popup opens and by input inside it, cleared by input that ends previews and
    // by deactivation; only fresh input inside the popup sets it again.
    PreviewEngagement e;
    CHECK(!e.allowsPreview(true));                   // popup window not known yet
    e.onPopupShown();
    CHECK(e.allowsPreview(true));
    CHECK(!e.allowsPreview(false));                  // Cubase not in front
    e.onInput(B, false, false, true);                // click outside (Activate Project, toolbar, arrange)
    CHECK(!e.allowsPreview(true));                   // the poll / focus-loss commit that follows is held
    e.onInput(O, true, false, false);                // mouse moves, button-ups: no change
    CHECK(!e.allowsPreview(true));
    e.onInput(K, true, true, false);                 // a modifier on its own: no change
    CHECK(!e.allowsPreview(true));
    e.onInput(B, true, false, false);                // a click inside the popup: engaged again
    CHECK(e.allowsPreview(true));
    e.onInput(K, true, true, false);                 // Ctrl pressed before a key command: still engaged
    CHECK(e.allowsPreview(true));
    e.onInput(K, true, false, true);                 // Ctrl+S with the popup focused: ends previews
    CHECK(!e.allowsPreview(true));
    e.onInput(K, true, false, false);                // typing into a field of the popup
    CHECK(e.allowsPreview(true));
    e.onDeactivated();                               // Alt+Tab / taskbar / another app
    CHECK(!e.allowsPreview(true));
    e.onPopupShown();
    e.onInput(B, false, false, false);               // a press outside that does not end previews: no change
    CHECK(e.allowsPreview(true));

    // Byte pattern parser (resolvePatternNear).
    uint8_t bytes[8]{};
    uint8_t mask[8]{};
    CHECK(parseBytePattern("48 8B ? 05", bytes, mask, 8) == 4);
    CHECK(bytes[0] == 0x48 && bytes[1] == 0x8B && bytes[3] == 0x05);
    CHECK(mask[0] == 1 && mask[1] == 1 && mask[2] == 0 && mask[3] == 1);
    CHECK(parseBytePattern("  e8 ?? ?\tff ", bytes, mask, 8) == 4);
    CHECK(bytes[0] == 0xE8 && mask[1] == 0 && mask[2] == 0 && bytes[3] == 0xFF);
    CHECK(parseBytePattern("48 8G", bytes, mask, 8) == 0);   // bad digit
    CHECK(parseBytePattern("48 8", bytes, mask, 8) == 0);    // half a byte
    CHECK(parseBytePattern("", bytes, mask, 8) == 0);
    CHECK(parseBytePattern("   ", bytes, mask, 8) == 0);
    CHECK(parseBytePattern(nullptr, bytes, mask, 8) == 0);
    CHECK(parseBytePattern("01 02 03", bytes, mask, 2) == 2); // stops at the capacity
}

} // namespace

int main()
{
    RUN_TEST(testHexParser);
    RUN_TEST(testEditSourceAndUntouchedCancel);
    RUN_TEST(testPaletteSlotDecision);
    RUN_TEST(testNameTruncationAndIdentityChecks);
    RUN_TEST(testDeleteReplaceHelpers);
    RUN_TEST(testEditRowFollowSelection);
    RUN_TEST(testPickerFollowSwatchAndHelpers);
    RUN_TEST(testPreviewStateMachineAndNodeViewport);
    RUN_TEST(testPreviewInputEndsPreview);
    RUN_TEST(testRestoreEchoGuardAndThrottleBoundaries);
    RUN_TEST(testPreviewEngagementAndInputClassification);
    runPopupRulesTests();
    runPaletteRulesTests();
    runStartColorTests();
    runPreviewRulesTests();
    runPickerPlanTests();

    std::printf("custom-selftest: %d passed, %d failed (%d test functions)\n",
                selftest::g_pass, selftest::g_fail, selftest::g_tests);
    return selftest::g_fail == 0 ? 0 : 1;
}
