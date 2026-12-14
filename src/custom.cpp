// Custom mod 0.1.3: embeds Cubase's colour picker, hex input, OK / Cancel, and
// an always-shown Delete / Replace row into Cubase's four colour popups via the
// core gen-4 skin-extension and Edit History APIs. While a popup stays open,
// clicking swatches or Default updates the picker, Current/New Color, and Hex
// (resetting edit state), and the Delete / Replace row live-tracks the white-
// framed custom slot (>= 128). Hook-free (hot-reloadable). UI thread only.

#include <windows.h>
#include <commctrl.h>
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
int g_buildingPopupId = 0;

// Timer window for model -> hex polling (only active while >= 1 popup is open).
constexpr wchar_t kMsgWndClass[] = L"CubaysCustomPollWnd";
constexpr UINT_PTR kPollTimerId = 1;
constexpr UINT kPollIntervalMs = 30;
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
};

Syms g_sym;
bool g_editSlotReady = false;
bool g_syncing = false;
bool g_exiting = false;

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

bool resolvedColorOfTrack(void* trackEvent, void* pal, uint32_t& outArgb, int32_t& outSlot)
{
    outSlot = -1;
    if (!trackEvent) return false;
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
                    if (H && H->skinColor) {
                        outArgb = H->skinColor("eventBackDefault", 0xFF90A0B0u) | 0xFF000000u;
                        return;
                    }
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
        void* ev = nullptr;
        if (sehRead(ctrl, 0x108, ev) && ev && g_sym.evGetTrack) {
            void* tev = nullptr;
            if (sehCallR(tev, reinterpret_cast<void*>(g_sym.evGetTrack), ev) && tev) {
                int32_t trackSlotUnused = -1;
                if (resolvedColorOfTrack(tev, pal, outArgb, trackSlotUnused)) return;
            }
        }
        outArgb = (H && H->skinColor) ? (H->skinColor("eventBackDefault", 0xFF90A0B0u) | 0xFF000000u) : 0xFF90A0B0u;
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

struct Popup {
    int                            id = 0;
    bool                           alive = true;
    EntryKind                      entry = EntryKind::None;
    void*                          ctrl = nullptr;
    custom::logic::EditRowState    editRow{};
    WatchedValue                   watchedColorIndex{};
    WatchedValue                   watchedUseDefault{};
    bool                           useDefaultWasActive = true;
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
};

constexpr UINT_PTR kPopupSubclassId = 0x43555354u; // 'CUST'

std::map<int, Popup> g_popups;
std::map<void*, int> g_byVc;
int g_nextPopupId = 1;

void setHexFieldText(Popup& p, const std::string& text);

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
        if (!isDefaultAction && pal && idx >= 0 && idx < palCount(pal)) {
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

void __fastcall valueDepUpdate(ValueDep* self, void*, int32_t message)
{
    if (g_exiting || !self) return;
    auto it = g_popups.find(self->popupId);
    if (it == g_popups.end() || !it->second.alive) return;
    Popup& p = it->second;
    WatchedValue& w = (self->kind == WatchKind::ColorIndex) ? p.watchedColorIndex : p.watchedUseDefault;

    if (message == kDepMsgDestroyed) {
        // Detach from UpdateHandler while Binding::Value's vtable is still intact; do NOT release during dtor.
        if (w.obj) {
            sehCallV(vslotFn(w.obj, 9), w.obj, self);
            w.obj = nullptr;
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
        const int32_t idx = ivGetInt(w.obj);
        if (custom::logic::shouldIgnoreDeferredMaxEcho(p.suppressMaxEcho, p.maxEchoVal, idx)) {
            return;
        }
        syncPopupEditRow(p, false);
        const uint32_t argb = resolveFollowedColor(p, idx, idx < 0);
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
    syncPopupEditRow(p, false);
    const uint32_t argb = resolveFollowedColor(p, -1, true);
    syncPickerToFollowedColor(p, argb);
    if (H) {
        const std::string hexStr = custom::hex::formatRgb(argb);
        H->log(H, CU_LOG_DEBUG, "custom: popup #%d useDefault triggered (val=%d active=%d) -> targetSlot=%d enabled=%d picker=%s",
               p.id, val, activeNow ? 1 : 0, p.editRow.targetSlot, p.editRow.enabled ? 1 : 0, hexStr.c_str());
    }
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

// ---------------------------------------------------------------- Popup window subclass (swatch re-click detection)
// Binding::IntValue::setInt suppresses changed(1) when clicking the swatch that is already current.
// Subclassing only the open popup's Win32 HWND (hook-free, removed on teardown / WM_NCDESTROY / exit)
// lets us detect a left-click on any visible IndexColorCell without polling.
bool readViewBounds(void* uv, int32_t outBnd[4])
{
    if (!uv || !g_sym.viewGetBounds) return false;
    const int32_t* bnd = nullptr;
    if (!sehCallR(bnd, reinterpret_cast<void*>(g_sym.viewGetBounds), uv) || !bnd) return false;
    return sehCopy(bnd, outBnd, sizeof(int32_t) * 4);
}

int32_t hitTestColorCellRec(void* uv, void* skipView, const custom::logic::DipRect& clip,
                            int32_t dipX, int32_t dipY, int depth)
{
    if (!uv || depth > 16 || uv == skipView) return -1;
    uint32_t flags = 0;
    if (!sehRead(uv, 0x28, flags) || (flags & 1u) == 0) return -1; // hidden view

    custom::logic::DipRect viewClip = clip;
    void* node = nullptr;
    if (!sehRead(uv, 0x30, node) || !node) return -1;

    if (depth > 0) {
        int32_t bnd[4]{};
        int32_t frame[4]{};
        int32_t orig[2]{ 0, 0 };
        if (!readViewBounds(uv, bnd) || !sehCopy(static_cast<const char*>(node) + 0x200, frame, sizeof(frame)) ||
            !sehCallV(vslotFn(uv, 100), uv, orig)) {
            return -1;
        }
        const int32_t vpLeft = orig[0] - bnd[0];
        const int32_t vpTop = orig[1] - bnd[1];
        const custom::logic::DipRect vpRect{
            vpLeft,
            vpTop,
            vpLeft + (frame[2] - frame[0]),
            vpTop + (frame[3] - frame[1]),
        };
        viewClip = custom::logic::intersectRect(clip, vpRect);
    }

    if (!custom::logic::rectContains(viewClip, dipX, dipY)) return -1;

    void* vt = safeVtable(uv);
    if (vt && ((g_sym.vtCmdColorCell && vt == g_sym.vtCmdColorCell) ||
               (g_sym.vtValColorCell && vt == g_sym.vtValColorCell))) {
        int32_t slot = -1;
        return (sehRead(uv, 0x58, slot) && slot >= 0) ? slot : -1;
    }

    void** data = nullptr;
    size_t byteLen = 0;
    if (!sehRead(node, 0x198, data) || !sehRead(node, 0x1A0, byteLen) || !data) return -1;
    size_t n = byteLen >> 3;
    if (n > 2048) n = 2048;
    for (size_t i = 0; i < n; ++i) {
        void* chNode = nullptr;
        if (!sehCopy(data + i, &chNode, sizeof(chNode)) || !chNode) continue;
        void* chView = nullptr;
        if (sehRead(chNode, 0x138, chView) && chView) {
            const int32_t hit = hitTestColorCellRec(chView, skipView, viewClip, dipX, dipY, depth + 1);
            if (hit >= 0) return hit;
        }
    }
    return -1;
}

int32_t hitTestPopupColorCell(const Popup& p, HWND hwnd, int32_t clientX, int32_t clientY)
{
    if (!p.popupWin || !g_sym.viewGetBounds || (!g_sym.vtCmdColorCell && !g_sym.vtValColorCell)) return -1;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return -1;
    int32_t wb[4]{};
    if (!readViewBounds(p.popupWin, wb)) return -1;
    const int32_t winDipW = wb[2] - wb[0];
    const int32_t winDipH = wb[3] - wb[1];
    int32_t dipX = 0, dipY = 0;
    if (!custom::logic::clientPxToDip(clientX, clientY, rc.right - rc.left, rc.bottom - rc.top,
                                      winDipW, winDipH, dipX, dipY)) {
        return -1;
    }
    const custom::logic::DipRect rootClip{ 0, 0, winDipW, winDipH };
    return hitTestColorCellRec(p.popupWin, p.picker.view, rootClip, dipX, dipY, 0);
}

LRESULT CALLBACK popupSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                   UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    const int popupId = static_cast<int>(dwRefData);

    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &popupSubclassProc, uIdSubclass);
        auto it = g_popups.find(popupId);
        if (it != g_popups.end() && it->second.popupHwnd == hwnd) {
            it->second.popupHwnd = nullptr;
            it->second.popupWin = nullptr;
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    if (msg == WM_LBUTTONDOWN && !g_exiting) {
        int32_t hitSlot = -1;
        int32_t idxBefore = INT32_MIN;
        auto beforeIt = g_popups.find(popupId);
        if (beforeIt != g_popups.end() && beforeIt->second.alive && beforeIt->second.popupWin) {
            Popup& p = beforeIt->second;
            hitSlot = hitTestPopupColorCell(p, hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hitSlot >= 0) {
                void* iv = p.watchedColorIndex.obj ? p.watchedColorIndex.obj : indexValueOfController(p.entry, p.ctrl);
                idxBefore = ivGetInt(iv);
            }
        }

        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);

        if (hitSlot >= 0 && !g_exiting) {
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
        }
        return res;
    }

    return DefSubclassProc(hwnd, msg, wp, lp);
}

void attachPopupSubclass(int popupId)
{
    if (g_exiting || !g_sym.viewGetBounds || (!g_sym.vtCmdColorCell && !g_sym.vtValColorCell)) return;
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
    H->valueAddText(c, kTagHex, "hex");
    H->valueAdd(c, kTagOk, "ok");
    H->valueAdd(c, kTagCancel, "cancel");
    H->valueAdd(c, kTagDelete, "delete");
    H->valueAdd(c, kTagReplace, "replace");
}

void rowDestroyed(void* user, CuController)
{
    const int id = static_cast<int>(reinterpret_cast<intptr_t>(user));
    auto it = g_popups.find(id);
    if (it == g_popups.end()) return;

    detachPopupDeps(it->second);
    it->second.rowNativeCtn = nullptr;

    void* vc = it->second.picker.vc;
    const bool releaseVc = it->second.picker.vcOwnedByUs && vc != nullptr;
    void* model = it->second.picker.model;
    const bool releaseMdl = it->second.picker.modelOwnedByUs && model != nullptr;
    if (vc) g_byVc.erase(vc);
    g_popups.erase(it);
    updatePollTimer();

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
}

void rowValueChanged(void* user, CuController c, int tag)
{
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
            if ((GetKeyState(VK_RETURN) & 0x8000) != 0) schedulePopupClose(id);
            return;
        }
        if (needsWrite && p.picker.vc && p.picker.model) {
            uint32_t writtenTag8 = argb;
            custom::picker::writeExactArgb(p.picker.vc, p.picker.model, argb, writtenTag8);
            p.edit.markOwnModelWrite(writtenTag8);
        }
        // Pressing Enter in the Hex field commits and applies the valid colour immediately.
        if ((GetKeyState(VK_RETURN) & 0x8000) != 0) {
            applyOkForPopup(p);
            schedulePopupClose(id);
        }
        return;
    }

    if (g_syncing) return;
    if (!H->valueGetBool(c, tag)) return; // act once on press

    if (tag == kTagOk) {
        applyOkForPopup(p);
    } else if (tag == kTagReplace) {
        syncPopupEditRow(p, false);
        if (!p.editRow.enabled) return;
        uint32_t tag8 = 0;
        int hsv[3]{};
        const bool modelOk = p.picker.model && custom::picker::readState(p.picker.model, tag8, hsv);
        uint32_t argb = 0;
        if (p.edit.resolveApplyColor(modelOk, tag8, argb)) {
            void* pal = paletteOfController(p.ctrl);
            replacePaletteSlotUndoable(pal, p.editRow.targetSlot, argb);
        }
    } else if (tag == kTagDelete) {
        syncPopupEditRow(p, false);
        if (!p.editRow.enabled) return;
        void* pal = paletteOfController(p.ctrl);
        deletePaletteSlotUndoable(p.entry, p.ctrl, pal, p.editRow.targetSlot);
    }
    // Cancel (and all other actions) close the popup.
    schedulePopupClose(id);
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
    if (g_buildingPopupId != 0 && site && site->controller) {
        auto it = g_popups.find(g_buildingPopupId);
        if (it != g_popups.end()) {
            it->second.rowNativeCtn = static_cast<char*>(site->controller) - 0x10;
        }
    }
    return nullptr;
}

CuView buttonsViewFactory(void*, const CuSkinViewSite* site)
{
    if (!site || !site->controller) return nullptr;
    void* vc = static_cast<char*>(site->controller) - 0x10;
    if (safeVtable(vc) != custom::picker::viewControllerVtable()) return nullptr;

    auto vcIt = g_byVc.find(vc);
    if (vcIt == g_byVc.end()) return nullptr;
    const int popupId = vcIt->second;
    if (g_popups.find(popupId) == g_popups.end()) return nullptr;

    CuControllerClass cls{};
    cls.user = reinterpret_cast<void*>(static_cast<intptr_t>(popupId));
    cls.created = &rowCreated;
    cls.onValue = &rowValueChanged;
    cls.destroyed = &rowDestroyed;

    CuController c = H->controllerCreate(H, &cls);
    if (!c) return nullptr;

    const int prevBuilding = g_buildingPopupId;
    g_buildingPopupId = popupId;
    const char* tmpl = selectButtonsTemplate();
    CuView view = H->skinCreateView(tmpl, c);
    g_buildingPopupId = prevBuilding;
    if (!view) {
        H->controllerRelease(c);
        return nullptr;
    }

    auto popIt = g_popups.find(popupId);
    if (popIt == g_popups.end()) {
        H->controllerRelease(c);
        return view;
    }
    popIt->second.row = c;
    popIt->second.rowView = view;

    // Hand our creation reference to the view tree (which holds its own reference);
    // rowDestroyed marks popup teardown.
    H->controllerRelease(c);

    // Re-look up Popup by id in case controllerRelease triggered synchronous teardown.
    auto afterIt = g_popups.find(popupId);
    if (afterIt == g_popups.end() || !afterIt->second.alive) return view;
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
    return view;
}

CuView pickerViewFactory(void*, const CuSkinViewSite* site)
{
    if (!site || !site->controller) return nullptr;
    void* ctrl = static_cast<char*>(site->controller) - 0x10;
    const EntryKind entry = classifyController(ctrl);
    if (entry == EntryKind::None) {
        // Decline PLEColorMenuController and unknown controllers; core omits the view completely.
        return nullptr;
    }

    void* pal = paletteOfController(ctrl);
    if (!pal) return nullptr;

    uint32_t startArgb = 0xFF808080u;
    int32_t targetSlot = -1;
    resolveEntryStart(entry, ctrl, pal, startArgb, targetSlot);

    const bool entryHasWhiteFrame = (entry != EntryKind::Apply);

    custom::picker::Instance inst{};
    if (!custom::picker::createController(startArgb, inst)) {
        H->log(H, CU_LOG_WARN, "custom: failed to construct picker controller");
        return nullptr;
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
            detachPopupDeps(failIt->second);
            g_popups.erase(failIt);
        }
        g_byVc.erase(inst.vc);
        H->log(H, CU_LOG_WARN, "custom: failed to create picker view from %s", contentTmpl);
        return nullptr;
    }

    auto builtIt = g_popups.find(id);
    if (builtIt == g_popups.end()) return nullptr;
    void* builtView = builtIt->second.picker.view;
    if (!builtIt->second.row) {
        // Buttons view was never created, so rowDestroyed will never run; clear our placeholder
        // unconditionally (so DLL unload cannot leave a dangling vc+0x40) and drop our refs now.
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
        return reinterpret_cast<CuView>(builtView);
    }

    updatePollTimer();
    if (H && H->postToUi) {
        H->postToUi(H, [](void* u) {
            attachPopupSubclass(static_cast<int>(reinterpret_cast<intptr_t>(u)));
        }, reinterpret_cast<void*>(static_cast<intptr_t>(id)));
    }
    return reinterpret_cast<CuView>(builtView);
}

// ---------------------------------------------------------------- Model -> Hex polling
void pollModels()
{
    for (auto& kv : g_popups) {
        Popup& p = kv.second;
        if (!p.alive || !p.picker.model || !p.row) continue;
        uint32_t tag8 = 0;
        int hsv[3]{};
        if (!custom::picker::readState(p.picker.model, tag8, hsv)) continue;
        std::string newHex;
        if (p.edit.onModelPolled(tag8, hsv[0], hsv[1], hsv[2], newHex)) {
            setHexFieldText(p, newHex);
        }
        if (p.editRow.entryHasWhiteFrame) {
            void* pal = paletteOfController(p.ctrl);
            const int32_t count = pal ? palCount(pal) : -1;
            if (custom::logic::paletteCountChanged(p.lastPaletteCount, count)) {
                syncPopupEditRow(p, false);
            }
        }
    }
}

LRESULT CALLBACK pollWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_TIMER && wp == kPollTimerId) {
        pollModels();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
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

    return missing.empty();
}

void cleanupRegistrations()
{
    if (H) {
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

    H->log(H, CU_LOG_INFO, "custom 0.1.3 ready (editSlot=%d)", g_editSlotReady ? 1 : 0);
    return 0;
}

extern "C" CU_EXPORT void CubaysModExit(void)
{
    g_exiting = true;
    if (g_msgHwnd) {
        if (g_pollRunning) {
            KillTimer(g_msgHwnd, kPollTimerId);
            g_pollRunning = false;
        }
        DestroyWindow(g_msgHwnd);
        g_msgHwnd = nullptr;
    }
    UnregisterClassW(kMsgWndClass, g_self);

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
    g_exiting = false;
    H = nullptr;
}
