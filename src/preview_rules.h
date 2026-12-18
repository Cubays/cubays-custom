#pragma once

#include <cstdint>

#include "custom_logic.h"

// Live-preview decisions that sit around PreviewState (custom_logic.h): whether a preview may begin, whether
// the gate holds it, whether a showing preview is still valid, and the timing figures its end logs. Standard
// library only: no Cubase, no Windows header, no SDK. Time and Cubase state are passed in; the checks that ask
// Cubase are callables, run only where the old inline code ran them.

namespace custom::logic {

// Why a preview cannot begin, or null when it can. Checked in this order: the popup has a project root; that
// root is the active project's; Cubase's open-project list still contains it; the popup's window is known (the
// subclass and input hook that restore before swatch, Default, outside clicks and key commands need it).
// rootIsActive() runs only with a root, rootIsOpen() only when the root is the active one. The returned text
// is what the popup logs, once.
template <class RootIsActive, class RootIsOpen>
const char* previewBeginBlockReason(bool hasRoot, RootIsActive&& rootIsActive, RootIsOpen&& rootIsOpen,
                                    bool popupWindowKnown)
{
    return !hasRoot                ? "no project root"
         : !rootIsActive()         ? "popup belongs to an inactive project"
         : !rootIsOpen()           ? "project list not readable"
         : !popupWindowKnown       ? "popup window not known"
         : nullptr;
}

// Why the live-preview gate is closed, or null when it is open (see PreviewEngagement): the user's last input
// was outside the popup, or Cubase is not the foreground application. cubaseInForeground() runs only while
// the popup is engaged.
template <class CubaseInForeground>
const char* previewHeldReason(const PreviewEngagement& engagement, CubaseInForeground&& cubaseInForeground)
{
    if (!engagement.engaged) return "input outside the popup";
    if (!engagement.allowsPreview(cubaseInForeground())) return "Cubase not in front";
    return nullptr;
}

enum class PreviewRecheck {
    Keep,                // the preview stays (or was already ended by a closed gate)
    EndProjectChanged,   // restore: its project is no longer the active one, or the popup's project changed
    EndSelectionChanged, // restore: Colorize's selection changed under the preview
};

// The poll-tick check of a showing preview, in this order (a callable runs only when the checks before it
// passed):
//   - no preview is showing: Keep;
//   - the preview's project is no longer the active one (activeRoot()): EndProjectChanged;
//   - the live-preview gate is closed (gateOpen(); it also ends the preview itself): Keep;
//   - not a Colorize popup with a controller (`checkSelection` false): Keep;
//   - the popup's project (popupRoot()) is gone or is another one: EndProjectChanged;
//   - Colorize's selection differs from the one the preview started on (selectionChanged()): EndSelectionChanged.
template <class ActiveRoot, class GateOpen, class PopupRoot, class SelectionChanged>
PreviewRecheck recheckPreview(bool previewActive, const void* previewRoot, bool checkSelection,
                              ActiveRoot&& activeRoot, GateOpen&& gateOpen, PopupRoot&& popupRoot,
                              SelectionChanged&& selectionChanged)
{
    if (!previewActive) return PreviewRecheck::Keep;
    if (previewRoot != activeRoot()) return PreviewRecheck::EndProjectChanged;
    if (!gateOpen()) return PreviewRecheck::Keep;
    if (!checkSelection) return PreviewRecheck::Keep;
    const void* root = popupRoot();
    if (!root || root != previewRoot) return PreviewRecheck::EndProjectChanged;
    if (selectionChanged()) return PreviewRecheck::EndSelectionChanged;
    return PreviewRecheck::Keep;
}

// Timing figures of one preview, in milliseconds, for the log line at its end. Times come from the caller
// (a monotonic clock); nothing here reads a clock.
struct PreviewTiming {
    double   beginMs = 0.0;     // how long Begin took
    double   firstTickMs = 0.0; // clock at the end of the first tick (0 = none yet)
    double   lastTickMs = 0.0;  // clock at the end of the latest tick
    double   sumTickMs = 0.0;   // sum of tick durations
    double   maxTickMs = 0.0;   // longest tick
    uint64_t listNotifyCount = 0;

    // A successful Begin: its duration; the tick figures start over; the Begin itself did one list notify.
    void onBegin(double durationMs);
    // One tick that started at startMs and ended at endMs.
    void onTick(double startMs, double endMs);
    // One more list notify (a full tick or a deferred flush).
    void onListNotify() { ++listNotifyCount; }

    // First tick to last tick, 0 with fewer than two distinct ticks.
    double spanMs() const;
    // Tick rate over that span: `ticks` ticks include the first, so (ticks - 1) intervals; 0 below two ticks or
    // without a span.
    double rateHz(uint64_t ticks) const;
    // Mean tick duration over `ticks` ticks, 0 for none.
    double avgMs(uint64_t ticks) const;
};

} // namespace custom::logic
