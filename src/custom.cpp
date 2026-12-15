// Custom mod 0.2.0: embeds Cubase's colour picker, hex input, OK / Cancel, and
// an always-shown Delete / Replace row into Cubase's four colour popups via the
// core gen-4 skin-extension and Edit History APIs, with live colour preview on
// tracks and events (entries 1-3) via non-undoable direct 'Colr' commands that
// restore losslessly on Cancel / Esc / click outside / OK / Delete / Replace /
// swatch click / selection change / error / hot reload. Hook-free (hot-reloadable).
// UI thread only.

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

#include "custom_logic.h"
#include "hex.h"
#include "picker.h"

namespace {

const CuHost* H = nullptr;
HMODULE g_self = nullptr;

// Registered handles (cleaned up in CubaysModExit; core also removes them on unload).
int g_extHandle = 0;
int g_pickerViewHandle = 0;
int g_buttonsViewHandle = 0;
int g_buttonsInitViewHandle = 0;
int g_eventToken = 0;
int g_buildingPopupId = 0;

// Timer window for model -> hex polling (only active while >= 1 popup is open).
constexpr wchar_t kMsgWndClass[] = L"CubaysCustomPollWnd";
constexpr UINT_PTR kPollTimerId = 1;
constexpr UINT kPollIntervalMs = 30;
constexpr UINT kMsgFaultCleanup = WM_APP + 0x43; // posted by the fault handlers; runs the cleanup on a fresh stack
HWND g_msgHwnd = nullptr;
bool g_pollRunning = false;

// Row controller value tags.
enum RowTag {
    kTagHex     = 1,
    kTagOk      = 2,
    kTagCancel  = 3,
    kTagDelete  = 4,
    kTagReplace = 5,
};

// Supported ColorSelectorPopupPanel controller classes (PLEColorMenuController and unknown are declined).
enum class EntryKind {
    None   = 0,
    Apply  = 1, // ApplyColorFromColorSetPopupController (Project > Colorize, toolbar colour button)
    Track  = 2, // MTrackEventColorController (track header / Channel Settings / Inspector / MixConsole)
    Event  = 3, // MEventColorController (Color tool modifier-click on an event)
    Select = 4, // SelectColorFromColorSetPopupController (Add Track dialog & helper callers)
};

// Resolved Cubase symbols (zero hardcoded RVAs; all obtained from H->resolve / H->vtable).
using ProjectSetFn       = void* (__fastcall*)(void* mroot);
using ColorSetAccessorFn = void* (__fastcall*)();
using AddColorFn         = void (__fastcall*)(void* pal, const char16_t* name, void* ucolor, int32_t index);
using IndexOfFn          = int32_t (__fastcall*)(void* pal, const uint64_t* gtkColor);
using GetColorFn         = uint64_t* (__fastcall*)(void* pal, uint64_t* outGtk, int32_t index);
using GetNameFn          = void* (__fastcall*)(void* pal, int32_t index);
using RemoveAtFn         = void (__fastcall*)(void* pal, int32_t index);
using SetColorFn         = void (__fastcall*)(void* pal, int32_t index, const uint64_t* gtkColor);
using SetNameFn          = void (__fastcall*)(void* pal, int32_t index, const char16_t* name);
using UColorCtorArgbFn   = void* (__fastcall*)(void* mem, uint32_t argb);
using UColorDtorFn       = void (__fastcall*)(void* mem);
using ApplyIndexFn       = void (__fastcall*)(void* applyCtrl, int32_t index);
using CollectSelectedFn  = void (__fastcall*)(void* trackListColl, std::vector<void*>* out);
static_assert(sizeof(std::vector<void*>) == 24, "std::vector<void*> layout must match Cubase MSVC x64 release ABI");
using GetColorIndexFn    = uint8_t (__fastcall*)(void* eventOrTrack, int32_t* outIdx);
using GetTrackFn         = void* (__fastcall*)(void* event);
using GetResolvedColorFn = uint64_t* (__fastcall*)(void* evCtrlBase, uint64_t* outGtk);
using ValueByTagFn       = void* (__fastcall*)(void* container, int32_t tag);
using ViewBoundsFn       = const int32_t* (__fastcall*)(void* uview);
using TraversalCtorFn    = void* (__fastcall*)(void* mem, void* transformer, void* preparer);
using PreparerCtorFn     = void* (__fastcall*)(void* mem, void* root, void* parentMacro, uint8_t flag);
using PreparerDtorFn     = void (__fastcall*)(void* mem);
using PreparerCommitFn   = uint8_t (__fastcall*)(void* mem, const char16_t* name);
using ColorCmdCreateFn   = void** (__fastcall*)(void** outCmd, void* target, int32_t slotIdx, void* parentList);
using SetDirectColorFn   = void (__fastcall*)(void* eventOrTrack, uint32_t argb);
using GetDirectColorFn   = uint8_t (__fastcall*)(void* eventOrTrack, uint32_t* outArgb);
using CmdExecuteFn       = uint8_t (__fastcall*)(void* cmd);
using MarkListDirtyFn    = void (__fastcall*)(void* sublist, uint32_t flags);
using UpdateColorSpecFn  = void (__fastcall*)(void* evCtrlBase);
using GetTrackCtrlFn     = void* (__fastcall*)(void* trackEvent);

struct Syms {
    void**             gProject = nullptr;
    void**             gPrefMgr = nullptr;
    ProjectSetFn       projectSet = nullptr;
    ColorSetAccessorFn accessorInstance = nullptr;
    AddColorFn         palAddColor = nullptr;
    IndexOfFn          palIndexOf = nullptr;
    GetColorFn         palGetColor = nullptr;
    GetNameFn          palGetName = nullptr;
    RemoveAtFn         palRemoveAt = nullptr;
    SetColorFn         palSetColor = nullptr;
    SetNameFn          palSetName = nullptr;
    UColorCtorArgbFn   ucolorCtorArgb = nullptr;
    UColorDtorFn       ucolorDtor = nullptr;
    ApplyIndexFn       applyIndex = nullptr;
    CollectSelectedFn  collectSelected = nullptr;
    GetColorIndexFn    evGetColorIndex = nullptr;
    GetTrackFn         evGetTrack = nullptr;
    GetResolvedColorFn evGetResolvedColor = nullptr;
    ValueByTagFn       ctnValueByTag = nullptr;
    ViewBoundsFn       viewGetBounds = nullptr;
    TraversalCtorFn    traversalCtor = nullptr;
    PreparerCtorFn     preparerCtor = nullptr;
    PreparerDtorFn     preparerDtor = nullptr;
    PreparerCommitFn   preparerCommit = nullptr;
    ColorCmdCreateFn   colorCmdCreate = nullptr;
    SetDirectColorFn   evSetDirectColor = nullptr;
    GetDirectColorFn   evGetDirectColor = nullptr;
    CmdExecuteFn       cmdExecute = nullptr;
    MarkListDirtyFn    markListDirty = nullptr;
    UpdateColorSpecFn  updateColorSpec = nullptr;
    GetTrackCtrlFn     getTrackCtrl = nullptr;

    void* vtApplyCtrl = nullptr;
    void* vtTrackCtrl = nullptr;
    void* vtEventCtrl = nullptr;
    void* vtSelectCtrl = nullptr;
    void* vtMRoot = nullptr;
    void* vtTrackListColl = nullptr;
    void* vtUPanel = nullptr;
    void* vtUPopupWindow = nullptr;
    void* vtColorSetPrefCtrl = nullptr;
    void* vtBindingValue = nullptr;
    void* vtIntValue = nullptr;
    void* vtIntDefValue = nullptr;
    void* vtCmdColorCell = nullptr;
    void* vtValColorCell = nullptr;
    void* vtMColorCommand = nullptr;
    void* vtMMacroCommand = nullptr;
};

Syms g_sym;
bool g_editSlotReady = false;
bool g_previewReady = false;
bool g_syncing = false;
bool g_exiting = false;
bool g_unloaded = false;
bool g_faulted = false;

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

// ---------------------------------------------------------------- SEH helpers (no C++ objects inside)
void** vtblOf(void* obj) { return *reinterpret_cast<void***>(obj); }

bool sehCopy(const void* src, void* dst, size_t n)
{
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class T>
bool sehRead(const void* base, ptrdiff_t off, T& out)
{
    return base && sehCopy(static_cast<const char*>(base) + off, &out, sizeof(T));
}

template <class T>
bool sehWrite(void* base, ptrdiff_t off, const T& val)
{
    return base && sehCopy(&val, static_cast<char*>(base) + off, sizeof(T));
}

void* safeVtable(const void* obj)
{
    void* vt = nullptr;
    if (obj) sehCopy(obj, &vt, sizeof(vt));
    return vt;
}

template <class R, class... A>
bool sehCallR(R& out, void* fn, A... args)
{
    if (!fn) return false;
    __try {
        out = reinterpret_cast<R(__fastcall*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class... A>
bool sehCallV(void* fn, A... args)
{
    if (!fn) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* vslotFn(void* obj, int slot)
{
    void* vt = safeVtable(obj);
    void* fn = nullptr;
    if (vt) sehCopy(static_cast<const char*>(vt) + static_cast<ptrdiff_t>(slot) * 8, &fn, sizeof(fn));
    return fn;
}

// ---------------------------------------------------------------- Localization helpers
bool isZhUi()
{
    if (!H || !CU_HOST_HAS_FN(H, uiLanguage)) return false;
    const char* lang = H->uiLanguage();
    return lang && std::strcmp(lang, "zh") == 0;
}

std::string utf16ToUtf8(const char16_t* s, size_t len)
{
    if (!s || len == 0) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s),
                                     static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s),
                        static_cast<int>(len), out.data(), needed, nullptr, nullptr);
    return out;
}

// Reads a Cubase FString (+0x08 buffer, +0x10 flags: bits 0..29 length, bit 30 wide) as UTF-8.
std::string fstringToUtf8(const void* fs)
{
    void* buf = nullptr;
    uint32_t flags = 0;
    if (!sehRead(fs, 0x08, buf) || !sehRead(fs, 0x10, flags) || !buf) return {};
    uint32_t len = flags & 0x3FFFFFFFu;
    if (len == 0) return {};
    if (len > 256) len = 256;
    if (flags & 0x40000000u) {
        std::u16string u16(len, u'\0');
        if (!sehCopy(buf, u16.data(), len * sizeof(char16_t))) return {};
        return utf16ToUtf8(u16.data(), len);
    }
    std::string narrow(len, '\0');
    return sehCopy(buf, narrow.data(), len) ? narrow : std::string();
}

// Copies a Cubase FString into a NUL-terminated UTF-16 buffer (cap includes NUL).
void fstringToUtf16Buf(const void* fs, char16_t* out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = u'\0';
    void* buf = nullptr;
    uint32_t flags = 0;
    if (!sehRead(fs, 0x08, buf) || !sehRead(fs, 0x10, flags) || !buf) return;
    uint32_t len = flags & 0x3FFFFFFFu;
    if (len == 0) return;
    if (len > 4096) len = 4096;
    if (flags & 0x40000000u) {
        std::u16string tmp(len, u'\0');
        if (!sehCopy(buf, tmp.data(), len * sizeof(char16_t))) return;
        custom::logic::copyUtf16Truncated(tmp, out, cap);
    } else {
        std::string narrow(len, '\0');
        if (!sehCopy(buf, narrow.data(), len)) return;
        std::u16string wide(len, u'\0');
        for (uint32_t i = 0; i < len; ++i) wide[i] = static_cast<unsigned char>(narrow[i]);
        custom::logic::copyUtf16Truncated(wide, out, cap);
    }
}

// ---------------------------------------------------------------- Settings ColorSetPreferenceController reachability
// Mirrors Cubase's Preferences::Node (0x78 bytes, MSVC x64 release STL layout) for read-only reachability
// pre-check before appending or deleting palette slots. Actual refresh always calls H->colorSetPageRefresh(H).
struct PrefLeaf { void* a; void* b; };
struct PrefNode {
    int32_t               type;
    std::wstring          name;
    std::wstring          title;
    std::vector<PrefNode> children;
    std::vector<PrefLeaf> leaves;
};
static_assert(sizeof(PrefNode) == 0x78, "Preferences::Node size");
static_assert(offsetof(PrefNode, children) == 0x48 && offsetof(PrefNode, leaves) == 0x60, "Preferences::Node layout");

bool findPrefColorSetCtrlInNode(const PrefNode& node, void* targetVt, int depth, int& visited)
{
    if (depth > 8 || ++visited > 1024) return false;
    if (node.leaves.size() > 256 || node.children.size() > 256) return false;
    for (const PrefLeaf& leaf : node.leaves) {
        if (!leaf.b) continue;
        const void* cand = static_cast<const char*>(leaf.b) - 0x28;
        if (safeVtable(cand) == targetVt) return true;
    }
    for (const PrefNode& ch : node.children) {
        if (findPrefColorSetCtrlInNode(ch, targetVt, depth + 1, visited)) return true;
    }
    return false;
}

bool sehWalkPrefTree(void* mgr, void* targetVt)
{
    __try {
        const auto* root = reinterpret_cast<const PrefNode*>(static_cast<const char*>(mgr) + 0x20);
        if (root->children.empty() || root->children.size() > 64) return false;
        int visited = 0;
        return findPrefColorSetCtrlInNode(*root, targetVt, 0, visited);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool canReachSettingsColorPage()
{
    if (!H || !CU_HOST_HAS_FN(H, colorSetPageRefresh)) return false;
    if (!g_sym.gPrefMgr || !g_sym.vtColorSetPrefCtrl) return false;
    void* mgr = nullptr;
    if (!sehCopy(g_sym.gPrefMgr, &mgr, sizeof(mgr)) || !mgr) return false;
    return sehWalkPrefTree(mgr, g_sym.vtColorSetPrefCtrl);
}

// ---------------------------------------------------------------- Project / UColorSet helpers
struct alignas(8) UColorBuf { uint8_t bytes[0x18]; };

void* activeProjectRoot()
{
    if (!g_sym.gProject || !g_sym.vtMRoot) return nullptr;
    void* proj = nullptr;
    if (!sehCopy(g_sym.gProject, &proj, sizeof(proj)) || !proj) return nullptr;
    void* root = nullptr;
    if (!sehRead(proj, 0xF8, root) || !root) return nullptr;
    return safeVtable(root) == g_sym.vtMRoot ? root : nullptr;
}

void* activeProjectPalette(void* root)
{
    if (!root || !g_sym.projectSet || !g_sym.accessorInstance) return nullptr;
    void* acc = nullptr;
    sehCallR(acc, reinterpret_cast<void*>(g_sym.accessorInstance));
    void* pal = nullptr;
    if (!sehCallR(pal, reinterpret_cast<void*>(g_sym.projectSet), root)) return nullptr;
    return pal;
}

int32_t palCount(void* pal)
{
    if (!pal) return -1;
    void* arr = static_cast<char*>(pal) + 0x18;
    int32_t n = -1;
    sehCallR(n, vslotFn(arr, 2), arr);
    return n;
}

bool palGetColor(void* pal, int32_t index, uint64_t& outGtk)
{
    if (!pal || !g_sym.palGetColor) return false;
    uint64_t* r = nullptr;
    uint64_t tmp = 0;
    if (!sehCallR(r, reinterpret_cast<void*>(g_sym.palGetColor), pal, &tmp, index)) return false;
    outGtk = r ? *r : tmp;
    return true;
}

bool palGetArgbChecked(void* pal, int32_t index, uint32_t& outArgb)
{
    uint64_t g = 0;
    if (!palGetColor(pal, index, g)) return false;
    outArgb = custom::hex::gtkColorToArgb(g) | 0xFF000000u;
    return true;
}

uint32_t palGetArgb(void* pal, int32_t index)
{
    uint32_t argb = 0xFF808080u;
    palGetArgbChecked(pal, index, argb);
    return argb;
}

bool palCopyName16(void* pal, int32_t index, char16_t* out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = u'\0';
    if (!pal || !g_sym.palGetName) return false;
    void* fs = nullptr;
    if (!sehCallR(fs, reinterpret_cast<void*>(g_sym.palGetName), pal, index) || !fs) return false;
    fstringToUtf16Buf(fs, out, cap);
    return true;
}

int32_t palIndexOfArgb(void* pal, uint32_t argb)
{
    if (!pal || !g_sym.ucolorCtorArgb || !g_sym.palIndexOf || !g_sym.ucolorDtor) return -2;
    UColorBuf buf{};
    void* c = nullptr;
    if (!sehCallR(c, reinterpret_cast<void*>(g_sym.ucolorCtorArgb), buf.bytes, argb | 0xFF000000u)) return -2;
    int32_t idx = -2;
    sehCallR(idx, reinterpret_cast<void*>(g_sym.palIndexOf), pal,
             reinterpret_cast<const uint64_t*>(buf.bytes + 0x10));
    sehCallV(reinterpret_cast<void*>(g_sym.ucolorDtor), buf.bytes);
    return idx;
}

int32_t palIndexOfName(void* pal, const std::string& targetName)
{
    if (!pal || !g_sym.palGetName || targetName.empty()) return -1;
    int32_t n = palCount(pal);
    for (int32_t i = 0; i < n && i < 4096; ++i) {
        void* fs = nullptr;
        if (!sehCallR(fs, reinterpret_cast<void*>(g_sym.palGetName), pal, i) || !fs) continue;
        std::string nm = fstringToUtf8(fs);
        if (_stricmp(nm.c_str(), targetName.c_str()) == 0) return i;
    }
    return -1;
}

bool palAddColorAt(void* pal, const char16_t* name, uint32_t argb, int32_t index)
{
    if (!pal || !name || !g_sym.ucolorCtorArgb || !g_sym.palAddColor || !g_sym.ucolorDtor) return false;
    UColorBuf buf{};
    void* c = nullptr;
    if (!sehCallR(c, reinterpret_cast<void*>(g_sym.ucolorCtorArgb), buf.bytes, argb | 0xFF000000u)) return false;
    bool ok = sehCallV(reinterpret_cast<void*>(g_sym.palAddColor), pal, name, buf.bytes, index);
    sehCallV(reinterpret_cast<void*>(g_sym.ucolorDtor), buf.bytes);
    return ok;
}

bool palSetSlotColorAndName(void* pal, int32_t index, uint32_t argb, const char16_t* name)
{
    if (!pal || !name || !g_sym.palSetColor || !g_sym.palSetName) return false;
    uint64_t gtk = custom::hex::argbToGtkColor(argb | 0xFF000000u);
    bool ok1 = sehCallV(reinterpret_cast<void*>(g_sym.palSetColor), pal, index, &gtk);
    bool ok2 = sehCallV(reinterpret_cast<void*>(g_sym.palSetName), pal, index, name);
    return ok1 && ok2;
}

bool palRemoveSlotAt(void* pal, int32_t index)
{
    if (!pal || !g_sym.palRemoveAt) return false;
    return sehCallV(reinterpret_cast<void*>(g_sym.palRemoveAt), pal, index);
}

// Lookup by exact ARGB, then by uppercase "#RRGGBB" name (case-insensitive), else append (only if Settings page reachable).
int32_t lookupOrAppendSlot(void* pal, uint32_t argb, bool& outAppended)
{
    outAppended = false;
    if (!pal) return -1;

    const uint32_t opaque = argb | 0xFF000000u;
    const std::string hexName = custom::hex::formatRgb(opaque);
    const int32_t byArgb = palIndexOfArgb(pal, opaque);
    const int32_t byName = (byArgb < 0) ? palIndexOfName(pal, hexName) : -1;
    const bool settingsOk = (byArgb < 0 && byName < 0) ? canReachSettingsColorPage() : true;

    const custom::logic::PaletteSlotDecision dec =
        custom::logic::decidePaletteSlotAction(byArgb, byName, settingsOk);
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

    const std::u16string name16 = custom::hex::formatRgb16(opaque);
    if (!palAddColorAt(pal, name16.c_str(), opaque, -1)) {
        H->log(H, CU_LOG_ERROR, "custom: UColorSet::addColor failed for %s", hexName.c_str());
        return -1;
    }
    H->colorSetPageRefresh(H);

    int32_t n = palIndexOfArgb(pal, opaque);
    if (n < 0) {
        H->log(H, CU_LOG_ERROR, "custom: appended %s not found via indexOf", hexName.c_str());
        return -1;
    }
    outAppended = true;
    return n;
}

// ---------------------------------------------------------------- Binding::IntValue helpers
int32_t ivGetInt(void* iv)
{
    if (!iv) return INT32_MIN;
    int32_t v = INT32_MIN;
    if (sehCallR(v, vslotFn(iv, 28), iv)) return v;
    sehRead(iv, 0x40, v);
    return v;
}

int32_t ivGetMax(void* iv)
{
    int32_t mx = INT32_MIN;
    sehRead(iv, 0x48, mx);
    return mx;
}

bool ivSetMax(void* iv, int32_t newMax)
{
    if (!iv) return false;
    // Primary Binding::IntValue vslot 32 (+0x100) raises max (+0x48).
    return sehCallV(vslotFn(iv, 32), iv, newMax);
}

bool ivSetIntNotify(void* iv, int32_t value)
{
    if (!iv) return false;
    void* iface = static_cast<char*>(iv) + 0x10; // IValue subobject
    return sehCallV(vslotFn(iface, 6), iface, value);
}

bool ivSetIntSilent(void* iv, int32_t value)
{
    if (!iv) return false;
    // Primary Binding::IntValue vslot 27 (+0xD8): updates stored value + deferred changed(1) without calling owner->update.
    return sehCallV(vslotFn(iv, 27), iv, value);
}

int32_t ctnGetIntByTag(void* ctn, int32_t tag)
{
    if (!ctn || !g_sym.ctnValueByTag) return INT32_MIN;
    void* val = nullptr;
    if (!sehCallR(val, reinterpret_cast<void*>(g_sym.ctnValueByTag), ctn, tag) || !val) return INT32_MIN;
    return ivGetInt(val);
}

// Disables/enables a Binding::Value via Cubase's own IValue::setActive (vslot 13, +0x68 on Value+0x10).
// Toggles bit 9 (0x200) of Value+0x20 and broadcasts changed(1), which drives UControl::update ->
// AppUIControl::setEnabled(bool) so bound <push-button> views paint and behave as native disabled buttons.
bool ivIsActive(void* val)
{
    if (!val) return false;
    void* iface = static_cast<char*>(val) + 0x10; // IValue subobject
    uint8_t active = 0;
    if (sehCallR(active, vslotFn(iface, 14), iface)) return active != 0;
    return false;
}

bool setValueActive(void* val, bool active)
{
    if (!val || !g_sym.vtBindingValue || safeVtable(val) != g_sym.vtBindingValue) return false;
    void* iface = static_cast<char*>(val) + 0x10; // IValue subobject
    return sehCallV(vslotFn(iface, 13), iface, static_cast<uint8_t>(active ? 1 : 0));
}

bool setRowButtonEnabled(void* nativeCtn, int32_t tag, bool enabled)
{
    if (!nativeCtn || !g_sym.ctnValueByTag) return false;
    void* val = nullptr;
    if (!sehCallR(val, reinterpret_cast<void*>(g_sym.ctnValueByTag), nativeCtn, tag) || !val) return false;
    return setValueActive(val, enabled);
}

// ---------------------------------------------------------------- Four-entry recognition, palette, start colour, apply
EntryKind classifyController(void* ctrl)
{
    void* vt = safeVtable(ctrl);
    if (!vt) return EntryKind::None;
    if (vt == g_sym.vtApplyCtrl) return EntryKind::Apply;
    if (vt == g_sym.vtTrackCtrl) return EntryKind::Track;
    if (vt == g_sym.vtEventCtrl) return EntryKind::Event;
    if (vt == g_sym.vtSelectCtrl) return EntryKind::Select;
    return EntryKind::None;
}

// Shared +0x28 color-set popup interface vslot 3 returns IColorSet* = UColorSet* + 0x10.
void* paletteOfController(void* ctrl)
{
    if (!ctrl) return nullptr;
    void* iface = static_cast<char*>(ctrl) + 0x28;
    void* ics = nullptr;
    if (!sehCallR(ics, vslotFn(iface, 3), iface) || !ics) return nullptr;
    return static_cast<char*>(ics) - 0x10;
}

void* indexValueOfController(EntryKind kind, void* ctrl)
{
    if (!ctrl) return nullptr;
    void* iv = nullptr;
    if (kind == EntryKind::Apply) {
        if (g_sym.ctnValueByTag) {
            sehCallR(iv, reinterpret_cast<void*>(g_sym.ctnValueByTag),
                     static_cast<char*>(ctrl) + 0x128, 1);
        }
    } else if (kind == EntryKind::Track || kind == EntryKind::Event) {
        sehRead(ctrl, 0x120, iv);
    } else if (kind == EntryKind::Select) {
        sehRead(ctrl, 0x150, iv);
    }
    return iv;
}

void* useDefaultValueOfController(EntryKind kind, void* ctrl)
{
    if (!ctrl) return nullptr;
    void* val = nullptr;
    if (kind == EntryKind::Apply) {
        if (g_sym.ctnValueByTag) {
            sehCallR(val, reinterpret_cast<void*>(g_sym.ctnValueByTag),
                     static_cast<char*>(ctrl) + 0x128, 2);
        }
    } else if (kind == EntryKind::Track || kind == EntryKind::Event) {
        sehRead(ctrl, 0x130, val);
    } else if (kind == EntryKind::Select) {
        sehRead(ctrl, 0x160, val);
    }
    return val;
}

bool farbOfObject(void* obj, int32_t& outIdx)
{
    outIdx = -1;
    if (!obj || !g_sym.evGetColorIndex) return false;
    uint8_t has = 0;
    int32_t idx = -1;
    if (!sehCallR(has, reinterpret_cast<void*>(g_sym.evGetColorIndex), obj, &idx) || !has) return false;
    outIdx = idx;
    return true;
}

bool colrOfObject(void* obj, uint32_t& outArgb)
{
    outArgb = 0;
    if (!obj || !g_sym.evGetDirectColor) return false;
    uint8_t has = 0;
    uint32_t argb = 0;
    if (!sehCallR(has, reinterpret_cast<void*>(g_sym.evGetDirectColor), obj, &argb) || !has) return false;
    outArgb = argb | 0xFF000000u;
    return true;
}

uint32_t skinEventBackDefault()
{
    return (H && H->skinColor) ? (H->skinColor("eventBackDefault", 0xFF90A0B0u) | 0xFF000000u) : 0xFF90A0B0u;
}

bool defaultColorOfTrack(void* trackEvent, uint32_t& outArgb)
{
    if (!trackEvent) return false;
    void* ic = nullptr;
    if (sehRead(trackEvent, 0xA8, ic) && ic) {
        void* tc = static_cast<char*>(ic) - 0x10;
        if (safeVtable(tc) == g_sym.vtTrackCtrl) {
            uint64_t defGtk = 0;
            if (sehRead(tc, 0x138, defGtk)) {
                outArgb = custom::hex::gtkColorToArgb(defGtk) | 0xFF000000u;
                return true;
            }
        }
    }
    return false;
}

bool resolvedColorOfTrack(void* trackEvent, void* pal, uint32_t& outArgb, int32_t& outSlot)
{
    outSlot = -1;
    if (!trackEvent) return false;
    uint32_t directArgb = 0;
    if (colrOfObject(trackEvent, directArgb)) {
        outArgb = directArgb;
        return true;
    }
    int32_t idx = -1;
    if (farbOfObject(trackEvent, idx) && idx >= 0 && pal) {
        outSlot = idx;
        outArgb = palGetArgb(pal, idx);
        return true;
    }
    // Uncoloured track: read its cached MTrackEventColorController (MTrackEvent+0xA8 = IController*) for resolved default colour.
    void* ic = nullptr;
    if (sehRead(trackEvent, 0xA8, ic) && ic) {
        void* tc = static_cast<char*>(ic) - 0x10;
        if (safeVtable(tc) == g_sym.vtTrackCtrl && g_sym.evGetResolvedColor) {
            uint64_t gtk = 0;
            uint64_t* r = nullptr;
            if (sehCallR(r, reinterpret_cast<void*>(g_sym.evGetResolvedColor), tc, &gtk)) {
                outArgb = custom::hex::gtkColorToArgb(r ? *r : gtk) | 0xFF000000u;
                return true;
            }
        }
    }
    return false;
}

bool collectSelectedTracksInRoot(void* root, std::vector<void*>& outTracks)
{
    outTracks.clear();
    if (!root || !g_sym.vtTrackListColl || !g_sym.collectSelected) return false;
    void* coll = nullptr;
    if (!sehRead(root, 0x90, coll) || safeVtable(coll) != g_sym.vtTrackListColl) return false;
    return sehCallV(reinterpret_cast<void*>(g_sym.collectSelected), coll, &outTracks);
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

void resolveEntry1Start(void* ctrl, void* pal, uint32_t& outArgb)
{
    outArgb = 0xFF808080u;

    void* root = nullptr;
    if (sehRead(ctrl, 0x118, root) && safeVtable(root) != g_sym.vtMRoot) root = nullptr;

    // 1. Check focused view's event selection via SelectionAccessor (ctrl+0x200 -> sa+0x30).
    void* sa = nullptr;
    void* view = nullptr;
    if (sehRead(ctrl, 0x200, sa) && sa) sehRead(sa, 0x30, view);

    if (view) {
        void* sel = nullptr;
        uint8_t isEmpty = 1;
        if (sehCallR(sel, vslotFn(view, 0x3C8 / 8), view) && sel &&
            sehCallR(isEmpty, vslotFn(sel, 0xD8 / 8), sel) && !isEmpty) {
            void* it = nullptr;
            if (sehCallR(it, vslotFn(sel, 0x138 / 8), sel) && it) {
                void* firstEv = nullptr;
                for (int count = 0; count < 4096; ++count) {
                    uint8_t done = 1;
                    if (!sehCallR(done, vslotFn(it, 1), it) || done) break;
                    void* ev = nullptr;
                    if (sehCallR(ev, vslotFn(it, 2), it) && ev) {
                        firstEv = ev;
                        break;
                    }
                }
                sehCallV(vslotFn(it, 0), it, 1);

                if (firstEv) {
                    uint32_t directArgb = 0;
                    if (colrOfObject(firstEv, directArgb)) {
                        outArgb = directArgb;
                        return;
                    }
                    int32_t firstIdx = -1;
                    if (farbOfObject(firstEv, firstIdx) && firstIdx >= 0 && pal) {
                        outArgb = palGetArgb(pal, firstIdx);
                        return;
                    }
                    // Event has no own colour -> resolve start colour from its track.
                    void* tev = nullptr;
                    if (g_sym.evGetTrack) sehCallR(tev, reinterpret_cast<void*>(g_sym.evGetTrack), firstEv);
                    int32_t trackSlotUnused = -1;
                    if (tev && resolvedColorOfTrack(tev, pal, outArgb, trackSlotUnused)) return;
                    outArgb = skinEventBackDefault();
                    return;
                }
            }
        }
    }

    // 2. Track mode: collect selected tracks via Cubase's verified Tracks::collectSelected.
    std::vector<void*> selTracks;
    if (collectSelectedTracksInRoot(root, selTracks) && !selTracks.empty()) {
        int32_t unusedSlot = -1;
        if (resolvedColorOfTrack(selTracks[0], pal, outArgb, unusedSlot)) return;
    }

    // 3. Fallback (e.g. right after Cubase start): public trackList/trackInfo, then tag 1, then slot 0.
    if (firstSelectedTrackInfoColor(outArgb)) return;

    const int32_t tag1 = ctnGetIntByTag(static_cast<char*>(ctrl) + 0x128, 1);
    if (pal && tag1 >= 0 && tag1 < palCount(pal)) {
        outArgb = palGetArgb(pal, tag1);
        return;
    }
    if (pal && palCount(pal) > 0) {
        outArgb = palGetArgb(pal, 0);
    }
}

// Resolves what Entry 1's Default action turns the current selection into, without reading the
// stale pre-action 'Farb'/'Colr' of the selected track/event (GAction("Color","Apply",-1) may
// still be queued when the deferred useDefault update arrives).
uint32_t resolveEntry1DefaultColor(void* ctrl, void* pal)
{
    void* sa = nullptr;
    void* view = nullptr;
    if (sehRead(ctrl, 0x200, sa) && sa) sehRead(sa, 0x30, view);
    if (view) {
        void* sel = nullptr;
        uint8_t isEmpty = 1;
        if (sehCallR(sel, vslotFn(view, 0x3C8 / 8), view) && sel &&
            sehCallR(isEmpty, vslotFn(sel, 0xD8 / 8), sel) && !isEmpty) {
            void* it = nullptr;
            if (sehCallR(it, vslotFn(sel, 0x138 / 8), sel) && it) {
                void* firstEv = nullptr;
                for (int count = 0; count < 4096; ++count) {
                    uint8_t done = 1;
                    if (!sehCallR(done, vslotFn(it, 1), it) || done) break;
                    void* ev = nullptr;
                    if (sehCallR(ev, vslotFn(it, 2), it) && ev) {
                        firstEv = ev;
                        break;
                    }
                }
                sehCallV(vslotFn(it, 0), it, 1);
                if (firstEv) {
                    // Event mode: "Set Event Color to Track" -> parent track's colour.
                    void* tev = nullptr;
                    if (g_sym.evGetTrack) sehCallR(tev, reinterpret_cast<void*>(g_sym.evGetTrack), firstEv);
                    uint32_t trkArgb = 0;
                    int32_t unusedSlot = -1;
                    if (tev && resolvedColorOfTrack(tev, pal, trkArgb, unusedSlot)) return trkArgb;
                    return skinEventBackDefault();
                }
            }
        }
    }

    // Track mode: "Set Track Color to Default" -> track's default colour (ctrl+0x138) or eventBackDefault.
    void* root = nullptr;
    if (sehRead(ctrl, 0x118, root) && safeVtable(root) != g_sym.vtMRoot) root = nullptr;
    std::vector<void*> selTracks;
    if (collectSelectedTracksInRoot(root, selTracks) && !selTracks.empty()) {
        uint32_t defArgb = 0;
        if (defaultColorOfTrack(selTracks[0], defArgb)) return defArgb;
    }
    return skinEventBackDefault();
}

void resolveEntryStart(EntryKind kind, void* ctrl, void* pal, uint32_t& outArgb, int32_t& outTargetSlot)
{
    outTargetSlot = -1;
    outArgb = 0xFF808080u;

    if (kind == EntryKind::Apply) {
        // Entry 1 (Colorize) never draws Cubase's white selection frame on any swatch,
        // so outTargetSlot stays -1 and the Delete / Replace buttons stay disabled.
        resolveEntry1Start(ctrl, pal, outArgb);
        return;
    }

    void* iv = indexValueOfController(kind, ctrl);
    const int32_t idx = ivGetInt(iv);
    outTargetSlot = (idx >= 0) ? idx : -1;

    if (kind == EntryKind::Track) {
        uint64_t gtk = 0;
        uint64_t* r = nullptr;
        if (g_sym.evGetResolvedColor &&
            sehCallR(r, reinterpret_cast<void*>(g_sym.evGetResolvedColor), ctrl, &gtk)) {
            outArgb = custom::hex::gtkColorToArgb(r ? *r : gtk) | 0xFF000000u;
            return;
        }
        if (pal && idx >= 0) outArgb = palGetArgb(pal, idx);
        return;
    }

    if (kind == EntryKind::Event) {
        // An event with its own direct 'Colr' attribute has colorIndex == -1; check 'Colr' first.
        void* ev = nullptr;
        if (sehRead(ctrl, 0x108, ev) && ev) {
            uint32_t directArgb = 0;
            if (colrOfObject(ev, directArgb)) {
                outArgb = directArgb;
                return;
            }
        }
        // For an uncoloured event (-1), MEventColorControllerBase::getResolvedColor returns black (ctrl+0x138 = 0xFF000000).
        // Resolve start colour from the event's parent track instead, while keeping outTargetSlot = -1 (no white frame).
        if (idx >= 0) {
            uint64_t gtk = 0;
            uint64_t* r = nullptr;
            if (g_sym.evGetResolvedColor &&
                sehCallR(r, reinterpret_cast<void*>(g_sym.evGetResolvedColor), ctrl, &gtk)) {
                outArgb = custom::hex::gtkColorToArgb(r ? *r : gtk) | 0xFF000000u;
                return;
            }
            if (pal) outArgb = palGetArgb(pal, idx);
            return;
        }
        if (ev && g_sym.evGetTrack) {
            void* tev = nullptr;
            if (sehCallR(tev, reinterpret_cast<void*>(g_sym.evGetTrack), ev) && tev) {
                int32_t trackSlotUnused = -1;
                if (resolvedColorOfTrack(tev, pal, outArgb, trackSlotUnused)) return;
            }
        }
        outArgb = skinEventBackDefault();
        return;
    }

    if (kind == EntryKind::Select) {
        if (pal && idx >= 0) {
            outArgb = palGetArgb(pal, idx);
            return;
        }
        if (pal) {
            // IColorSet::getColor (vslot 4) returns packed 32-bit ARGB (0xFFFFFFFF for -1),
            // matching SelectColorFromColorSetPopupController's own colorspec.
            void* ics = static_cast<char*>(pal) + 0x10;
            uint32_t argb = 0;
            if (sehCallR(argb, vslotFn(ics, 4), ics, idx)) {
                outArgb = argb | 0xFF000000u;
            }
        }
    }
}

void applySlotToEntry(EntryKind kind, void* ctrl, void* pal, int32_t slotIndex, bool wasAppended)
{
    if (!ctrl || slotIndex < 0) return;

    if (kind == EntryKind::Apply) {
        if (safeVtable(ctrl) != g_sym.vtApplyCtrl || !g_sym.applyIndex) return;
        sehCallV(reinterpret_cast<void*>(g_sym.applyIndex), ctrl, slotIndex);
        return;
    }

    if (kind == EntryKind::Track || kind == EntryKind::Event) {
        void* expectedVt = (kind == EntryKind::Track) ? g_sym.vtTrackCtrl : g_sym.vtEventCtrl;
        if (safeVtable(ctrl) != expectedVt) return;
        void* iv = indexValueOfController(kind, ctrl);
        if (!iv) return;
        const int32_t mx = ivGetMax(iv);
        if (wasAppended || slotIndex > mx) {
            const int32_t count = pal ? palCount(pal) : -1;
            const int32_t targetMax = (count > slotIndex) ? (count - 1) : slotIndex;
            ivSetMax(iv, targetMax);
        }
        ivSetIntNotify(iv, slotIndex);
        return;
    }

    if (kind == EntryKind::Select) {
        if (safeVtable(ctrl) != g_sym.vtSelectCtrl) return;
        void* iv = indexValueOfController(kind, ctrl);
        if (!iv) return;
        // Entry 4's IntDefValue initializes max == palette count, so a newly appended slot needs no raise.
        ivSetIntNotify(iv, slotIndex);
    }
}

// ---------------------------------------------------------------- T3b: Undoable Replace / Delete on user-added slots
struct PaletteReplacePayload {
    int32_t  slotIndex;
    uint32_t oldArgb;
    uint32_t newArgb;
    char16_t oldName[128];
    char16_t newName[128];
};

struct PaletteDeletePayload {
    int32_t  slotIndex;
    uint32_t argb;
    char16_t name[128];
};

int onUndoPaletteReplace(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteReplacePayload)) return 0;
    const auto* p = static_cast<const PaletteReplacePayload*>(raw);
    void* root = activeProjectRoot();
    void* pal = activeProjectPalette(root);
    if (!pal) return 0;
    if (!custom::logic::canReplaceSlotAt(p->slotIndex, palCount(pal))) {
        if (H) H->log(H, CU_LOG_WARN, "custom: undo replace skipped - slot %d out of range", p->slotIndex);
        return 0;
    }
    uint32_t curArgb = 0;
    char16_t curName[128]{};
    if (!palGetArgbChecked(pal, p->slotIndex, curArgb) || !palCopyName16(pal, p->slotIndex, curName, 128) ||
        !custom::logic::slotMatchesExpected(curArgb, curName, p->newArgb, p->newName)) {
        if (H) H->log(H, CU_LOG_WARN, "custom: undo replace skipped - slot %d changed externally", p->slotIndex);
        return 0;
    }
    palSetSlotColorAndName(pal, p->slotIndex, p->oldArgb, p->oldName);
    if (H && CU_HOST_HAS_FN(H, colorSetPageRefresh)) H->colorSetPageRefresh(H);
    return 0;
}

int onRedoPaletteReplace(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteReplacePayload)) return 0;
    const auto* p = static_cast<const PaletteReplacePayload*>(raw);
    void* root = activeProjectRoot();
    void* pal = activeProjectPalette(root);
    if (!pal) return 0;
    if (!custom::logic::canReplaceSlotAt(p->slotIndex, palCount(pal))) {
        if (H) H->log(H, CU_LOG_WARN, "custom: redo replace skipped - slot %d out of range", p->slotIndex);
        return 0;
    }
    uint32_t curArgb = 0;
    char16_t curName[128]{};
    if (!palGetArgbChecked(pal, p->slotIndex, curArgb) || !palCopyName16(pal, p->slotIndex, curName, 128) ||
        !custom::logic::slotMatchesExpected(curArgb, curName, p->oldArgb, p->oldName)) {
        if (H) H->log(H, CU_LOG_WARN, "custom: redo replace skipped - slot %d changed externally", p->slotIndex);
        return 0;
    }
    palSetSlotColorAndName(pal, p->slotIndex, p->newArgb, p->newName);
    if (H && CU_HOST_HAS_FN(H, colorSetPageRefresh)) H->colorSetPageRefresh(H);
    return 0;
}

int onUndoPaletteDelete(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteDeletePayload)) return 0;
    const auto* p = static_cast<const PaletteDeletePayload*>(raw);
    void* root = activeProjectRoot();
    void* pal = activeProjectPalette(root);
    if (!pal) return 0;
    const int32_t insertAt = custom::logic::insertIndexForUndoDelete(p->slotIndex, palCount(pal));
    palAddColorAt(pal, p->name, p->argb, insertAt);
    if (H && CU_HOST_HAS_FN(H, colorSetPageRefresh)) H->colorSetPageRefresh(H);
    return 0;
}

int onRedoPaletteDelete(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteDeletePayload)) return 0;
    const auto* p = static_cast<const PaletteDeletePayload*>(raw);
    void* root = activeProjectRoot();
    void* pal = activeProjectPalette(root);
    if (!pal) return 0;
    if (!custom::logic::canRemoveSlotAt(p->slotIndex, palCount(pal))) {
        if (H) H->log(H, CU_LOG_WARN, "custom: redo delete skipped - slot %d out of range", p->slotIndex);
        return 0;
    }
    uint32_t curArgb = 0;
    char16_t curName[128]{};
    if (!palGetArgbChecked(pal, p->slotIndex, curArgb) || !palCopyName16(pal, p->slotIndex, curName, 128) ||
        !custom::logic::slotMatchesExpected(curArgb, curName, p->argb, p->name)) {
        if (H) H->log(H, CU_LOG_WARN, "custom: redo delete skipped - slot %d changed externally", p->slotIndex);
        return 0;
    }
    palRemoveSlotAt(pal, p->slotIndex);
    if (H && CU_HOST_HAS_FN(H, colorSetPageRefresh)) H->colorSetPageRefresh(H);
    return 0;
}

// Stack-allocated IColorIndexTransformer compatible with Cubase's MEventColoringTransformerTraversal.
struct DeleteIndexTransformer {
    void* const* vtable;
    int32_t      deletedSlot;
};

void* __fastcall deleteTransformerDtor(DeleteIndexTransformer* self, unsigned) { return self; }
uint8_t __fastcall deleteTransformerIsValid(DeleteIndexTransformer*) { return 1; }
int32_t __fastcall deleteTransformerMap(DeleteIndexTransformer* self, int32_t oldIdx)
{
    return custom::logic::remapIndexAfterDelete(oldIdx, self->deletedSlot);
}

void* const kDeleteTransformerVtable[3] = {
    reinterpret_cast<void*>(&deleteTransformerDtor),
    reinterpret_cast<void*>(&deleteTransformerIsValid),
    reinterpret_cast<void*>(&deleteTransformerMap),
};

// Runs MRoot traversal with MEventColoringTransformerTraversal + MCommandPreparer and commits
// the generated MColorCommand macro into the caller's open undo group via MCommandPreparer::commit.
bool sehRemapProjectColorsForDelete(void* root, int32_t delIdx, const char16_t* cmdName)
{
    if (!root || !g_sym.preparerCtor || !g_sym.preparerDtor || !g_sym.preparerCommit || !g_sym.traversalCtor)
        return false;

    DeleteIndexTransformer transformer{ kDeleteTransformerVtable, delIdx };
    alignas(16) uint8_t preparer[0x40]{};
    alignas(16) uint8_t traversal[0x20]{};
    bool preparerAlive = false;

    __try {
        g_sym.preparerCtor(preparer, root, nullptr, 0);
        preparerAlive = true;
        g_sym.traversalCtor(traversal, &transformer, preparer);

        // MRoot primary vslot 120 (+0x3C0): traverse(root, traversal, 0, 1).
        using TraverseFn = void (__fastcall*)(void*, void*, int64_t, int64_t);
        auto traverseFn = reinterpret_cast<TraverseFn>(vtblOf(root)[120]);
        traverseFn(root, traversal, 0, 1);

        // commit returns 1 if >= 1 command was pushed, 0 if no track/event needed remapping; both succeed.
        g_sym.preparerCommit(preparer, cmdName);
        g_sym.preparerDtor(preparer);
        preparerAlive = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (preparerAlive) {
            __try { g_sym.preparerDtor(preparer); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        return false;
    }
}

bool replacePaletteSlotUndoable(void* pal, int32_t slotIndex, uint32_t newArgb)
{
    if (!g_editSlotReady || !H || !CU_HOST_HAS_FN(H, undoPush)) return false;

    void* root = activeProjectRoot();
    void* activePal = activeProjectPalette(root);
    if (!root || !activePal) return false;
    if (pal && activePal != pal) {
        H->log(H, CU_LOG_WARN, "custom: popup palette differs from active project palette - refusing replace");
        return false;
    }
    pal = activePal;

    const int32_t count = palCount(pal);
    if (!custom::logic::canEditPaletteSlot(slotIndex, count, g_editSlotReady)) return false;

    const uint32_t opaqueNew = newArgb | 0xFF000000u;
    PaletteReplacePayload payload{};
    payload.slotIndex = slotIndex;
    if (!palGetArgbChecked(pal, slotIndex, payload.oldArgb)) return false;
    payload.newArgb = opaqueNew;
    palCopyName16(pal, slotIndex, payload.oldName, 128);

    const std::u16string newName16 = custom::hex::formatRgb16(opaqueNew);
    custom::logic::copyUtf16Truncated(newName16, payload.newName, 128);

    if (!palSetSlotColorAndName(pal, slotIndex, opaqueNew, payload.newName)) {
        H->log(H, CU_LOG_ERROR, "custom: failed to replace palette slot %d", slotIndex);
        return false;
    }
    if (CU_HOST_HAS_FN(H, colorSetPageRefresh)) H->colorSetPageRefresh(H);

    const char* title = isZhUi() ? "\xE6\x9B\xBF\xE6\x8D\xA2\xE8\xB0\x83\xE8\x89\xB2\xE6\x9D\xBF\xE9\xA2\x9C\xE8\x89\xB2"
                                 : "Replace Palette Color";
    int rc = H->undoPush(H, title, &payload, sizeof(payload),
                         &onUndoPaletteReplace, &onRedoPaletteReplace, nullptr);
    if (rc != CU_UNDO_OK) {
        H->log(H, CU_LOG_WARN, "custom: undoPush failed (%d) on replace slot %d - reverting", rc, slotIndex);
        palSetSlotColorAndName(pal, slotIndex, payload.oldArgb, payload.oldName);
        if (CU_HOST_HAS_FN(H, colorSetPageRefresh)) H->colorSetPageRefresh(H);
        return false;
    }
    return true;
}

bool deletePaletteSlotUndoable(EntryKind entry, void* ctrl, void* pal, int32_t delIdx)
{
    if (!g_editSlotReady || !H || !CU_HOST_HAS_FN(H, undoGroupBegin) || !CU_HOST_HAS_FN(H, undoGroupEnd) ||
        !CU_HOST_HAS_FN(H, undoGroupAbort) || !CU_HOST_HAS_FN(H, undoPush)) {
        return false;
    }
    if (!canReachSettingsColorPage()) {
        H->log(H, CU_LOG_WARN,
               "custom: Settings project colour page controller unreachable - refusing delete of slot %d", delIdx);
        return false;
    }

    void* root = activeProjectRoot();
    void* activePal = activeProjectPalette(root);
    if (!root || !activePal) return false;
    if (pal && activePal != pal) {
        H->log(H, CU_LOG_WARN, "custom: popup palette differs from active project palette - refusing delete");
        return false;
    }
    pal = activePal;

    const int32_t count = palCount(pal);
    if (!custom::logic::canEditPaletteSlot(delIdx, count, g_editSlotReady)) return false;

    PaletteDeletePayload payload{};
    payload.slotIndex = delIdx;
    if (!palGetArgbChecked(pal, delIdx, payload.argb)) return false;
    palCopyName16(pal, delIdx, payload.name, 128);

    if (H->undoGroupBegin(H) != CU_UNDO_OK) {
        H->log(H, CU_LOG_WARN, "custom: undoGroupBegin failed on delete slot %d", delIdx);
        return false;
    }

    // Step 1: Remap all project tracks and events first (delIdx -> -1, k > delIdx -> k - 1).
    const char16_t* cmdName16 = isZhUi() ? u"\u5220\u9664\u8C03\u8272\u677F\u989C\u8272"
                                         : u"Delete Palette Color";
    if (!sehRemapProjectColorsForDelete(root, delIdx, cmdName16)) {
        H->log(H, CU_LOG_ERROR, "custom: remap traversal failed on delete slot %d - aborting group", delIdx);
        H->undoGroupAbort(H, 1);
        return false;
    }

    // Step 2: Remove palette slot and push mod undo entry (reverse undo restores slot before restoring indices).
    if (!palRemoveSlotAt(pal, delIdx)) {
        H->log(H, CU_LOG_ERROR, "custom: UColorSet::removeAt failed on slot %d - aborting group", delIdx);
        H->undoGroupAbort(H, 1);
        return false;
    }
    H->colorSetPageRefresh(H);

    int pushRc = H->undoPush(H, nullptr, &payload, sizeof(payload),
                             &onUndoPaletteDelete, &onRedoPaletteDelete, nullptr);
    if (pushRc != CU_UNDO_OK) {
        H->log(H, CU_LOG_ERROR, "custom: undoPush failed (%d) inside delete group - rolling back", pushRc);
        onUndoPaletteDelete(&payload, sizeof(payload));
        H->undoGroupAbort(H, 1);
        return false;
    }

    // Add Track dialog keeps its own colorIndex outside MRoot; reset to default (-1) before ending the group
    // so the dialog cannot hold a stale slot and any recording listener joins the same History step.
    if (entry == EntryKind::Select && ctrl && safeVtable(ctrl) == g_sym.vtSelectCtrl) {
        if (void* iv = indexValueOfController(entry, ctrl)) ivSetIntNotify(iv, -1);
    }

    const char* title = isZhUi() ? "\xE5\x88\xA0\xE9\x99\xA4\xE8\xB0\x83\xE8\x89\xB2\xE6\x9D\xBF\xE9\xA2\x9C\xE8\x89\xB2"
                                 : "Delete Palette Color";
    if (H->undoGroupEnd(H, title) != CU_UNDO_OK) {
        H->log(H, CU_LOG_WARN, "custom: undoGroupEnd returned non-OK on delete slot %d", delIdx);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- Per-popup state & IDependent listeners
// Minimal Steinberg::IDependent COM object (4 vtable slots: queryInterface, addRef, release, update).
// Attached to the entry's colorIndex (tag 1 on Entry 1; Binding::IntValue on Entries 2-3;
// Binding::IntDefValue on Entry 4) and useDefault (Binding::Value) so the picker, Hex field,
// and (on Entries 2-4) Delete / Replace row follow swatch and Default clicks while the popup stays open.
enum class WatchKind {
    ColorIndex = 0,
    UseDefault = 1,
};

struct ValueDep {
    void* const* vtable;
    int          popupId;
    WatchKind    kind;
};

struct WatchedValue {
    void*     obj = nullptr; // addRef'd Binding::Value / IntValue / IntDefValue
    ValueDep* dep = nullptr;
};

// Windows COM-compatible TUID bytes for Steinberg::FUnknown and Steinberg::IDependent.
constexpr uint8_t kFUnknownIid[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46,
};
constexpr uint8_t kIDependentIid[16] = {
    0xAE, 0x7A, 0x2B, 0xF5, 0x72, 0xDE, 0x6D, 0x41,
    0x8A, 0xF1, 0x8A, 0xCE, 0x9D, 0xD7, 0xBD, 0x5E,
};
// Steinberg::UI::Platform::IWin32Window IID (from Win32PlugFrame::create 0x392F04A -> 0x4798B40).
constexpr uint8_t kIWin32WindowIid[16] = {
    0x43, 0xBE, 0x06, 0xC4, 0xB9, 0xAD, 0x43, 0xC8,
    0x90, 0xBA, 0x16, 0x14, 0xD9, 0xB9, 0x2B, 0x62,
};
constexpr int32_t kComResultOk       = 0;
constexpr int32_t kComNoInterface    = static_cast<int32_t>(0x80004002u);
constexpr int32_t kDepMsgChanged     = 1;
constexpr int32_t kDepMsgDestroyed   = 2;
constexpr int32_t kDepMsgWillDestroy = 3;

struct PreviewLeaf {
    void* cmd = nullptr;
    void* target = nullptr;
    void* parent = nullptr;
};

struct PreviewTargetSpec {
    void* target = nullptr;
    void* parentList = nullptr;
};

struct PopupPreview {
    custom::logic::PreviewState state{};
    void*                       root = nullptr;
    std::vector<void*>          rootCmds;
    std::vector<PreviewLeaf>    leaves;
    std::vector<void*>          selectionKey;
    bool                        hasSavedColorIndex = false;
    int32_t                     savedColorIndex = -1;
    double                      beginMs = 0.0;
    double                      firstTickMs = 0.0;
    double                      lastTickMs = 0.0;
    double                      sumTickMs = 0.0;
    double                      maxTickMs = 0.0;
    uint64_t                    listNotifyCount = 0;
};

struct Popup {
    int                            id = 0;
    bool                           alive = true;
    EntryKind                      entry = EntryKind::None;
    void*                          ctrl = nullptr;
    custom::logic::EditRowState    editRow{};
    WatchedValue                   watchedColorIndex{};
    WatchedValue                   watchedUseDefault{};
    bool                           useDefaultWasActive = true;
    bool                           mouseDownOnDefault = false;
    HWND                           popupHwnd = nullptr;
    void*                          popupWin = nullptr;
    bool                           suppressMaxEcho = false;
    int32_t                        maxEchoVal = INT32_MIN;
    int32_t                        lastPaletteCount = -1;
    custom::picker::Instance       picker{};
    CuController                   row = nullptr;
    void*                          rowNativeCtn = nullptr; // alive until rowDestroyed
    void*                          rowView = nullptr;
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
std::map<void*, int> g_byVc;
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

bool entrySupportsLivePreview(EntryKind entry)
{
    return entry == EntryKind::Apply || entry == EntryKind::Track || entry == EntryKind::Event;
}

void* previewRootOf(EntryKind entry, void* ctrl)
{
    void* root = nullptr;
    if (entry == EntryKind::Apply) {
        sehRead(ctrl, 0x118, root);
    } else if (entry == EntryKind::Track || entry == EntryKind::Event) {
        sehRead(ctrl, 0x110, root);
    }
    // No fallback to the active project: a popup's preview belongs to its own project only.
    return (root && safeVtable(root) == g_sym.vtMRoot) ? root : nullptr;
}

// True while `root` is still one of Cubase's open projects: the project list at gProject+0x78 answers
// contains(root) (vslot 0x120 / 8, as MProjectManager::removeProject 0x279E390 asks before closing one).
// Only compares the pointer, so it is safe for a root that was closed and freed.
bool projectRootOpen(void* root)
{
    if (!root || !g_sym.gProject) return false;
    void* proj = nullptr;
    if (!sehCopy(g_sym.gProject, &proj, sizeof(proj)) || !proj) return false;
    void* list = static_cast<char*>(proj) + 0x78;
    uint8_t open = 0;
    return sehCallR(open, vslotFn(list, 0x120 / 8), list, root) && open != 0;
}

int projectIsModifiedFlag(void* root)
{
    if (!root || safeVtable(root) != g_sym.vtMRoot) return -1;
    void* iface = static_cast<char*>(root) + 0x98; // IProject4 subobject
    uint8_t mod = 0;
    if (!sehCallR(mod, vslotFn(iface, 21), iface)) return -1;
    return mod ? 1 : 0;
}

void* projectTopUndoAction(void* root)
{
    if (!root || safeVtable(root) != g_sym.vtMRoot) return nullptr;
    void* impl = nullptr;
    void* ium = nullptr;
    if (!sehRead(root, 0x178, impl) || !impl || !sehRead(impl, 0xC0, ium) || !ium) return nullptr;
    void* top = nullptr;
    sehCallR(top, vslotFn(ium, 7), ium); // IUndoManager::getTopAction (+0x38)
    return top;
}

std::string formatTargetColorState(void* obj)
{
    int32_t farb = -1;
    const bool hasFarb = farbOfObject(obj, farb);
    uint32_t colr = 0;
    const bool hasColr = colrOfObject(obj, colr);
    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "Farb=%s%d Colr=%s0x%08X",
                  hasFarb ? "" : "none/", hasFarb ? farb : -1,
                  hasColr ? "" : "none/", hasColr ? colr : 0u);
    return buf;
}

void* trackColorControllerOf(void* target)
{
    if (!target || !g_sym.vtTrackCtrl) return nullptr;
    void* ic = nullptr;
    if (!sehRead(target, 0xA8, ic) || !ic) return nullptr;
    void* ctrl = static_cast<char*>(ic) - 0x10;
    return (safeVtable(ctrl) == g_sym.vtTrackCtrl) ? ctrl : nullptr;
}

void notifyOneTrackColorCtrl(void* tc)
{
    if (!tc || !g_sym.updateColorSpec || safeVtable(tc) != g_sym.vtTrackCtrl) return;
    sehCallV(reinterpret_cast<void*>(g_sym.updateColorSpec), tc);
    // MTrackEventColorController vslot 29 (+0xE8) = notifyColorChanged (repaints track header band + tint).
    sehCallV(vslotFn(tc, 29), tc);
}

bool isTrackEventObj(void* obj)
{
    if (!obj) return false;
    uint8_t yes = 0;
    return sehCallR(yes, vslotFn(obj, 7), obj, "MTrackEvent", static_cast<uint8_t>(1)) && yes != 0;
}

void notifyPreviewTrackControllers(const std::vector<PreviewLeaf>& leaves, void* extraCtrl = nullptr)
{
    if (!g_sym.updateColorSpec) return;
    void* lastTarget = nullptr;
    bool notifiedExtra = (extraCtrl == nullptr);
    for (const PreviewLeaf& l : leaves) {
        if (!l.target || l.target == lastTarget) continue;
        lastTarget = l.target;
        void* tc1 = trackColorControllerOf(l.target);
        if (tc1) {
            notifyOneTrackColorCtrl(tc1);
            if (tc1 == extraCtrl) notifiedExtra = true;
        }
        // Folder / marker / tempo / video tracks allocate a separate MTrackEventColorController on their
        // PTrackController (0x2E948E0 -> ptc+0x40) instead of sharing MTrackEvent+0xA8.
        if (g_sym.getTrackCtrl && isTrackEventObj(l.target)) {
            void* ptc = nullptr;
            if (sehCallR(ptc, reinterpret_cast<void*>(g_sym.getTrackCtrl), l.target) && ptc) {
                void* ic2 = nullptr;
                if (sehRead(ptc, 0x40, ic2) && ic2) {
                    void* tc2 = static_cast<char*>(ic2) - 0x10;
                    if (tc2 != tc1 && safeVtable(tc2) == g_sym.vtTrackCtrl) {
                        notifyOneTrackColorCtrl(tc2);
                        if (tc2 == extraCtrl) notifiedExtra = true;
                    }
                }
                sehCallV(vslotFn(ptc, 2), ptc); // release addRef'd PTrackController from 0x273F5F0
            }
        }
    }
    if (!notifiedExtra && extraCtrl && safeVtable(extraCtrl) == g_sym.vtTrackCtrl) {
        notifyOneTrackColorCtrl(extraCtrl);
    }
}

void runPreviewRealParentDiffNotifies(const std::vector<PreviewLeaf>& leaves)
{
    for (const PreviewLeaf& l : leaves) {
        if (!l.target) continue;
        void* realParent = nullptr;
        sehCallR(realParent, vslotFn(l.target, 0x258 / 8), l.target);
        // Folder commands (0x1D0B8B0) store the folder's child sub-list at cmd+0x30 instead of MRoot;
        // notify the true parent list so PFolderTrackView repaints its header strip on begin/restore.
        if (realParent && realParent != l.parent) {
            sehCallV(vslotFn(realParent, 31), realParent, l.target, 0u);
        }
    }
}

void runPreviewListNotifies(const std::vector<PreviewLeaf>& leaves)
{
    for (const PreviewLeaf& l : leaves) {
        if (!l.target) continue;
        void* realParent = nullptr;
        sehCallR(realParent, vslotFn(l.target, 0x258 / 8), l.target);
        if (realParent) sehCallV(vslotFn(realParent, 31), realParent, l.target, 0u);
        if (l.parent && l.parent != realParent) {
            sehCallV(vslotFn(l.parent, 31), l.parent, l.target, 0u);
        }
        void* sub = nullptr;
        sehCallR(sub, vslotFn(l.target, 0x230 / 8), l.target);
        if (sub && g_sym.markListDirty) {
            sehCallV(reinterpret_cast<void*>(g_sym.markListDirty), sub, 2u);
        }
    }
}

void walkPreviewCommandLeaves(void* cmd, std::vector<PreviewLeaf>& out, int depth)
{
    if (!cmd || depth > 8 || out.size() >= 4096) return;
    void* vt = safeVtable(cmd);
    if (!vt) return;
    if (vt == g_sym.vtMColorCommand) {
        PreviewLeaf leaf{};
        leaf.cmd = cmd;
        sehRead(cmd, 0x28, leaf.target);
        sehRead(cmd, 0x30, leaf.parent);
        if (leaf.target) out.push_back(leaf);
        return;
    }
    if (vt == g_sym.vtMMacroCommand) {
        void* node = nullptr;
        if (!sehRead(cmd, 0x30 + 0x18, node)) return;
        for (int i = 0; node && i < 20000; ++i) {
            void* el = nullptr;
            if (sehRead(node, 8, el) && el) {
                walkPreviewCommandLeaves(el, out, depth + 1);
            }
            void* next = nullptr;
            if (!sehRead(node, 0, next)) break;
            node = next;
        }
    }
}

bool isObjectLocked(void* evOrTrack)
{
    uint8_t locked = 0;
    return evOrTrack && sehCallR(locked, vslotFn(evOrTrack, 0x2D0 / 8), evOrTrack) && locked != 0;
}

bool collectPreviewTargets(EntryKind entry, void* ctrl, void* root,
                           std::vector<PreviewTargetSpec>& outSpecs,
                           std::vector<void*>& outSelectionKey)
{
    outSpecs.clear();
    outSelectionKey.clear();
    if (!ctrl) return false;

    if (entry == EntryKind::Track || entry == EntryKind::Event) {
        void* target = nullptr;
        if (!sehRead(ctrl, 0x108, target) || !target) return false;
        void* parent = nullptr;
        sehCallR(parent, vslotFn(target, 0x258 / 8), target);
        outSpecs.push_back(PreviewTargetSpec{ target, parent });
        outSelectionKey.push_back(target);
        return true;
    }

    if (entry == EntryKind::Apply) {
        // 1. Event mode (mirrors 0x2E99570 and 0x2D9BA90): focused view's non-empty event selection.
        void* sa = nullptr;
        void* view = nullptr;
        if (sehRead(ctrl, 0x200, sa) && sa) sehRead(sa, 0x30, view);
        if (view) {
            void* sel = nullptr;
            uint8_t isEmpty = 1;
            if (sehCallR(sel, vslotFn(view, 0x3C8 / 8), view) && sel &&
                sehCallR(isEmpty, vslotFn(sel, 0xD8 / 8), sel) && !isEmpty) {
                void* it = nullptr;
                if (sehCallR(it, vslotFn(sel, 0x138 / 8), sel) && it) {
                    for (int count = 0; count < 4096; ++count) {
                        uint8_t done = 1;
                        if (!sehCallR(done, vslotFn(it, 1), it) || done) break;
                        void* ev = nullptr;
                        if (!sehCallR(ev, vslotFn(it, 2), it) || !ev) continue;
                        if (isObjectLocked(ev)) continue;
                        void* parent = nullptr;
                        sehCallR(parent, vslotFn(ev, 0x258 / 8), ev);
                        outSpecs.push_back(PreviewTargetSpec{ ev, parent });
                        outSelectionKey.push_back(ev);
                    }
                    sehCallV(vslotFn(it, 0), it, 1);
                }
                // Non-empty event selection stays in event mode even if all events are locked.
                return !outSpecs.empty();
            }
        }

        // 2. Track mode, only when the focused view is the Project window's track list (as Cubase's
        //    0x2E34CA0 checks): with an editor focused and nothing selected in it, Cubase's apply goes to
        //    the editor and changes nothing, so the preview must not colour the selected tracks either.
        uint8_t isTrackList = 0;
        if (!view || !sehCallR(isTrackList, vslotFn(view, 0x38 / 8), view, "PTrackViewList", 1) || !isTrackList) {
            return false;
        }
        std::vector<void*> selTracks;
        if (collectSelectedTracksInRoot(root, selTracks)) {
            for (void* trk : selTracks) {
                if (!trk || isObjectLocked(trk)) continue;
                outSpecs.push_back(PreviewTargetSpec{ trk, nullptr });
                outSelectionKey.push_back(trk);
            }
        }
        return !outSpecs.empty();
    }

    return false;
}

void logPreviewTargetsSummary(const char* phase, int popupId, const std::vector<PreviewLeaf>& leaves,
                              void* root)
{
    if (!H) return;
    const int mod = projectIsModifiedFlag(root);
    void* topAct = projectTopUndoAction(root);
    H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview %s: targets=%zu isModified=%d topAction=%p",
           popupId, phase, leaves.size(), mod, topAct);
    const size_t limit = std::min<size_t>(leaves.size(), 10);
    for (size_t i = 0; i < limit; ++i) {
        const std::string st = formatTargetColorState(leaves[i].target);
        H->log(H, CU_LOG_DEBUG, "custom:   [%zu] target=%p %s", i, leaves[i].target, st.c_str());
    }
    if (leaves.size() > limit) {
        H->log(H, CU_LOG_DEBUG, "custom:   ... %zu more target(s)", leaves.size() - limit);
    }
}

bool beginPopupPreview(Popup& p, uint32_t argb, uint64_t nowMs)
{
    if (!g_previewReady || !entrySupportsLivePreview(p.entry) || !p.ctrl) {
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    const double t0 = qpcNowMs();
    void* root = previewRootOf(p.entry, p.ctrl);
    // Preview only in the active project, only when the open-project check works (restore relies on it)
    // and only while the popup window is known: the subclass / input hook that restore before swatch,
    // Default, outside clicks and key commands need the popup window.
    const char* noPreview = !root ? "no project root"
                          : root != activeProjectRoot() ? "popup belongs to an inactive project"
                          : !projectRootOpen(root) ? "project list not readable"
                          : !p.popupHwnd ? "popup window not known"
                          : nullptr;
    if (noPreview) {
        if (H && !p.loggedNoPreview) {
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d no live preview: %s", p.id, noPreview);
        }
        p.loggedNoPreview = true;
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    std::vector<PreviewTargetSpec> specs;
    std::vector<void*> selKey;
    if (!collectPreviewTargets(p.entry, p.ctrl, root, specs, selKey) || specs.empty()) {
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    const uint32_t opaque = argb | 0xFF000000u;
    std::vector<void*> rootCmds;
    std::vector<PreviewLeaf> allLeaves;
    std::vector<PreviewLeaf> uniqueLeaves;
    std::vector<void*> seenTargets;
    rootCmds.reserve(specs.size());

    auto targetSeen = [&](void* t) {
        return std::find(seenTargets.begin(), seenTargets.end(), t) != seenTargets.end();
    };

    for (const PreviewTargetSpec& spec : specs) {
        if (!spec.target || targetSeen(spec.target)) continue;
        void* cmd = nullptr;
        void** r = nullptr;
        if (!sehCallR(r, reinterpret_cast<void*>(g_sym.colorCmdCreate), &cmd, spec.target, 0, spec.parentList) || !cmd) {
            continue;
        }
        std::vector<PreviewLeaf> cmdLeaves;
        walkPreviewCommandLeaves(cmd, cmdLeaves, 0);
        if (cmdLeaves.empty()) {
            sehCallV(vslotFn(cmd, 2), cmd);
            continue;
        }
        for (const PreviewLeaf& leaf : cmdLeaves) {
            uint16_t flags = 0;
            if (sehRead(leaf.cmd, 0x20, flags)) {
                flags &= static_cast<uint16_t>(~6u); // clear bit 2 (default) & bit 4 ('Farb') -> apply 'Colr' ARGB
                sehWrite(leaf.cmd, 0x20, flags);
            }
            sehWrite(leaf.cmd, 0x3C, opaque);
            allLeaves.push_back(leaf);
            if (!targetSeen(leaf.target)) {
                seenTargets.push_back(leaf.target);
                uniqueLeaves.push_back(leaf);
            }
        }
        rootCmds.push_back(cmd);
    }

    if (rootCmds.empty() || uniqueLeaves.empty()) {
        for (void* cmd : rootCmds) sehCallV(vslotFn(cmd, 2), cmd);
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    p.restoreEcho.disarm();
    p.preview.hasSavedColorIndex = false;
    p.preview.savedColorIndex = -1;
    if (p.entry == EntryKind::Track || p.entry == EntryKind::Event) {
        void* iv = p.watchedColorIndex.obj ? p.watchedColorIndex.obj : indexValueOfController(p.entry, p.ctrl);
        if (iv) {
            p.preview.savedColorIndex = ivGetInt(iv);
            p.preview.hasSavedColorIndex = true;
        }
    }

    logPreviewTargetsSummary("before", p.id, uniqueLeaves, root);

    // Execute commands without UndoManager; track executed count so a partial failure restores cleanly.
    size_t executed = 0;
    bool allOk = true;
    for (void* cmd : rootCmds) {
        uint8_t ok = 0;
        if (!sehCallR(ok, reinterpret_cast<void*>(g_sym.cmdExecute), cmd) || !ok) {
            allOk = false;
            break;
        }
        ++executed;
    }
    if (!allOk) {
        for (size_t i = executed; i-- > 0;) {
            sehCallV(vslotFn(rootCmds[i], 26), rootCmds[i]);
        }
        runPreviewRealParentDiffNotifies(uniqueLeaves);
    notifyPreviewTrackControllers(uniqueLeaves, (p.entry == EntryKind::Track) ? p.ctrl : nullptr);
        for (void* cmd : rootCmds) sehCallV(vslotFn(cmd, 2), cmd);
        p.preview.state.onBeginResult(false, 0, argb, nowMs);
        return false;
    }

    runPreviewRealParentDiffNotifies(uniqueLeaves);
    notifyPreviewTrackControllers(uniqueLeaves, (p.entry == EntryKind::Track) ? p.ctrl : nullptr);

    p.preview.root = root;
    p.preview.rootCmds = std::move(rootCmds);
    p.preview.leaves = std::move(uniqueLeaves);
    p.preview.selectionKey = std::move(selKey);
    p.preview.beginMs = qpcNowMs() - t0;
    p.preview.firstTickMs = 0.0;
    p.preview.lastTickMs = 0.0;
    p.preview.sumTickMs = 0.0;
    p.preview.maxTickMs = 0.0;
    p.preview.listNotifyCount = 1;
    p.preview.state.onBeginResult(true, p.preview.leaves.size(), opaque, nowMs);
    updatePreviewInputHook();

    if (H) {
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview begin 0x%08X on %zu target(s) in %.2f ms",
               p.id, opaque, p.preview.leaves.size(), p.preview.beginMs);
    }
    return true;
}

void tickPopupPreview(Popup& p, uint32_t argb, bool runListNotifies)
{
    if (!p.preview.state.active || !g_sym.evSetDirectColor) return;
    const uint32_t opaque = argb | 0xFF000000u;
    const double t0 = qpcNowMs();
    for (const PreviewLeaf& l : p.preview.leaves) {
        if (!l.target) continue;
        sehCallV(reinterpret_cast<void*>(g_sym.evSetDirectColor), l.target, opaque);
    }
    if (runListNotifies) {
        runPreviewListNotifies(p.preview.leaves);
        ++p.preview.listNotifyCount;
    }
    notifyPreviewTrackControllers(p.preview.leaves, (p.entry == EntryKind::Track) ? p.ctrl : nullptr);
    const double t1 = qpcNowMs();
    const double dt = t1 - t0;
    if (p.preview.firstTickMs == 0.0) p.preview.firstTickMs = t1;
    p.preview.lastTickMs = t1;
    p.preview.sumTickMs += dt;
    if (dt > p.preview.maxTickMs) p.preview.maxTickMs = dt;
}

void flushPopupPreviewListNotifies(Popup& p, uint64_t nowMs)
{
    if (!p.preview.state.active) return;
    runPreviewListNotifies(p.preview.leaves);
    notifyPreviewTrackControllers(p.preview.leaves, (p.entry == EntryKind::Track) ? p.ctrl : nullptr);
    ++p.preview.listNotifyCount;
    p.preview.state.markListNotified(nowMs);
}

// Live-preview gate (see custom::logic::PreviewEngagement): the popup is where the user works and Cubase
// is the foreground app. Returns the reason when it is closed.
const char* previewHeldReason(const Popup& p)
{
    if (!p.engagement.engaged) return "input outside the popup";
    const HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    if (!p.engagement.allowsPreview(fg && fgPid == GetCurrentProcessId())) return "Cubase not in front";
    return nullptr;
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
    const auto act = p.preview.state.onColorEdited(entrySupportsLivePreview(p.entry), g_previewReady, argb, nowMs);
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
    const uint64_t listNotifies = p.preview.listNotifyCount;
    const double spanMs = (p.preview.lastTickMs > p.preview.firstTickMs)
                              ? (p.preview.lastTickMs - p.preview.firstTickMs)
                              : 0.0;
    const double hz = (ticks >= 2 && spanMs > 0.0) ? ((static_cast<double>(ticks - 1) * 1000.0) / spanMs) : 0.0;

    // Restore on the preview's own project while it is open, active or not; a closed project (no longer in
    // Cubase's project list) is never touched: its commands are dropped unreleased.
    void* root = p.preview.root;
    const bool rootAlive = (root != nullptr && projectRootOpen(root) && safeVtable(root) == g_sym.vtMRoot);

    if (rootAlive) {
        // Undo every captured MCommand in reverse order (self-inverting vslot 26 restores exact prior 'Farb'/'Colr'/-1).
        for (size_t i = p.preview.rootCmds.size(); i-- > 0;) {
            void* cmd = p.preview.rootCmds[i];
            if (cmd) sehCallV(vslotFn(cmd, 26), cmd);
        }
        // Synchronously restore Entry 2/3 colorIndex so Replace / Delete / OK / swatch re-click immediately see the true slot.
        if (p.preview.hasSavedColorIndex && (p.entry == EntryKind::Track || p.entry == EntryKind::Event) && p.ctrl) {
            void* iv = p.watchedColorIndex.obj ? p.watchedColorIndex.obj : indexValueOfController(p.entry, p.ctrl);
            if (iv) ivSetIntSilent(iv, p.preview.savedColorIndex);
        }
        runPreviewRealParentDiffNotifies(p.preview.leaves);
        notifyPreviewTrackControllers(p.preview.leaves, (p.entry == EntryKind::Track) ? p.ctrl : nullptr);
        if (p.preview.hasSavedColorIndex && (p.entry == EntryKind::Track || p.entry == EntryKind::Event) && p.ctrl) {
            // The deferred colorIndex notifications of this restore must not reset the picker / edit state
            // when the popup stays open (a key command or gate close with the popup open).
            const int32_t saved = p.preview.savedColorIndex;
            p.restoreEcho.arm(saved, resolveFollowedColor(p, saved, saved < 0));
        }
        const double restoreMs = qpcNowMs() - t0;
        if (H) {
            H->log(H, CU_LOG_DEBUG,
                   "custom: popup #%d preview end (%s): targets=%zu restore=%.2f ms begin=%.2f ms ticks=%llu (full=%llu fast=%llu listNotifies=%llu avg=%.2f ms max=%.2f ms rate=%.1f Hz)",
                   p.id, why ? why : "?", p.preview.leaves.size(), restoreMs, p.preview.beginMs,
                   static_cast<unsigned long long>(ticks),
                   static_cast<unsigned long long>(fullTicks),
                   static_cast<unsigned long long>(fastTicks),
                   static_cast<unsigned long long>(listNotifies),
                   ticks ? (p.preview.sumTickMs / static_cast<double>(ticks)) : 0.0,
                   p.preview.maxTickMs, hz);
        }
        logPreviewTargetsSummary("restored", p.id, p.preview.leaves, root);
        for (void* cmd : p.preview.rootCmds) {
            if (cmd) sehCallV(vslotFn(cmd, 2), cmd);
        }
    } else if (H) {
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d preview dropped (%s): its project was closed",
               p.id, why ? why : "?");
    }

    p.preview.root = nullptr;
    p.preview.rootCmds.clear();
    p.preview.leaves.clear();
    p.preview.selectionKey.clear();
    p.preview.hasSavedColorIndex = false;
    p.preview.savedColorIndex = -1;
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
    if (!g_previewReady) return false;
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
void checkPreviewStillValid(Popup& p)
{
    if (!p.preview.state.active) return;
    if (p.preview.root != activeProjectRoot()) {
        endPopupPreview(p, "project-changed");
        return;
    }
    if (!previewAllowed(p)) return;
    if (p.entry != EntryKind::Apply || !p.ctrl) return;
    void* root = previewRootOf(p.entry, p.ctrl);
    if (!root || root != p.preview.root) {
        endPopupPreview(p, "project-changed");
        return;
    }
    std::vector<PreviewTargetSpec> curSpecs;
    std::vector<void*> curKey;
    collectPreviewTargets(p.entry, p.ctrl, root, curSpecs, curKey);
    if (curKey != p.preview.selectionKey) {
        endPopupPreview(p, "selection-changed");
    }
}

bool isWatchedIntValue(void* iv)
{
    if (!iv) return false;
    void* vt = safeVtable(iv);
    return vt && ((g_sym.vtIntValue && vt == g_sym.vtIntValue) ||
                  (g_sym.vtIntDefValue && vt == g_sym.vtIntDefValue));
}

bool isWatchedBindingValue(void* val)
{
    if (!val || !g_sym.vtBindingValue) return false;
    return safeVtable(val) == g_sym.vtBindingValue;
}

bool hasExpectedIndexVtable(EntryKind entry)
{
    return (entry == EntryKind::Select) ? (g_sym.vtIntDefValue != nullptr) : (g_sym.vtIntValue != nullptr);
}

void applyEditRowButtons(const Popup& p)
{
    if (!p.rowNativeCtn) return;
    const bool prevSyncing = g_syncing;
    g_syncing = true;
    const bool dOk = setRowButtonEnabled(p.rowNativeCtn, kTagDelete, p.editRow.enabled);
    const bool rOk = setRowButtonEnabled(p.rowNativeCtn, kTagReplace, p.editRow.enabled);
    g_syncing = prevSyncing;
    if ((!dOk || !rOk) && H) {
        H->log(H, CU_LOG_WARN, "custom: popup #%d could not %s Delete/Replace buttons (%d, %d)",
               p.id, p.editRow.enabled ? "enable" : "disable", dOk ? 1 : 0, rOk ? 1 : 0);
    }
}

void syncPopupEditRow(Popup& p, bool forceApplyButtons)
{
    int32_t observedSlot = -1;
    if (p.editRow.entryHasWhiteFrame) {
        void* iv = p.watchedColorIndex.obj ? p.watchedColorIndex.obj : indexValueOfController(p.entry, p.ctrl);
        observedSlot = ivGetInt(iv);
    }
    void* pal = paletteOfController(p.ctrl);
    const int32_t count = pal ? palCount(pal) : -1;
    if (count >= 0) p.lastPaletteCount = count;
    const bool changed = custom::logic::updateEditRowState(p.editRow, observedSlot, count >= 0 ? count : 0, g_editSlotReady);
    if (forceApplyButtons || changed) {
        applyEditRowButtons(p);
    }
}

uint32_t resolveFollowedColor(const Popup& p, int32_t idx, bool isDefaultAction)
{
    void* pal = paletteOfController(p.ctrl);
    uint32_t argb = 0xFF808080u;
    if (p.entry == EntryKind::Apply) {
        if (isDefaultAction) {
            return resolveEntry1DefaultColor(p.ctrl, pal);
        }
        if (pal && idx >= 0 && idx < palCount(pal)) {
            return palGetArgb(pal, idx);
        }
        resolveEntry1Start(p.ctrl, pal, argb);
        return argb;
    }
    int32_t unusedSlot = -1;
    resolveEntryStart(p.entry, p.ctrl, pal, argb, unusedSlot);
    return argb;
}

void syncPickerToFollowedColor(Popup& p, uint32_t argb)
{
    if (!p.picker.vc || !p.picker.model) return;
    uint32_t tag8 = argb | 0xFF000000u;
    int hsv[3]{};
    if (!custom::picker::resetToArgb(p.picker.vc, p.picker.model, argb, tag8, hsv)) return;
    p.edit.resetFromSwatch(tag8, hsv[0], hsv[1], hsv[2]);
    setHexFieldText(p, custom::hex::formatRgb(tag8));
}

int32_t __fastcall valueDepQI(ValueDep* self, const uint8_t* iid, void** obj)
{
    if (!obj) return kComNoInterface;
    if (iid && (std::memcmp(iid, kFUnknownIid, 16) == 0 || std::memcmp(iid, kIDependentIid, 16) == 0)) {
        *obj = self;
        return kComResultOk;
    }
    *obj = nullptr;
    return kComNoInterface;
}

uint32_t __fastcall valueDepAddRef(ValueDep*) { return 1; }
uint32_t __fastcall valueDepRelease(ValueDep*) { return 1; }

void valueDepUpdateInner(ValueDep* self, void* sender, int32_t message)
{
    if (!self) return;
    if (g_faulted || g_unloaded) {
        // Mod faulted or unloaded: detach this dependent immediately and do not touch mod state.
        if (sender) sehCallV(vslotFn(sender, 9), sender, self);
        return;
    }
    if (g_exiting) return;
    auto it = g_popups.find(self->popupId);
    if (it == g_popups.end() || !it->second.alive) return;
    Popup& p = it->second;
    WatchedValue& w = (self->kind == WatchKind::ColorIndex) ? p.watchedColorIndex : p.watchedUseDefault;

    if (message == kDepMsgDestroyed) {
        // Detach from UpdateHandler while Binding::Value's vtable is still intact; do NOT release during dtor.
        // w.obj is cleared first so no later cleanup (fault cleanup included) touches the dying value.
        if (void* dying = w.obj) {
            w.obj = nullptr;
            sehCallV(vslotFn(dying, 9), dying, self);
        }
        if (self->kind == WatchKind::ColorIndex &&
            custom::logic::updateEditRowState(p.editRow, -1, 0, g_editSlotReady)) {
            applyEditRowButtons(p);
        }
        return;
    }

    if (message == kDepMsgWillDestroy) {
        if (w.obj) {
            sehCallV(vslotFn(w.obj, 9), w.obj, self);
        }
        if (self->kind == WatchKind::ColorIndex &&
            custom::logic::updateEditRowState(p.editRow, -1, 0, g_editSlotReady)) {
            applyEditRowButtons(p);
        }
        return;
    }

    if (message != kDepMsgChanged || !w.obj) return;

    if (self->kind == WatchKind::ColorIndex) {
        if (p.preview.state.shouldIgnoreColorIndexDep()) {
            // Ignore colorIndex updates produced by preview 'Colr' sync (0x2781CD0) and notifyColorChanged (0x277F330).
            return;
        }
        const int32_t idx = ivGetInt(w.obj);
        if (custom::logic::shouldIgnoreDeferredMaxEcho(p.suppressMaxEcho, p.maxEchoVal, idx)) {
            return;
        }
        const uint32_t argb = resolveFollowedColor(p, idx, idx < 0);
        if (p.restoreEcho.consume(idx, argb)) {
            return;
        }
        syncPopupEditRow(p, false);
        syncPickerToFollowedColor(p, argb);
        if (H) {
            const std::string hexStr = custom::hex::formatRgb(argb);
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d colorIndex changed -> idx=%d targetSlot=%d enabled=%d picker=%s",
                   p.id, idx, p.editRow.targetSlot, p.editRow.enabled ? 1 : 0, hexStr.c_str());
        }
        return;
    }

    // WatchKind::UseDefault: PushSwitch::handleMouseRelease sets 1 then 0 synchronously before idle
    // delivery, so ivGetInt is 0 when kChanged arrives; filter out IValue::setActive flips instead.
    const int32_t val = ivGetInt(w.obj);
    const bool activeNow = ivIsActive(w.obj);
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

void __fastcall valueDepUpdate(ValueDep* self, void* sender, int32_t message)
{
    runFaultContained("value dependent", [&] { valueDepUpdateInner(self, sender, message); });
}

void* const kValueDepVtable[4] = {
    reinterpret_cast<void*>(&valueDepQI),
    reinterpret_cast<void*>(&valueDepAddRef),
    reinterpret_cast<void*>(&valueDepRelease),
    reinterpret_cast<void*>(&valueDepUpdate),
};

void attachWatchedValue(int popupId, WatchKind kind, const char* label, void* obj, WatchedValue& w)
{
    if (!obj || w.dep) return;
    uint32_t refs = 0;
    if (!sehCallR(refs, vslotFn(obj, 1), obj)) return; // FObject::addRef
    auto* dep = new ValueDep{ kValueDepVtable, popupId, kind };
    if (!sehCallV(vslotFn(obj, 8), obj, dep)) {        // Binding::Value::addDependent
        delete dep;
        uint32_t rem = 0;
        sehCallR(rem, vslotFn(obj, 2), obj);           // FObject::release
        return;
    }
    w.obj = obj;
    w.dep = dep;
    if (H) {
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d watching %s %p (refs=%u)",
               popupId, label, obj, refs);
    }
}

void detachWatchedValue(int popupId, const char* label, WatchedValue& w)
{
    void* obj = w.obj;
    ValueDep* dep = w.dep;
    w.obj = nullptr;
    w.dep = nullptr;
    if (obj && dep) {
        sehCallV(vslotFn(obj, 9), obj, dep);           // FObject::removeDependent
        uint32_t rem = 0;
        if (sehCallR(rem, vslotFn(obj, 2), obj) && H) { // FObject::release
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d detached %s %p (refs remaining=%u)",
                   popupId, label, obj, rem);
        }
    }
    delete dep;
}

void attachPopupDeps(Popup& p)
{
    if (!hasExpectedIndexVtable(p.entry)) return;

    if (!p.watchedColorIndex.dep) {
        void* iv = indexValueOfController(p.entry, p.ctrl);
        if (isWatchedIntValue(iv)) {
            // Entry 1's cached tag 1 initializes max to the palette count when the window opened;
            // raise it before watching so clicking newly appended user slots (>= 128) is not clamped.
            if (p.entry == EntryKind::Apply) {
                void* pal = paletteOfController(p.ctrl);
                const int32_t count = pal ? palCount(pal) : 0;
                const int32_t mx = ivGetMax(iv);
                if (count > 0 && count - 1 > mx) {
                    p.maxEchoVal = ivGetInt(iv);
                    p.suppressMaxEcho = true;
                    ivSetMax(iv, count - 1);
                }
            }
            attachWatchedValue(p.id, WatchKind::ColorIndex, "colorIndex", iv, p.watchedColorIndex);
        } else if (H) {
            H->log(H, CU_LOG_WARN, "custom: popup #%d colorIndex %p unexpected vtable - live follow off",
                   p.id, iv);
        }
    }

    if (!p.watchedUseDefault.dep) {
        void* defVal = useDefaultValueOfController(p.entry, p.ctrl);
        if (isWatchedBindingValue(defVal)) {
            p.useDefaultWasActive = ivIsActive(defVal);
            attachWatchedValue(p.id, WatchKind::UseDefault, "useDefault", defVal, p.watchedUseDefault);
        }
    }
}

void detachPopupSubclass(Popup& p);

void detachPopupDeps(Popup& p)
{
    detachPopupSubclass(p);
    detachWatchedValue(p.id, "useDefault", p.watchedUseDefault);
    detachWatchedValue(p.id, "colorIndex", p.watchedColorIndex);
}

void updatePollTimer()
{
    if (!g_msgHwnd) return;
    bool anyLive = false;
    for (const auto& kv : g_popups) {
        if (kv.second.alive && kv.second.picker.model && kv.second.row) {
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

void closePopupWindow(const Popup& p)
{
    void* view = p.rowView ? p.rowView : p.picker.view;
    if (!view) return;
    void* win = nullptr;
    if (!sehCallR(win, vslotFn(view, 94), view) || !win) return; // UView::getWindow
    void* vt = safeVtable(win);
    if (vt == g_sym.vtUPanel || vt == g_sym.vtUPopupWindow) {
        sehCallV(vslotFn(win, 120), win); // UWindow::close
    }
}

// ---------------------------------------------------------------- Popup window subclass (swatch re-click + preview restore)
// Binding::IntValue::setInt suppresses changed(1) when clicking the swatch that is already current.
// Subclassing only the open popup's Win32 HWND (hook-free, removed on teardown / WM_NCDESTROY / exit)
// lets us detect clicks on IndexColorCell (grid or scrolled ColorSelectorList) and useDefault, restore
// live preview before Cubase executes swatch / Default / Esc / close, and pin our shadow DLL across
// modal-capable DefSubclassProc calls so hot reload during a nested modal loop never returns to unmapped code.
bool readViewBounds(void* uv, int32_t outBnd[4])
{
    if (!uv || !g_sym.viewGetBounds) return false;
    const int32_t* bnd = nullptr;
    if (!sehCallR(bnd, reinterpret_cast<void*>(g_sym.viewGetBounds), uv) || !bnd) return false;
    return sehCopy(bnd, outBnd, sizeof(int32_t) * 4);
}

enum class PopupHitKind {
    None = 0,
    ColorCell = 1,
    UseDefault = 2,
};

struct PopupHitResult {
    PopupHitKind kind = PopupHitKind::None;
    int32_t      slot = -1;
};

bool isUControlBindingValue(void* uv, void* targetVal)
{
    if (!uv || !targetVal) return false;
    uint8_t isCtrl = 0;
    if (!sehCallR(isCtrl, vslotFn(uv, 7), uv, "UControl", static_cast<uint8_t>(1)) || !isCtrl) return false;
    void* val = nullptr;
    return sehRead(uv, 0x48, val) && val == targetVal;
}

// Walks the UI::View node tree directly (including ownerless layout containers), checking
// UI::View visibility (node+0x08 & 1, proven at 0x38EAA00) and UView visibility (uview+0x28 & 1,
// proven at UView::isVisible 0x35D0750), computing viewport clip and scrolled child origin via
// custom::logic::computeNodeViewport (matching UView::localToWindow 0x35CEB20).
PopupHitResult hitTestNodeRec(void* node, void* skipView, void* useDefaultVal,
                              int32_t parentOrigX, int32_t parentOrigY,
                              const custom::logic::DipRect& parentClip,
                              int32_t dipX, int32_t dipY, int depth)
{
    if (!node || depth > 24) return {};

    uint32_t nodeFlags = 0;
    if (!sehRead(node, 0x08, nodeFlags) || (nodeFlags & 1u) == 0) return {}; // UI::View hidden

    void* owner = nullptr;
    sehRead(node, 0x138, owner);
    if (owner) {
        if (owner == skipView) return {};
        uint32_t uvFlags = 0;
        if (!sehRead(owner, 0x28, uvFlags) || (uvFlags & 1u) == 0) return {}; // UView hidden
    }

    custom::logic::DipRect nodeClip = parentClip;
    int32_t childOrigX = parentOrigX;
    int32_t childOrigY = parentOrigY;
    if (depth > 0) {
        int32_t frame[4]{};
        int32_t bounds[4]{};
        if (!sehCopy(static_cast<const char*>(node) + 0x200, frame, sizeof(frame)) ||
            !sehCopy(static_cast<const char*>(node) + 0x1F0, bounds, sizeof(bounds))) {
            return {};
        }
        nodeClip = custom::logic::computeNodeViewport(parentOrigX, parentOrigY, frame, bounds,
                                                      parentClip, childOrigX, childOrigY);
    }

    if (!custom::logic::rectContains(nodeClip, dipX, dipY)) return {};

    if (owner) {
        void* vt = safeVtable(owner);
        if (vt && ((g_sym.vtCmdColorCell && vt == g_sym.vtCmdColorCell) ||
                   (g_sym.vtValColorCell && vt == g_sym.vtValColorCell))) {
            int32_t slot = -1;
            if (sehRead(owner, 0x58, slot) && slot >= 0) {
                return PopupHitResult{ PopupHitKind::ColorCell, slot };
            }
            return {};
        }
        if (useDefaultVal && isUControlBindingValue(owner, useDefaultVal)) {
            return PopupHitResult{ PopupHitKind::UseDefault, -1 };
        }
    }

    void** data = nullptr;
    size_t byteLen = 0;
    if (!sehRead(node, 0x198, data) || !sehRead(node, 0x1A0, byteLen) || !data) return {};
    size_t n = byteLen >> 3;
    if (n > 2048) n = 2048;
    for (size_t i = 0; i < n; ++i) {
        void* chNode = nullptr;
        if (!sehCopy(data + i, &chNode, sizeof(chNode)) || !chNode) continue;
        const PopupHitResult hit = hitTestNodeRec(chNode, skipView, useDefaultVal,
                                                  childOrigX, childOrigY, nodeClip,
                                                  dipX, dipY, depth + 1);
        if (hit.kind != PopupHitKind::None) return hit;
    }
    return {};
}

PopupHitResult hitTestPopupControl(const Popup& p, HWND hwnd, int32_t clientX, int32_t clientY)
{
    if (!p.popupWin || !g_sym.viewGetBounds) return {};
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return {};
    int32_t wb[4]{};
    if (!readViewBounds(p.popupWin, wb)) return {};
    const int32_t winDipW = wb[2] - wb[0];
    const int32_t winDipH = wb[3] - wb[1];
    int32_t dipX = 0, dipY = 0;
    if (!custom::logic::clientPxToDip(clientX, clientY, rc.right - rc.left, rc.bottom - rc.top,
                                      winDipW, winDipH, dipX, dipY)) {
        return {};
    }
    void* rootNode = nullptr;
    if (!sehRead(p.popupWin, 0x30, rootNode) || !rootNode) return {};
    void* defVal = p.watchedUseDefault.obj ? p.watchedUseDefault.obj : useDefaultValueOfController(p.entry, p.ctrl);
    const custom::logic::DipRect rootClip{ 0, 0, winDipW, winDipH };
    return hitTestNodeRec(rootNode, p.picker.view, defVal, 0, 0, rootClip, dipX, dipY, 0);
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
                    it->second.popupWin = nullptr;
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
            if (beforeIt != g_popups.end() && beforeIt->second.alive && beforeIt->second.popupWin) {
                Popup& p = beforeIt->second;
                p.mouseDownOnDefault = false;
                const PopupHitResult hit = hitTestPopupControl(p, hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                if (hit.kind == PopupHitKind::ColorCell || hit.kind == PopupHitKind::UseDefault) {
                    // Cubase applies what the user pressed: its colorIndex change is never an echo of a restore.
                    p.restoreEcho.disarm();
                }
                if (hit.kind == PopupHitKind::ColorCell && hit.slot >= 0) {
                    hitSlot = hit.slot;
                    // Restore preview BEFORE Cubase applies the clicked swatch so Undo records the original colour.
                    endPopupPreview(p, "swatch-click");
                    void* iv = p.watchedColorIndex.obj ? p.watchedColorIndex.obj : indexValueOfController(p.entry, p.ctrl);
                    idxBefore = ivGetInt(iv);
                } else if (hit.kind == PopupHitKind::UseDefault) {
                    p.mouseDownOnDefault = true;
                }
                p.pressOnSwatchOrDefault = (hitSlot >= 0 || p.mouseDownOnDefault);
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
                    void* iv = p.watchedColorIndex.obj ? p.watchedColorIndex.obj : indexValueOfController(p.entry, p.ctrl);
                    const int32_t idxAfter = ivGetInt(iv);
                    if (!p.watchedColorIndex.obj || idxAfter == idxBefore) {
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
    if (g_exiting || g_unloaded || g_faulted || !g_sym.viewGetBounds) return;
    auto it = g_popups.find(popupId);
    if (it == g_popups.end() || !it->second.alive || it->second.popupHwnd) return;
    Popup& p = it->second;

    void* view = p.rowView ? p.rowView : p.picker.view;
    if (!view) return;
    void* win = nullptr;
    if (!sehCallR(win, vslotFn(view, 94), view) || !win) return;
    void* winVt = safeVtable(win);
    if (winVt != g_sym.vtUPanel && winVt != g_sym.vtUPopupWindow) return;

    void* impl = nullptr;
    void* pwin = nullptr;
    HWND hwnd = nullptr;
    if (sehRead(win, 0x50, impl) && impl && sehRead(impl, 0x80, pwin) && pwin) {
        void* w32 = nullptr;
        int32_t qr = kComNoInterface;
        if (sehCallR(qr, vslotFn(pwin, 0), pwin, kIWin32WindowIid, &w32) && qr == kComResultOk && w32) {
            sehCallR(hwnd, vslotFn(w32, 3), w32);
            sehCallV(vslotFn(w32, 2), w32);
        }
    }
    if (!hwnd || !IsWindow(hwnd) || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) return;

    if (SetWindowSubclass(hwnd, &popupSubclassProc, kPopupSubclassId, static_cast<DWORD_PTR>(p.id))) {
        p.popupHwnd = hwnd;
        p.popupWin = win;
        p.engagement.onPopupShown(); // it just opened under the user's action and takes the input
        updatePreviewInputHook();
        if (H) {
            H->log(H, CU_LOG_DEBUG, "custom: popup #%d watching window %p (hwnd=%p)", p.id, win, hwnd);
        }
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
    p.popupWin = nullptr;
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
    uint32_t tag8 = 0;
    int hsv[3]{};
    const bool modelOk = p.picker.model && custom::picker::readState(p.picker.model, tag8, hsv);

    uint32_t argb = 0;
    if (!p.edit.resolveApplyColor(modelOk, tag8, argb)) {
        // Untouched OK (or unreadable picker model when picker is the source) acts as Cancel.
        return;
    }

    void* pal = paletteOfController(p.ctrl);
    if (!pal) return;
    bool wasAppended = false;
    int32_t slot = lookupOrAppendSlot(pal, argb, wasAppended);
    if (slot < 0) return;
    applySlotToEntry(p.entry, p.ctrl, pal, slot, wasAppended);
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
        // if any, is still restored there).
        auto it = g_popups.find(static_cast<int>(reinterpret_cast<intptr_t>(user)));
        if (it != g_popups.end()) {
            Popup& p = it->second;
            p.alive = false;
            p.row = nullptr;
            p.rowView = nullptr;
            p.rowNativeCtn = nullptr;
            p.picker.vc = nullptr;
            p.picker.vcOwnedByUs = false;
            p.picker.model = nullptr;
            p.picker.modelOwnedByUs = false;
        }
        return;
    }
    runFaultGuarded([&] {
        const int id = static_cast<int>(reinterpret_cast<intptr_t>(user));
        auto it = g_popups.find(id);
        if (it == g_popups.end()) return;

        endPopupPreview(it->second, "row-destroyed");
        detachPopupDeps(it->second);
        it->second.rowNativeCtn = nullptr;

        void* vc = it->second.picker.vc;
        const bool releaseVc = it->second.picker.vcOwnedByUs && vc != nullptr;
        void* model = it->second.picker.model;
        const bool releaseMdl = it->second.picker.modelOwnedByUs && model != nullptr;
        if (vc) g_byVc.erase(vc);
        g_popups.erase(it);
        updatePollTimer();
        updatePreviewInputHook();

        if (releaseMdl) {
            uint32_t rem = 0;
            const bool ok = custom::picker::releaseModel(model, &rem);
            if (H && ok) {
                H->log(H, CU_LOG_DEBUG, "custom: popup #%d rowDestroyed (model refs remaining=%u)", id, rem);
            }
        }
        if (releaseVc) {
            custom::picker::clearWindowPlaceholder(vc);
            if (!g_exiting && H && H->postToUi) {
                H->postToUi(H, [](void* v) { custom::picker::releaseObject(v); }, vc);
            }
            // During exit (or without postToUi), skip releasing a mod-owned vc rather than
            // destroying it mid view-tree teardown or posting a DLL callback across unload.
        }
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
            if (res == custom::logic::HexInputResult::Unchanged) {
                // Focus/blur or Enter on an unchanged start colour stays untouched (no apply, no History step).
                if ((GetKeyState(VK_RETURN) & 0x8000) != 0) {
                    endPopupPreview(p, "hex-enter-unchanged");
                    schedulePopupClose(id);
                }
                return;
            }
            if (needsWrite && p.picker.vc && p.picker.model) {
                uint32_t writtenTag8 = argb;
                custom::picker::writeExactArgb(p.picker.vc, p.picker.model, argb, writtenTag8);
                p.edit.markOwnModelWrite(writtenTag8);
            }
            // Pressing Enter in the Hex field commits and applies the valid colour immediately.
            if ((GetKeyState(VK_RETURN) & 0x8000) != 0) {
                endPopupPreview(p, "hex-enter-ok");
                applyOkForPopup(p);
                schedulePopupClose(id);
            } else if (p.pressOnSwatchOrDefault) {
                // A commit on focus loss caused by a swatch or Default press: that press restores the
                // preview before Cubase applies it, so do not start a new one under it. (Commits caused by
                // input outside the popup or by leaving Cubase are held by the gate in updatePopupPreview.)
                if (H) {
                    H->log(H, CU_LOG_DEBUG, "custom: popup #%d hex committed by a swatch/Default press: no preview", p.id);
                }
            } else {
                updatePopupPreview(p, argb);
            }
            return;
        }

        if (g_syncing) return;
        if (!H->valueGetBool(c, tag)) return; // act once on press

        if (tag == kTagOk) {
            // Mandatory restore-before-OK: Cubase's OK apply must record the true original colour for Ctrl+Z.
            endPopupPreview(p, "ok");
            applyOkForPopup(p);
        } else if (tag == kTagReplace) {
            uint32_t tag8 = 0;
            int hsv[3]{};
            const bool modelOk = p.picker.model && custom::picker::readState(p.picker.model, tag8, hsv);
            uint32_t argb = 0;
            const bool hasEdit = p.edit.resolveApplyColor(modelOk, tag8, argb);
            // Restore preview before reading targetSlot and replacing the slot so 'Colr' never shadows the slot.
            endPopupPreview(p, "replace");
            syncPopupEditRow(p, false);
            if (!p.editRow.enabled) return;
            if (hasEdit) {
                void* pal = paletteOfController(p.ctrl);
                replacePaletteSlotUndoable(pal, p.editRow.targetSlot, argb);
            }
        } else if (tag == kTagDelete) {
            // Restore preview before Delete remaps 'Farb' indices across the project.
            endPopupPreview(p, "delete");
            syncPopupEditRow(p, false);
            if (!p.editRow.enabled) return;
            void* pal = paletteOfController(p.ctrl);
            deletePaletteSlotUndoable(p.entry, p.ctrl, pal, p.editRow.targetSlot);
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
           "\t\t\t<view name=\"custom.ButtonsInit\"/>\n"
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
// Captures the native UValueContainer* of the buttons CuController while its template is built,
// then declines so skinext omits the node without inserting a child view or flow-layout gap.
CuView buttonsInitViewFactory(void*, const CuSkinViewSite* site)
{
    if (g_faulted) return nullptr;
    runFaultGuarded([&] {
        if (g_buildingPopupId != 0 && site && site->controller) {
            auto it = g_popups.find(g_buildingPopupId);
            if (it != g_popups.end()) {
                it->second.rowNativeCtn = static_cast<char*>(site->controller) - 0x10;
            }
        }
    });
    return nullptr;
}

CuView buttonsViewFactory(void*, const CuSkinViewSite* site)
{
    CuView out = nullptr;
    if (g_faulted) return out;
    runFaultGuarded([&] {
        if (!site || !site->controller) return;
        void* vc = static_cast<char*>(site->controller) - 0x10;
        if (safeVtable(vc) != custom::picker::viewControllerVtable()) return;

        auto vcIt = g_byVc.find(vc);
        if (vcIt == g_byVc.end()) return;
        const int popupId = vcIt->second;
        if (g_popups.find(popupId) == g_popups.end()) return;

        CuControllerClass cls{};
        cls.user = reinterpret_cast<void*>(static_cast<intptr_t>(popupId));
        cls.created = &rowCreated;
        cls.onValue = &rowValueChanged;
        cls.destroyed = &rowDestroyed;

        CuController c = H->controllerCreate(H, &cls);
        if (!c) return;

        const int prevBuilding = g_buildingPopupId;
        g_buildingPopupId = popupId;
        const char* tmpl = selectButtonsTemplate();
        CuView view = H->skinCreateView(tmpl, c);
        g_buildingPopupId = prevBuilding;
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
        if (p.picker.model) {
            uint32_t tag8 = 0;
            int hsv[3]{};
            if (custom::picker::readState(p.picker.model, tag8, hsv)) {
                p.edit.seed(tag8, hsv[0], hsv[1], hsv[2]);
                setHexFieldText(p, custom::hex::formatRgb(tag8));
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
        void* ctrl = static_cast<char*>(site->controller) - 0x10;
        const EntryKind entry = classifyController(ctrl);
        if (entry == EntryKind::None) {
            // Decline PLEColorMenuController and unknown controllers; core omits the view completely.
            return;
        }

        void* pal = paletteOfController(ctrl);
        if (!pal) return;

        uint32_t startArgb = 0xFF808080u;
        int32_t targetSlot = -1;
        resolveEntryStart(entry, ctrl, pal, startArgb, targetSlot);

        const bool entryHasWhiteFrame = (entry != EntryKind::Apply);

        custom::picker::Instance inst{};
        if (!custom::picker::createController(startArgb, inst)) {
            H->log(H, CU_LOG_WARN, "custom: failed to construct picker controller");
            return;
        }

        const int id = g_nextPopupId++;
        Popup p{};
        p.id = id;
        p.alive = true;
        p.entry = entry;
        p.ctrl = ctrl;
        // Newly created native push-buttons start active; buttonsViewFactory syncs them to the live slot.
        p.editRow.entryHasWhiteFrame = entryHasWhiteFrame;
        p.editRow.targetSlot = entryHasWhiteFrame ? targetSlot : -1;
        p.editRow.enabled = true;
        p.picker = inst;
        g_popups[id] = p;
        g_byVc[inst.vc] = id;

        const char* contentTmpl = "custom.PickerContent";
        if (!custom::picker::createView(g_popups[id].picker, contentTmpl)) {
            auto failIt = g_popups.find(id);
            if (failIt != g_popups.end()) {
                endPopupPreview(failIt->second, "createView-failed");
                detachPopupDeps(failIt->second);
                g_popups.erase(failIt);
            }
            g_byVc.erase(inst.vc);
            H->log(H, CU_LOG_WARN, "custom: failed to create picker view from %s", contentTmpl);
            return;
        }

        auto builtIt = g_popups.find(id);
        if (builtIt == g_popups.end()) return;
        void* builtView = builtIt->second.picker.view;
        if (!builtIt->second.row) {
            // Buttons view was never created, so rowDestroyed will never run; clear our placeholder
            // unconditionally (so DLL unload cannot leave a dangling vc+0x40) and drop our refs now.
            endPopupPreview(builtIt->second, "buttons-missing");
            detachPopupDeps(builtIt->second);
            if (builtIt->second.picker.vc) {
                custom::picker::clearWindowPlaceholder(builtIt->second.picker.vc);
            }
            if (builtIt->second.picker.modelOwnedByUs && builtIt->second.picker.model) {
                custom::picker::releaseModel(builtIt->second.picker.model);
            }
            if (builtIt->second.picker.vcOwnedByUs && builtIt->second.picker.vc) {
                custom::picker::releaseObject(builtIt->second.picker.vc);
            }
            g_byVc.erase(builtIt->second.picker.vc);
            g_popups.erase(builtIt);
            H->log(H, CU_LOG_WARN, "custom: buttons view not created for popup #%d - dropped tracking entry", id);
            out = reinterpret_cast<CuView>(builtView);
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
        out = reinterpret_cast<CuView>(builtView);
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
        if (!p.alive || !p.picker.model || !p.row) continue;

        checkPreviewStillValid(p);

        uint32_t tag8 = 0;
        int hsv[3]{};
        if (!custom::picker::readState(p.picker.model, tag8, hsv)) continue;
        std::string newHex;
        if (p.edit.onModelPolled(tag8, hsv[0], hsv[1], hsv[2], newHex)) {
            setHexFieldText(p, newHex);
            updatePopupPreview(p, tag8);
        } else if (p.preview.state.onIdlePoll(nowMs) == custom::logic::PreviewAction::FlushDeferred) {
            flushPopupPreviewListNotifies(p, nowMs);
        }
        if (p.editRow.entryHasWhiteFrame && !p.preview.state.active) {
            void* pal = paletteOfController(p.ctrl);
            const int32_t count = pal ? palCount(pal) : -1;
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
// showing previews on projects that are still open (closed ones are never touched; restore needs no other
// state than the preview's own commands and targets, which an open project keeps alive: every edit that
// could remove a target restores the preview first and Cubase keeps removed objects in Edit History),
// detaches the dependents (we hold a reference on each watched value) and window subclasses, clears the
// picker placeholders and forgets every popup, so later callbacks for those popups find nothing.
void deferredFaultCleanup()
{
    for (auto& kv : g_popups) {
        Popup& p = kv.second;
        endPopupPreview(p, "fault-cleanup");
        detachPopupDeps(p);
        if (p.alive && p.picker.vc) custom::picker::clearWindowPlaceholder(p.picker.vc);
        p.alive = false;
        p.ctrl = nullptr;
        p.row = nullptr;
        p.rowView = nullptr;
        p.rowNativeCtn = nullptr;
        p.picker.vc = nullptr;
        p.picker.vcOwnedByUs = false;
        p.picker.model = nullptr;
        p.picker.modelOwnedByUs = false;
    }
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

// Checks a space-separated hex pattern (with '?' wildcards) at a candidate address under SEH.
bool sehMatchPatternAt(const void* addr, const uint8_t* bytes, const uint8_t* mask, size_t len)
{
    if (!addr || !bytes || !mask || len == 0) return false;
    __try {
        const auto* p = static_cast<const uint8_t*>(addr);
        for (size_t i = 0; i < len; ++i) {
            if (mask[i] && p[i] != bytes[i]) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* resolvePatternNear(void* anchor, ptrdiff_t relOff, const char* pattern)
{
    if (!pattern || !*pattern) return nullptr;
    if (anchor) {
        uint8_t bytes[64]{};
        uint8_t mask[64]{};
        const size_t len = custom::logic::parseBytePattern(pattern, bytes, mask, sizeof(bytes));
        if (len > 0) {
            void* cand = static_cast<char*>(anchor) + relOff;
            if (sehMatchPatternAt(cand, bytes, mask, len)) return cand;
        }
    }
    return (H && CU_HOST_HAS_FN(H, findPattern)) ? H->findPattern(pattern) : nullptr;
}

// ---------------------------------------------------------------- Startup symbol resolution
bool resolveCoreSymbols(std::string& missing)
{
    g_sym = Syms{};
    auto reqSym = [&](const char* name) -> void* {
        void* p = H->resolve(name);
        if (!p) {
            if (!missing.empty()) missing += ", ";
            missing += name;
        }
        return p;
    };
    auto reqVt = [&](const char* rtti) -> void* {
        void* p = H->vtable(rtti, 0);
        if (!p) {
            if (!missing.empty()) missing += ", ";
            missing += rtti;
        }
        return p;
    };

    g_sym.gProject           = reinterpret_cast<void**>(reqSym("gProject"));
    g_sym.projectSet         = reinterpret_cast<ProjectSetFn>(reqSym("ColorSet::projectSet"));
    g_sym.accessorInstance   = reinterpret_cast<ColorSetAccessorFn>(reqSym("ColorSetAccessor::instance"));
    g_sym.palAddColor        = reinterpret_cast<AddColorFn>(reqSym("UColorSet::addColor"));
    g_sym.palIndexOf         = reinterpret_cast<IndexOfFn>(reqSym("UColorSet::indexOf"));
    g_sym.palGetColor        = reinterpret_cast<GetColorFn>(reqSym("UColorSet::getColor"));
    g_sym.palGetName         = reinterpret_cast<GetNameFn>(reqSym("UColorSet::getName"));
    g_sym.ucolorCtorArgb     = reinterpret_cast<UColorCtorArgbFn>(reqSym("UColor::ctorArgb"));
    g_sym.ucolorDtor         = reinterpret_cast<UColorDtorFn>(reqSym("UColorObj::dtor"));
    g_sym.applyIndex         = reinterpret_cast<ApplyIndexFn>(reqSym("ApplyColorPopup::applyIndex"));
    g_sym.evGetColorIndex    = reinterpret_cast<GetColorIndexFn>(reqSym("MEvent::getColorIndex"));
    g_sym.evGetTrack         = reinterpret_cast<GetTrackFn>(reqSym("MEvent::getTrack"));
    g_sym.evGetResolvedColor = reinterpret_cast<GetResolvedColorFn>(reqSym("MEventColorControllerBase::getResolvedColor"));
    g_sym.ctnValueByTag      = reinterpret_cast<ValueByTagFn>(reqSym("UValueContainer::getValueByTag"));

    g_sym.vtApplyCtrl     = reqVt(".?AVApplyColorFromColorSetPopupController@Coloring@Steinberg@@");
    g_sym.vtTrackCtrl     = reqVt(".?AVMTrackEventColorController@Steinberg@@");
    g_sym.vtEventCtrl     = reqVt(".?AVMEventColorController@Steinberg@@");
    g_sym.vtSelectCtrl    = reqVt(".?AVSelectColorFromColorSetPopupController@Coloring@Steinberg@@");
    g_sym.vtMRoot         = reqVt(".?AVMRoot@Steinberg@@");
    g_sym.vtTrackListColl = reqVt(".?AVPTrackListCollection@Steinberg@@");
    g_sym.vtUPanel        = reqVt(".?AVUPanel@Steinberg@@");
    g_sym.vtUPopupWindow  = reqVt(".?AVUPopupWindow@Steinberg@@");
    g_sym.vtBindingValue  = reqVt(".?AVValue@Binding@Steinberg@@");

    // Optional live-follow vtables (missing -> mod still starts; swatch/row following degrades off).
    g_sym.vtIntValue      = H->vtable(".?AVIntValue@Binding@Steinberg@@", 0);
    g_sym.vtIntDefValue   = H->vtable(".?AVIntDefValue@Binding@Steinberg@@", 0);
    g_sym.vtCmdColorCell  = H->vtable(".?AVCommandIndexColorCell@RenderHelper@Steinberg@@", 0);
    g_sym.vtValColorCell  = H->vtable(".?AVValueIndexColorCell@RenderHelper@Steinberg@@", 0);
    g_sym.viewGetBounds   = reinterpret_cast<ViewBoundsFn>(H->resolve("UView::getBounds"));

    // Optional verified track-selection helper (fallback uses core trackList/trackInfo for start colour).
    g_sym.collectSelected = reinterpret_cast<CollectSelectedFn>(H->resolve("Tracks::collectSelected"));

    // Optional Settings reachability symbols (missing -> append/delete fail closed while reuse stays on).
    g_sym.gPrefMgr           = reinterpret_cast<void**>(H->resolve("Preferences::gManager"));
    g_sym.vtColorSetPrefCtrl = H->vtable(".?AVColorSetPreferenceController@ColorSetPreference@Project@Steinberg@@", 0);

    // Optional T3b symbols (missing -> Delete / Replace buttons stay disabled; T3 stays active).
    g_sym.palRemoveAt    = reinterpret_cast<RemoveAtFn>(H->resolve("UColorSet::removeAt"));
    g_sym.palSetColor    = reinterpret_cast<SetColorFn>(H->resolve("UColorSet::setColor"));
    g_sym.palSetName     = reinterpret_cast<SetNameFn>(H->resolve("UColorSet::setName"));
    g_sym.traversalCtor  = reinterpret_cast<TraversalCtorFn>(H->resolve("MEventColoringTransformerTraversal::ctor"));
    g_sym.preparerCtor   = reinterpret_cast<PreparerCtorFn>(H->resolve("MCommandPreparer::ctor"));
    g_sym.preparerDtor   = reinterpret_cast<PreparerDtorFn>(H->resolve("MCommandPreparer::dtor"));
    g_sym.preparerCommit = reinterpret_cast<PreparerCommitFn>(H->resolve("MCommandPreparer::commit"));

    const bool hasUndoApi = CU_HOST_HAS_FN(H, undoPush) && CU_HOST_HAS_FN(H, undoGroupBegin) &&
                            CU_HOST_HAS_FN(H, undoGroupEnd) && CU_HOST_HAS_FN(H, undoGroupAbort) &&
                            CU_HOST_HAS_FN(H, undoInProgress);
    const bool hasEditSyms = g_sym.palRemoveAt && g_sym.palSetColor && g_sym.palSetName &&
                             g_sym.traversalCtor && g_sym.preparerCtor && g_sym.preparerDtor &&
                             g_sym.preparerCommit;
    g_editSlotReady = hasUndoApi && hasEditSyms && CU_HOST_HAS_FN(H, colorSetPageRefresh);

    // Optional live-preview symbols (B2 direct 'Colr' path; missing -> live preview off while 0.1.3 stays active).
    // Fast-path verifies the exact byte pattern at the known offset from an already-resolved neighbor symbol
    // (< 0.01 ms, avoiding multi-second full-.text scans on hot reload) and falls back to H->findPattern.
    g_sym.colorCmdCreate  = reinterpret_cast<ColorCmdCreateFn>(H->resolve("MColorCommand::create"));
    g_sym.vtMColorCommand = H->vtable(".?AVMColorCommand@Steinberg@@", 0);
    g_sym.vtMMacroCommand = H->vtable(".?AVMMacroCommand@Steinberg@@", 0);
    void* pushToHistory = H->resolve("MCommand::pushToHistory");
    void* trackFromList = H->resolve("MTrackEvent::fromList");
    g_sym.evSetDirectColor = reinterpret_cast<SetDirectColorFn>(resolvePatternNear(
        reinterpret_cast<void*>(g_sym.evGetColorIndex), 0x450,
        "48 89 5C 24 08 57 48 83 EC 20 48 8D 59 28 8B FA 8B 15 E6 C9 DC 02 48 8B CB E8 ? ? ? ?"));
    g_sym.evGetDirectColor = reinterpret_cast<GetDirectColorFn>(resolvePatternNear(
        reinterpret_cast<void*>(g_sym.evGetColorIndex), -0x40,
        "40 53 48 83 EC 20 48 8B DA 48 83 C1 28 8B 15 7D CE DC 02 E8 ? ? ? ? 48 85 C0 74 12"));
    g_sym.getTrackCtrl = reinterpret_cast<GetTrackCtrlFn>(resolvePatternNear(
        reinterpret_cast<void*>(g_sym.evGetColorIndex), -0x4970,
        "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 8B 15 ? ? ? ? 48 8B F1 48 83 C1 28 E8 ? ? ? ? 48 85 C0 74 ? 0F B7 50 18 F6 C2 02"));
    g_sym.cmdExecute = reinterpret_cast<CmdExecuteFn>(resolvePatternNear(
        pushToHistory, 0x130,
        "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 33 D2 48 8B D9 FF 90 E0 00 00 00 48 8B 03 48 8B CB FF 90 C8 00 00 00"));
    g_sym.markListDirty = reinterpret_cast<MarkListDirtyFn>(resolvePatternNear(
        trackFromList, 0x800,
        "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 8B F2 48 8B D9 09 91 90 00 00 00 F6 C2 08 74 04"));
    g_sym.updateColorSpec = reinterpret_cast<UpdateColorSpecFn>(resolvePatternNear(
        reinterpret_cast<void*>(g_sym.evGetResolvedColor), 0x29F0,
        "40 53 48 83 EC 40 48 8B D9 48 8D 54 24 50 E8 FD D5 FF FF 48 8D 0D ? ? ? ? 48 89 4C 24 20"));
    g_previewReady = g_sym.colorCmdCreate && g_sym.vtMColorCommand && g_sym.vtMMacroCommand &&
                     g_sym.evSetDirectColor && g_sym.evGetDirectColor && g_sym.cmdExecute &&
                     g_sym.markListDirty && g_sym.updateColorSpec &&
                     // restore before swatch / Default clicks needs the hit-test symbols
                     g_sym.viewGetBounds && g_sym.vtCmdColorCell && g_sym.vtValColorCell;

    return missing.empty();
}

void cleanupRegistrations()
{
    if (H) {
        if (g_eventToken > 0 && CU_HOST_HAS_FN(H, unsubscribe)) {
            H->unsubscribe(g_eventToken);
        }
        if (g_extHandle > 0 && CU_HOST_HAS_FN(H, skinTemplateRemove)) {
            H->skinTemplateRemove(H, g_extHandle);
        }
        if (g_pickerViewHandle > 0 && CU_HOST_HAS_FN(H, skinViewUnregister)) {
            H->skinViewUnregister(H, g_pickerViewHandle);
        }
        if (g_buttonsViewHandle > 0 && CU_HOST_HAS_FN(H, skinViewUnregister)) {
            H->skinViewUnregister(H, g_buttonsViewHandle);
        }
        if (g_buttonsInitViewHandle > 0 && CU_HOST_HAS_FN(H, skinViewUnregister)) {
            H->skinViewUnregister(H, g_buttonsInitViewHandle);
        }
    }
    g_eventToken = 0;
    g_extHandle = 0;
    g_pickerViewHandle = 0;
    g_buttonsViewHandle = 0;
    g_buttonsInitViewHandle = 0;
    g_buildingPopupId = 0;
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

    if (!CU_HOST_HAS_FN(host, postToUi) || !CU_HOST_HAS_FN(host, resolve) || !CU_HOST_HAS_FN(host, vtable) ||
        !CU_HOST_HAS_FN(host, controllerCreate) || !CU_HOST_HAS_FN(host, controllerRelease) ||
        !CU_HOST_HAS_FN(host, valueAdd) || !CU_HOST_HAS_FN(host, valueGetBool) || !CU_HOST_HAS_FN(host, valueSetBool) ||
        !CU_HOST_HAS_FN(host, valueAddText) || !CU_HOST_HAS_FN(host, valueGetText) || !CU_HOST_HAS_FN(host, valueSetText) ||
        !CU_HOST_HAS_FN(host, skinAddXml) || !CU_HOST_HAS_FN(host, skinHasTemplate) || !CU_HOST_HAS_FN(host, skinCreateView) ||
        !CU_HOST_HAS_FN(host, skinTemplateExtend) || !CU_HOST_HAS_FN(host, skinTemplateRemove) ||
        !CU_HOST_HAS_FN(host, skinViewRegister) || !CU_HOST_HAS_FN(host, skinViewUnregister)) {
        H->log(H, CU_LOG_WARN, "custom: inactive - required Cubays 0.16.0 skin-extension API unavailable");
        return 1;
    }

    if (!host->hostVersion || std::strncmp(host->hostVersion, "16.0.5.", 7) != 0) {
        H->log(H, CU_LOG_WARN, "custom: inactive - Cubase %s is not 16.0.5",
               host->hostVersion ? host->hostVersion : "(unknown)");
        return 1;
    }

    std::string missing;
    if (!resolveCoreSymbols(missing) || !custom::picker::init(host)) {
        H->log(H, CU_LOG_WARN, "custom: inactive - required Cubase symbols unavailable (%s)",
               missing.empty() ? "picker symbols" : missing.c_str());
        custom::picker::shutdown();
        return 1;
    }

    if (!g_editSlotReady) {
        H->log(H, CU_LOG_WARN, "custom: Delete / Replace buttons disabled (Edit History or remap symbols missing)");
    }
    if (!g_previewReady) {
        H->log(H, CU_LOG_WARN,
               "custom: live colour preview disabled (cmd=%d vtCmd=%d vtMacro=%d set=%d get=%d exec=%d list=%d spec=%d bounds=%d cellCmd=%d cellVal=%d)",
               g_sym.colorCmdCreate ? 1 : 0, g_sym.vtMColorCommand ? 1 : 0, g_sym.vtMMacroCommand ? 1 : 0,
               g_sym.evSetDirectColor ? 1 : 0, g_sym.evGetDirectColor ? 1 : 0, g_sym.cmdExecute ? 1 : 0,
               g_sym.markListDirty ? 1 : 0, g_sym.updateColorSpec ? 1 : 0, g_sym.viewGetBounds ? 1 : 0,
               g_sym.vtCmdColorCell ? 1 : 0, g_sym.vtValColorCell ? 1 : 0);
    }
    if (!g_sym.vtIntValue || !g_sym.vtIntDefValue) {
        H->log(H, CU_LOG_WARN,
               "custom: Binding::IntValue/IntDefValue vtable missing (IntValue=%d IntDefValue=%d) - live swatch follow off where unavailable",
               g_sym.vtIntValue ? 1 : 0, g_sym.vtIntDefValue ? 1 : 0);
    }
    if (!g_sym.vtCmdColorCell || !g_sym.vtValColorCell || !g_sym.viewGetBounds) {
        H->log(H, CU_LOG_WARN,
               "custom: IndexColorCell vtable or UView::getBounds missing (cmd=%d val=%d bounds=%d) - swatch re-click reset off where unavailable",
               g_sym.vtCmdColorCell ? 1 : 0, g_sym.vtValColorCell ? 1 : 0, g_sym.viewGetBounds ? 1 : 0);
    }
    if (!CU_HOST_HAS_FN(host, colorSetPageRefresh)) {
        H->log(H, CU_LOG_WARN, "custom: colorSetPageRefresh unavailable - palette reuse works, appending disabled");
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
    g_pickerViewHandle      = H->skinViewRegister(H, "custom.Picker", &pickerViewFactory, nullptr);
    g_buttonsViewHandle     = H->skinViewRegister(H, "custom.PickerButtonsHost", &buttonsViewFactory, nullptr);
    g_buttonsInitViewHandle = H->skinViewRegister(H, "custom.ButtonsInit", &buttonsInitViewFactory, nullptr);
    if (g_pickerViewHandle <= 0 || g_buttonsViewHandle <= 0 || g_buttonsInitViewHandle <= 0) {
        H->log(H, CU_LOG_WARN, "custom: inactive - skinViewRegister failed (%d, %d, %d)",
               g_pickerViewHandle, g_buttonsViewHandle, g_buttonsInitViewHandle);
        cleanupRegistrations();
        if (g_msgHwnd) { DestroyWindow(g_msgHwnd); g_msgHwnd = nullptr; }
        UnregisterClassW(kMsgWndClass, g_self);
        custom::picker::shutdown();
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
        custom::picker::shutdown();
        return 1;
    }

    if (CU_HOST_HAS_FN(host, subscribe)) {
        g_eventToken = H->subscribe(H, &onHostEvent, nullptr);
    }

    H->log(H, CU_LOG_INFO, "custom 0.2.0 ready (editSlot=%d preview=%d)",
           g_editSlotReady ? 1 : 0, g_previewReady ? 1 : 0);
    return 0;
}

extern "C" CU_EXPORT void CubaysModExit(void)
{
    g_exiting = true;
    g_unloaded = true;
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

    // Close any open popups cleanly before DLL unload so no live ViewController retains our placeholder pointer.
    std::vector<int> openIds;
    openIds.reserve(g_popups.size());
    for (const auto& kv : g_popups) {
        if (kv.second.alive) openIds.push_back(kv.first);
    }
    for (int id : openIds) {
        auto it = g_popups.find(id);
        if (it == g_popups.end()) continue;
        custom::picker::clearWindowPlaceholder(it->second.picker.vc);
        closePopupWindow(it->second);
    }
    std::vector<Popup> leftover;
    leftover.reserve(g_popups.size());
    for (const auto& kv : g_popups) leftover.push_back(kv.second);
    g_popups.clear();
    g_byVc.clear();
    for (auto& p : leftover) {
        endPopupPreview(p, "mod-exit-leftover");
        detachPopupDeps(p);
        p.rowNativeCtn = nullptr;
        custom::picker::clearWindowPlaceholder(p.picker.vc);
        if (p.picker.modelOwnedByUs && p.picker.model) {
            custom::picker::releaseModel(p.picker.model);
        }
        // Skip releasing a mod-owned vc during exit while its view tree may still be tearing down.
    }

    cleanupRegistrations();
    custom::picker::shutdown();
    g_sym = Syms{};
    g_editSlotReady = false;
    g_previewReady = false;
    g_exiting = false;
    H = nullptr;
}
