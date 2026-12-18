#include "check.h"
#include "start_color.h"

#include <climits>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace custom::logic;

// A world of fake tracks and events (any distinct address is a handle), answering ColorFacts from tables and
// logging every question in order.
struct FakeFacts final : ColorFacts {
    bool                           palette = true;
    std::vector<uint32_t>          colors;                 // palette slots
    std::map<const void*, uint32_t> direct;                // 'Colr'
    std::map<const void*, int32_t>  slotOf;                // 'Farb'
    std::map<const void*, void*>    trackOf;               // event -> track
    std::map<const void*, uint32_t> trackCtl;              // uncoloured track -> controller colour
    std::map<const void*, uint32_t> trackDef;              // track -> default colour
    void*                          selEvent = nullptr;
    void*                          selTrack = nullptr;
    bool                           infoOk = false;
    uint32_t                       info = 0;
    int32_t                        tag1 = -1;
    int32_t                        ctrlIdx = INT32_MIN;
    void*                          ctrlEvent = nullptr;
    bool                           ctrlResolvedOk = false;
    uint32_t                       ctrlResolved = 0;
    std::map<int32_t, uint32_t>    selectColor;            // Add Track palette interface getColor
    uint32_t                       skin = 0xFF90A0B0u;
    std::vector<std::string>       calls;

    bool has(const char* name) const
    {
        for (const std::string& c : calls) {
            if (c == name) return true;
        }
        return false;
    }
    int count(const char* name) const
    {
        int n = 0;
        for (const std::string& c : calls) n += (c == name);
        return n;
    }

    bool hasPalette() override { calls.push_back("hasPalette"); return palette; }
    int32_t paletteCount() override { calls.push_back("paletteCount"); return static_cast<int32_t>(colors.size()); }
    uint32_t paletteArgb(int32_t idx) override
    {
        calls.push_back("paletteArgb");
        return (idx >= 0 && static_cast<size_t>(idx) < colors.size()) ? colors[static_cast<size_t>(idx)] : 0xFF808080u;
    }
    bool directColor(void* obj, uint32_t& argb) override
    {
        calls.push_back("directColor");
        auto it = direct.find(obj);
        if (it == direct.end()) return false;
        argb = it->second;
        return true;
    }
    bool colorSlot(void* obj, int32_t& idx) override
    {
        calls.push_back("colorSlot");
        auto it = slotOf.find(obj);
        if (it == slotOf.end()) return false;
        idx = it->second;
        return true;
    }
    void* trackOfEvent(void* ev) override
    {
        calls.push_back("trackOfEvent");
        auto it = trackOf.find(ev);
        return it == trackOf.end() ? nullptr : it->second;
    }
    bool trackControllerColor(void* track, uint32_t& argb) override
    {
        calls.push_back("trackControllerColor");
        auto it = trackCtl.find(track);
        if (it == trackCtl.end()) return false;
        argb = it->second;
        return true;
    }
    bool trackDefaultColor(void* track, uint32_t& argb) override
    {
        calls.push_back("trackDefaultColor");
        auto it = trackDef.find(track);
        if (it == trackDef.end()) return false;
        argb = it->second;
        return true;
    }
    void* firstSelectedEvent() override { calls.push_back("firstSelectedEvent"); return selEvent; }
    void* firstSelectedTrack() override { calls.push_back("firstSelectedTrack"); return selTrack; }
    bool trackInfoColor(uint32_t& argb) override
    {
        calls.push_back("trackInfoColor");
        if (!infoOk) return false;
        argb = info;
        return true;
    }
    int32_t entry1Tag1() override { calls.push_back("entry1Tag1"); return tag1; }
    int32_t controllerIndex() override { calls.push_back("controllerIndex"); return ctrlIdx; }
    void* controllerEvent() override { calls.push_back("controllerEvent"); return ctrlEvent; }
    bool controllerResolvedColor(uint32_t& argb) override
    {
        calls.push_back("controllerResolvedColor");
        if (!ctrlResolvedOk) return false;
        argb = ctrlResolved;
        return true;
    }
    bool selectColorAt(int32_t idx, uint32_t& argb) override
    {
        calls.push_back("selectColorAt");
        auto it = selectColor.find(idx);
        if (it == selectColor.end()) return false;
        argb = it->second;
        return true;
    }
    uint32_t eventBackDefault() override { calls.push_back("eventBackDefault"); return skin; }
};

// Handles.
char gEvA, gEvB, gTrkA, gTrkB, gTrkC;

constexpr uint32_t kGrey = 0xFF808080u;
constexpr uint32_t kSkin = 0xFF90A0B0u;
// A skin colour that is not the built-in default: a fallback that returns kEventBackDefaultArgb instead of asking the
// facts (Cubase's skin changes with the colour scheme) is caught by it.
constexpr uint32_t kSkinOther = 0xFF102030u;

void testDefaults()
{
    CHECK(kFallbackStartArgb == 0xFF808080u);
    CHECK(kEventBackDefaultArgb == 0xFF90A0B0u);
}

void testResolvedColorOfTrack()
{
    uint32_t out = 0xDEADBEEFu;
    int32_t slot = 77;

    // No track: false, slot reset, colour untouched, nothing asked.
    {
        FakeFacts f;
        CHECK(!resolvedColorOfTrack(f, nullptr, out, slot) && slot == -1 && out == 0xDEADBEEFu && f.calls.empty());
    }
    // Direct 'Colr' wins over a slot and the controller; the slot is not reported.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.direct[&gTrkA] = 0xFF123456u;
        f.slotOf[&gTrkA] = 1;
        f.trackCtl[&gTrkA] = 0xFF654321u;
        slot = 55;
        CHECK(resolvedColorOfTrack(f, &gTrkA, out, slot) && out == 0xFF123456u && slot == -1);
        CHECK(!f.has("colorSlot") && !f.has("trackControllerColor"));
    }
    // 'Farb' slot with a palette: the palette colour and the slot.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.slotOf[&gTrkA] = 1;
        CHECK(resolvedColorOfTrack(f, &gTrkA, out, slot) && out == 0xFF000002u && slot == 1);
        f.slotOf[&gTrkA] = 0;                                    // slot 0 counts (>= 0)
        CHECK(resolvedColorOfTrack(f, &gTrkA, out, slot) && out == 0xFF000001u && slot == 0);
    }
    // A slot below 0, or a slot with no palette, falls through to the controller; no controller: false.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.slotOf[&gTrkA] = -1;
        f.trackCtl[&gTrkA] = 0xFF778899u;
        CHECK(resolvedColorOfTrack(f, &gTrkA, out, slot) && out == 0xFF778899u && slot == -1);
        f.palette = false;
        f.slotOf[&gTrkA] = 0;
        CHECK(resolvedColorOfTrack(f, &gTrkA, out, slot) && out == 0xFF778899u && slot == -1);
        f.trackCtl.clear();
        out = 0xCAFEF00Du;
        CHECK(!resolvedColorOfTrack(f, &gTrkA, out, slot) && out == 0xCAFEF00Du && slot == -1);
    }
}

void testEntry1StartEvents()
{
    // The first selected event decides: its own colour.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.selEvent = &gEvA;
        f.direct[&gEvA] = 0xFF010203u;
        f.slotOf[&gEvA] = 1;
        f.selTrack = &gTrkA;
        CHECK(resolveEntry1Start(f) == 0xFF010203u);
        CHECK(!f.has("firstSelectedTrack") && !f.has("trackInfoColor") && !f.has("entry1Tag1"));
    }
    // Its slot, with a palette.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.selEvent = &gEvA;
        f.slotOf[&gEvA] = 1;
        CHECK(resolveEntry1Start(f) == 0xFF000002u);
        f.slotOf[&gEvA] = 0;
        CHECK(resolveEntry1Start(f) == 0xFF000001u);
    }
    // No own colour: its track's colour; a slot below 0 or no palette counts as no own colour.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;
        f.direct[&gTrkA] = 0xFF445566u;
        CHECK(resolveEntry1Start(f) == 0xFF445566u);
        f.slotOf[&gEvA] = -1;
        CHECK(resolveEntry1Start(f) == 0xFF445566u);
        f.slotOf[&gEvA] = 0;
        f.palette = false;
        CHECK(resolveEntry1Start(f) == 0xFF445566u);
    }
    // The track has only a slot / only a controller colour.
    {
        FakeFacts f;
        f.colors = { 0xFF0000AAu, 0xFF0000BBu };
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;
        f.slotOf[&gTrkA] = 1;
        CHECK(resolveEntry1Start(f) == 0xFF0000BBu);
        f.slotOf.clear();
        f.trackCtl[&gTrkA] = 0xFF00CC00u;
        CHECK(resolveEntry1Start(f) == 0xFF00CC00u);
    }
    // The track resolves nothing, or the event has no track: the skin default, and the selected-track / info /
    // tag-1 fallbacks are not consulted (the event decided).
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;
        f.selTrack = &gTrkB;
        f.direct[&gTrkB] = 0xFF999999u;
        f.infoOk = true;
        f.info = 0xFF888888u;
        f.tag1 = 0;
        CHECK(resolveEntry1Start(f) == kSkin);
        CHECK(!f.has("firstSelectedTrack") && !f.has("trackInfoColor") && !f.has("entry1Tag1"));
        f.calls.clear();
        f.trackOf.clear();
        CHECK(resolveEntry1Start(f) == kSkin);
        f.skin = 0xFF102030u;                                   // the skin value is whatever the fact says
        CHECK(resolveEntry1Start(f) == 0xFF102030u);
    }
    // The call order inside the event path.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;
        f.trackCtl[&gTrkA] = 0xFF00CC00u;
        resolveEntry1Start(f);
        const std::vector<std::string> expect = { "firstSelectedEvent", "directColor", "colorSlot", "trackOfEvent",
                                                  "directColor", "colorSlot", "trackControllerColor" };
        CHECK(f.calls == expect);
    }
}

void testEntry1StartTracksAndFallbacks()
{
    // No event selection: the first selected track.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.selTrack = &gTrkA;
        f.direct[&gTrkA] = 0xFF5A5A5Au;
        CHECK(resolveEntry1Start(f) == 0xFF5A5A5Au);
        CHECK(!f.has("trackInfoColor"));
        f.direct.clear();
        f.slotOf[&gTrkA] = 1;
        CHECK(resolveEntry1Start(f) == 0xFF000002u);
        f.slotOf.clear();
        f.trackCtl[&gTrkA] = 0xFF123123u;
        CHECK(resolveEntry1Start(f) == 0xFF123123u);
    }
    // The track resolves nothing: the public trackList / trackInfo colour.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.selTrack = &gTrkA;
        f.infoOk = true;
        f.info = 0xFF0A0B0Cu;
        CHECK(resolveEntry1Start(f) == 0xFF0A0B0Cu);
        CHECK(!f.has("entry1Tag1"));
        f.selTrack = nullptr;                                    // no selected track at all: same fallback
        CHECK(resolveEntry1Start(f) == 0xFF0A0B0Cu);
    }
    // Then the cached tag-1 slot: in range, at the last slot, at count (out of range), negative.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u, 0xFF000003u };
        f.tag1 = 1;
        CHECK(resolveEntry1Start(f) == 0xFF000002u);
        f.tag1 = 2;                                              // count - 1: still in range
        CHECK(resolveEntry1Start(f) == 0xFF000003u);
        f.tag1 = 0;
        CHECK(resolveEntry1Start(f) == 0xFF000001u);
        f.tag1 = 3;                                              // count: out of range -> slot 0
        CHECK(resolveEntry1Start(f) == 0xFF000001u);
        f.tag1 = -1;                                             // negative -> slot 0
        CHECK(resolveEntry1Start(f) == 0xFF000001u);
        f.tag1 = INT32_MIN;                                      // unreadable -> slot 0
        CHECK(resolveEntry1Start(f) == 0xFF000001u);
    }
    // The palette is only asked for its count where the tag can be in range.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.tag1 = -1;
        resolveEntry1Start(f);
        CHECK(f.count("paletteCount") == 1);                     // only the slot-0 check
        f.calls.clear();
        f.tag1 = 1;
        resolveEntry1Start(f);
        CHECK(f.count("paletteCount") == 1 && f.count("paletteArgb") == 1);
    }
    // Slot 0 is the last resort for any non-empty palette, also a single-colour one.
    {
        FakeFacts f;
        f.colors = { 0xFF0000AAu };
        f.tag1 = -1;
        CHECK(resolveEntry1Start(f) == 0xFF0000AAu);
        f.tag1 = 1;                                              // == count: out of range
        CHECK(resolveEntry1Start(f) == 0xFF0000AAu);
        f.tag1 = 0;
        CHECK(resolveEntry1Start(f) == 0xFF0000AAu);
    }
    // Nothing at all: no palette, or an empty one -> grey.
    {
        FakeFacts f;
        CHECK(resolveEntry1Start(f) == kGrey);                   // empty palette
        CHECK(!f.has("paletteArgb"));                            // slot 0 of an empty palette is never read
        f.colors = { 0xFF000001u };
        f.palette = false;
        f.tag1 = 0;
        f.calls.clear();
        CHECK(resolveEntry1Start(f) == kGrey);                   // no palette
        CHECK(!f.has("paletteCount") && !f.has("paletteArgb"));
    }
    // The order of the fallback path.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.selTrack = &gTrkA;
        f.tag1 = 0;
        resolveEntry1Start(f);
        const std::vector<std::string> expect = { "firstSelectedEvent", "firstSelectedTrack", "directColor",
                                                  "colorSlot", "trackControllerColor", "trackInfoColor", "entry1Tag1",
                                                  "hasPalette", "paletteCount", "paletteArgb" };
        CHECK(f.calls == expect);
    }
}

void testEntry1Default()
{
    // Event mode: the event's track colour.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;
        f.direct[&gTrkA] = 0xFF1A2B3Cu;
        f.selTrack = &gTrkB;
        f.trackDef[&gTrkB] = 0xFF666666u;
        CHECK(resolveEntry1DefaultColor(f) == 0xFF1A2B3Cu);
        CHECK(!f.has("firstSelectedTrack") && !f.has("trackDefaultColor"));
        // The event's own colour is not looked at (stale before the action): only the track's.
        f.direct[&gEvA] = 0xFFAAAAAAu;
        f.slotOf[&gEvA] = 0;
        CHECK(resolveEntry1DefaultColor(f) == 0xFF1A2B3Cu);
        f.direct.erase(&gTrkA);
        f.slotOf[&gTrkA] = 1;
        CHECK(resolveEntry1DefaultColor(f) == 0xFF000002u);
        f.slotOf.clear();
        f.trackCtl[&gTrkA] = 0xFF3C2B1Au;
        CHECK(resolveEntry1DefaultColor(f) == 0xFF3C2B1Au);
    }
    // Event mode, track unresolved or unknown: the skin default.
    {
        FakeFacts f;
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;
        CHECK(resolveEntry1DefaultColor(f) == kSkin);
        f.trackOf.clear();
        CHECK(resolveEntry1DefaultColor(f) == kSkin);
    }
    // ... and it is the skin's colour as the facts report it, not the built-in default.
    {
        FakeFacts f;
        f.skin = kSkinOther;
        f.selEvent = &gEvA;
        f.trackOf[&gEvA] = &gTrkA;                               // the track resolves nothing
        CHECK(resolveEntry1DefaultColor(f) == kSkinOther);
        CHECK(f.count("eventBackDefault") == 1);
        f.trackOf.clear();                                       // the event has no track
        f.calls.clear();
        CHECK(resolveEntry1DefaultColor(f) == kSkinOther);
        CHECK(f.count("eventBackDefault") == 1);
    }
    // Track mode: the track's default colour; none -> skin default.
    {
        FakeFacts f;
        f.selTrack = &gTrkA;
        f.trackDef[&gTrkA] = 0xFF6A6A6Au;
        f.direct[&gTrkA] = 0xFFFFFFFFu;                          // stale colour: not used
        CHECK(resolveEntry1DefaultColor(f) == 0xFF6A6A6Au);
        f.trackDef.clear();
        CHECK(resolveEntry1DefaultColor(f) == kSkin);
        f.selTrack = nullptr;
        CHECK(resolveEntry1DefaultColor(f) == kSkin);
        CHECK(!f.has("trackInfoColor") && !f.has("entry1Tag1"));
    }
    // ... the skin's colour as the facts report it (track without a default, then no selected track at all).
    {
        FakeFacts f;
        f.skin = kSkinOther;
        f.selTrack = &gTrkA;
        CHECK(resolveEntry1DefaultColor(f) == kSkinOther);
        CHECK(f.count("eventBackDefault") == 1);
        f.selTrack = nullptr;
        f.calls.clear();
        CHECK(resolveEntry1DefaultColor(f) == kSkinOther);
        CHECK(f.count("eventBackDefault") == 1);
    }
}

void testEntryStartApplyAndNone()
{
    // Entry 1: Entry 1's start colour, never a white-framed slot.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.tag1 = 1;
        f.ctrlIdx = 1;
        uint32_t argb = 0;
        int32_t slot = 9;
        resolveEntryStart(EntryKind::Apply, f, argb, slot);
        CHECK(argb == 0xFF000002u && slot == -1 && !f.has("controllerIndex"));
    }
    // A declined popup kind: grey, no slot, but the index is still read (as the old code did).
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.ctrlIdx = 0;
        uint32_t argb = 0;
        int32_t slot = 9;
        resolveEntryStart(EntryKind::None, f, argb, slot);
        CHECK(argb == kGrey && slot == 0 && f.has("controllerIndex"));
        CHECK(f.calls.size() == 1);
    }
}

void testEntryStartTrack()
{
    uint32_t argb = 0;
    int32_t slot = 9;
    // The controller's resolved colour wins; the slot is the controller's index.
    {
        FakeFacts f;
        f.colors.assign(131, 0xFF000001u);
        f.colors[130] = 0xFF00AA00u;
        f.ctrlIdx = 130;
        f.ctrlResolvedOk = true;
        f.ctrlResolved = 0xFF77AA77u;
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == 0xFF77AA77u && slot == 130 && !f.has("paletteArgb"));
    }
    // No resolved colour: the palette slot.
    {
        FakeFacts f;
        f.colors.assign(131, 0xFF000001u);
        f.colors[130] = 0xFF00AA00u;
        f.ctrlIdx = 130;
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == 0xFF00AA00u && slot == 130);
        f.ctrlIdx = 0;                                           // slot 0 counts
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == 0xFF000001u && slot == 0);
    }
    // Default (-1) or unreadable index: the slot is -1; no palette lookup; grey when nothing resolves.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.ctrlIdx = -1;
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == kGrey && slot == -1 && !f.has("paletteArgb"));
        f.ctrlIdx = INT32_MIN;
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == kGrey && slot == -1);
        f.ctrlResolvedOk = true;
        f.ctrlResolved = 0xFF204060u;
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == 0xFF204060u && slot == -1);
    }
    // No palette: grey even with an index; the palette is not read (it would show a colour at slot 3 here).
    {
        FakeFacts f;
        f.colors.assign(8, 0xFF00AA00u);
        f.palette = false;
        f.ctrlIdx = 3;
        resolveEntryStart(EntryKind::Track, f, argb, slot);
        CHECK(argb == kGrey && slot == 3);
        CHECK(!f.has("paletteArgb") && !f.has("paletteCount"));
    }
}

void testEntryStartEvent()
{
    uint32_t argb = 0;
    int32_t slot = 9;
    // An event with its own 'Colr': first, whatever its index says.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.ctrlEvent = &gEvA;
        f.direct[&gEvA] = 0xFF0F1E2Du;
        f.ctrlIdx = 0;
        f.ctrlResolvedOk = true;
        f.ctrlResolved = 0xFF111111u;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == 0xFF0F1E2Du && slot == 0 && !f.has("controllerResolvedColor"));
    }
    // Slot 0 is a coloured event too: no track lookup, the slot is 0.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.ctrlEvent = &gEvA;
        f.ctrlIdx = 0;
        f.trackOf[&gEvA] = &gTrkA;
        f.direct[&gTrkA] = 0xFF334455u;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == 0xFF000001u && slot == 0 && !f.has("trackOfEvent"));
        f.ctrlResolvedOk = true;
        f.ctrlResolved = 0xFF111111u;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == 0xFF111111u && slot == 0);
    }
    // A coloured event (index >= 0): the controller's resolved colour, else the palette slot.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.ctrlEvent = &gEvA;
        f.ctrlIdx = 1;
        f.ctrlResolvedOk = true;
        f.ctrlResolved = 0xFF111111u;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == 0xFF111111u && slot == 1);
        f.ctrlResolvedOk = false;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == 0xFF000002u && slot == 1);
        f.palette = false;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kGrey && slot == 1);
        CHECK(!f.has("trackOfEvent"));
    }
    // An uncoloured event (index < 0): its track's colour (the controller would resolve black), slot -1.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.ctrlEvent = &gEvA;
        f.ctrlIdx = -1;
        f.ctrlResolvedOk = true;
        f.ctrlResolved = 0xFF000000u;                            // never used here
        f.trackOf[&gEvA] = &gTrkA;
        f.direct[&gTrkA] = 0xFF334455u;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == 0xFF334455u && slot == -1 && !f.has("controllerResolvedColor"));
    }
    // Uncoloured event, its track unresolved / unknown / no event at all: the skin default.
    {
        FakeFacts f;
        f.ctrlEvent = &gEvA;
        f.ctrlIdx = -1;
        f.trackOf[&gEvA] = &gTrkA;
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkin && slot == -1);
        f.trackOf.clear();
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkin && slot == -1);
        f.ctrlEvent = nullptr;
        f.calls.clear();
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkin && slot == -1);
        CHECK(!f.has("directColor") && !f.has("trackOfEvent"));  // no event: no event question asked
        f.ctrlIdx = INT32_MIN;                                   // unreadable index: like uncoloured
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkin && slot == -1);
    }
    // ... and it is the skin's colour as the facts report it, not the built-in default.
    {
        FakeFacts f;
        f.skin = kSkinOther;
        f.ctrlEvent = &gEvA;
        f.ctrlIdx = -1;
        f.trackOf[&gEvA] = &gTrkA;                               // the track resolves nothing
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkinOther && slot == -1 && f.count("eventBackDefault") == 1);
        f.trackOf.clear();                                       // the event has no track
        f.calls.clear();
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkinOther && slot == -1 && f.count("eventBackDefault") == 1);
        f.ctrlEvent = nullptr;                                   // no event at all
        f.calls.clear();
        resolveEntryStart(EntryKind::Event, f, argb, slot);
        CHECK(argb == kSkinOther && slot == -1 && f.count("eventBackDefault") == 1);
    }
}

void testEntryStartSelect()
{
    uint32_t argb = 0;
    int32_t slot = 9;
    // Add Track: the palette slot.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.ctrlIdx = 1;
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == 0xFF000002u && slot == 1 && !f.has("selectColorAt"));
        f.ctrlIdx = 0;
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == 0xFF000001u && slot == 0);
    }
    // Default (-1): the palette interface's colour at -1, forced opaque.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        f.ctrlIdx = -1;
        f.selectColor[-1] = 0xFFFFFFFFu;
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == 0xFFFFFFFFu && slot == -1);
        f.selectColor[-1] = 0x00112233u;                         // alpha forced to FF
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == 0xFF112233u && slot == -1);
        f.selectColor.clear();                                   // the call fails: grey
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == kGrey && slot == -1);
        f.ctrlIdx = INT32_MIN;                                   // unreadable index: asked with that value
        f.selectColor[INT32_MIN] = 0xFF445566u;
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == 0xFF445566u && slot == -1);
    }
    // No palette: grey, nothing asked.
    {
        FakeFacts f;
        f.palette = false;
        f.ctrlIdx = 1;
        resolveEntryStart(EntryKind::Select, f, argb, slot);
        CHECK(argb == kGrey && slot == 1 && !f.has("selectColorAt") && !f.has("paletteArgb"));
    }
}

void testResolveFollowedColor()
{
    // Colorize: Default -> what Default turns the selection into.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.selTrack = &gTrkA;
        f.trackDef[&gTrkA] = 0xFF6A6A6Au;
        CHECK(resolveFollowedColor(EntryKind::Apply, f, -1, true) == 0xFF6A6A6Au);
        CHECK(resolveFollowedColor(EntryKind::Apply, f, 1, true) == 0xFF6A6A6Au);    // the index is ignored
    }
    // Colorize: a swatch in range -> its colour (without asking the selection).
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u, 0xFF000003u };
        CHECK(resolveFollowedColor(EntryKind::Apply, f, 0, false) == 0xFF000001u);
        CHECK(resolveFollowedColor(EntryKind::Apply, f, 2, false) == 0xFF000003u);    // count - 1
        CHECK(!f.has("firstSelectedEvent"));
    }
    // Out of range (== count), negative, or no palette -> Entry 1's start colour.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u, 0xFF000003u };
        f.selTrack = &gTrkA;
        f.direct[&gTrkA] = 0xFF909090u;
        CHECK(resolveFollowedColor(EntryKind::Apply, f, 3, false) == 0xFF909090u);
        CHECK(resolveFollowedColor(EntryKind::Apply, f, -1, false) == 0xFF909090u);
        CHECK(resolveFollowedColor(EntryKind::Apply, f, INT32_MIN, false) == 0xFF909090u);
        f.palette = false;
        CHECK(resolveFollowedColor(EntryKind::Apply, f, 1, false) == 0xFF909090u);
    }
    // The palette count is asked only for a non-negative index with a palette.
    {
        FakeFacts f;
        f.colors = { 0xFF000001u };
        resolveFollowedColor(EntryKind::Apply, f, -1, false);
        CHECK(f.count("paletteCount") == 1);                      // only Entry 1's own slot-0 check
        f.calls.clear();
        resolveFollowedColor(EntryKind::Apply, f, 0, false);
        CHECK(f.count("paletteCount") == 1 && f.count("paletteArgb") == 1 && !f.has("firstSelectedEvent"));
    }
    // The other popups: their start colour rules (the index is read from the controller, not the argument).
    {
        FakeFacts f;
        f.colors = { 0xFF000001u, 0xFF000002u };
        f.ctrlIdx = 1;
        CHECK(resolveFollowedColor(EntryKind::Track, f, 0, false) == 0xFF000002u);
        CHECK(resolveFollowedColor(EntryKind::Select, f, 0, true) == 0xFF000002u);
        f.ctrlEvent = &gEvB;
        f.direct[&gEvB] = 0xFF0A0A0Au;
        CHECK(resolveFollowedColor(EntryKind::Event, f, -1, true) == 0xFF0A0A0Au);
        CHECK(resolveFollowedColor(EntryKind::None, f, 1, false) == kGrey);
    }
}

} // namespace

void runStartColorTests()
{
    RUN_TEST(testDefaults);
    RUN_TEST(testResolvedColorOfTrack);
    RUN_TEST(testEntry1StartEvents);
    RUN_TEST(testEntry1StartTracksAndFallbacks);
    RUN_TEST(testEntry1Default);
    RUN_TEST(testEntryStartApplyAndNone);
    RUN_TEST(testEntryStartTrack);
    RUN_TEST(testEntryStartEvent);
    RUN_TEST(testEntryStartSelect);
    RUN_TEST(testResolveFollowedColor);
}
