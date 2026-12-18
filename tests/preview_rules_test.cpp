#include "check.h"
#include "preview_rules.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace custom::logic;

bool sameText(const char* a, const char* b)
{
    return a && b && std::strcmp(a, b) == 0;
}

void testPreviewBeginBlockReason()
{
    int activeCalls = 0, openCalls = 0;
    auto run = [&](bool hasRoot, bool active, bool open, bool popupKnown) {
        activeCalls = openCalls = 0;
        return previewBeginBlockReason(hasRoot, [&] { ++activeCalls; return active; },
                                       [&] { ++openCalls; return open; }, popupKnown);
    };

    // Everything holds: the preview may begin (null), every check ran.
    CHECK(run(true, true, true, true) == nullptr && activeCalls == 1 && openCalls == 1);

    // No project root: first reason; nothing else is asked.
    CHECK(sameText(run(false, true, true, true), "no project root") && activeCalls == 0 && openCalls == 0);
    CHECK(sameText(run(false, false, false, false), "no project root") && activeCalls == 0 && openCalls == 0);

    // Not the active project: the open-project list is not asked.
    CHECK(sameText(run(true, false, true, true), "popup belongs to an inactive project") &&
          activeCalls == 1 && openCalls == 0);
    CHECK(sameText(run(true, false, false, false), "popup belongs to an inactive project") && openCalls == 0);

    // Not in the open-project list.
    CHECK(sameText(run(true, true, false, true), "project list not readable") && activeCalls == 1 && openCalls == 1);
    CHECK(sameText(run(true, true, false, false), "project list not readable"));

    // The popup window is not known yet.
    CHECK(sameText(run(true, true, true, false), "popup window not known") && activeCalls == 1 && openCalls == 1);
}

void testPreviewHeldReason()
{
    int fgCalls = 0;
    auto run = [&](bool engaged, bool inForeground) {
        fgCalls = 0;
        PreviewEngagement e;
        e.engaged = engaged;
        return previewHeldReason(e, [&] { ++fgCalls; return inForeground; });
    };

    // Open gate: engaged and Cubase in front.
    CHECK(run(true, true) == nullptr && fgCalls == 1);
    // Cubase not in front.
    CHECK(sameText(run(true, false), "Cubase not in front") && fgCalls == 1);
    // Not engaged: the last input was outside the popup; the foreground is not even asked.
    CHECK(sameText(run(false, true), "input outside the popup") && fgCalls == 0);
    CHECK(sameText(run(false, false), "input outside the popup") && fgCalls == 0);
}

void testRecheckPreview()
{
    int root = 0, other = 0;
    std::vector<std::string> calls;
    auto run = [&](bool active, const void* previewRoot, bool checkSelection, const void* activeRoot, bool gateOpen,
                   const void* popupRoot, bool selectionChanged) {
        calls.clear();
        return recheckPreview(
            active, previewRoot, checkSelection,
            [&] { calls.push_back("active"); return activeRoot; },
            [&] { calls.push_back("gate"); return gateOpen; },
            [&] { calls.push_back("popupRoot"); return popupRoot; },
            [&] { calls.push_back("selection"); return selectionChanged; });
    };

    // No preview showing: nothing is asked.
    CHECK(run(false, &root, true, &other, false, nullptr, true) == PreviewRecheck::Keep && calls.empty());

    // The preview's project is no longer the active one: restore; the gate is not asked.
    CHECK(run(true, &root, true, &other, true, &root, true) == PreviewRecheck::EndProjectChanged);
    CHECK(calls == std::vector<std::string>({ "active" }));
    CHECK(run(true, &root, true, nullptr, true, &root, true) == PreviewRecheck::EndProjectChanged);

    // Gate closed (the check ends the preview itself): keep, nothing after it is asked.
    CHECK(run(true, &root, true, &root, false, &root, true) == PreviewRecheck::Keep);
    CHECK(calls == std::vector<std::string>({ "active", "gate" }));

    // Not a Colorize popup with a controller: the project check is all there is.
    CHECK(run(true, &root, false, &root, true, &other, true) == PreviewRecheck::Keep);
    CHECK(calls == std::vector<std::string>({ "active", "gate" }));

    // Colorize: the popup's project is gone or another one.
    CHECK(run(true, &root, true, &root, true, nullptr, true) == PreviewRecheck::EndProjectChanged);
    CHECK(calls == std::vector<std::string>({ "active", "gate", "popupRoot" }));
    CHECK(run(true, &root, true, &root, true, &other, true) == PreviewRecheck::EndProjectChanged);

    // The selection changed under the preview.
    CHECK(run(true, &root, true, &root, true, &root, true) == PreviewRecheck::EndSelectionChanged);
    CHECK(calls == std::vector<std::string>({ "active", "gate", "popupRoot", "selection" }));

    // Everything still holds.
    CHECK(run(true, &root, true, &root, true, &root, false) == PreviewRecheck::Keep);
    CHECK(calls == std::vector<std::string>({ "active", "gate", "popupRoot", "selection" }));

    // A null preview root (never expected while active) equals a null active root: not "changed" ...
    CHECK(run(true, nullptr, false, nullptr, true, nullptr, false) == PreviewRecheck::Keep);
    // ... but a popup that reports no project is a changed project even then (not only when it differs from the preview's).
    CHECK(run(true, nullptr, true, nullptr, true, nullptr, false) == PreviewRecheck::EndProjectChanged);
    CHECK(calls == std::vector<std::string>({ "active", "gate", "popupRoot" }));
    CHECK(run(true, nullptr, true, nullptr, true, nullptr, true) == PreviewRecheck::EndProjectChanged);
}

void testPreviewTiming()
{
    PreviewTiming t;
    CHECK(t.beginMs == 0.0 && t.listNotifyCount == 0);
    CHECK(t.firstTickMs == 0.0 && t.lastTickMs == 0.0 && t.sumTickMs == 0.0 && t.maxTickMs == 0.0);

    // Begin: its duration, tick figures cleared, one list notify.
    t.onBegin(12.5);
    CHECK(t.beginMs == 12.5 && t.listNotifyCount == 1);
    CHECK(t.firstTickMs == 0.0 && t.lastTickMs == 0.0 && t.sumTickMs == 0.0 && t.maxTickMs == 0.0);

    // No tick yet: no span, no rate, no mean.
    CHECK(t.spanMs() == 0.0 && t.rateHz(0) == 0.0 && t.rateHz(1) == 0.0 && t.avgMs(0) == 0.0);

    // First tick: runs 1000.0 .. 1002.0 (clock time).
    t.onTick(1000.0, 1002.0);
    CHECK(t.firstTickMs == 1002.0 && t.lastTickMs == 1002.0 && t.sumTickMs == 2.0 && t.maxTickMs == 2.0);
    CHECK(t.spanMs() == 0.0);                    // a single tick has no span
    CHECK(t.rateHz(1) == 0.0);                   // below two ticks: no rate
    CHECK(t.rateHz(2) == 0.0);                   // two ticks counted but no span yet: no rate
    CHECK(t.avgMs(1) == 2.0);

    // More ticks: the first end time stays, the last moves, the sum adds up, the max only grows.
    t.onTick(1030.0, 1031.0);                    // 1.0 ms
    t.onTick(1060.0, 1065.0);                    // 5.0 ms
    t.onTick(1090.0, 1093.0);                    // 3.0 ms
    CHECK(t.firstTickMs == 1002.0 && t.lastTickMs == 1093.0);
    CHECK(t.sumTickMs == 11.0 && t.maxTickMs == 5.0);
    t.onTick(1100.0, 1105.0);                    // 5.0 ms: equal to the max, not above
    CHECK(t.maxTickMs == 5.0 && t.sumTickMs == 16.0);

    // Span from the first to the last tick end; the rate counts intervals (ticks - 1).
    CHECK(t.spanMs() == 103.0);                  // 1105 - 1002
    CHECK(t.rateHz(2) == 1.0 * 1000.0 / 103.0);
    CHECK(t.rateHz(5) == 4.0 * 1000.0 / 103.0);
    CHECK(t.rateHz(1) == 0.0 && t.rateHz(0) == 0.0);
    CHECK(t.avgMs(5) == 16.0 / 5.0);
    CHECK(t.avgMs(0) == 0.0);

    // A span under a millisecond still gives a rate (only a zero span gives none).
    PreviewTiming fast;
    fast.onTick(10.0, 10.25);
    fast.onTick(10.25, 10.75);
    CHECK(fast.spanMs() == 0.5);
    CHECK(fast.rateHz(2) == 1.0 * 1000.0 / 0.5);
    CHECK(fast.rateHz(3) == 2.0 * 1000.0 / 0.5);
    CHECK(fast.rateHz(1) == 0.0);

    // List notifies count one by one on top of Begin's.
    t.onListNotify();
    t.onListNotify();
    CHECK(t.listNotifyCount == 3);

    // A new Begin starts the figures over.
    t.onBegin(3.0);
    CHECK(t.beginMs == 3.0 && t.listNotifyCount == 1 && t.firstTickMs == 0.0 && t.lastTickMs == 0.0 &&
          t.sumTickMs == 0.0 && t.maxTickMs == 0.0);
    CHECK(t.spanMs() == 0.0 && t.rateHz(10) == 0.0 && t.avgMs(10) == 0.0);

    // A clock that does not advance between ticks (equal end times): no span, no rate.
    t.onTick(2000.0, 2001.0);
    t.onTick(2001.0, 2001.0);
    CHECK(t.spanMs() == 0.0 && t.rateHz(2) == 0.0 && t.sumTickMs == 1.0);

    // A clock that steps back (last tick ends before the first): no span, no rate, never a negative span.
    PreviewTiming back;
    back.onBegin(1.0);
    back.onTick(2000.0, 2005.0);
    back.onTick(2000.0, 2001.0);
    CHECK(back.firstTickMs == 2005.0 && back.lastTickMs == 2001.0);
    CHECK(back.spanMs() == 0.0 && back.rateHz(2) == 0.0 && back.rateHz(10) == 0.0);
}

} // namespace

void runPreviewRulesTests()
{
    RUN_TEST(testPreviewBeginBlockReason);
    RUN_TEST(testPreviewHeldReason);
    RUN_TEST(testRecheckPreview);
    RUN_TEST(testPreviewTiming);
}
