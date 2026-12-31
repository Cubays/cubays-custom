// Custom mod 1.2.1: embeds Cubase's colour picker, hex input, OK / Cancel, and
// an always-shown Delete / Replace row into Cubase's four colour popups via the
// core gen-4 skin-extension API and the core colour services (cubays.exp.color,
// cubays.exp.color_popup, cubays.exp.skin: no Cubase internal is touched here),
// with live colour preview on tracks and events (entries 1-3) via the core's
// non-undoable direct 'Colr' preview, which restores losslessly on Cancel / Esc /
// click outside / OK / Delete / Replace / swatch click / selection change / error /
// hot reload. Hook-free (hot-reloadable): the only hooks are Win32 ones (a message
// hook and a popup window subclass). UI thread only.
// The figure behind events and notes is a feature of its own: figures.cpp.

#include <windows.h>
#include <commctrl.h>
#include <malloc.h>
#include <windowsx.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <cubays/cubays.h>
#include <cubays/service_color.h>
#include <cubays/service_color_popup.h>
#include <cubays/service_skin.h>

#include "custom_logic.h"
#include "figures.h"
#include "hex.h"
#include "palette_rules.h"
#include "popup_rules.h"
#include "preview_rules.h"
#include "start_color.h"

namespace {

const CuHost* H = nullptr;
HMODULE g_self = nullptr;

// The core colour services: every read and write of Cubase state goes through them. Looked up once in
// CubaysModMain; a table lives until Cubase exits.
const CuColorApi*      g_color = nullptr;
const CuColorPopupApi* g_popupApi = nullptr;
const CuSkinApi*       g_skin = nullptr;

// Registered handles (cleaned up in CubaysModExit; core also removes them on unload).
int g_extHandle = 0;
int g_pickerViewHandle = 0;
int g_buttonsViewHandle = 0;
int g_eventToken = 0;
int g_settingToken = 0;

// Timer window for model -> hex polling (only active while >= 1 popup is open).
constexpr wchar_t kMsgWndClass[] = L"CubaysCustomPollWnd";
constexpr UINT_PTR kPollTimerId = 1;
constexpr UINT kPollIntervalMs = 30;
constexpr UINT kMsgFaultCleanup = WM_APP + 0x43; // posted by the fault handlers; runs the cleanup on a fresh stack
HWND g_msgHwnd = nullptr;
bool g_pollRunning = false;

// Row controller value tags (kTagHex ... kTagReplace), the supported popup kinds, and the popup decisions
// built on them live in popup_rules.h (Cubase-free, tested offline).
using enum custom::logic::RowTag;
using custom::logic::EntryKind;
using custom::logic::entrySupportsLivePreview;

bool g_syncing = false;
bool g_exiting = false;
bool g_unloaded = false;
bool g_faulted = false;

// The colour services start only when the core verified every symbol they need (Edit History, palette remap,
// preview commands, hit-test), so once Custom runs, Delete / Replace and the live preview are available.
constexpr bool kUndoAndRemapReady = true;

// UI-thread WH_GETMESSAGE hook, installed while a preview-capable popup is open (see previewInputHookProc).
HHOOK g_previewInputHook = nullptr;
bool g_inPreviewInputHook = false;

void emergencyFaultCleanup();
void updatePreviewInputHook();

template <class Fn>
void runFaultGuardedImpl(Fn* fn)
{
    __try {
        (*fn)();
    } __finally {
        if (AbnormalTermination()) {
            emergencyFaultCleanup();
        }
    }
}

template <class Fn>
void runFaultGuarded(Fn&& fn)
{
    runFaultGuardedImpl(&fn);
}

// The contained fault being cleaned up (set in the handler, read by the deferred cleanup).
const char* g_faultWhere = nullptr;
DWORD g_faultCode = 0;
bool g_faultCleanupDone = false;

// For entry points called by Windows or Cubase directly (window/subclass procs, the input hook, IDependent
// updates): no core __except frame sits above them, so the fault is caught here. The handler only switches
// Custom off (emergencyFaultCleanup); the rest of the cleanup runs later on a fresh stack.
template <class Fn>
void runFaultContainedImpl(Fn* fn, const char* where)
{
    bool stackOverflow = false;
    __try {
        (*fn)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        stackOverflow = (GetExceptionCode() == EXCEPTION_STACK_OVERFLOW);
        if (!g_faulted) {
            g_faultWhere = where;
            g_faultCode = GetExceptionCode();
        }
        emergencyFaultCleanup();
    }
    // Gives the guard page back once the handler has run (not inside the filter or the handler).
    if (stackOverflow) _resetstkoflw();
}

template <class Fn>
void runFaultContained(const char* where, Fn&& fn)
{
    runFaultContainedImpl(&fn, where);
}

// ---------------------------------------------------------------- Localization helpers
bool isZhUi()
{
    if (!H || !CU_HOST_HAS_FN(H, uiLanguage)) return false;
    const char* lang = H->uiLanguage();
    return lang && std::strcmp(lang, "zh") == 0;
}

// ---------------------------------------------------------------- Skin colour and track-list reads
uint32_t skinEventBackDefault()
{
    return (H && H->skinColor)
               ? (H->skinColor("eventBackDefault", custom::logic::kEventBackDefaultArgb) | 0xFF000000u)
               : custom::logic::kEventBackDefaultArgb;
}

bool firstSelectedTrackInfoColor(uint32_t& outArgb)
{
    if (!H || !CU_HOST_HAS_FN(H, trackList) || !CU_HOST_HAS_FN(H, trackInfo)) return false;
    const int total = H->trackList(nullptr, 0);
    if (total <= 0) return false;
    std::vector<CuTrack> ts(static_cast<size_t>(total));
    const int n = H->trackList(ts.data(), total);
    for (int i = 0; i < n && i < total; ++i) {
        CuTrackInfo ti{};
        ti.structSize = sizeof(ti);
        if (!H->trackInfo(ts[static_cast<size_t>(i)], &ti)) continue;
        if ((ti.flags & CU_TRACK_SELECTED) && (ti.flags & CU_TRACK_HAS_COLOR)) {
            outArgb = ti.colorArgb | 0xFF000000u;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- Popup state, start-colour facts, palette
// The popup kind as the core reports it (CuColorPopupKind) -> the Cubase-free rules' EntryKind.
EntryKind entryOfKind(int32_t kind)
{
    switch (kind) {
    case CU_COLOR_POPUP_APPLY:  return EntryKind::Apply;
    case CU_COLOR_POPUP_TRACK:  return EntryKind::Track;
    case CU_COLOR_POPUP_EVENT:  return EntryKind::Event;
    case CU_COLOR_POPUP_SELECT: return EntryKind::Select;
    default:                    return EntryKind::None;
    }
}

// A popup's state as the core reads it now. The defaults stand for "unreadable" (a handle the core no longer holds,
// a failed read): no palette, an unreadable slot.
CuColorPopupInfo readPopupInfo(CuColorPopup popup)
{
    CuColorPopupInfo fresh{};
    fresh.structSize = sizeof(fresh);
    if (popup && g_popupApi->info(popup, &fresh) == CU_COLOR_OK) return fresh;
    CuColorPopupInfo none{};
    none.structSize = sizeof(none);
    none.slotNow = INT32_MIN;
    none.paletteCount = -1;
    none.paletteMatchesActive = 1;
    none.useDefaultActive = 1;
    return none;
}

// The start-colour rules (start_color.h) only pass back the handle of "a track" / "an event" that one of their facts
// gave them. Here a handle names the popup target role the core reads; it is never a Cubase pointer.
void* targetHandle(int32_t role) { return reinterpret_cast<void*>(static_cast<intptr_t>(role)); }
int32_t targetRole(void* handle) { return static_cast<int32_t>(reinterpret_cast<intptr_t>(handle)); }

// The reads for the start-colour rules (custom::logic::ColorFacts) of one popup, taken from the core's plain-data reads.
class PopupColorFacts final : public custom::logic::ColorFacts {
public:
    explicit PopupColorFacts(CuColorPopup popup) : popup_(popup) {}

    bool hasPalette() override { return readPopupInfo(popup_).hasPalette != 0; }
    int32_t paletteCount() override { return readPopupInfo(popup_).paletteCount; }
    uint32_t paletteArgb(int32_t idx) override
    {
        CuColorSlot slot{};
        slot.structSize = sizeof(slot);
        if (g_popupApi->paletteGet(popup_, idx, &slot) == CU_COLOR_OK) return slot.argb | 0xFF000000u;
        return 0xFF808080u;
    }

    bool directColor(void* obj, uint32_t& argb) override
    {
        const CuColorPopupTargetColor t = target(obj);
        if (!t.exists || !t.hasDirect) return false;
        argb = t.directArgb | 0xFF000000u;
        return true;
    }
    bool colorSlot(void* obj, int32_t& idx) override
    {
        idx = -1;
        const CuColorPopupTargetColor t = target(obj);
        if (!t.exists || !t.hasSlot) return false;
        idx = t.slot;
        return true;
    }
    void* trackOfEvent(void* ev) override
    {
        int32_t trackRole = 0;
        switch (targetRole(ev)) {
        case CU_POPUP_TARGET_FIRST_EVENT: trackRole = CU_POPUP_TARGET_FIRST_EVENT_TRACK; break;
        case CU_POPUP_TARGET_CTRL_EVENT:  trackRole = CU_POPUP_TARGET_CTRL_EVENT_TRACK; break;
        default: return nullptr;
        }
        return roleOrNull(trackRole);
    }
    bool trackControllerColor(void* track, uint32_t& argb) override
    {
        const CuColorPopupTargetColor t = target(track);
        if (!t.exists || !t.hasControllerColor) return false;
        argb = t.controllerColorArgb | 0xFF000000u;
        return true;
    }
    bool trackDefaultColor(void* track, uint32_t& argb) override
    {
        const CuColorPopupTargetColor t = target(track);
        if (!t.exists || !t.hasDefaultColor) return false;
        argb = t.defaultColorArgb | 0xFF000000u;
        return true;
    }

    void* firstSelectedEvent() override { return roleOrNull(CU_POPUP_TARGET_FIRST_EVENT); }
    void* firstSelectedTrack() override { return roleOrNull(CU_POPUP_TARGET_FIRST_TRACK); }
    bool trackInfoColor(uint32_t& argb) override { return firstSelectedTrackInfoColor(argb); }
    int32_t entry1Tag1() override { return readPopupInfo(popup_).slotNow; }

    int32_t controllerIndex() override { return readPopupInfo(popup_).slotNow; }
    void* controllerEvent() override { return roleOrNull(CU_POPUP_TARGET_CTRL_EVENT); }
    bool controllerResolvedColor(uint32_t& argb) override
    {
        const CuColorPopupInfo info = readPopupInfo(popup_);
        if (!info.hasControllerResolved) return false;
        argb = info.controllerResolvedArgb | 0xFF000000u;
        return true;
    }
    bool selectColorAt(int32_t idx, uint32_t& argb) override
    {
        return g_popupApi->selectColorAt(popup_, idx, &argb) == CU_COLOR_OK;
    }

    uint32_t eventBackDefault() override { return skinEventBackDefault(); }

private:
    CuColorPopupTargetColor target(void* handle) const
    {
        CuColorPopupTargetColor t{};
        t.structSize = sizeof(t);
        if (popup_ && handle && g_popupApi->readTargetColor(popup_, targetRole(handle), &t) == CU_COLOR_OK) return t;
        CuColorPopupTargetColor none{};
        none.structSize = sizeof(none);
        return none;
    }
    // The role's handle when the core resolves it to a live object, else null.
    void* roleOrNull(int32_t role) const { return target(targetHandle(role)).exists ? targetHandle(role) : nullptr; }

    CuColorPopup popup_;
};

// Whether the Settings project colour-set page can be refreshed (appending or deleting a slot needs it).
bool paletteSettingsReachable()
{
    CuColorPaletteInfo pi{};
    pi.structSize = sizeof(pi);
    g_color->paletteInfo(&pi); // fills settingsReachable before it looks for a project
    return pi.settingsReachable != 0;
}

// First popup-palette slot whose name is `targetName` (case-insensitive), or -1.
int32_t paletteSlotByName(CuColorPopup popup, const std::string& targetName)
{
    if (!popup || targetName.empty()) return -1;
    return custom::logic::findSlotByName(readPopupInfo(popup).paletteCount, targetName, [&](int32_t i, std::string& name) {
        CuColorSlot slot{};
        slot.structSize = sizeof(slot);
        if (g_popupApi->paletteGet(popup, i, &slot) != CU_COLOR_OK) return false;
        name = slot.name;
        return true;
    });
}

// Lookup by exact ARGB, then by uppercase "#RRGGBB" name (case-insensitive), else append (only if Settings page reachable).
int32_t lookupOrAppendSlot(CuColorPopup popup, uint32_t argb, bool& outAppended)
{
    outAppended = false;
    if (!popup) return -1;

    const uint32_t opaque = argb | 0xFF000000u;
    const std::string hexName = custom::hex::formatRgb(opaque);
    const custom::logic::PaletteSlotDecision dec = custom::logic::resolvePaletteSlot(
        [&] {
            int32_t idx = -2;
            return g_popupApi->paletteFind(popup, opaque, nullptr, CU_COLOR_FIND_ARGB, &idx) == CU_COLOR_OK ? idx : -2;
        },
        [&] { return paletteSlotByName(popup, hexName); },
        [&] { return paletteSettingsReachable(); });
    switch (dec.action) {
    case custom::logic::PaletteSlotAction::ReuseByArgb:
    case custom::logic::PaletteSlotAction::ReuseByName:
        return dec.slotIndex;
    case custom::logic::PaletteSlotAction::RefuseSettingsUnreachable:
        H->log(H, CU_LOG_WARN,
               "custom: Settings project colour page controller unreachable - refusing append for %s",
               hexName.c_str());
        return -1;
    case custom::logic::PaletteSlotAction::Append:
        break;
    }

    int32_t n = -1;
    const int rc = g_popupApi->paletteAppend(H, popup, hexName.c_str(), opaque, &n);
    if (rc != CU_COLOR_OK || n < 0) {
        H->log(H, CU_LOG_ERROR, "custom: palette append failed for %s (%d)", hexName.c_str(), rc);
        return -1;
    }
    outAppended = true;
    return n;
}

// ---------------------------------------------------------------- Undoable Replace / Delete on user-added slots
// The core pushes the Edit History step (Ctrl+Z / Ctrl+Shift+Z restore the slot and every colour index remapped by a
// delete) through this mod's Edit History handle; the checks before the call only keep the refusals logged here.
bool replacePaletteSlotUndoable(CuColorPopup popup, int32_t slotIndex, uint32_t newArgb)
{
    if (!popup) return false;

    CuColorPaletteInfo pi{};
    pi.structSize = sizeof(pi);
    if (g_color->paletteInfo(&pi) != CU_COLOR_OK || !pi.projectOpen) return false;
    if (!readPopupInfo(popup).paletteMatchesActive) {
        H->log(H, CU_LOG_WARN, "custom: popup palette differs from active project palette - refusing replace");
        return false;
    }
    if (!custom::logic::canEditPaletteSlot(slotIndex, pi.count, kUndoAndRemapReady)) return false;

    const uint32_t opaqueNew = newArgb | 0xFF000000u;
    const std::string newName = custom::hex::formatRgb(opaqueNew);
    const char* title = isZhUi() ? "\xE6\x9B\xBF\xE6\x8D\xA2\xE8\xB0\x83\xE8\x89\xB2\xE6\x9D\xBF\xE9\xA2\x9C\xE8\x89\xB2"
                                 : "Replace Palette Color";
    const int rc = g_color->paletteReplace(H, slotIndex, opaqueNew, newName.c_str(), title);
    if (rc != CU_COLOR_OK) {
        H->log(H, CU_LOG_ERROR, "custom: failed to replace palette slot %d (%d)", slotIndex, rc);
        return false;
    }
    return true;
}

bool deletePaletteSlotUndoable(CuColorPopup popup, int32_t delIdx)
{
    if (!popup) return false;

    CuColorPaletteInfo pi{};
    pi.structSize = sizeof(pi);
    const int infoRc = g_color->paletteInfo(&pi);
    if (!pi.settingsReachable) {
        H->log(H, CU_LOG_WARN,
               "custom: Settings project colour page controller unreachable - refusing delete of slot %d", delIdx);
        return false;
    }
    if (infoRc != CU_COLOR_OK || !pi.projectOpen) return false;
    if (!readPopupInfo(popup).paletteMatchesActive) {
        H->log(H, CU_LOG_WARN, "custom: popup palette differs from active project palette - refusing delete");
        return false;
    }
    if (!custom::logic::canEditPaletteSlot(delIdx, pi.count, kUndoAndRemapReady)) return false;

    // One outermost History step: remap of every track / event colour index, removal of the slot, the Settings page
    // refresh and, for the Add Track dialog, the reset of its own colour index to Default.
    const char* title = isZhUi() ? "\xE5\x88\xA0\xE9\x99\xA4\xE8\xB0\x83\xE8\x89\xB2\xE6\x9D\xBF\xE9\xA2\x9C\xE8\x89\xB2"
                                 : "Delete Palette Color";
    const int rc = g_popupApi->deleteSlot(H, popup, delIdx, title);
    if (rc != CU_COLOR_OK) {
        H->log(H, CU_LOG_ERROR, "custom: failed to delete palette slot %d (%d)", delIdx, rc);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- Per-popup state
// One open colour popup. The core holds the Cubase side (the popup's controller, the colour-index / Default
// watchers, the picker model and its view controller, the preview commands) behind the CuColorPopup / CuColorPicker
// handles; this struct only keeps the handles and the Cubase-free state the decision units work on.
struct PopupPreview {
    custom::logic::PreviewState  state{};
    CuColorPreview               token = 0;       // the core's preview session (0 = none)
    size_t                       targetCount = 0; // how many targets the core coloured at begin
    custom::logic::PreviewTiming timing{};
};

struct Popup {
    int                            id = 0;
    bool                           alive = true;
    EntryKind                      entry = EntryKind::None;
    CuColorPopup                   popup = nullptr;
    custom::logic::EditRowState    editRow{};
    bool                           watching = false;       // our event callback is registered with the core (watch)
    bool                           useDefaultWasActive = true;
    bool                           mouseDownOnDefault = false;
    HWND                           popupHwnd = nullptr;
    bool                           suppressMaxEcho = false;
    int32_t                        maxEchoVal = INT32_MIN;
    int32_t                        lastPaletteCount = -1;
    CuColorPicker                  picker = nullptr;
    CuView                         pickerView = nullptr;
    CuController                   row = nullptr;
    CuView                         rowView = nullptr;
    custom::logic::PickerEditState edit{};
    PopupPreview                   preview{};
    custom::logic::RestoreEchoGuard restoreEcho{};     // colorIndex echoes of our own restore (Entry 2/3)
    custom::logic::PreviewEngagement engagement{};   // the popup is where the user works (see previewAllowed)
    bool                           pressOnSwatchOrDefault = false; // inside Cubase's handling of a swatch / Default press
    bool                           loggedNoPreview = false;
    bool                           loggedPreviewHeld = false;
};

constexpr UINT_PTR kPopupSubclassId = 0x43555354u; // 'CUST'

std::map<int, Popup> g_popups;
std::map<CuColorPicker, int> g_byPicker;
int g_nextPopupId = 1;

void setHexFieldText(Popup& p, const std::string& text);
void endPopupPreview(Popup& p, const char* why);
uint32_t resolveFollowedColor(const Popup& p, int32_t idx, bool isDefaultAction);
void detachPopupSubclass(Popup& p);

double qpcNowMs()
{
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    return freq.QuadPart ? (static_cast<double>(cnt.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart)) : 0.0;
}

void setHexFieldText(Popup& p, const std::string& text)
{
    if (!p.row || !H || !CU_HOST_HAS_FN(H, valueSetText)) return;
    const bool prevSyncing = g_syncing;
    g_syncing = true;
    H->valueSetText(p.row, kTagHex, text.c_str());
    g_syncing = prevSyncing;
}

std::string getHexFieldText(const Popup& p)
{
    char buf[128]{};
    if (p.row && H && H->valueGetText) H->valueGetText(p.row, kTagHex, buf, sizeof(buf));
    return std::string(buf);
}

// ---------------------------------------------------------------- Live preview (the core runs the Cubase commands)
bool beginPopupPreview(Popup& p, uint32_t argb, uint64_t nowMs)
{
    if (!entrySupportsLivePreview(p.entry) || !p.popup) {
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    const double t0 = qpcNowMs();
    int32_t hasRoot = 0;
    int32_t rootIsActive = 0;
    int32_t rootIsOpen = 0;
    g_popupApi->previewPreflight(p.popup, &hasRoot, &rootIsActive, &rootIsOpen);
    // Preview only in the active project, only when the open-project check works (restore relies on it)
    // and only while the popup window is known: the subclass / input hook that restore before swatch,
    // Default, outside clicks and key commands need the popup window.
    const char* noPreview = custom::logic::previewBeginBlockReason(
        hasRoot != 0,
        [&] { return rootIsActive != 0; },
        [&] { return rootIsOpen != 0; },
        p.popupHwnd != nullptr);
    if (noPreview) {
        if (H && !p.loggedNoPreview) {
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d no live preview: %s", p.id, noPreview);
        }
        p.loggedNoPreview = true;
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    const uint32_t opaque = argb | 0xFF000000u;
    int targetCount = 0;
    const CuColorPreview token = g_popupApi->previewBegin(H, p.popup, opaque, &targetCount);
    if (!token) {
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    p.restoreEcho.disarm();
    p.preview.token = token;
    p.preview.targetCount = static_cast<size_t>(targetCount);
    p.preview.timing.onBegin(qpcNowMs() - t0);
    p.preview.state.onBeginResult(true, p.preview.targetCount, opaque, nowMs);
    updatePreviewInputHook();

    if (H) {
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview begin 0x%08X on %zu target(s) in %.2f ms",
               p.id, opaque, p.preview.targetCount, p.preview.timing.beginMs);
    }
    return true;
}

void tickPopupPreview(Popup& p, uint32_t argb, bool runListNotifies)
{
    if (!p.preview.state.active || !p.preview.token) return;
    const uint32_t opaque = argb | 0xFF000000u;
    const double t0 = qpcNowMs();
    g_popupApi->previewSet(p.preview.token, opaque, runListNotifies ? 1 : 0);
    if (runListNotifies) {
        p.preview.timing.onListNotify();
    }
    p.preview.timing.onTick(t0, qpcNowMs());
}

void flushPopupPreviewListNotifies(Popup& p, uint64_t nowMs)
{
    if (!p.preview.state.active || !p.preview.token) return;
    g_popupApi->previewFlush(p.preview.token);
    p.preview.timing.onListNotify();
    p.preview.state.markListNotified(nowMs);
}

// Live-preview gate (see custom::logic::PreviewEngagement): the popup is where the user works and Cubase
// is the foreground app. Returns the reason when it is closed.
const char* previewHeldReason(const Popup& p)
{
    return custom::logic::previewHeldReason(p.engagement, [] {
        const HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        if (fg) GetWindowThreadProcessId(fg, &fgPid);
        return fg && fgPid == GetCurrentProcessId();
    });
}

// Restores a showing preview when the gate closed (poll tick, value change); logs a closed gate once.
bool previewAllowed(Popup& p)
{
    const char* held = previewHeldReason(p);
    if (!held) {
        p.loggedPreviewHeld = false;
        return true;
    }
    if (p.preview.state.active) endPopupPreview(p, "gate-closed");
    if (H && !p.loggedPreviewHeld) {
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview held: %s", p.id, held);
    }
    p.loggedPreviewHeld = true;
    return false;
}

void updatePopupPreview(Popup& p, uint32_t argb)
{
    if (g_exiting || g_unloaded || g_faulted) return;
    if (!entrySupportsLivePreview(p.entry) || !previewAllowed(p)) return;
    const uint64_t nowMs = GetTickCount64();
    const auto act = p.preview.state.onColorEdited(entrySupportsLivePreview(p.entry), true, argb, nowMs);
    switch (act) {
    case custom::logic::PreviewAction::Begin:
        beginPopupPreview(p, argb, nowMs);
        break;
    case custom::logic::PreviewAction::TickFull:
        tickPopupPreview(p, argb, true);
        break;
    case custom::logic::PreviewAction::TickFastOnly:
        tickPopupPreview(p, argb, false);
        break;
    default:
        break;
    }
}

void endPopupPreview(Popup& p, const char* why)
{
    if (p.preview.state.requestRestore() != custom::logic::PreviewAction::Restore) {
        return;
    }

    const double t0 = qpcNowMs();
    const uint64_t ticks = p.preview.state.totalTicks;
    const uint64_t fullTicks = p.preview.state.fullNotifyTicks;
    const uint64_t fastTicks = p.preview.state.fastOnlyTicks;
    const uint64_t listNotifies = p.preview.timing.listNotifyCount;
    const double hz = p.preview.timing.rateHz(ticks);
    const size_t targets = p.preview.targetCount;
    const CuColorPreview token = p.preview.token;

    // The core restores on the preview's own project while it is open, active or not; a closed project (no longer in
    // Cubase's project list) is never touched: the preview is dropped there (restored = 0).
    CuColorPopupPreviewEndInfo endInfo{};
    endInfo.structSize = sizeof(endInfo);
    int rc = CU_COLOR_STALE;
    if (p.popup && token) rc = g_popupApi->previewEnd(p.popup, token, &endInfo);

    if (rc == CU_COLOR_OK && endInfo.restored) {
        // Entry 2/3: the core put the saved colorIndex back silently; the deferred colorIndex notifications of this
        // restore must not reset the picker / edit state when the popup stays open (a key command or gate close
        // with the popup open).
        if (endInfo.hasSavedSlot && (p.entry == EntryKind::Track || p.entry == EntryKind::Event)) {
            const int32_t saved = endInfo.savedSlot;
            p.restoreEcho.arm(saved, resolveFollowedColor(p, saved, saved < 0));
        }
        const double restoreMs = qpcNowMs() - t0;
        if (H) {
            H->log(H, CU_LOG_DEBUG,
                   "custom: popup #%d preview end (%s): targets=%zu restore=%.2f ms begin=%.2f ms ticks=%llu (full=%llu fast=%llu listNotifies=%llu avg=%.2f ms max=%.2f ms rate=%.1f Hz)",
                   p.id, why ? why : "?", targets, restoreMs, p.preview.timing.beginMs,
                   static_cast<unsigned long long>(ticks),
                   static_cast<unsigned long long>(fullTicks),
                   static_cast<unsigned long long>(fastTicks),
                   static_cast<unsigned long long>(listNotifies),
                   p.preview.timing.avgMs(ticks),
                   p.preview.timing.maxTickMs, hz);
        }
    } else if (H) {
        if (rc == CU_COLOR_OK) {
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview dropped (%s): its project was closed",
                   p.id, why ? why : "?");
        } else {
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview end (%s): the core no longer holds it (%d)",
                   p.id, why ? why : "?", rc);
        }
    }

    p.preview.token = 0;
    p.preview.targetCount = 0;
    updatePreviewInputHook();
}

void restoreAllPreviews(const char* why)
{
    for (auto& kv : g_popups) {
        endPopupPreview(kv.second, why);
    }
}

// True while a colour popup that can show a live preview is open (the input hook's lifetime).
bool anyPreviewCapablePopupAlive()
{
    for (const auto& kv : g_popups) {
        if (kv.second.alive && entrySupportsLivePreview(kv.second.entry)) return true;
    }
    return false;
}

// The input classification in custom_logic uses raw Win32 numbers; check them against <windows.h>.
static_assert(custom::logic::previewInputKindOfMessage(WM_KEYDOWN) == custom::logic::PreviewInputKind::KeyDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_SYSKEYDOWN) == custom::logic::PreviewInputKind::KeyDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_LBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_LBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_RBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_RBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_MBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_MBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_XBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_XBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCLBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCLBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCRBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCRBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCMBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCMBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCXBUTTONDOWN) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::previewInputKindOfMessage(WM_NCXBUTTONDBLCLK) == custom::logic::PreviewInputKind::ButtonDown);
static_assert(custom::logic::isModifierVirtualKey(VK_SHIFT) && custom::logic::isModifierVirtualKey(VK_CONTROL) &&
              custom::logic::isModifierVirtualKey(VK_MENU) && custom::logic::isModifierVirtualKey(VK_LSHIFT) &&
              custom::logic::isModifierVirtualKey(VK_RSHIFT) && custom::logic::isModifierVirtualKey(VK_LCONTROL) &&
              custom::logic::isModifierVirtualKey(VK_RCONTROL) && custom::logic::isModifierVirtualKey(VK_LMENU) &&
              custom::logic::isModifierVirtualKey(VK_RMENU) && custom::logic::isModifierVirtualKey(VK_LWIN) &&
              custom::logic::isModifierVirtualKey(VK_RWIN));

// True when `w` is the popup window, one of its children, or a window owned by it (an in-place edit
// field may be its own top-level window).
bool windowInPopupTree(HWND w, HWND popup)
{
    if (!w || !popup) return false;
    HWND root = GetAncestor(w, GA_ROOT);
    for (int depth = 0; root && depth < 4; ++depth) {
        if (root == popup) return true;
        root = GetWindow(root, GW_OWNER);
    }
    return false;
}

// Sees every key and button press the UI thread takes from its queue before Cubase translates or
// dispatches it, so a key command (Ctrl+S save, Ctrl+Z undo) or a click outside the popup (menu bar,
// arrange) restores the preview first and never saves or undoes on preview colours. Needed for the
// non-modal Colorize panel, which stays open while the rest of Cubase is used. It also keeps each popup's
// engagement current (custom::logic::PreviewEngagement): an input that ends previews clears it before
// Cubase dispatches the input, so a value committed by that input (focus leaving the Hex / H / S / V
// field) or polled afterwards does not start a new preview.
LRESULT CALLBACK previewInputHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE && lp && !g_inPreviewInputHook &&
        !g_exiting && !g_unloaded && !g_faulted && !g_popups.empty()) {
        const MSG* m = reinterpret_cast<const MSG*>(lp);
        const auto kind = custom::logic::previewInputKindOfMessage(m->message);
        if (kind != custom::logic::PreviewInputKind::Other) {
            HMODULE hPin = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                               reinterpret_cast<LPCWSTR>(&previewInputHookProc), &hPin);
            g_inPreviewInputHook = true;
            runFaultContained("input hook", [&] {
                const bool isKey = (kind == custom::logic::PreviewInputKind::KeyDown);
                const bool isModifier = isKey && custom::logic::isModifierVirtualKey(static_cast<uint32_t>(m->wParam));
                const bool ctrlOrAlt = isKey && (m->message == WM_SYSKEYDOWN ||
                                                 (GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
                                                 (GetKeyState(VK_MENU) & 0x8000) != 0);
                const HWND target = m->hwnd;
                for (auto& kv : g_popups) {
                    Popup& p = kv.second;
                    if (!p.alive || !entrySupportsLivePreview(p.entry)) continue;
                    const bool popupKnown = p.popupHwnd != nullptr;
                    const bool inPopup = popupKnown && windowInPopupTree(target, p.popupHwnd);
                    const bool isChild = inPopup && target != p.popupHwnd;
                    const bool ends = custom::logic::previewInputEndsPreview(kind, popupKnown, inPopup, isChild,
                                                                             isModifier, ctrlOrAlt);
                    p.engagement.onInput(kind, inPopup, isModifier, ends);
                    if (ends && p.preview.state.active) {
                        endPopupPreview(p, isKey ? "input-key" : "input-click-outside");
                    }
                }
            });
            g_inPreviewInputHook = false;
            if (hPin && !g_unloaded) FreeLibrary(hPin);
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// Installs the input hook while a preview-capable popup is open and removes it once none is (popup
// close, poll tick). Removal is left to the next call when running inside the hook itself; exit and
// fault cleanup remove it unconditionally.
void updatePreviewInputHook()
{
    const bool want = !g_exiting && !g_unloaded && !g_faulted && anyPreviewCapablePopupAlive();
    if (want && !g_previewInputHook) {
        g_previewInputHook = SetWindowsHookExW(WH_GETMESSAGE, &previewInputHookProc, nullptr,
                                               GetCurrentThreadId());
        if (H) {
            if (g_previewInputHook) H->log(H, CU_LOG_DEBUG, "custom: preview input hook on");
            else H->log(H, CU_LOG_WARN, "custom: preview input hook not installed (error %lu)", GetLastError());
        }
    } else if (!want && g_previewInputHook && !g_inPreviewInputHook) {
        UnhookWindowsHookEx(g_previewInputHook);
        g_previewInputHook = nullptr;
        if (H) H->log(H, CU_LOG_DEBUG, "custom: preview input hook off");
    }
}

void removePreviewInputHook()
{
    if (g_previewInputHook) {
        UnhookWindowsHookEx(g_previewInputHook);
        g_previewInputHook = nullptr;
    }
}

// Poll-tick checks of a showing preview: its project is no longer the active one (restored on that
// project, which stays open), the gate closed (input outside, Cubase left), Entry 1's selection changed.
// The core answers each check (previewCheck) in the order the rules ask; they compare "project roots", so a fixed
// token stands for the preview's own root and a root the core reports as another one (or none) is null.
void checkPreviewStillValid(Popup& p)
{
    static const char kPreviewRoot = 0;
    const void* const rootToken = &kPreviewRoot;
    auto check = [&](uint32_t flags) { return g_popupApi->previewCheck(p.popup, p.preview.token, flags); };
    const auto verdict = custom::logic::recheckPreview(
        p.preview.state.active, rootToken, p.entry == EntryKind::Apply && p.popup != nullptr,
        [&]() -> const void* { return check(CU_COLOR_PREVIEW_CHECK_ACTIVE_PROJECT) == 0 ? rootToken : nullptr; },
        [&] { return previewAllowed(p); },
        [&]() -> const void* { return check(CU_COLOR_PREVIEW_CHECK_POPUP_ROOT) == 0 ? rootToken : nullptr; },
        [&] { return check(CU_COLOR_PREVIEW_CHECK_SELECTION) == 2; });
    switch (verdict) {
    case custom::logic::PreviewRecheck::EndProjectChanged:
        endPopupPreview(p, "project-changed");
        break;
    case custom::logic::PreviewRecheck::EndSelectionChanged:
        endPopupPreview(p, "selection-changed");
        break;
    case custom::logic::PreviewRecheck::Keep:
        break;
    }
}

void applyEditRowButtons(const Popup& p)
{
    if (!p.row) return;
    const bool prevSyncing = g_syncing;
    g_syncing = true;
    const int active = p.editRow.enabled ? 1 : 0;
    const bool dOk = g_skin->valueSetActive(p.row, kTagDelete, active) == CU_SKIN_OK;
    const bool rOk = g_skin->valueSetActive(p.row, kTagReplace, active) == CU_SKIN_OK;
    g_syncing = prevSyncing;
    if ((!dOk || !rOk) && H) {
        H->log(H, CU_LOG_WARN, "custom: popup #%d could not %s Delete/Replace buttons (%d, %d)",
               p.id, p.editRow.enabled ? "enable" : "disable", dOk ? 1 : 0, rOk ? 1 : 0);
    }
}

void syncPopupEditRow(Popup& p, bool forceApplyButtons)
{
    const CuColorPopupInfo info = readPopupInfo(p.popup);
    const int32_t observedSlot = p.editRow.entryHasWhiteFrame ? info.slotNow : -1;
    const bool changed = custom::logic::syncEditRowObservation(p.editRow, p.lastPaletteCount, observedSlot,
                                                               info.paletteCount, kUndoAndRemapReady);
    if (forceApplyButtons || changed) {
        applyEditRowButtons(p);
    }
}

uint32_t resolveFollowedColor(const Popup& p, int32_t idx, bool isDefaultAction)
{
    PopupColorFacts facts(p.popup);
    return custom::logic::resolveFollowedColor(p.entry, facts, idx, isDefaultAction);
}

void syncPickerToFollowedColor(Popup& p, uint32_t argb)
{
    if (!p.picker) return;
    CuColorPickerState st{};
    if (g_color->pickerWrite(p.picker, argb, /*resetWas=*/1, &st) != CU_COLOR_OK) return;
    p.edit.resetFromSwatch(st.argb, st.h, st.s, st.v);
    setHexFieldText(p, custom::hex::formatRgb(st.argb));
}

// ---------------------------------------------------------------- Popup watchers (the core calls these)
// The core follows the popup's colorIndex (tag 1 on Entry 1; Binding::IntValue on Entries 2-3; Binding::IntDefValue on
// Entry 4) and Default (Binding::Value) and calls popupEventInner for each deferred change, so the picker, Hex field and
// (on Entries 2-4) Delete / Replace row follow swatch and Default clicks while the popup stays open.
void popupEventInner(void* user, int32_t ev, int32_t value, int32_t active)
{
    if (g_faulted || g_unloaded || g_exiting) return;
    auto it = g_popups.find(static_cast<int>(reinterpret_cast<intptr_t>(user)));
    if (it == g_popups.end() || !it->second.alive) return;
    Popup& p = it->second;

    if (ev == CU_COLOR_POPUP_EV_DESTROYED) {
        // The colorIndex value is going away: no slot to follow any more.
        if (value == 0 && custom::logic::updateEditRowState(p.editRow, -1, 0, kUndoAndRemapReady)) {
            applyEditRowButtons(p);
        }
        return;
    }

    if (ev == CU_COLOR_POPUP_EV_INDEX_CHANGED) {
        // Ignored: colorIndex updates produced by the preview 'Colr' sync and by Cubase's notifyColorChanged, the deferred
        // echo of raising Entry 1's max, the echo of a preview restore.
        const custom::logic::ColorIndexUpdate update = custom::logic::decideColorIndexUpdate(
            p.preview.state.shouldIgnoreColorIndexDep(), p.suppressMaxEcho, p.maxEchoVal, p.restoreEcho,
            [&] { return value; },
            [&](int32_t idx) { return resolveFollowedColor(p, idx, idx < 0); });
        if (!update.follow) return;
        const int32_t idx = update.index;
        const uint32_t argb = update.argb;
        syncPopupEditRow(p, false);
        syncPickerToFollowedColor(p, argb);
        if (H) {
            const std::string hexStr = custom::hex::formatRgb(argb);
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d colorIndex changed -> idx=%d targetSlot=%d enabled=%d picker=%s",
                   p.id, idx, p.editRow.targetSlot, p.editRow.enabled ? 1 : 0, hexStr.c_str());
        }
        return;
    }

    if (ev != CU_COLOR_POPUP_EV_USE_DEFAULT) return;

    // PushSwitch::handleMouseRelease sets 1 then 0 synchronously before idle delivery, so the value is 0 when
    // kChanged arrives; filter out IValue::setActive flips instead.
    const int32_t val = value;
    const bool activeNow = active != 0;
    if (!custom::logic::shouldTriggerUseDefaultReset(p.useDefaultWasActive, activeNow, val)) {
        return;
    }
    endPopupPreview(p, "useDefault-dep");
    syncPopupEditRow(p, false);
    const uint32_t argb = resolveFollowedColor(p, -1, true);
    syncPickerToFollowedColor(p, argb);
    if (H) {
        const std::string hexStr = custom::hex::formatRgb(argb);
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d useDefault triggered (val=%d active=%d) -> targetSlot=%d enabled=%d picker=%s",
               p.id, val, activeNow ? 1 : 0, p.editRow.targetSlot, p.editRow.enabled ? 1 : 0, hexStr.c_str());
    }
}

void popupEvent(void* user, CuColorPopup, int32_t ev, int32_t value, int32_t active)
{
    if (g_faulted) return;
    runFaultGuarded([&] { popupEventInner(user, ev, value, active); });
}

void attachPopupDeps(Popup& p)
{
    if (p.watching || !p.popup) return;

    // Entry 1's cached tag 1 initializes max to the palette count when the window opened;
    // raise it before watching so clicking newly appended user slots (>= 128) is not clamped.
    if (p.entry == EntryKind::Apply) {
        int32_t prior = INT32_MIN;
        if (g_popupApi->raiseMaxOnOpen(p.popup, &prior) == 1) {
            p.maxEchoVal = prior;
            p.suppressMaxEcho = true;
        }
    }

    p.useDefaultWasActive = readPopupInfo(p.popup).useDefaultActive != 0;
    if (g_popupApi->watch(p.popup, &popupEvent, reinterpret_cast<void*>(static_cast<intptr_t>(p.id))) == CU_COLOR_OK) {
        p.watching = true;
        // As in step 1: a colorIndex the core could not follow is logged; swatch presses then follow by hand.
        if (H && (readPopupInfo(p.popup).watched & CU_COLOR_POPUP_WATCH_INDEX) == 0) {
            H->log(H, CU_LOG_WARN, "custom: popup #%d colorIndex could not be followed - live follow off", p.id);
        }
    } else if (H) {
        H->log(H, CU_LOG_WARN, "custom: popup #%d could not follow colorIndex / Default - live follow off", p.id);
    }
}

void detachPopupDeps(Popup& p)
{
    detachPopupSubclass(p);
    if (p.watching && p.popup) g_popupApi->unwatch(p.popup);
    p.watching = false;
}

void updatePollTimer()
{
    if (!g_msgHwnd) return;
    bool anyLive = false;
    for (const auto& kv : g_popups) {
        if (kv.second.alive && kv.second.picker && kv.second.row) {
            anyLive = true;
            break;
        }
    }
    if (anyLive && !g_pollRunning) {
        SetTimer(g_msgHwnd, kPollTimerId, kPollIntervalMs, nullptr);
        g_pollRunning = true;
    } else if (!anyLive && g_pollRunning) {
        KillTimer(g_msgHwnd, kPollTimerId);
        g_pollRunning = false;
    }
}

void closePopupWindow(const Popup& p)
{
    const CuView view = p.rowView ? p.rowView : p.pickerView;
    if (!view) return;
    g_skin->viewCloseWindow(view); // closes only an exact UPanel / UPopupWindow, never the project window
}

// ---------------------------------------------------------------- Popup window subclass (swatch re-click + preview restore)
// Binding::IntValue::setInt suppresses changed(1) when clicking the swatch that is already current.
// Subclassing only the open popup's Win32 HWND (hook-free, removed on teardown / WM_NCDESTROY / exit)
// lets us detect clicks on IndexColorCell (grid or scrolled ColorSelectorList) and useDefault, restore
// live preview before Cubase executes swatch / Default / Esc / close, and pin our shadow DLL across
// modal-capable DefSubclassProc calls so hot reload during a nested modal loop never returns to unmapped code.
using custom::logic::PopupHitKind;
using custom::logic::PopupHitResult;

// What the core's hit-test finds at a client-pixel position of the popup window (the picker's own view is skipped):
// a swatch with its slot, or Default.
PopupHitResult hitTestPopupControl(const Popup& p, int32_t clientX, int32_t clientY)
{
    const CuView anyView = p.rowView ? p.rowView : p.pickerView;
    if (!p.popup || !anyView) return {};
    CuColorPopupHit hit{};
    if (g_popupApi->hitTest(p.popup, anyView, p.pickerView, clientX, clientY, &hit) != CU_COLOR_OK) return {};
    if (hit.kind == CU_COLOR_HIT_SWATCH) return PopupHitResult{ PopupHitKind::ColorCell, hit.slot };
    if (hit.kind == CU_COLOR_HIT_USE_DEFAULT) return PopupHitResult{ PopupHitKind::UseDefault, -1 };
    return {};
}

bool isModalCapableMessage(UINT msg)
{
    switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_NCLBUTTONDOWN:
    case WM_NCRBUTTONDOWN:
    case WM_SYSCOMMAND:
    case WM_CONTEXTMENU:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        return true;
    default:
        return false;
    }
}

LRESULT CALLBACK popupSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                   UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    const int popupId = static_cast<int>(dwRefData);

    if (g_faulted || g_unloaded) {
        RemoveWindowSubclass(hwnd, &popupSubclassProc, uIdSubclass);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &popupSubclassProc, uIdSubclass);
        runFaultContained("popup subclass", [&] {
            auto it = g_popups.find(popupId);
            if (it != g_popups.end()) {
                endPopupPreview(it->second, "wm-ncdestroy");
                it->second.mouseDownOnDefault = false;
                if (it->second.popupHwnd == hwnd) {
                    it->second.popupHwnd = nullptr;
                }
            }
            if (H) {
                H->log(H, CU_LOG_DEBUG, "custom: popup #%d detached window subclass %p (WM_NCDESTROY)",
                       popupId, hwnd);
            }
        });
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    // Pin our shadow DLL across modal-capable DefSubclassProc calls so hot reload triggered inside
    // a nested modal loop (menu, titlebar drag) cannot unmap this frame before DefSubclassProc returns.
    HMODULE hPin = nullptr;
    if (isModalCapableMessage(msg)) {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(&popupSubclassProc), &hPin);
    }

    auto releasePinIfSafe = [&]() {
        // If CubaysModExit ran while DefSubclassProc was nested, the loader already called FreeLibrary
        // once; leave hPin mapped until process exit rather than unmapping under our own return instruction.
        if (hPin && !g_unloaded) {
            FreeLibrary(hPin);
        }
    };

    if (msg == WM_CLOSE && !g_exiting) {
        runFaultContained("popup subclass", [&] {
            auto it = g_popups.find(popupId);
            if (it != g_popups.end() && it->second.alive) {
                endPopupPreview(it->second, "wm-close");
            }
        });
        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        releasePinIfSafe();
        return res;
    }

    if (msg == WM_CAPTURECHANGED && !g_exiting) {
        auto it = g_popups.find(popupId);
        if (it != g_popups.end()) it->second.mouseDownOnDefault = false;
        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        releasePinIfSafe();
        return res;
    }

    // The popup (or Cubase) lost activation to a window outside the popup: app switch (Alt+Tab, taskbar,
    // another app), or another Cubase window activated without a click the input hook saw. Ends the
    // engagement and restores a showing preview before the focus-loss commit of an edit field follows.
    if (((msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) || (msg == WM_ACTIVATEAPP && !wp)) && !g_exiting) {
        runFaultContained("popup subclass", [&] {
            auto it = g_popups.find(popupId);
            if (it == g_popups.end() || !it->second.alive) return;
            const bool leaves = (msg == WM_ACTIVATEAPP) ||
                                !windowInPopupTree(reinterpret_cast<HWND>(lp), hwnd);
            if (!leaves) return;
            it->second.engagement.onDeactivated();
            endPopupPreview(it->second, msg == WM_ACTIVATEAPP ? "app-deactivated" : "popup-deactivated");
        });
        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        releasePinIfSafe();
        return res;
    }

    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && !g_exiting) {
        runFaultContained("popup subclass", [&] {
            auto it = g_popups.find(popupId);
            if (it != g_popups.end() && it->second.alive) {
                endPopupPreview(it->second, "esc-key");
            }
        });
        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        releasePinIfSafe();
        return res;
    }

    if (msg == WM_LBUTTONUP && !g_exiting) {
        runFaultContained("popup subclass", [&] {
            auto it = g_popups.find(popupId);
            if (it != g_popups.end() && it->second.alive && it->second.mouseDownOnDefault) {
                it->second.mouseDownOnDefault = false;
                // Restore preview BEFORE PushSwitch::handleMouseRelease applies Default so Undo captures the original state.
                endPopupPreview(it->second, "default-click");
            }
        });
        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        releasePinIfSafe();
        return res;
    }

    if (msg == WM_LBUTTONDOWN && !g_exiting) {
        int32_t hitSlot = -1;
        int32_t idxBefore = INT32_MIN;
        runFaultContained("popup subclass", [&] {
            auto beforeIt = g_popups.find(popupId);
            if (beforeIt != g_popups.end() && beforeIt->second.alive && beforeIt->second.popupHwnd) {
                Popup& p = beforeIt->second;
                p.mouseDownOnDefault = false;
                const PopupHitResult hit = hitTestPopupControl(p, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                const custom::logic::PopupPressDecision press = custom::logic::decidePopupPress(hit);
                if (press.disarmRestoreEcho) {
                    // Cubase applies what the user pressed: its colorIndex change is never an echo of a restore.
                    p.restoreEcho.disarm();
                }
                if (press.restoreForSwatch) {
                    hitSlot = press.swatchSlot;
                    // Restore preview BEFORE Cubase applies the clicked swatch so Undo records the original colour.
                    endPopupPreview(p, "swatch-click");
                    idxBefore = readPopupInfo(p.popup).slotNow;
                } else if (press.defaultPressed) {
                    p.mouseDownOnDefault = true;
                }
                p.pressOnSwatchOrDefault = press.pressOnSwatchOrDefault;
            }
        });

        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);

        if (!g_unloaded) {
            auto pressIt = g_popups.find(popupId);
            if (pressIt != g_popups.end()) pressIt->second.pressOnSwatchOrDefault = false;
        }

        if (hitSlot >= 0 && !g_exiting && !g_unloaded && !g_faulted) {
            runFaultContained("popup subclass", [&] {
                auto afterIt = g_popups.find(popupId);
                if (afterIt != g_popups.end() && afterIt->second.alive) {
                    Popup& p = afterIt->second;
                    const CuColorPopupInfo infoAfter = readPopupInfo(p.popup);
                    const int32_t idxAfter = infoAfter.slotNow;
                    // As in step 1: is colorIndex watched right now (not: did `watch` succeed)? Cubase's own change of a
                    // watched value reaches the popup through the watcher, so only an unchanged index (a re-click on the
                    // current swatch) or an unwatched value needs the manual follow.
                    const bool indexWatched = (infoAfter.watched & CU_COLOR_POPUP_WATCH_INDEX) != 0;
                    if (custom::logic::swatchPressNeedsManualFollow(indexWatched, idxBefore, idxAfter)) {
                        syncPopupEditRow(p, false);
                        const uint32_t argb = resolveFollowedColor(p, hitSlot, false);
                        syncPickerToFollowedColor(p, argb);
                        if (H) {
                            const std::string hexStr = custom::hex::formatRgb(argb);
                            H->log(H, CU_LOG_DEBUG, "custom: popup #%d swatch re-clicked -> slot=%d targetSlot=%d enabled=%d picker=%s",
                                   p.id, hitSlot, p.editRow.targetSlot, p.editRow.enabled ? 1 : 0, hexStr.c_str());
                        }
                    }
                }
            });
        }
        releasePinIfSafe();
        return res;
    }

    const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
    releasePinIfSafe();
    return res;
}

void attachPopupSubclass(int popupId)
{
    if (g_exiting || g_unloaded || g_faulted) return;
    auto it = g_popups.find(popupId);
    if (it == g_popups.end() || !it->second.alive || it->second.popupHwnd) return;
    Popup& p = it->second;

    // The Win32 window of the popup's (or the picker's) view, only when it is the exact popup / panel window class.
    const CuView view = p.rowView ? p.rowView : p.pickerView;
    if (!view) return;
    const HWND hwnd = static_cast<HWND>(g_skin->viewWindowHwnd(view));
    if (!hwnd || !IsWindow(hwnd) || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) return;

    if (SetWindowSubclass(hwnd, &popupSubclassProc, kPopupSubclassId, static_cast<DWORD_PTR>(p.id))) {
        p.popupHwnd = hwnd;
        p.engagement.onPopupShown(); // it just opened under the user's action and takes the input
        updatePreviewInputHook();
    }
}

void detachPopupSubclass(Popup& p)
{
    if (p.popupHwnd) {
        RemoveWindowSubclass(p.popupHwnd, &popupSubclassProc, kPopupSubclassId);
        if (H) {
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d detached window subclass %p", p.id, p.popupHwnd);
        }
        p.popupHwnd = nullptr;
    }
}

void schedulePopupClose(int popupId)
{
    if (!H || !H->postToUi) return;
    H->postToUi(H, [](void* u) {
        if (g_faulted) return;
        auto it = g_popups.find(static_cast<int>(reinterpret_cast<intptr_t>(u)));
        if (it == g_popups.end() || !it->second.alive) return;
        Popup& p = it->second;
        if (p.row) {
            H->valueSetBool(p.row, kTagOk, 0);
            H->valueSetBool(p.row, kTagCancel, 0);
            H->valueSetBool(p.row, kTagDelete, 0);
            H->valueSetBool(p.row, kTagReplace, 0);
        }
        closePopupWindow(p);
    }, reinterpret_cast<void*>(static_cast<intptr_t>(popupId)));
}

void applyOkForPopup(Popup& p)
{
    CuColorPickerState st{};
    const bool modelOk = p.picker && g_color->pickerRead(p.picker, &st) == CU_COLOR_OK;

    uint32_t argb = 0;
    if (!p.edit.resolveApplyColor(modelOk, st.argb, argb)) {
        // Untouched OK (or unreadable picker model when picker is the source) acts as Cancel.
        return;
    }

    if (!p.popup) return;
    bool wasAppended = false;
    const int32_t slot = lookupOrAppendSlot(p.popup, argb, wasAppended);
    if (slot < 0) return;
    g_popupApi->applySlot(p.popup, slot, wasAppended ? 1 : 0);
}

// ---------------------------------------------------------------- Buttons CuController callbacks
void rowCreated(void*, CuController c)
{
    if (g_faulted) return;
    runFaultGuarded([&] {
        H->valueAddText(c, kTagHex, "hex");
        H->valueAdd(c, kTagOk, "ok");
        H->valueAdd(c, kTagCancel, "cancel");
        H->valueAdd(c, kTagDelete, "delete");
        H->valueAdd(c, kTagReplace, "replace");
    });
}

void rowDestroyed(void* user, CuController)
{
    if (g_faulted) {
        // Custom is off: only make sure the fault cleanup never touches this popup's views again (its preview,
        // if any, is still restored there, and the core handles it holds are released there).
        auto it = g_popups.find(static_cast<int>(reinterpret_cast<intptr_t>(user)));
        if (it != g_popups.end()) {
            Popup& p = it->second;
            p.alive = false;
            p.row = nullptr;
            p.rowView = nullptr;
            p.pickerView = nullptr;
        }
        return;
    }
    runFaultGuarded([&] {
        const int id = static_cast<int>(reinterpret_cast<intptr_t>(user));
        auto it = g_popups.find(id);
        if (it == g_popups.end()) return;

        endPopupPreview(it->second, "row-destroyed");
        detachPopupDeps(it->second);

        const CuColorPicker picker = it->second.picker;
        const CuColorPopup popup = it->second.popup;
        if (picker) g_byPicker.erase(picker);
        g_popups.erase(it);
        updatePollTimer();
        updatePreviewInputHook();

        // The core drops its references: the picker model now, the picker's view controller and the popup's
        // controller once the view tree is gone (its own deferred release; during exit the core skips it).
        if (picker) g_color->pickerRelease(picker);
        if (popup) g_popupApi->detach(popup);
    });
}

void rowValueChanged(void* user, CuController c, int tag)
{
    if (g_faulted) return;
    runFaultGuarded([&] {
        const int id = static_cast<int>(reinterpret_cast<intptr_t>(user));
        auto it = g_popups.find(id);
        if (it == g_popups.end() || !it->second.alive) return;
        Popup& p = it->second;

        if (tag == kTagHex) {
            if (g_syncing) return;
            const std::string text = getHexFieldText(p);
            uint32_t argb = 0;
            bool needsWrite = false;
            const auto res = p.edit.onHexInput(text, argb, needsWrite);
            if (res == custom::logic::HexInputResult::Invalid) return; // invalid hex: text kept, picker unchanged
            if (needsWrite && p.picker) {
                uint32_t writtenTag8 = argb;
                CuColorPickerState written{};
                if (g_color->pickerWrite(p.picker, argb, /*resetWas=*/0, &written) == CU_COLOR_OK) {
                    writtenTag8 = written.argb;
                }
                p.edit.markOwnModelWrite(writtenTag8);
            }
            const bool enterDown = (GetKeyState(VK_RETURN) & 0x8000) != 0;
            switch (custom::logic::decideHexCommit(res, enterDown, p.pressOnSwatchOrDefault)) {
            case custom::logic::HexCommitAction::Ignore:
                // Focus/blur on an unchanged start colour stays untouched (no apply, no History step).
                break;
            case custom::logic::HexCommitAction::CloseUntouched:
                // Enter on an unchanged start colour: still no apply, no History step.
                endPopupPreview(p, "hex-enter-unchanged");
                schedulePopupClose(id);
                break;
            case custom::logic::HexCommitAction::ApplyAndClose:
                // Pressing Enter in the Hex field commits and applies the valid colour immediately.
                endPopupPreview(p, "hex-enter-ok");
                applyOkForPopup(p);
                schedulePopupClose(id);
                break;
            case custom::logic::HexCommitAction::HoldNoPreview:
                // A commit on focus loss caused by a swatch or Default press: that press restores the
                // preview before Cubase applies it, so do not start a new one under it. (Commits caused by
                // input outside the popup or by leaving Cubase are held by the gate in updatePopupPreview.)
                if (H) {
                    H->log(H, CU_LOG_DEBUG, "custom: popup #%d hex committed by a swatch/Default press: no preview", p.id);
                }
                break;
            case custom::logic::HexCommitAction::UpdatePreview:
                updatePopupPreview(p, argb);
                break;
            }
            return;
        }

        if (g_syncing) return;
        if (!H->valueGetBool(c, tag)) return; // act once on press

        const custom::logic::RowButton button = custom::logic::rowButtonOfTag(tag);
        if (button == custom::logic::RowButton::Ok) {
            // Mandatory restore-before-OK: Cubase's OK apply must record the true original colour for Ctrl+Z.
            endPopupPreview(p, "ok");
            applyOkForPopup(p);
        } else if (button == custom::logic::RowButton::Replace) {
            CuColorPickerState st{};
            const bool modelOk = p.picker && g_color->pickerRead(p.picker, &st) == CU_COLOR_OK;
            uint32_t argb = 0;
            const bool hasEdit = p.edit.resolveApplyColor(modelOk, st.argb, argb);
            // Restore preview before reading targetSlot and replacing the slot so 'Colr' never shadows the slot.
            endPopupPreview(p, "replace");
            syncPopupEditRow(p, false);
            const custom::logic::RowButtonOutcome outcome =
                custom::logic::rowButtonOutcome(button, p.editRow.enabled, hasEdit);
            if (outcome == custom::logic::RowButtonOutcome::KeepOpen) return;
            if (outcome == custom::logic::RowButtonOutcome::ActAndClose) {
                replacePaletteSlotUndoable(p.popup, p.editRow.targetSlot, argb);
            }
        } else if (button == custom::logic::RowButton::Delete) {
            // Restore preview before Delete remaps 'Farb' indices across the project.
            endPopupPreview(p, "delete");
            syncPopupEditRow(p, false);
            if (custom::logic::rowButtonOutcome(button, p.editRow.enabled, false) ==
                custom::logic::RowButtonOutcome::KeepOpen) {
                return;
            }
            deletePaletteSlotUndoable(p.popup, p.editRow.targetSlot);
        } else {
            endPopupPreview(p, "cancel");
        }
        // Cancel (and all other actions) close the popup.
        schedulePopupClose(id);
    });
}

// ---------------------------------------------------------------- Localized buttons template helper
constexpr const char* kZhButtonsTemplate = "custom.PickerButtons.zh";

// Merges the localized Chinese buttons template outside UIWizard::createView (called from CubaysModMain).
void registerZhButtonsTemplate()
{
    if (!isZhUi() || !CU_HOST_HAS_FN(H, skinText)) return;
    if (H->skinHasTemplate(kZhButtonsTemplate)) return;

    const char* kCancel  = H->skinText("\xE5\x8F\x96\xE6\xB6\x88"); // 取消
    const char* kDelete  = H->skinText("\xE5\x88\xA0\xE9\x99\xA4"); // 删除
    const char* kReplace = H->skinText("\xE6\x9B\xBF\xE6\x8D\xA2"); // 替换
    if (!kCancel || !kDelete || !kReplace) return;

    std::string xml;
    xml.reserve(768);
    xml += "<skin>\n<template name=\"custom.PickerButtons.zh\">\n"
           "\t<container>\n\t\t<flow-layout preset=\"column\"/>\n"
           "\t\t<locale unit-size=\"10,1\">\n"
           "\t\t\t<locale value-display-unit-range=\"10,10\" value-display-text-just=\"left\">\n"
           "\t\t\t\t<text-entry name=\"hex\" title=\"Hex\" placeholder=\"#RRGGBB\"/>\n"
           "\t\t\t</locale>\n"
           "\t\t\t<container>\n\t\t\t\t<flow-layout preset=\"row\"/>\n"
           "\t\t\t\t<locale unit-size=\"5,1\">\n"
           "\t\t\t\t\t<push-button name=\"ok\" title=\"OK\"/>\n"
           "\t\t\t\t\t<push-button name=\"cancel\" title=\"";
    xml += kCancel;
    xml += "\"/>\n\t\t\t\t</locale>\n\t\t\t</container>\n"
           "\t\t\t<container>\n\t\t\t\t<flow-layout preset=\"row\"/>\n"
           "\t\t\t\t<locale unit-size=\"5,1\">\n"
           "\t\t\t\t\t<push-button name=\"delete\" title=\"";
    xml += kDelete;
    xml += "\"/>\n\t\t\t\t\t<push-button name=\"replace\" title=\"";
    xml += kReplace;
    xml += "\"/>\n\t\t\t\t</locale>\n\t\t\t</container>\n"
           "\t\t</locale>\n\t</container>\n</template>\n</skin>\n";

    if (H->skinAddXml(xml.c_str()) != 0) {
        H->log(H, CU_LOG_WARN, "custom: failed to merge %s - falling back to English buttons", kZhButtonsTemplate);
    }
}

const char* selectButtonsTemplate()
{
    if (isZhUi() && H && H->skinHasTemplate(kZhButtonsTemplate)) return kZhButtonsTemplate;
    return "custom.PickerButtons";
}

// ---------------------------------------------------------------- Named view factories
CuView buttonsViewFactory(void*, const CuSkinViewSite* site)
{
    CuView out = nullptr;
    if (g_faulted) return out;
    runFaultGuarded([&] {
        if (!site || !site->controller) return;
        // Maps the template's controller (the picker's view controller) back to this mod's picker handle.
        const CuColorPicker picker = g_color->pickerFromSite(H, site->controller);
        if (!picker) return;

        auto pickerIt = g_byPicker.find(picker);
        if (pickerIt == g_byPicker.end()) return;
        const int popupId = pickerIt->second;
        if (g_popups.find(popupId) == g_popups.end()) return;

        CuControllerClass cls{};
        cls.user = reinterpret_cast<void*>(static_cast<intptr_t>(popupId));
        cls.created = &rowCreated;
        cls.onValue = &rowValueChanged;
        cls.destroyed = &rowDestroyed;

        CuController c = H->controllerCreate(H, &cls);
        if (!c) return;

        const char* tmpl = selectButtonsTemplate();
        CuView view = H->skinCreateView(tmpl, c);
        if (!view) {
            H->controllerRelease(c);
            return;
        }

        auto popIt = g_popups.find(popupId);
        if (popIt == g_popups.end()) {
            H->controllerRelease(c);
            out = view;
            return;
        }
        popIt->second.row = c;
        popIt->second.rowView = view;

        // Hand our creation reference to the view tree (which holds its own reference);
        // rowDestroyed marks popup teardown.
        H->controllerRelease(c);

        // Re-look up Popup by id in case controllerRelease triggered synchronous teardown.
        auto afterIt = g_popups.find(popupId);
        if (afterIt == g_popups.end() || !afterIt->second.alive) {
            out = view;
            return;
        }
        Popup& p = afterIt->second;
        attachPopupDeps(p);
        syncPopupEditRow(p, false);
        if (p.picker) {
            CuColorPickerState st{};
            if (g_color->pickerRead(p.picker, &st) == CU_COLOR_OK) {
                p.edit.seed(st.argb, st.h, st.s, st.v);
                setHexFieldText(p, custom::hex::formatRgb(st.argb));
            }
        }
        out = view;
    });
    return out;
}

CuView pickerViewFactory(void*, const CuSkinViewSite* site)
{
    CuView out = nullptr;
    if (g_faulted) return out; // after a contained fault Cubase's popups open without Custom's picker
    runFaultGuarded([&] {
        if (!site || !site->controller) return;

        // The core recognises the four supported controllers (PLEColorMenuController and unknown ones are declined)
        // and holds the popup's controller for as long as the handle lives.
        CuColorPopupInfo info{};
        info.structSize = sizeof(info);
        const CuColorPopup popup = g_popupApi->attach(H, site->controller, &info);
        if (!popup) {
            // Decline; core omits the view completely.
            return;
        }
        const EntryKind entry = entryOfKind(info.kind);
        if (entry == EntryKind::None) {
            g_popupApi->detach(popup);
            return;
        }

        uint32_t startArgb = custom::logic::kFallbackStartArgb;
        int32_t targetSlot = -1;
        {
            PopupColorFacts facts(popup);
            custom::logic::resolveEntryStart(entry, facts, startArgb, targetSlot);
        }

        const CuColorPicker picker = g_color->pickerCreate(H, startArgb);
        if (!picker) {
            H->log(H, CU_LOG_WARN, "custom: failed to construct picker controller");
            g_popupApi->detach(popup);
            return;
        }

        const int id = g_nextPopupId++;
        Popup p{};
        p.id = id;
        p.alive = true;
        p.entry = entry;
        p.popup = popup;
        // Newly created native push-buttons start active; buttonsViewFactory syncs them to the live slot.
        p.editRow = custom::logic::initialEditRowState(entry, targetSlot);
        p.picker = picker;
        g_popups[id] = p;
        g_byPicker[picker] = id;

        const char* contentTmpl = "custom.PickerContent";
        const CuView builtView = g_color->pickerCreateView(picker, contentTmpl);
        if (!builtView) {
            auto failIt = g_popups.find(id);
            if (failIt != g_popups.end()) {
                endPopupPreview(failIt->second, "createView-failed");
                detachPopupDeps(failIt->second);
                g_popups.erase(failIt);
            }
            g_byPicker.erase(picker);
            g_color->pickerRelease(picker);
            g_popupApi->detach(popup);
            H->log(H, CU_LOG_WARN, "custom: failed to create picker view from %s", contentTmpl);
            return;
        }

        auto builtIt = g_popups.find(id);
        if (builtIt == g_popups.end()) return;
        builtIt->second.pickerView = builtView;
        if (!builtIt->second.row) {
            // Buttons view was never created, so rowDestroyed will never run: drop our references now.
            endPopupPreview(builtIt->second, "buttons-missing");
            detachPopupDeps(builtIt->second);
            g_byPicker.erase(picker);
            g_popups.erase(builtIt);
            g_color->pickerRelease(picker);
            g_popupApi->detach(popup);
            H->log(H, CU_LOG_WARN, "custom: buttons view not created for popup #%d - dropped tracking entry", id);
            out = builtView;
            return;
        }

        updatePollTimer();
        if (H && H->postToUi) {
            H->postToUi(H, [](void* u) {
                runFaultGuarded([&] {
                    attachPopupSubclass(static_cast<int>(reinterpret_cast<intptr_t>(u)));
                });
            }, reinterpret_cast<void*>(static_cast<intptr_t>(id)));
        }
        out = builtView;
    });
    return out;
}

// ---------------------------------------------------------------- Model -> Hex & live preview polling
void pollModels()
{
    if (g_exiting || g_unloaded || g_faulted) return;
    const uint64_t nowMs = GetTickCount64();
    for (auto& kv : g_popups) {
        Popup& p = kv.second;
        if (!p.alive || !p.picker || !p.row) continue;

        checkPreviewStillValid(p);

        CuColorPickerState st{};
        if (g_color->pickerRead(p.picker, &st) != CU_COLOR_OK) continue;
        std::string newHex;
        if (p.edit.onModelPolled(st.argb, st.h, st.s, st.v, newHex)) {
            setHexFieldText(p, newHex);
            updatePopupPreview(p, st.argb);
        } else if (p.preview.state.onIdlePoll(nowMs) == custom::logic::PreviewAction::FlushDeferred) {
            flushPopupPreviewListNotifies(p, nowMs);
        }
        if (p.editRow.entryHasWhiteFrame && !p.preview.state.active) {
            const int32_t count = readPopupInfo(p.popup).paletteCount;
            if (custom::logic::paletteCountChanged(p.lastPaletteCount, count)) {
                syncPopupEditRow(p, false);
            }
        }
    }
    // Drops the input hook left installed by a restore that ran inside the hook itself.
    updatePreviewInputHook();
}

void runDeferredFaultCleanup();

LRESULT CALLBACK pollWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == kMsgFaultCleanup) {
        runDeferredFaultCleanup();
        return 0;
    }
    if (msg == WM_TIMER && wp == kPollTimerId) {
        if (g_faulted || g_unloaded) {
            KillTimer(hwnd, kPollTimerId);
            g_pollRunning = false;
            return 0;
        }
        runFaultContained("poll", [&] { pollModels(); });
        return 0;
    }
    if (msg == WM_TIMER && wp == custom::figures::kTimerId) {
        if (g_faulted || g_unloaded) KillTimer(hwnd, custom::figures::kTimerId);
        else runFaultContained("figure", [&] { custom::figures::onTimer(); });
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void onHostEvent(void*, CuEvent ev)
{
    if (g_faulted) return;
    runFaultGuarded([&] {
        if (ev == CU_EVENT_PROJECT_CHANGED || ev == CU_EVENT_SHUTDOWN) {
            restoreAllPreviews(ev == CU_EVENT_SHUTDOWN ? "host-shutdown" : "project-changed");
        }
    });
}

void onSettingChanged(void*, const char* key)
{
    if (g_faulted) return;
    runFaultGuarded([&] { custom::figures::onSetting(key); });
}

// Runs at a fault: from runFaultGuarded's __finally (a fault in a callback the core guards; the core stops
// the mod) and from runFaultContained's __except (a fault in a callback Windows or Cubase calls directly).
// Does the minimum on the faulting stack: switches every entry point off (g_faulted), removes the input
// hook and the poll timer, and posts the rest of the cleanup to the message window (runDeferredFaultCleanup)
// so it runs on a fresh stack, outside any exception handler.
void emergencyFaultCleanup()
{
    if (g_faulted) return; // the first fault already did this (an inner guard's __finally, then an outer __except)
    g_faulted = true;
    removePreviewInputHook();
    if (g_msgHwnd && g_pollRunning) {
        KillTimer(g_msgHwnd, kPollTimerId);
        g_pollRunning = false;
    }
    if (!g_msgHwnd || !PostMessageW(g_msgHwnd, kMsgFaultCleanup, 0, 0)) {
        g_faultCleanupDone = true; // no message window: nothing restorable is left to a later pass
    }
}

// The deferred part of the fault cleanup, guarded itself (a second fault here only stops it). Restores
// showing previews on projects that are still open (the core ends a preview whose project was closed without
// touching it), detaches the core's watchers and the window subclasses, releases the core handles of every
// popup (the picker and the popup controller: the core clears the picker placeholder and drops its references)
// and forgets every popup, so later callbacks for those popups find nothing.
void deferredFaultCleanup()
{
    for (auto& kv : g_popups) {
        Popup& p = kv.second;
        endPopupPreview(p, "fault-cleanup");
        detachPopupDeps(p);
        const CuColorPicker picker = p.picker;
        const CuColorPopup popup = p.popup;
        p.alive = false;
        p.popup = nullptr;
        p.picker = nullptr;
        p.pickerView = nullptr;
        p.row = nullptr;
        p.rowView = nullptr;
        if (picker && g_color) g_color->pickerRelease(picker);
        if (popup && g_popupApi) g_popupApi->detach(popup);
    }
    g_byPicker.clear();
    custom::figures::stop();
    if (H) {
        H->log(H, CU_LOG_ERROR,
               "custom: fault in %s (0x%08lX) caught; previews restored, Custom stays off until it is reloaded",
               g_faultWhere ? g_faultWhere : "a Cubays callback", static_cast<unsigned long>(g_faultCode));
    }
}

void runDeferredFaultCleanup()
{
    if (!g_faulted || g_faultCleanupDone) return;
    g_faultCleanupDone = true;
    __try {
        deferredFaultCleanup();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // A second fault: stop here. Custom stays off (g_faulted).
    }
}

void cleanupRegistrations()
{
    if (H) {
        if (g_eventToken > 0 && CU_HOST_HAS_FN(H, unsubscribe)) {
            H->unsubscribe(g_eventToken);
        }
        if (g_settingToken > 0) H->settingUnsubscribe(g_settingToken);
        if (g_extHandle > 0 && CU_HOST_HAS_FN(H, skinTemplateRemove)) {
            H->skinTemplateRemove(H, g_extHandle);
        }
        if (g_pickerViewHandle > 0 && CU_HOST_HAS_FN(H, skinViewUnregister)) {
            H->skinViewUnregister(H, g_pickerViewHandle);
        }
        if (g_buttonsViewHandle > 0 && CU_HOST_HAS_FN(H, skinViewUnregister)) {
            H->skinViewUnregister(H, g_buttonsViewHandle);
        }
    }
    g_eventToken = 0;
    g_settingToken = 0;
    g_extHandle = 0;
    g_pickerViewHandle = 0;
    g_buttonsViewHandle = 0;
}

// Looks the three core services up and checks that every function this mod calls is in the running core's table
// (an older core lacks the tail; an unmeasured Cubase build leaves functions NULL). All or nothing: names what is
// missing, empty when the services are complete.
std::string lookUpCoreServices(const CuHost* host)
{
    g_color = cuGetColorApi(host);
    g_popupApi = cuGetColorPopupApi(host);
    g_skin = cuGetSkinApi(host);

    std::string missing;
    auto need = [&](bool ok, const char* name) {
        if (ok) return;
        if (!missing.empty()) missing += ", ";
        missing += name;
    };
    need(g_color != nullptr, "cubays.exp.color");
    need(g_popupApi != nullptr, "cubays.exp.color_popup");
    need(g_skin != nullptr, "cubays.exp.skin");
    if (!missing.empty()) return missing;

#define CUSTOM_NEED_COLOR(fn) need(CU_SVC_HAS_FN(CuColorApi, g_color, fn), "color." #fn)
    CUSTOM_NEED_COLOR(paletteInfo);
    CUSTOM_NEED_COLOR(paletteReplace);
    CUSTOM_NEED_COLOR(pickerCreate);
    CUSTOM_NEED_COLOR(pickerCreateView);
    CUSTOM_NEED_COLOR(pickerFromSite);
    CUSTOM_NEED_COLOR(pickerRead);
    CUSTOM_NEED_COLOR(pickerWrite);
    CUSTOM_NEED_COLOR(pickerRelease);
#undef CUSTOM_NEED_COLOR

#define CUSTOM_NEED_POPUP(fn) need(CU_SVC_HAS_FN(CuColorPopupApi, g_popupApi, fn), "color_popup." #fn)
    CUSTOM_NEED_POPUP(attach);
    CUSTOM_NEED_POPUP(detach);
    CUSTOM_NEED_POPUP(info);
    CUSTOM_NEED_POPUP(readTargetColor);
    CUSTOM_NEED_POPUP(selectColorAt);
    CUSTOM_NEED_POPUP(paletteGet);
    CUSTOM_NEED_POPUP(paletteFind);
    CUSTOM_NEED_POPUP(paletteAppend);
    CUSTOM_NEED_POPUP(applySlot);
    CUSTOM_NEED_POPUP(deleteSlot);
    CUSTOM_NEED_POPUP(raiseMaxOnOpen);
    CUSTOM_NEED_POPUP(watch);
    CUSTOM_NEED_POPUP(unwatch);
    CUSTOM_NEED_POPUP(hitTest);
    CUSTOM_NEED_POPUP(previewPreflight);
    CUSTOM_NEED_POPUP(previewBegin);
    CUSTOM_NEED_POPUP(previewSet);
    CUSTOM_NEED_POPUP(previewFlush);
    CUSTOM_NEED_POPUP(previewEnd);
    CUSTOM_NEED_POPUP(previewCheck);
#undef CUSTOM_NEED_POPUP

#define CUSTOM_NEED_SKIN(fn) need(CU_SVC_HAS_FN(CuSkinApi, g_skin, fn), "skin." #fn)
    CUSTOM_NEED_SKIN(valueSetActive);
    CUSTOM_NEED_SKIN(viewWindowHwnd);
    CUSTOM_NEED_SKIN(viewCloseWindow);
#undef CUSTOM_NEED_SKIN
    return missing;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void*)
{
    if (reason == DLL_PROCESS_ATTACH) g_self = inst;
    return TRUE;
}

extern "C" CU_EXPORT int CubaysModMain(const CuHost* host)
{
    if (!host || host->apiVersion < 4 || !CU_HOST_HAS_FN(host, log)) return 1;
    g_exiting = false;
    g_unloaded = false;
    g_faulted = false;
    g_faultCleanupDone = false;
    g_faultWhere = nullptr;
    g_faultCode = 0;
    H = host;

    if (!CU_HOST_HAS_FN(host, postToUi) ||
        !CU_HOST_HAS_FN(host, controllerCreate) || !CU_HOST_HAS_FN(host, controllerRelease) ||
        !CU_HOST_HAS_FN(host, valueAdd) || !CU_HOST_HAS_FN(host, valueGetBool) || !CU_HOST_HAS_FN(host, valueSetBool) ||
        !CU_HOST_HAS_FN(host, valueAddText) || !CU_HOST_HAS_FN(host, valueGetText) || !CU_HOST_HAS_FN(host, valueSetText) ||
        !CU_HOST_HAS_FN(host, skinAddXml) || !CU_HOST_HAS_FN(host, skinHasTemplate) || !CU_HOST_HAS_FN(host, skinCreateView) ||
        !CU_HOST_HAS_FN(host, skinTemplateExtend) || !CU_HOST_HAS_FN(host, skinTemplateRemove) ||
        !CU_HOST_HAS_FN(host, skinViewRegister) || !CU_HOST_HAS_FN(host, skinViewUnregister) ||
        !CU_HOST_HAS_FN(host, service)) {
        H->log(H, CU_LOG_WARN, "custom: inactive - required Cubays 1.2.0 skin-extension and service API unavailable");
        return 1;
    }

    // Every Cubase internal sits behind the core's colour services: when the core cannot offer them (no verified
    // symbol map for this Cubase build, a service that failed its checks) Custom stays inactive as a whole.
    const std::string missing = lookUpCoreServices(host);
    if (!missing.empty()) {
        H->log(H, CU_LOG_WARN, "custom: inactive - core colour services unavailable (%s)", missing.c_str());
        g_color = nullptr;
        g_popupApi = nullptr;
        g_skin = nullptr;
        return 1;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &pollWndProc;
    wc.hInstance = g_self;
    wc.lpszClassName = kMsgWndClass;
    RegisterClassExW(&wc);
    g_msgHwnd = CreateWindowExW(0, kMsgWndClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_self, nullptr);

    // Registered named views must not share a name with any <template name="..."> in skin XML
    // (Cubase resolves templates before registered ViewFactories).
    g_pickerViewHandle  = H->skinViewRegister(H, "custom.Picker", &pickerViewFactory, nullptr);
    g_buttonsViewHandle = H->skinViewRegister(H, "custom.PickerButtonsHost", &buttonsViewFactory, nullptr);
    if (g_pickerViewHandle <= 0 || g_buttonsViewHandle <= 0) {
        H->log(H, CU_LOG_WARN, "custom: inactive - skinViewRegister failed (%d, %d)",
               g_pickerViewHandle, g_buttonsViewHandle);
        cleanupRegistrations();
        if (g_msgHwnd) { DestroyWindow(g_msgHwnd); g_msgHwnd = nullptr; }
        UnregisterClassW(kMsgWndClass, g_self);
        g_color = nullptr;
        g_popupApi = nullptr;
        g_skin = nullptr;
        return 1;
    }

    registerZhButtonsTemplate();

    CuSkinExtension ext{};
    ext.structSize   = sizeof(ext);
    ext.templateName = "ColorSelectorPopupPanel";
    ext.anchor       = "<container>";
    ext.where        = CU_SKIN_WRAP_ROW;
    // Fixed 253 x 547 DIPs (two 5 u columns = 250 DIPs + 3 DIP flow-layout row gap; 3-row buttons)
    // with resizable="none" matches 0.1.0's right-column width (662/663 px at 125% DPI) while
    // holding the 3-row popup height across 128/129-slot palettes.
    ext.xml          = "<view name=\"custom.Picker\" size=\"0,0,253,547\" resizable=\"none\"/>";
    g_extHandle = H->skinTemplateExtend(H, &ext);
    if (g_extHandle <= 0) {
        H->log(H, CU_LOG_WARN, "custom: inactive - skinTemplateExtend(ColorSelectorPopupPanel) failed (%d)",
               g_extHandle);
        cleanupRegistrations();
        if (g_msgHwnd) { DestroyWindow(g_msgHwnd); g_msgHwnd = nullptr; }
        UnregisterClassW(kMsgWndClass, g_self);
        g_color = nullptr;
        g_popupApi = nullptr;
        g_skin = nullptr;
        return 1;
    }

    if (CU_HOST_HAS_FN(host, subscribe)) {
        g_eventToken = H->subscribe(H, &onHostEvent, nullptr);
    }

    if (CU_HOST_HAS_FN(host, settingSubscribe) && CU_HOST_HAS_FN(host, settingUnsubscribe)) {
        custom::figures::start(H, g_msgHwnd, isZhUi());
        g_settingToken = H->settingSubscribe(H, &onSettingChanged, nullptr);
    }

    // Delete / Replace and the live preview come with the colour services (they start all or nothing), so both
    // are always on once Custom runs.
    H->log(H, CU_LOG_INFO, "custom 1.2.1 ready (editSlot=%d preview=%d)", kUndoAndRemapReady ? 1 : 0, 1);
    return 0;
}

extern "C" CU_EXPORT void CubaysModExit(void)
{
    g_exiting = true;
    g_unloaded = true;
    custom::figures::stop();
    if (g_msgHwnd) {
        if (g_pollRunning) {
            KillTimer(g_msgHwnd, kPollTimerId);
            g_pollRunning = false;
        }
        DestroyWindow(g_msgHwnd);
        g_msgHwnd = nullptr;
    }
    UnregisterClassW(kMsgWndClass, g_self);

    // Restore every active live preview BEFORE closing popups or unloading so zero preview colour remains.
    restoreAllPreviews("mod-exit");
    removePreviewInputHook();

    // Close any open popups cleanly before DLL unload so no live view keeps a callback into this image.
    std::vector<int> openIds;
    openIds.reserve(g_popups.size());
    for (const auto& kv : g_popups) {
        if (kv.second.alive) openIds.push_back(kv.first);
    }
    for (int id : openIds) {
        auto it = g_popups.find(id);
        if (it == g_popups.end()) continue;
        closePopupWindow(it->second);
    }
    std::vector<Popup> leftover;
    leftover.reserve(g_popups.size());
    for (const auto& kv : g_popups) leftover.push_back(kv.second);
    g_popups.clear();
    g_byPicker.clear();
    for (auto& p : leftover) {
        endPopupPreview(p, "mod-exit-leftover");
        detachPopupDeps(p);
        // The core clears the picker placeholder and drops its references (its own deferred release; none while
        // Cubase shuts down).
        if (p.picker && g_color) g_color->pickerRelease(p.picker);
        if (p.popup && g_popupApi) g_popupApi->detach(p.popup);
    }

    cleanupRegistrations();
    g_color = nullptr;
    g_popupApi = nullptr;
    g_skin = nullptr;
    g_exiting = false;
    H = nullptr;
}
