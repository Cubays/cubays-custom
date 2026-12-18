#include "start_color.h"

namespace custom::logic {

bool resolvedColorOfTrack(ColorFacts& f, void* track, uint32_t& outArgb, int32_t& outSlot)
{
    outSlot = -1;
    if (!track) return false;
    uint32_t directArgb = 0;
    if (f.directColor(track, directArgb)) {
        outArgb = directArgb;
        return true;
    }
    int32_t idx = -1;
    if (f.colorSlot(track, idx) && idx >= 0 && f.hasPalette()) {
        outSlot = idx;
        outArgb = f.paletteArgb(idx);
        return true;
    }
    // Uncoloured track: its cached colour controller holds the resolved default colour.
    return f.trackControllerColor(track, outArgb);
}

uint32_t resolveEntry1Start(ColorFacts& f)
{
    uint32_t out = kFallbackStartArgb;

    // 1. The focused view's event selection.
    if (void* firstEv = f.firstSelectedEvent()) {
        uint32_t directArgb = 0;
        if (f.directColor(firstEv, directArgb)) return directArgb;
        int32_t firstIdx = -1;
        if (f.colorSlot(firstEv, firstIdx) && firstIdx >= 0 && f.hasPalette()) return f.paletteArgb(firstIdx);
        // Event has no own colour -> resolve start colour from its track.
        void* tev = f.trackOfEvent(firstEv);
        int32_t trackSlotUnused = -1;
        if (tev && resolvedColorOfTrack(f, tev, out, trackSlotUnused)) return out;
        return f.eventBackDefault();
    }

    // 2. Track mode: the first selected track.
    if (void* firstTrack = f.firstSelectedTrack()) {
        int32_t unusedSlot = -1;
        if (resolvedColorOfTrack(f, firstTrack, out, unusedSlot)) return out;
    }

    // 3. Fallback (e.g. right after Cubase start): public trackList/trackInfo, then tag 1, then slot 0.
    if (f.trackInfoColor(out)) return out;

    const int32_t tag1 = f.entry1Tag1();
    if (f.hasPalette() && tag1 >= 0 && tag1 < f.paletteCount()) return f.paletteArgb(tag1);
    if (f.hasPalette() && f.paletteCount() > 0) return f.paletteArgb(0);
    return out;
}

uint32_t resolveEntry1DefaultColor(ColorFacts& f)
{
    if (void* firstEv = f.firstSelectedEvent()) {
        // Event mode: "Set Event Color to Track" -> parent track's colour.
        void* tev = f.trackOfEvent(firstEv);
        uint32_t trkArgb = 0;
        int32_t unusedSlot = -1;
        if (tev && resolvedColorOfTrack(f, tev, trkArgb, unusedSlot)) return trkArgb;
        return f.eventBackDefault();
    }

    // Track mode: "Set Track Color to Default" -> track's default colour or eventBackDefault.
    if (void* firstTrack = f.firstSelectedTrack()) {
        uint32_t defArgb = 0;
        if (f.trackDefaultColor(firstTrack, defArgb)) return defArgb;
    }
    return f.eventBackDefault();
}

void resolveEntryStart(EntryKind kind, ColorFacts& f, uint32_t& outArgb, int32_t& outTargetSlot)
{
    outTargetSlot = -1;
    outArgb = kFallbackStartArgb;

    if (kind == EntryKind::Apply) {
        // Entry 1 (Colorize) never draws Cubase's white selection frame on any swatch,
        // so outTargetSlot stays -1 and the Delete / Replace buttons stay disabled.
        outArgb = resolveEntry1Start(f);
        return;
    }

    const int32_t idx = f.controllerIndex();
    outTargetSlot = (idx >= 0) ? idx : -1;

    if (kind == EntryKind::Track) {
        uint32_t resolved = 0;
        if (f.controllerResolvedColor(resolved)) {
            outArgb = resolved;
            return;
        }
        if (f.hasPalette() && idx >= 0) outArgb = f.paletteArgb(idx);
        return;
    }

    if (kind == EntryKind::Event) {
        // An event with its own direct 'Colr' attribute has colorIndex == -1; check 'Colr' first.
        void* ev = f.controllerEvent();
        if (ev) {
            uint32_t directArgb = 0;
            if (f.directColor(ev, directArgb)) {
                outArgb = directArgb;
                return;
            }
        }
        // For an uncoloured event (-1) the controller resolves black: resolve the start colour from the event's
        // parent track instead, while keeping outTargetSlot = -1 (no white frame).
        if (idx >= 0) {
            uint32_t resolved = 0;
            if (f.controllerResolvedColor(resolved)) {
                outArgb = resolved;
                return;
            }
            if (f.hasPalette()) outArgb = f.paletteArgb(idx);
            return;
        }
        if (ev) {
            void* tev = f.trackOfEvent(ev);
            if (tev) {
                int32_t trackSlotUnused = -1;
                if (resolvedColorOfTrack(f, tev, outArgb, trackSlotUnused)) return;
            }
        }
        outArgb = f.eventBackDefault();
        return;
    }

    if (kind == EntryKind::Select) {
        if (f.hasPalette() && idx >= 0) {
            outArgb = f.paletteArgb(idx);
            return;
        }
        if (f.hasPalette()) {
            // The palette interface returns packed 32-bit ARGB (0xFFFFFFFF for -1), matching the Add Track
            // controller's own colour spec.
            uint32_t argb = 0;
            if (f.selectColorAt(idx, argb)) outArgb = argb | 0xFF000000u;
        }
    }
}

uint32_t resolveFollowedColor(EntryKind kind, ColorFacts& f, int32_t idx, bool isDefaultAction)
{
    if (kind == EntryKind::Apply) {
        if (isDefaultAction) return resolveEntry1DefaultColor(f);
        if (f.hasPalette() && idx >= 0 && idx < f.paletteCount()) return f.paletteArgb(idx);
        return resolveEntry1Start(f);
    }
    uint32_t argb = kFallbackStartArgb;
    int32_t unusedSlot = -1;
    resolveEntryStart(kind, f, argb, unusedSlot);
    return argb;
}

} // namespace custom::logic
