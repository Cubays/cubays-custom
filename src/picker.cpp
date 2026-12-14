#include "picker.h"

#include "hex.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace custom::picker {

namespace {

using SetColorFn    = void* (__fastcall*)(void* params, uint64_t gtkColor);
using CreateModelFn = void** (__fastcall*)(void** outModel, void* params);
using VcCtorFn      = void* (__fastcall*)(void* mem, void** model);
using OpNewFn       = void* (__fastcall*)(size_t bytes);
using ValueByTagFn  = void* (__fastcall*)(void* container, int tag);
using RgbToHsvFn    = void (__fastcall*)(const uint64_t* gtkColor, int* h, int* s, int* v);
using UiWizardFn    = void* (__fastcall*)();

struct Symbols {
    SetColorFn    paramsSetColor = nullptr;
    CreateModelFn createModel = nullptr;
    VcCtorFn      vcCtor = nullptr;
    OpNewFn       opNew = nullptr;
    ValueByTagFn  valueByTag = nullptr;
    RgbToHsvFn    rgbToHsv = nullptr;
    UiWizardFn    uiWizard = nullptr;
    void*         vtHsvModel = nullptr;
    void*         vtViewController = nullptr;
};

Symbols g_sym;

// Pickers::Params layout (0x40 bytes, MSVC x64 release std::string SSO layout).
struct alignas(8) PickerParams {
    uint64_t    color = 0;
    int32_t     x = static_cast<int32_t>(0x80000001u);
    int32_t     y = static_cast<int32_t>(0x80000001u);
    uint8_t     templateKind = 1; // ColorSelector
    uint8_t     scope = 7;        // hue | sat | val
    uint8_t     modelKind = 2;    // HSV
    uint8_t     pad[5]{};
    void*       source = nullptr; // IPtr<UColorValue>
    std::string templateOverride;
};
static_assert(sizeof(PickerParams) == 0x40, "PickerParams size must match Cubase Pickers::Params");
static_assert(offsetof(PickerParams, source) == 0x18, "PickerParams::source offset");
static_assert(offsetof(PickerParams, templateOverride) == 0x20, "PickerParams::templateOverride offset");

// ViewController::update only recomputes RGB/now and repaints the SV square when vc+0x40 is non-null.
// That pointer is only dereferenced by Cubase's own action/cancel buttons (which our templates never bind);
// a full no-op vtable keeps even an unexpected call harmless.
void* __fastcall placeholderNoop(void*, void*, void*, void*) { return nullptr; }
void* g_placeholderVtable[192]{};
struct PlaceholderWindow {
    void** vtable = nullptr;
    char   pad[0x200]{};
};
PlaceholderWindow g_placeholder{};

void** vtblOf(void* obj) { return *reinterpret_cast<void***>(obj); }

bool sehReadPtr(const void* addr, void** out)
{
    __try {
        *out = *reinterpret_cast<void* const volatile*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehRead32(const void* addr, int32_t* out)
{
    __try {
        *out = *reinterpret_cast<const volatile int32_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehWritePtr(void* addr, void* val)
{
    __try {
        *reinterpret_cast<void* volatile*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* safeVtable(void* obj)
{
    void* vt = nullptr;
    if (obj) sehReadPtr(obj, &vt);
    return vt;
}

int32_t refCountOf(void* obj)
{
    int32_t rc = -1;
    if (obj) sehRead32(static_cast<const char*>(obj) + 0x08, &rc);
    return rc;
}

bool sehRelease(void* obj, uint32_t* outRemaining = nullptr)
{
    if (!obj) return false;
    __try {
        uint32_t rem = reinterpret_cast<uint32_t(__fastcall*)(void*)>(vtblOf(obj)[2])(obj);
        if (outRemaining) *outRemaining = rem;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehChanged(void* fobj, int32_t msg)
{
    if (!fobj) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, int32_t)>(vtblOf(fobj)[10])(fobj, msg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehBuildModelAndVc(PickerParams* prm, uint64_t gtkColor, void** outModel, void** outVc)
{
    *outModel = nullptr;
    *outVc = nullptr;
    __try {
        g_sym.paramsSetColor(prm, gtkColor);
        void* model = nullptr;
        g_sym.createModel(&model, prm);
        if (prm->source) {
            reinterpret_cast<void(__fastcall*)(void*)>(vtblOf(prm->source)[2])(prm->source);
            prm->source = nullptr;
        }
        if (!model || *reinterpret_cast<void**>(model) != g_sym.vtHsvModel) {
            if (model) {
                void* mobj = static_cast<char*>(model) + 0x08;
                reinterpret_cast<void(__fastcall*)(void*)>(vtblOf(mobj)[2])(mobj);
            }
            return false;
        }
        void* mem = g_sym.opNew(0x58);
        if (!mem) {
            void* mobj = static_cast<char*>(model) + 0x08;
            reinterpret_cast<void(__fastcall*)(void*)>(vtblOf(mobj)[2])(mobj);
            return false;
        }
        void* vc = g_sym.vcCtor(mem, &model);
        if (!vc || *reinterpret_cast<void**>(vc) != g_sym.vtViewController) {
            void* mobj = static_cast<char*>(model) + 0x08;
            reinterpret_cast<uint32_t(__fastcall*)(void*)>(vtblOf(mobj)[2])(mobj);
            if (vc) reinterpret_cast<uint32_t(__fastcall*)(void*)>(vtblOf(vc)[2])(vc);
            return false;
        }
        // Keep our creation reference on model+0x08 so polling cannot read a freed HSVModel
        // if Cubase destroys ViewController before rowDestroyed runs.
        *reinterpret_cast<void**>(static_cast<char*>(vc) + 0x40) = &g_placeholder;
        *outModel = model;
        *outVc = vc;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* sehWizardCreateView(const char* templateName, void* ictrl)
{
    __try {
        void* wiz = g_sym.uiWizard();
        if (!wiz) return nullptr;
        using CreateViewFn = void* (__fastcall*)(void*, const char*, void*, void*);
        return reinterpret_cast<CreateViewFn>(vtblOf(wiz)[25])(wiz, templateName, ictrl, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool sehGetTagInt(void* container, int tag, int32_t* outVal)
{
    __try {
        void* val = g_sym.valueByTag(container, tag);
        if (!val) return false;
        *outVal = reinterpret_cast<int32_t(__fastcall*)(void*)>(vtblOf(val)[28])(val);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehUiSetTagInt(void* container, int tag, int32_t v)
{
    __try {
        void* val = g_sym.valueByTag(container, tag);
        if (!val) return false;
        void* iv = static_cast<char*>(val) + 0x10;
        reinterpret_cast<void(__fastcall*)(void*, int32_t)>(vtblOf(iv)[6])(iv, v);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehUiSetTagActive(void* container, int tag, bool active)
{
    __try {
        void* val = g_sym.valueByTag(container, tag);
        if (!val) return false;
        void* iv = static_cast<char*>(val) + 0x10;
        reinterpret_cast<void(__fastcall*)(void*, uint8_t)>(vtblOf(iv)[13])(iv, active ? 1 : 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehRgbToHsv(const uint64_t* gtkColor, int* h, int* s, int* v)
{
    __try {
        g_sym.rgbToHsv(gtkColor, h, s, v);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

bool init(const CuHost* host)
{
    g_sym = Symbols{};
    if (!host || !host->resolve || !host->vtable) return false;

    for (void*& slot : g_placeholderVtable) slot = reinterpret_cast<void*>(&placeholderNoop);
    g_placeholder.vtable = g_placeholderVtable;

    g_sym.paramsSetColor   = reinterpret_cast<SetColorFn>(host->resolve("Pickers::Params::setColor"));
    g_sym.createModel      = reinterpret_cast<CreateModelFn>(host->resolve("Pickers::createModel"));
    g_sym.vcCtor           = reinterpret_cast<VcCtorFn>(host->resolve("Pickers::ViewController::ctor"));
    g_sym.opNew            = reinterpret_cast<OpNewFn>(host->resolve("Cubase::operatorNew"));
    g_sym.valueByTag       = reinterpret_cast<ValueByTagFn>(host->resolve("UValueContainer::getValueByTag"));
    g_sym.rgbToHsv         = reinterpret_cast<RgbToHsvFn>(host->resolve("GTK::Color::rgbToHsv"));
    g_sym.uiWizard         = reinterpret_cast<UiWizardFn>(host->resolve("UIWizard::instance"));
    g_sym.vtHsvModel       = host->vtable(".?AVHSVModel@Pickers@Colors@AppUI@Steinberg@@", 0);
    g_sym.vtViewController = host->vtable(".?AVViewController@Pickers@Colors@AppUI@Steinberg@@", 0);

    return g_sym.paramsSetColor && g_sym.createModel && g_sym.vcCtor && g_sym.opNew &&
           g_sym.valueByTag && g_sym.rgbToHsv && g_sym.uiWizard &&
           g_sym.vtHsvModel && g_sym.vtViewController;
}

void shutdown()
{
    g_sym = Symbols{};
}

void* viewControllerVtable()
{
    return g_sym.vtViewController;
}

bool createController(uint32_t startArgb, Instance& out)
{
    out = Instance{};
    if (!g_sym.createModel || !g_sym.vcCtor) return false;

    PickerParams prm{};
    const uint64_t gtk = hex::argbToGtkColor(startArgb | 0xFF000000u);
    void* model = nullptr;
    void* vc = nullptr;
    if (!sehBuildModelAndVc(&prm, gtk, &model, &vc)) return false;

    out.vc = vc;
    out.model = model;
    out.vcOwnedByUs = true;
    out.modelOwnedByUs = true;
    return true;
}

bool createView(Instance& inst, const char* templateName)
{
    if (!inst.vc || !templateName || !*templateName) return false;

    const int32_t before = refCountOf(inst.vc);
    void* view = sehWizardCreateView(templateName, static_cast<char*>(inst.vc) + 0x10);
    const int32_t after = refCountOf(inst.vc);

    if (!view) {
        if (inst.vcOwnedByUs) {
            inst.vcOwnedByUs = false;
            clearWindowPlaceholder(inst.vc);
            sehRelease(inst.vc);
        }
        if (inst.modelOwnedByUs && inst.model) {
            inst.modelOwnedByUs = false;
            releaseModel(inst.model);
        }
        inst = Instance{};
        return false;
    }

    inst.view = view;
    if (after > before && inst.vcOwnedByUs) {
        // The view tree now holds a reference to ViewController; drop our creation reference.
        inst.vcOwnedByUs = false;
        sehRelease(inst.vc);
    }
    return true;
}

bool readState(void* model, uint32_t& outTag8, int outHsv[3])
{
    if (!model || !g_sym.valueByTag) return false;
    void* ctn = static_cast<char*>(model) + 0x60;
    int32_t t8 = 0, h = 0, s = 0, v = 0;
    if (!sehGetTagInt(ctn, 8, &t8) || !sehGetTagInt(ctn, 4, &h) ||
        !sehGetTagInt(ctn, 5, &s) || !sehGetTagInt(ctn, 6, &v)) {
        return false;
    }
    outTag8 = static_cast<uint32_t>(t8);
    outHsv[0] = h;
    outHsv[1] = s;
    outHsv[2] = v;
    return true;
}

bool writeModelColor(void* vc, void* model, uint32_t argb, bool updateWas,
                     uint32_t& outTag8, int outHsv[3])
{
    if (!vc || !model || !g_sym.valueByTag || !g_sym.rgbToHsv) return false;
    if (safeVtable(vc) != g_sym.vtViewController) return false;

    void* ctn = static_cast<char*>(model) + 0x60;
    const uint32_t opaque = argb | 0xFF000000u;
    const uint64_t gtk = hex::argbToGtkColor(opaque);
    int h = 0, s = 0, v = 0;
    if (!sehRgbToHsv(&gtk, &h, &s, &v)) return false;

    void* savedWin = nullptr;
    sehReadPtr(static_cast<const char*>(vc) + 0x40, &savedWin);
    sehWritePtr(static_cast<char*>(vc) + 0x40, nullptr);

    // Exact path: set H/S/V for the hue bar and SV square, then exact R/G/B, optionally
    // "was" (Current Color, tag 7), and "now" (New Color, tag 8), with vc+0x40 cleared so
    // ViewController::update does not round now through integer HSV.
    sehUiSetTagInt(ctn, 4, h);
    sehUiSetTagInt(ctn, 5, s);
    sehUiSetTagInt(ctn, 6, v);
    sehUiSetTagInt(ctn, 1, static_cast<int32_t>((opaque >> 16) & 0xFFu));
    sehUiSetTagInt(ctn, 2, static_cast<int32_t>((opaque >> 8) & 0xFFu));
    sehUiSetTagInt(ctn, 3, static_cast<int32_t>(opaque & 0xFFu));
    if (updateWas) {
        sehUiSetTagInt(ctn, 7, static_cast<int32_t>(opaque));
    }
    sehUiSetTagInt(ctn, 8, static_cast<int32_t>(opaque));

    // Match HSVModel::init / HSVModel::recompute active-state rules for hue (tag 4) and sat (tag 5).
    sehUiSetTagActive(ctn, 4, s != 0 && v != 0);
    sehUiSetTagActive(ctn, 5, v != 0);

    sehWritePtr(static_cast<char*>(vc) + 0x40, savedWin);
    sehChanged(static_cast<char*>(model) + 0x10, 1);

    if (!readState(model, outTag8, outHsv)) {
        outTag8 = opaque;
        outHsv[0] = h;
        outHsv[1] = s;
        outHsv[2] = v;
    }
    return true;
}

bool writeExactArgb(void* vc, void* model, uint32_t argb, uint32_t& outTag8)
{
    int hsv[3]{};
    return writeModelColor(vc, model, argb, false, outTag8, hsv);
}

bool resetToArgb(void* vc, void* model, uint32_t argb, uint32_t& outTag8, int outHsv[3])
{
    return writeModelColor(vc, model, argb, true, outTag8, outHsv);
}

void clearWindowPlaceholder(void* vc)
{
    if (!vc) return;
    if (safeVtable(vc) == g_sym.vtViewController) {
        sehWritePtr(static_cast<char*>(vc) + 0x40, nullptr);
    }
}

void releaseObject(void* obj)
{
    sehRelease(obj);
}

bool releaseModel(void* model, uint32_t* outRemaining)
{
    if (!model) return false;
    return sehRelease(static_cast<char*>(model) + 0x08, outRemaining);
}

} // namespace custom::picker
