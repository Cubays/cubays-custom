#pragma once

#include <cstdint>

#include "popup_rules.h"

// What the picker shows when a colour popup opens, and what it follows afterwards (a swatch or Default click
// while the popup stays open): the order in which colour sources are tried for each popup kind. Standard
// library only: no Cubase, no Windows header, no SDK. Every read of Cubase's state goes through ColorFacts;
// the rules call a fact only where the old inline code read it, in the same order, so an implementation can
// rely on that (the event-selection iterator of firstSelectedEvent, for one, is created and released inside it).

namespace custom::logic {

// The colour a popup shows when no source resolves (opaque mid grey).
inline constexpr uint32_t kFallbackStartArgb = 0xFF808080u;

// Cubase's skin colour "eventBackDefault" when the host cannot supply it.
inline constexpr uint32_t kEventBackDefaultArgb = 0xFF90A0B0u;

// The reads the start-colour rules need. Colours are opaque 0xFFRRGGBB. `obj` / `track` / `ev` are opaque
// handles of Cubase objects (a track or an event); a rule only passes back a handle it got from a fact.
class ColorFacts {
public:
    virtual ~ColorFacts() = default;

    // The popup's palette: whether there is one, its slot count (negative when unreadable), a slot's colour
    // (a fixed grey when the read fails).
    virtual bool hasPalette() = 0;
    virtual int32_t paletteCount() = 0;
    virtual uint32_t paletteArgb(int32_t idx) = 0;

    // A track or event: its direct 'Colr' colour, its 'Farb' palette slot (either false when it has none).
    virtual bool directColor(void* obj, uint32_t& argb) = 0;
    virtual bool colorSlot(void* obj, int32_t& idx) = 0;
    // The track an event sits on, null when unknown.
    virtual void* trackOfEvent(void* ev) = 0;
    // An uncoloured track's colour as its own colour controller resolves it; its default colour.
    virtual bool trackControllerColor(void* track, uint32_t& argb) = 0;
    virtual bool trackDefaultColor(void* track, uint32_t& argb) = 0;

    // Entry 1 (Colorize): the first event of the focused view's selection (null when that view has no
    // selection), the first selected track, the public trackList / trackInfo fallback, the popup's cached
    // tag-1 slot.
    virtual void* firstSelectedEvent() = 0;
    virtual void* firstSelectedTrack() = 0;
    virtual bool trackInfoColor(uint32_t& argb) = 0;
    virtual int32_t entry1Tag1() = 0;

    // Entries 2-4: the controller's current slot (INT32_MIN when unreadable), the event it targets (Entry 3),
    // the colour its own controller resolves (false when it cannot), the colour at a slot as the Add Track
    // popup's palette interface reports it (packed ARGB; false when the call fails).
    virtual int32_t controllerIndex() = 0;
    virtual void* controllerEvent() = 0;
    virtual bool controllerResolvedColor(uint32_t& argb) = 0;
    virtual bool selectColorAt(int32_t idx, uint32_t& argb) = 0;

    // The skin's default event colour.
    virtual uint32_t eventBackDefault() = 0;
};

// A track's colour: direct 'Colr', then its 'Farb' slot, then the colour its controller resolves. On success
// writes outArgb and returns true (outSlot is the palette slot when it came from one, else -1); a null track
// or no source leaves outArgb untouched.
bool resolvedColorOfTrack(ColorFacts& f, void* track, uint32_t& outArgb, int32_t& outSlot);

// Entry 1's start colour: the first selected event decides (its own colour, its slot, its track, then the
// skin default, even when nothing resolves); with no event selection the first selected track; then the
// public trackList / trackInfo colour; then the cached tag-1 slot; then slot 0; else grey.
uint32_t resolveEntry1Start(ColorFacts& f);

// What Entry 1's Default turns the selection into, without reading the stale pre-action colour: an event's
// track colour (event mode), or a track's default colour; the skin default when neither resolves.
uint32_t resolveEntry1DefaultColor(ColorFacts& f);

// The start colour of any popup kind, and the slot that popup shows with its white frame (-1: none).
void resolveEntryStart(EntryKind kind, ColorFacts& f, uint32_t& outArgb, int32_t& outTargetSlot);

// The colour a followed slot (or Default, `isDefaultAction`) shows in the picker.
uint32_t resolveFollowedColor(EntryKind kind, ColorFacts& f, int32_t idx, bool isDefaultAction);

} // namespace custom::logic
