#include "check.h"
#include "popup_rules.h"

#include <climits>
#include <cstdint>

namespace {

using namespace custom::logic;

void testClassifyEntryByVtable()
{
    int vtApply = 0, vtTrack = 0, vtEvent = 0, vtSelect = 0, vtOther = 0;

    CHECK(classifyEntryByVtable(&vtApply, &vtApply, &vtTrack, &vtEvent, &vtSelect) == EntryKind::Apply);
    CHECK(classifyEntryByVtable(&vtTrack, &vtApply, &vtTrack, &vtEvent, &vtSelect) == EntryKind::Track);
    CHECK(classifyEntryByVtable(&vtEvent, &vtApply, &vtTrack, &vtEvent, &vtSelect) == EntryKind::Event);
    CHECK(classifyEntryByVtable(&vtSelect, &vtApply, &vtTrack, &vtEvent, &vtSelect) == EntryKind::Select);

    // Anything else (PLEColorMenuController, an unrelated controller) is declined.
    CHECK(classifyEntryByVtable(&vtOther, &vtApply, &vtTrack, &vtEvent, &vtSelect) == EntryKind::None);
    // An unreadable controller (null vtable) is declined even when a symbol did not resolve (also null).
    CHECK(classifyEntryByVtable(nullptr, &vtApply, &vtTrack, &vtEvent, &vtSelect) == EntryKind::None);
    CHECK(classifyEntryByVtable(nullptr, nullptr, nullptr, nullptr, nullptr) == EntryKind::None);
    // A symbol that did not resolve never matches a real vtable.
    CHECK(classifyEntryByVtable(&vtTrack, nullptr, nullptr, nullptr, nullptr) == EntryKind::None);
    CHECK(classifyEntryByVtable(&vtTrack, nullptr, &vtTrack, nullptr, nullptr) == EntryKind::Track);
    // Same address in two slots: the first kind in the order Apply, Track, Event, Select wins.
    CHECK(classifyEntryByVtable(&vtApply, &vtApply, &vtApply, &vtApply, &vtApply) == EntryKind::Apply);
    CHECK(classifyEntryByVtable(&vtEvent, nullptr, &vtEvent, &vtEvent, &vtEvent) == EntryKind::Track);
}

void testEnumValues()
{
    // The numeric values are the ones the old inline enums had (they are also what a cast to int shows).
    CHECK(static_cast<int>(EntryKind::None) == 0 && static_cast<int>(EntryKind::Apply) == 1 &&
          static_cast<int>(EntryKind::Track) == 2 && static_cast<int>(EntryKind::Event) == 3 &&
          static_cast<int>(EntryKind::Select) == 4);
    CHECK(static_cast<int>(PopupHitKind::None) == 0 && static_cast<int>(PopupHitKind::ColorCell) == 1 &&
          static_cast<int>(PopupHitKind::UseDefault) == 2);
    const PopupHitResult none;
    CHECK(none.kind == PopupHitKind::None && none.slot == -1);
    const ColorIndexUpdate ignored;
    CHECK(!ignored.follow && ignored.index == 0 && ignored.argb == 0);
}

void testEntryCapabilities()
{
    CHECK(!entrySupportsLivePreview(EntryKind::None));
    CHECK(entrySupportsLivePreview(EntryKind::Apply));
    CHECK(entrySupportsLivePreview(EntryKind::Track));
    CHECK(entrySupportsLivePreview(EntryKind::Event));
    CHECK(!entrySupportsLivePreview(EntryKind::Select));   // Add Track has no live preview

    CHECK(!entryHasWhiteFrame(EntryKind::Apply));          // Colorize draws no white frame
    CHECK(entryHasWhiteFrame(EntryKind::Track));
    CHECK(entryHasWhiteFrame(EntryKind::Event));
    CHECK(entryHasWhiteFrame(EntryKind::Select));
    CHECK(entryHasWhiteFrame(EntryKind::None));            // "anything but Apply" (a declined popup never gets here)

    CHECK(deleteResetsEntryIndex(EntryKind::Select));
    CHECK(!deleteResetsEntryIndex(EntryKind::Apply));
    CHECK(!deleteResetsEntryIndex(EntryKind::Track));
    CHECK(!deleteResetsEntryIndex(EntryKind::Event));
    CHECK(!deleteResetsEntryIndex(EntryKind::None));

    CHECK(applyPathOfEntry(EntryKind::Apply) == ApplyPath::ApplyIndex);
    CHECK(applyPathOfEntry(EntryKind::Track) == ApplyPath::SetIndexRaisingMax);
    CHECK(applyPathOfEntry(EntryKind::Event) == ApplyPath::SetIndexRaisingMax);
    CHECK(applyPathOfEntry(EntryKind::Select) == ApplyPath::SetIndex);
    CHECK(applyPathOfEntry(EntryKind::None) == ApplyPath::None);
}

void testInitialEditRowState()
{
    // Entry 1: no white frame -> the target slot stays -1 whatever the start slot was; buttons start active.
    EditRowState r = initialEditRowState(EntryKind::Apply, 130);
    CHECK(!r.entryHasWhiteFrame && r.targetSlot == -1 && r.enabled);
    r = initialEditRowState(EntryKind::Apply, -1);
    CHECK(!r.entryHasWhiteFrame && r.targetSlot == -1 && r.enabled);

    // Entries 2-4: the start slot is kept (also a preset or "none").
    r = initialEditRowState(EntryKind::Track, 130);
    CHECK(r.entryHasWhiteFrame && r.targetSlot == 130 && r.enabled);
    r = initialEditRowState(EntryKind::Event, 0);
    CHECK(r.entryHasWhiteFrame && r.targetSlot == 0 && r.enabled);
    r = initialEditRowState(EntryKind::Select, -1);
    CHECK(r.entryHasWhiteFrame && r.targetSlot == -1 && r.enabled);
}

void testSyncEditRowObservation()
{
    // A readable count is remembered; the row follows slot and count (user slots are >= 128).
    EditRowState row{ true, -1, false };
    int32_t last = -1;
    CHECK(syncEditRowObservation(row, last, 128, 129, true));    // slot 128 of 129: enabled
    CHECK(row.targetSlot == 128 && row.enabled && last == 129);
    CHECK(!syncEditRowObservation(row, last, 128, 129, true));   // unchanged: no toggle
    CHECK(syncEditRowObservation(row, last, 128, 128, true));    // count == slot: out of bounds, disabled
    CHECK(!row.enabled && last == 128);

    // An empty palette (0) is readable and remembered.
    CHECK(!syncEditRowObservation(row, last, 128, 0, true));
    CHECK(last == 0 && !row.enabled);

    // Unreadable count (negative): not remembered, and treated as an empty palette: Delete / Replace off.
    last = 129;
    row = EditRowState{ true, 128, true };
    CHECK(syncEditRowObservation(row, last, 128, -1, true));
    CHECK(!row.enabled && last == 129);
    row = EditRowState{ true, 128, true };
    CHECK(syncEditRowObservation(row, last, 128, INT32_MIN, true));
    CHECK(!row.enabled && last == 129);

    // Undo / remap unavailable stays disabled.
    row = EditRowState{ true, -1, false };
    CHECK(!syncEditRowObservation(row, last, 129, 130, false));
    CHECK(row.targetSlot == 129 && !row.enabled && last == 130);

    // Entry 1 (no white frame): never enabled, target stays -1; the count is still remembered.
    EditRowState entry1{ false, -1, false };
    last = -1;
    CHECK(!syncEditRowObservation(entry1, last, 128, 130, true));
    CHECK(entry1.targetSlot == -1 && !entry1.enabled && last == 130);
}

void testDecideHexCommit()
{
    // Invalid text: never anything, whatever Enter and the press flag say.
    for (bool enter : { false, true }) {
        for (bool press : { false, true }) {
            CHECK(decideHexCommit(HexInputResult::Invalid, enter, press) == HexCommitAction::Ignore);
        }
    }
    // Unchanged start colour: only Enter closes (without applying); the press flag is irrelevant.
    CHECK(decideHexCommit(HexInputResult::Unchanged, false, false) == HexCommitAction::Ignore);
    CHECK(decideHexCommit(HexInputResult::Unchanged, false, true) == HexCommitAction::Ignore);
    CHECK(decideHexCommit(HexInputResult::Unchanged, true, false) == HexCommitAction::CloseUntouched);
    CHECK(decideHexCommit(HexInputResult::Unchanged, true, true) == HexCommitAction::CloseUntouched);
    // Valid colour: Enter applies and closes first; else a swatch / Default press holds the preview; else preview.
    CHECK(decideHexCommit(HexInputResult::Updated, true, false) == HexCommitAction::ApplyAndClose);
    CHECK(decideHexCommit(HexInputResult::Updated, true, true) == HexCommitAction::ApplyAndClose);
    CHECK(decideHexCommit(HexInputResult::Updated, false, true) == HexCommitAction::HoldNoPreview);
    CHECK(decideHexCommit(HexInputResult::Updated, false, false) == HexCommitAction::UpdatePreview);
}

void testRowButtons()
{
    CHECK(kTagHex == 1 && kTagOk == 2 && kTagCancel == 3 && kTagDelete == 4 && kTagReplace == 5);

    CHECK(rowButtonOfTag(kTagOk) == RowButton::Ok);
    CHECK(rowButtonOfTag(kTagReplace) == RowButton::Replace);
    CHECK(rowButtonOfTag(kTagDelete) == RowButton::Delete);
    CHECK(rowButtonOfTag(kTagCancel) == RowButton::Cancel);
    // Every other tag acts as Cancel (the Hex tag is handled before the buttons).
    CHECK(rowButtonOfTag(kTagHex) == RowButton::Cancel);
    CHECK(rowButtonOfTag(0) == RowButton::Cancel);
    CHECK(rowButtonOfTag(6) == RowButton::Cancel);
    CHECK(rowButtonOfTag(-1) == RowButton::Cancel);
    CHECK(rowButtonOfTag(INT_MAX) == RowButton::Cancel);

    // OK and Cancel never depend on the row.
    for (bool enabled : { false, true }) {
        for (bool edit : { false, true }) {
            CHECK(rowButtonOutcome(RowButton::Ok, enabled, edit) == RowButtonOutcome::ActAndClose);
            CHECK(rowButtonOutcome(RowButton::Cancel, enabled, edit) == RowButtonOutcome::CloseOnly);
        }
    }
    // Delete / Replace pressed while disabled: nothing happens, the popup stays open.
    CHECK(rowButtonOutcome(RowButton::Delete, false, false) == RowButtonOutcome::KeepOpen);
    CHECK(rowButtonOutcome(RowButton::Delete, false, true) == RowButtonOutcome::KeepOpen);
    CHECK(rowButtonOutcome(RowButton::Replace, false, false) == RowButtonOutcome::KeepOpen);
    CHECK(rowButtonOutcome(RowButton::Replace, false, true) == RowButtonOutcome::KeepOpen);
    // Enabled: Delete always acts; Replace acts only with an edit, else the popup just closes.
    CHECK(rowButtonOutcome(RowButton::Delete, true, false) == RowButtonOutcome::ActAndClose);
    CHECK(rowButtonOutcome(RowButton::Delete, true, true) == RowButtonOutcome::ActAndClose);
    CHECK(rowButtonOutcome(RowButton::Replace, true, true) == RowButtonOutcome::ActAndClose);
    CHECK(rowButtonOutcome(RowButton::Replace, true, false) == RowButtonOutcome::CloseOnly);
}

void testPopupPress()
{
    // Not on a control: nothing to restore, nothing remembered.
    PopupPressDecision d = decidePopupPress(PopupHitResult{});
    CHECK(!d.disarmRestoreEcho && !d.restoreForSwatch && d.swatchSlot == -1 && !d.defaultPressed &&
          !d.pressOnSwatchOrDefault);
    d = decidePopupPress(PopupHitResult{ PopupHitKind::None, 5 });   // a slot without a hit kind is ignored
    CHECK(!d.disarmRestoreEcho && !d.restoreForSwatch && d.swatchSlot == -1 && !d.pressOnSwatchOrDefault);

    // A swatch: restore the preview first, remember the slot, drop the restore-echo guard.
    for (int32_t slot : { 0, 1, 127, 128, 4095 }) {
        d = decidePopupPress(PopupHitResult{ PopupHitKind::ColorCell, slot });
        CHECK(d.disarmRestoreEcho && d.restoreForSwatch && d.swatchSlot == slot && !d.defaultPressed &&
              d.pressOnSwatchOrDefault);
    }
    // A swatch hit without a valid slot (below 0): the guard is dropped, but no restore and no press flag.
    d = decidePopupPress(PopupHitResult{ PopupHitKind::ColorCell, -1 });
    CHECK(d.disarmRestoreEcho && !d.restoreForSwatch && d.swatchSlot == -1 && !d.pressOnSwatchOrDefault);
    d = decidePopupPress(PopupHitResult{ PopupHitKind::ColorCell, INT32_MIN });
    CHECK(d.disarmRestoreEcho && !d.restoreForSwatch && d.swatchSlot == -1 && !d.pressOnSwatchOrDefault);

    // Default: remembered until the button is released; no swatch.
    d = decidePopupPress(PopupHitResult{ PopupHitKind::UseDefault, -1 });
    CHECK(d.disarmRestoreEcho && !d.restoreForSwatch && d.swatchSlot == -1 && d.defaultPressed &&
          d.pressOnSwatchOrDefault);

    // After the press: follow by hand when the watcher is missing or the index did not move.
    CHECK(swatchPressNeedsManualFollow(false, 5, 9));
    CHECK(swatchPressNeedsManualFollow(false, 5, 5));
    CHECK(swatchPressNeedsManualFollow(true, 5, 5));
    CHECK(!swatchPressNeedsManualFollow(true, 5, 6));
    CHECK(!swatchPressNeedsManualFollow(true, 5, 4));
    CHECK(swatchPressNeedsManualFollow(true, INT32_MIN, INT32_MIN));   // both unreadable: equal
    CHECK(!swatchPressNeedsManualFollow(true, INT32_MIN, 5));
}

void testIndexMaxRules()
{
    // Entries 2-3 raise the max before setting a slot that was appended, or one above the current max.
    CHECK(shouldRaiseIndexMax(true, 5, 100));      // appended: always
    CHECK(shouldRaiseIndexMax(true, 129, 129));
    CHECK(!shouldRaiseIndexMax(false, 128, 129));  // below max
    CHECK(!shouldRaiseIndexMax(false, 129, 129));  // at max
    CHECK(shouldRaiseIndexMax(false, 130, 129));   // one above max
    CHECK(shouldRaiseIndexMax(false, 0, INT32_MIN)); // max unreadable (INT32_MIN): raise

    // The raised max is the last slot of the palette, or the slot itself when the count does not exceed it.
    CHECK(raisedIndexMax(128, 130) == 129);        // count - 1
    CHECK(raisedIndexMax(128, 129) == 128);        // count == slot + 1: count - 1 == slot
    CHECK(raisedIndexMax(128, 128) == 128);        // count == slot: slot
    CHECK(raisedIndexMax(128, 100) == 128);        // count below slot: slot
    CHECK(raisedIndexMax(128, -1) == 128);         // unreadable count: slot
    CHECK(raisedIndexMax(0, 1) == 0);
    CHECK(raisedIndexMax(0, 2) == 1);

    // Entry 1 raises its cached max to count - 1 once at open, when that is above the max.
    CHECK(!shouldRaiseMaxOnOpen(0, 0));
    CHECK(!shouldRaiseMaxOnOpen(0, -1));           // an empty palette has no last slot, whatever the max
    CHECK(!shouldRaiseMaxOnOpen(0, -2));
    CHECK(!shouldRaiseMaxOnOpen(0, INT32_MIN));    // max unreadable
    CHECK(!shouldRaiseMaxOnOpen(-1, 0));           // unreadable count
    CHECK(!shouldRaiseMaxOnOpen(-1, INT32_MIN));
    CHECK(shouldRaiseMaxOnOpen(1, -1));            // last slot 0 above max -1
    CHECK(!shouldRaiseMaxOnOpen(1, 0));            // last slot 0 == max 0
    CHECK(!shouldRaiseMaxOnOpen(129, 128));        // last slot 128 == max
    CHECK(shouldRaiseMaxOnOpen(129, 127));         // last slot 128 above max 127
    CHECK(!shouldRaiseMaxOnOpen(129, 129));        // max already above
    CHECK(shouldRaiseMaxOnOpen(129, INT32_MIN));   // max unreadable
}

void testColorIndexUpdate()
{
    int reads = 0, resolves = 0;
    auto readIdx = [&](int32_t v) { return [&reads, v] { ++reads; return v; }; };
    auto resolve = [&](uint32_t argb) { return [&resolves, argb](int32_t) { ++resolves; return argb; }; };

    // While a preview runs: ignored without reading anything, the one-shot max-echo flag is not consumed.
    {
        bool suppress = true;
        RestoreEchoGuard guard;
        guard.arm(7, 0xFF112233u);
        reads = resolves = 0;
        ColorIndexUpdate u = decideColorIndexUpdate(true, suppress, 7, guard, readIdx(7), resolve(0xFF112233u));
        CHECK(!u.follow && reads == 0 && resolves == 0);
        CHECK(suppress && guard.armed);
    }
    // The max echo: observed == expected is swallowed once (the colour is not resolved).
    {
        bool suppress = true;
        RestoreEchoGuard guard;
        reads = resolves = 0;
        ColorIndexUpdate u = decideColorIndexUpdate(false, suppress, 5, guard, readIdx(5), resolve(0xFF000001u));
        CHECK(!u.follow && reads == 1 && resolves == 0 && !suppress);
        // The next change is not an echo any more.
        reads = resolves = 0;
        u = decideColorIndexUpdate(false, suppress, 5, guard, readIdx(5), resolve(0xFF000001u));
        CHECK(u.follow && u.index == 5 && u.argb == 0xFF000001u && reads == 1 && resolves == 1);
    }
    // A real click before the deferred echo arrives: the flag is consumed, the change is followed.
    {
        bool suppress = true;
        RestoreEchoGuard guard;
        reads = resolves = 0;
        ColorIndexUpdate u = decideColorIndexUpdate(false, suppress, 5, guard, readIdx(129), resolve(0xFF22CC88u));
        CHECK(u.follow && u.index == 129 && u.argb == 0xFF22CC88u && !suppress && reads == 1 && resolves == 1);
    }
    // The restore echo: same slot and same colour as restored is swallowed; anything else disarms and is followed.
    {
        bool suppress = false;
        RestoreEchoGuard guard;
        guard.arm(3, 0xFF404040u);
        reads = resolves = 0;
        ColorIndexUpdate u = decideColorIndexUpdate(false, suppress, 0, guard, readIdx(3), resolve(0xFF404040u));
        CHECK(!u.follow && reads == 1 && resolves == 1 && guard.armed);
        u = decideColorIndexUpdate(false, suppress, 0, guard, readIdx(3), resolve(0xFF404041u));  // other colour
        CHECK(u.follow && u.index == 3 && u.argb == 0xFF404041u && !guard.armed);
        guard.arm(3, 0xFF404040u);
        u = decideColorIndexUpdate(false, suppress, 0, guard, readIdx(4), resolve(0xFF404040u));  // other slot
        CHECK(u.follow && u.index == 4 && !guard.armed);
    }
    // Default (index below 0) is followed like any slot; the resolver gets the observed index.
    {
        bool suppress = false;
        RestoreEchoGuard guard;
        int32_t seen = 123;
        ColorIndexUpdate u = decideColorIndexUpdate(false, suppress, 0, guard, [] { return -1; },
                                                    [&seen](int32_t idx) { seen = idx; return 0xFF808080u; });
        CHECK(u.follow && u.index == -1 && u.argb == 0xFF808080u && seen == -1);
    }
}

void testFeatureGates()
{
    EditSlotPrereqs e;
    CHECK(!editSlotReady(e));
    bool* const editFlags[] = { &e.undoPush, &e.undoGroupBegin, &e.undoGroupEnd, &e.undoGroupAbort, &e.undoInProgress,
                                &e.removeAt, &e.setColor, &e.setName, &e.traversalCtor, &e.preparerCtor,
                                &e.preparerDtor, &e.preparerCommit, &e.colorSetPageRefresh };
    for (bool* f : editFlags) CHECK(!*f);     // nothing is assumed present: every flag starts false
    for (bool* f : editFlags) *f = true;
    CHECK(editSlotReady(e));
    for (bool* f : editFlags) {               // each missing piece alone switches Delete / Replace off
        *f = false;
        CHECK(!editSlotReady(e));
        *f = true;
    }
    CHECK(sizeof(editFlags) / sizeof(editFlags[0]) == 13);

    PreviewPrereqs p;
    CHECK(!previewReady(p));
    bool* const previewFlags[] = { &p.colorCmdCreate, &p.vtMColorCommand, &p.vtMMacroCommand, &p.setDirectColor,
                                   &p.getDirectColor, &p.cmdExecute, &p.markListDirty, &p.updateColorSpec,
                                   &p.viewGetBounds, &p.vtCmdColorCell, &p.vtValColorCell };
    for (bool* f : previewFlags) CHECK(!*f);  // nothing is assumed present: every flag starts false
    for (bool* f : previewFlags) *f = true;
    CHECK(previewReady(p));
    for (bool* f : previewFlags) {            // each missing symbol alone switches the live preview off
        *f = false;
        CHECK(!previewReady(p));
        *f = true;
    }
    CHECK(sizeof(previewFlags) / sizeof(previewFlags[0]) == 11);

    CHECK(isSupportedCubaseVersion("16.0.5.123"));
    CHECK(isSupportedCubaseVersion("16.0.5.0"));
    CHECK(isSupportedCubaseVersion("16.0.5."));        // the dot after 5 is part of the prefix
    CHECK(!isSupportedCubaseVersion("16.0.5"));        // too short: no trailing dot
    CHECK(!isSupportedCubaseVersion("16.0.50.1"));     // another patch level
    CHECK(!isSupportedCubaseVersion("16.0.4.9"));
    CHECK(!isSupportedCubaseVersion("16.0.6.1"));
    CHECK(!isSupportedCubaseVersion("16.1.5.1"));
    CHECK(!isSupportedCubaseVersion("15.0.5.1"));
    CHECK(!isSupportedCubaseVersion(" 16.0.5.1"));
    CHECK(!isSupportedCubaseVersion(""));
    CHECK(!isSupportedCubaseVersion(nullptr));
}

} // namespace

void runPopupRulesTests()
{
    RUN_TEST(testEnumValues);
    RUN_TEST(testClassifyEntryByVtable);
    RUN_TEST(testEntryCapabilities);
    RUN_TEST(testInitialEditRowState);
    RUN_TEST(testSyncEditRowObservation);
    RUN_TEST(testDecideHexCommit);
    RUN_TEST(testRowButtons);
    RUN_TEST(testPopupPress);
    RUN_TEST(testIndexMaxRules);
    RUN_TEST(testColorIndexUpdate);
    RUN_TEST(testFeatureGates);
}
