// Rive Player — After Effects SmartFX effect that renders a Rive CLI project in the layer.
//
// Parameters: Source (registry id) + load button, Layer time / Time (keyable, seconds), Transparent, then generic
// numbers / checkboxes / colours renamed after the project's view model properties (in declaration order).
// The frame comes from rv::Source (RvCore.h): today the `rive` CLI in command-stream mode.
//
// SDK rules followed (same as Rive Shader, see ../plugin/README.md): SmartFX, worlds traversed by rowbytes, pixel
// format from PF_WorldSuite2, pre_render_data handed over with its delete function, never a modal (status in the
// "Source" parameter name + riveplayer.log), no C++ exception across the C entry point.
#include "AEConfig.h"
#include "entry.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectSuites.h"
#include "AE_Macros.h"
#include "AE_GeneralPlug.h"
#include "AE_EffectPixelFormat.h"
#include "Param_Utils.h"
#include "RivePlayer.h"
#include "RvCore.h"
#include "RvDialog.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

std::mutex g_statusMutex;
std::map<int, std::string> g_status;
void setStatus(int id, const std::string& s) {
    std::lock_guard<std::mutex> lk(g_statusMutex);
    if (g_status[id] != s) {
        g_status[id] = s;
        if (!s.empty()) rv::logLine("source " + std::to_string(id) + ": " + s);
    }
}
std::string getStatus(int id) {
    std::lock_guard<std::mutex> lk(g_statusMutex);
    auto it = g_status.find(id);
    return it == g_status.end() ? std::string() : it->second;
}

struct PreRenderData {
    PF_LRect outRect;     // our result rect (layer coords)
    PF_LRect layerRect;   // the Rive frame: the layer itself at the current downsample
    bool inputChecked;
};
void DeletePreRenderData(void* p) { delete static_cast<PreRenderData*>(p); }

// View model properties -> generic parameters, in declaration order.
enum class Slot { None, Number, Bool, Color };
struct PropMap {
    std::vector<Slot> slot;
    std::vector<int> index;
    int numbers = 0, bools = 0, colors = 0;
};
PropMap mapProps(const std::vector<rv::Prop>& props) {
    PropMap m;
    for (const auto& p : props) {
        if (p.type == "number" && m.numbers < RV_NUM_NUMBERS) { m.slot.push_back(Slot::Number); m.index.push_back(m.numbers++); }
        else if (p.type == "boolean" && m.bools < RV_NUM_BOOLS) { m.slot.push_back(Slot::Bool); m.index.push_back(m.bools++); }
        else if (p.type == "color" && m.colors < RV_NUM_COLORS) { m.slot.push_back(Slot::Color); m.index.push_back(m.colors++); }
        else { m.slot.push_back(Slot::None); m.index.push_back(-1); }
    }
    return m;
}
std::shared_ptr<rv::Source> sourceForId(int id, std::string& err) {
    if (id <= 0) return nullptr;
    std::string path = rv::resolveSource(id);
    if (path.empty()) { err = "id " + std::to_string(id) + " not in " + rv::registryPath(); return nullptr; }
    return rv::Source::open(path, err);
}
std::string baseName(const std::string& p) {
    size_t s = p.find_last_of("/\\");
    return s == std::string::npos ? p : p.substr(s + 1);
}

PF_LRect Intersect(const PF_LRect& a, const PF_LRect& b) {
    PF_LRect r;
    r.left = std::max(a.left, b.left); r.top = std::max(a.top, b.top); r.right = std::min(a.right, b.right); r.bottom = std::min(a.bottom, b.bottom);
    if (r.right <= r.left || r.bottom <= r.top) r.left = r.top = r.right = r.bottom = 0;
    return r;
}
PF_LRect LayerRect(const PF_InData* in_data) {
    PF_LRect r;
    r.left = r.top = 0;
    const double sx = in_data->downsample_x.den ? (double)in_data->downsample_x.num / in_data->downsample_x.den : 1.0;
    const double sy = in_data->downsample_y.den ? (double)in_data->downsample_y.num / in_data->downsample_y.den : 1.0;
    r.right = (A_long)std::ceil(in_data->width * sx - 1e-6);
    r.bottom = (A_long)std::ceil(in_data->height * sy - 1e-6);
    return r;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- selectors
static PF_Err About(PF_InData* in_data, PF_OutData* out_data) {
    std::snprintf(out_data->return_msg, sizeof(out_data->return_msg), "%s v%d.%d.%d\r%s", RV_NAME, RV_MAJOR_VERSION, RV_MINOR_VERSION,
                  RV_BUG_VERSION, RV_DESCRIPTION);
    return PF_Err_NONE;
}

static PF_Err GlobalSetup(PF_InData* in_data, PF_OutData* out_data) {
    out_data->my_version = PF_VERSION(RV_MAJOR_VERSION, RV_MINOR_VERSION, RV_BUG_VERSION, RV_STAGE_VERSION, RV_BUILD_VERSION);
    out_data->out_flags = RV_OUT_FLAGS;
    out_data->out_flags2 = RV_OUT_FLAGS2;
    return PF_Err_NONE;
}

static PF_Err GlobalSetdown(PF_InData* in_data, PF_OutData* out_data) {
    rv::closeAllSources();
    return PF_Err_NONE;
}

static PF_Err ParamsSetup(PF_InData* in_data, PF_OutData* out_data) {
    PF_ParamDef def;
    AEFX_CLR_STRUCT(def);
    PF_ADD_FLOAT_SLIDERX("Source", 0, 999999, 0, 100, 0, PF_Precision_INTEGER, 0, PF_ParamFlag_SUPERVISE | PF_ParamFlag_CANNOT_TIME_VARY, RV_ID_SOURCE);
    AEFX_CLR_STRUCT(def);
    PF_ADD_BUTTON("", "Load Rive project...", 0, PF_ParamFlag_SUPERVISE | PF_ParamFlag_CANNOT_TIME_VARY, RV_ID_LOAD);
    AEFX_CLR_STRUCT(def);
    PF_ADD_FLOAT_SLIDERX("Artboard", 0, 999, 0, 12, 0, PF_Precision_INTEGER, 0, PF_ParamFlag_SUPERVISE | PF_ParamFlag_CANNOT_TIME_VARY, RV_ID_ARTBOARD);
    AEFX_CLR_STRUCT(def);
    PF_ADD_CHECKBOXX("Layer time", TRUE, PF_ParamFlag_SUPERVISE | PF_ParamFlag_CANNOT_TIME_VARY, RV_ID_LAYER_TIME);
    AEFX_CLR_STRUCT(def);
    PF_ADD_FLOAT_SLIDERX("Time (s)", 0, 36000, 0, 10, 0, PF_Precision_THOUSANDTHS, 0, 0, RV_ID_TIME);
    AEFX_CLR_STRUCT(def);
    PF_ADD_CHECKBOXX("Transparent background", TRUE, PF_ParamFlag_CANNOT_TIME_VARY, RV_ID_ALPHA);
    AEFX_CLR_STRUCT(def);
    PF_ADD_CHECKBOXX("Live edit (fast)", TRUE, PF_ParamFlag_CANNOT_TIME_VARY, RV_ID_LIVE);
    AEFX_CLR_STRUCT(def);
    PF_ADD_TOPICX("View Model", PF_ParamFlag_START_COLLAPSED, RV_ID_VM_START);
    for (int i = 0; i < RV_NUM_NUMBERS; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "N%d", i + 1);
        AEFX_CLR_STRUCT(def);
        PF_ADD_FLOAT_SLIDERX(name, -1000000, 1000000, 0, 100, 0, PF_Precision_THOUSANDTHS, 0, 0, RV_ID_N1 + i);
    }
    for (int i = 0; i < RV_NUM_BOOLS; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "B%d", i + 1);
        AEFX_CLR_STRUCT(def);
        PF_ADD_CHECKBOXX(name, FALSE, 0, RV_ID_B1 + i);
    }
    for (int i = 0; i < RV_NUM_COLORS; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "C%d", i + 1);
        AEFX_CLR_STRUCT(def);
        PF_ADD_COLOR(name, 255, 255, 255, RV_ID_C1 + i);
    }
    AEFX_CLR_STRUCT(def);
    PF_END_TOPIC(RV_ID_VM_END);
    out_data->num_params = RV_NUM_PARAMS;
    return PF_Err_NONE;
}

// Rename / enable the generic parameters after the project's view model (UI thread; cosmetic only).
static PF_Err UpdateParamsUI(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[]) {
    PF_Err err = PF_Err_NONE;
    PF_ParamUtilsSuite3* pu = nullptr;
    SPBasicSuite* basic = in_data->pica_basicP;
    if (!basic || basic->AcquireSuite(kPFParamUtilsSuite, kPFParamUtilsSuiteVersion3, (const void**)&pu) != kSPNoError || !pu) return PF_Err_NONE;

    const int id = (int)std::lround(params[RV_PARAM_SOURCE]->u.fs_d.value);
    std::string openErr;
    auto src = sourceForId(id, openErr);
    const std::string status = getStatus(id);
    {
        PF_ParamDef d = *params[RV_PARAM_SOURCE];
        std::string label = "Source";
        if (id > 0 && !src) label = "Source (not found, see log)";
        else if (!status.empty()) label = "Source (error, see log)";
        else if (src) label = "Source: " + baseName(rv::resolveSource(id));
        std::snprintf(d.PF_DEF_NAME, sizeof(d.PF_DEF_NAME), "%s", label.c_str());
        if (std::strcmp(d.PF_DEF_NAME, params[RV_PARAM_SOURCE]->PF_DEF_NAME) != 0 || d.ui_flags != params[RV_PARAM_SOURCE]->ui_flags)
            ERR(pu->PF_UpdateParamUI(in_data->effect_ref, RV_PARAM_SOURCE, &d));
    }
    const int artboard = (int)std::lround(params[RV_PARAM_ARTBOARD]->u.fs_d.value);
    {
        // "Artboard 2/5: Name"; 0 = the file's default one
        PF_ParamDef d = *params[RV_PARAM_ARTBOARD];
        std::string label = "Artboard";
        if (src) {
            const auto names = src->artboards();
            const std::string count = std::to_string(names.size());
            if (artboard <= 0) label = "Artboard: default (0 of " + count + ")";
            else if (artboard > (int)names.size()) label = "Artboard " + std::to_string(artboard) + ": none, the file has " + count;
            else label = "Artboard " + std::to_string(artboard) + "/" + count + ": " + names[(size_t)artboard - 1];
        }
        std::snprintf(d.PF_DEF_NAME, sizeof(d.PF_DEF_NAME), "%s", label.c_str());
        if (std::strcmp(d.PF_DEF_NAME, params[RV_PARAM_ARTBOARD]->PF_DEF_NAME) != 0 || d.ui_flags != params[RV_PARAM_ARTBOARD]->ui_flags)
            ERR(pu->PF_UpdateParamUI(in_data->effect_ref, RV_PARAM_ARTBOARD, &d));
    }
    {
        // the Time slider only counts when "Layer time" is off
        PF_ParamDef d = *params[RV_PARAM_TIME];
        if (params[RV_PARAM_LAYER_TIME]->u.bd.value) d.ui_flags |= PF_PUI_DISABLED; else d.ui_flags &= ~PF_PUI_DISABLED;
        if (std::strcmp(d.PF_DEF_NAME, params[RV_PARAM_TIME]->PF_DEF_NAME) != 0 || d.ui_flags != params[RV_PARAM_TIME]->ui_flags)
            ERR(pu->PF_UpdateParamUI(in_data->effect_ref, RV_PARAM_TIME, &d));
    }
    std::vector<std::string> nn(RV_NUM_NUMBERS), bn(RV_NUM_BOOLS), cn(RV_NUM_COLORS);
    if (src) {
        const auto& props = src->props(artboard);
        PropMap m = mapProps(props);
        for (size_t i = 0; i < props.size(); ++i) {
            if (m.slot[i] == Slot::Number) nn[m.index[i]] = props[i].path;
            else if (m.slot[i] == Slot::Bool) bn[m.index[i]] = props[i].path;
            else if (m.slot[i] == Slot::Color) cn[m.index[i]] = props[i].path;
        }
    }
    auto rename = [&](int paramIndex, const std::string& used, const char* prefix, int n) {
        PF_ParamDef d = *params[paramIndex];
        std::string label = !used.empty() ? used : std::string(prefix) + std::to_string(n) + " (unused)";
        std::snprintf(d.PF_DEF_NAME, sizeof(d.PF_DEF_NAME), "%s", label.c_str());
        if (!used.empty()) d.ui_flags &= ~PF_PUI_DISABLED; else d.ui_flags |= PF_PUI_DISABLED;
        if (std::strcmp(d.PF_DEF_NAME, params[paramIndex]->PF_DEF_NAME) != 0 || d.ui_flags != params[paramIndex]->ui_flags)
            ERR(pu->PF_UpdateParamUI(in_data->effect_ref, paramIndex, &d));
    };
    for (int i = 0; i < RV_NUM_NUMBERS; ++i) rename(RV_PARAM_N1 + i, nn[i], "N", i + 1);
    for (int i = 0; i < RV_NUM_BOOLS; ++i) rename(RV_PARAM_B1 + i, bn[i], "B", i + 1);
    for (int i = 0; i < RV_NUM_COLORS; ++i) rename(RV_PARAM_C1 + i, cn[i], "C", i + 1);
    basic->ReleaseSuite(kPFParamUtilsSuite, kPFParamUtilsSuiteVersion3);
    return err;
}

// Source changed -> the view model's own defaults go into the parameters; button -> folder picker + registry.
static PF_Err UserChangedParam(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], const PF_UserChangedParamExtra* which) {
    if (which->param_index == RV_PARAM_LOAD) {
        std::string path = rv::pickProject();
        if (!path.empty()) {
            std::string err;
            auto src = rv::Source::open(path, err);
            if (!src) rv::logLine("load: " + err);
            else {
                // Source::open maps a file to its folder; register the folder
                std::string dir = path;
                if (dir.size() > 5 && (dir.rfind(".yaml") == dir.size() - 5 || dir.rfind(".rml") == dir.size() - 4)) dir = dir.substr(0, dir.find_last_of("/\\"));
                int id = rv::registerSource(dir);
                if (id > 0) {
                    params[RV_PARAM_SOURCE]->u.fs_d.value = id;
                    params[RV_PARAM_SOURCE]->uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
                    params[RV_PARAM_ARTBOARD]->u.fs_d.value = 0;   // a new file starts on its default artboard
                    params[RV_PARAM_ARTBOARD]->uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
                    setStatus(id, "");
                    rv::logLine("registered " + std::to_string(id) + " -> " + dir);
                    which = nullptr;
                }
            }
        }
    }
    // source or artboard changed: that artboard's view model defaults go into the parameters
    if (!which || which->param_index == RV_PARAM_SOURCE || which->param_index == RV_PARAM_ARTBOARD) {
        const int id = (int)std::lround(params[RV_PARAM_SOURCE]->u.fs_d.value);
        const int artboard = (int)std::lround(params[RV_PARAM_ARTBOARD]->u.fs_d.value);
        std::string err;
        auto src = sourceForId(id, err);
        if (src) {
            const auto& props = src->props(artboard);
            PropMap m = mapProps(props);
            for (size_t i = 0; i < props.size(); ++i) {
                const std::string& v = props[i].value;
                if (m.slot[i] == Slot::Number) {
                    PF_ParamDef* p = params[RV_PARAM_N1 + m.index[i]];
                    p->u.fs_d.value = std::atof(v.c_str());
                    p->uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
                } else if (m.slot[i] == Slot::Bool) {
                    PF_ParamDef* p = params[RV_PARAM_B1 + m.index[i]];
                    p->u.bd.value = v == "true" ? 1 : 0;
                    p->uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
                } else if (m.slot[i] == Slot::Color && v.size() == 8) {
                    PF_ParamDef* p = params[RV_PARAM_C1 + m.index[i]];
                    unsigned long argb = std::strtoul(v.c_str(), nullptr, 16);
                    p->u.cd.value.alpha = 255;
                    p->u.cd.value.red = (A_u_char)((argb >> 16) & 255);
                    p->u.cd.value.green = (A_u_char)((argb >> 8) & 255);
                    p->u.cd.value.blue = (A_u_char)(argb & 255);
                    p->uu.change_flags = PF_ChangeFlag_CHANGED_VALUE;
                }
            }
        }
    }
    out_data->out_flags |= PF_OutFlag_REFRESH_UI;
    return PF_Err_NONE;
}

static PF_Err PreRender(PF_InData* in_data, PF_OutData* out_data, PF_PreRenderExtra* extra) {
    PF_Err err = PF_Err_NONE;
    PF_RenderRequest req = extra->input->output_request;
    PF_CheckoutResult in_result;
    std::memset(&in_result, 0, sizeof in_result);
    // the input is not used (the effect replaces the layer), but it is checked out so AE knows the layer's extent
    ERR(extra->cb->checkout_layer(in_data->effect_ref, RV_PARAM_INPUT, RV_CHECKOUT_INPUT, &req, in_data->current_time,
                                  in_data->time_step, in_data->time_scale, &in_result));
    if (!err) {
        std::unique_ptr<PreRenderData> prd(new PreRenderData());
        PF_LRect layer = LayerRect(in_data);
        if (layer.right <= 0 || layer.bottom <= 0) layer = in_result.max_result_rect;
        prd->layerRect = layer;
        prd->outRect = Intersect(layer, extra->input->output_request.rect);
        prd->inputChecked = true;
        extra->output->result_rect = prd->outRect;
        extra->output->max_result_rect = layer;
        extra->output->solid = FALSE;
        extra->output->pre_render_data = prd.release();
        extra->output->delete_pre_render_data_func = DeletePreRenderData;
    }
    return err;
}

static A_long BytesPerPixel(PF_PixelFormat f) {
    switch (f) {
        case PF_PixelFormat_ARGB32: return 4;
        case PF_PixelFormat_ARGB64: return 8;
        case PF_PixelFormat_ARGB128: return 16;
        default: return 0;
    }
}

// Premultiplied RGBA8 frame -> AE world (straight alpha, A,R,G,B), frame origin at (ox, oy) in the world; the rest is cleared.
static void FrameToWorld(const rv::Frame* f, int ox, int oy, PF_EffectWorld* out, PF_PixelFormat fmt) {
    const A_long bpp = BytesPerPixel(fmt);
    for (A_long y = 0; y < out->height; ++y) {
        char* drow = reinterpret_cast<char*>(out->data) + (size_t)y * out->rowbytes;
        std::memset(drow, 0, (size_t)out->width * bpp);
        const A_long fy = y - oy;
        if (!f || fy < 0 || fy >= f->height) continue;
        for (A_long x = 0; x < out->width; ++x) {
            const A_long fx = x - ox;
            if (fx < 0 || fx >= f->width) continue;
            const uint8_t* s = f->rgba.data() + ((size_t)fy * f->width + fx) * 4;
            const unsigned a = s[3];
            if (a == 0) continue;
            unsigned r = s[0], g = s[1], b = s[2];
            if (a < 255) { r = std::min(255u, (r * 255u + a / 2) / a); g = std::min(255u, (g * 255u + a / 2) / a); b = std::min(255u, (b * 255u + a / 2) / a); }
            if (fmt == PF_PixelFormat_ARGB32) {
                PF_Pixel8* p = reinterpret_cast<PF_Pixel8*>(drow) + x;
                p->alpha = (A_u_char)a; p->red = (A_u_char)r; p->green = (A_u_char)g; p->blue = (A_u_char)b;
            } else if (fmt == PF_PixelFormat_ARGB64) {
                PF_Pixel16* p = reinterpret_cast<PF_Pixel16*>(drow) + x;
                auto q = [](unsigned v) { return (A_u_short)((v * (unsigned)PF_MAX_CHAN16 + 127) / 255); };
                p->alpha = q(a); p->red = q(r); p->green = q(g); p->blue = q(b);
            } else {
                PF_PixelFloat* p = reinterpret_cast<PF_PixelFloat*>(drow) + x;
                p->alpha = a / 255.f; p->red = r / 255.f; p->green = g / 255.f; p->blue = b / 255.f;
            }
        }
    }
}

static PF_Err SmartRender(PF_InData* in_data, PF_OutData* out_data, PF_SmartRenderExtra* extra) {
    PF_Err err = PF_Err_NONE, err2 = PF_Err_NONE;
    const PreRenderData* prd = static_cast<const PreRenderData*>(extra->input->pre_render_data);
    PF_EffectWorld* inW = nullptr;
    PF_EffectWorld* outW = nullptr;

    double num[RV_NUM_PARAMS] = {0};
    PF_Pixel col[RV_NUM_COLORS];
    std::memset(col, 0, sizeof col);
    for (int i = RV_PARAM_SOURCE; i < RV_NUM_PARAMS; ++i) {
        if (i == RV_PARAM_LOAD || i == RV_PARAM_VM_START || i == RV_PARAM_VM_END) continue;
        PF_ParamDef def;
        AEFX_CLR_STRUCT(def);
        ERR(PF_CHECKOUT_PARAM(in_data, i, in_data->current_time, in_data->time_step, in_data->time_scale, &def));
        if (err) break;
        if (i >= RV_PARAM_C1 && i <= RV_PARAM_C4) col[i - RV_PARAM_C1] = def.u.cd.value;
        else if (i == RV_PARAM_LAYER_TIME || i == RV_PARAM_ALPHA || i == RV_PARAM_LIVE || (i >= RV_PARAM_B1 && i <= RV_PARAM_B6)) num[i] = def.u.bd.value ? 1 : 0;
        else num[i] = def.u.fs_d.value;
        ERR2(PF_CHECKIN_PARAM(in_data, &def));
    }
    const int id = (int)std::lround(num[RV_PARAM_SOURCE]);
    const int artboard = std::max(0, (int)std::lround(num[RV_PARAM_ARTBOARD]));

    if (!err && prd && prd->inputChecked) ERR(extra->cb->checkout_layer_pixels(in_data->effect_ref, RV_CHECKOUT_INPUT, &inW));
    ERR(extra->cb->checkout_output(in_data->effect_ref, &outW));
    if (!err && outW && prd && outW->data) {
        PF_PixelFormat fmt = PF_PixelFormat_INVALID;
        PF_WorldSuite2* wsP = nullptr;
        SPBasicSuite* basic = in_data->pica_basicP;
        if (!basic || basic->AcquireSuite(kPFWorldSuite, kPFWorldSuiteVersion2, (const void**)&wsP) != kSPNoError || !wsP) err = PF_Err_BAD_CALLBACK_PARAM;
        else { ERR(wsP->PF_GetPixelFormat(outW, &fmt)); basic->ReleaseSuite(kPFWorldSuite, kPFWorldSuiteVersion2); }
        if (!err && BytesPerPixel(fmt) == 0) err = PF_Err_BAD_CALLBACK_PARAM;

        rv::Frame frame;
        bool have = false;
        double frameMs = 0, frameT = 0;
        bool cancelled = false;
        std::string problem;
        const int w = (int)(prd->layerRect.right - prd->layerRect.left), h = (int)(prd->layerRect.bottom - prd->layerRect.top);
        if (!err && id > 0 && w > 0 && h > 0) {
            auto src = sourceForId(id, problem);
            if (src) {
                const auto& props = src->props(artboard);
                PropMap m = mapProps(props);
                std::vector<rv::Value> values;
                char b[64];
                for (size_t i = 0; i < props.size(); ++i) {
                    if (m.slot[i] == Slot::Number) { std::snprintf(b, sizeof b, "%.6g", num[RV_PARAM_N1 + m.index[i]]); values.push_back({props[i].path, b}); }
                    else if (m.slot[i] == Slot::Bool) values.push_back({props[i].path, num[RV_PARAM_B1 + m.index[i]] != 0 ? "true" : "false"});
                    else if (m.slot[i] == Slot::Color) {
                        const PF_Pixel& c = col[m.index[i]];
                        std::snprintf(b, sizeof b, "FF%02X%02X%02X", c.red, c.green, c.blue);
                        values.push_back({props[i].path, b});
                    }
                }
                const double seconds = num[RV_PARAM_LAYER_TIME] != 0
                                           ? (in_data->time_scale ? (double)in_data->current_time / in_data->time_scale : 0.0)
                                           : num[RV_PARAM_TIME];
                const auto t0 = std::chrono::steady_clock::now();
                rv::FrameHints hints;
                hints.frameStep = in_data->time_scale ? (double)in_data->time_step / in_data->time_scale : 0.0;
                // a long replay gives way as soon as the user touches something
                hints.cancel = [in_data]() { return PF_ABORT(in_data) != PF_Err_NONE; };
                have = src->frame(seconds, values, w, h, num[RV_PARAM_ALPHA] != 0, frame, problem, artboard, num[RV_PARAM_LIVE] != 0, &hints);
                cancelled = hints.cancelled;
                frameMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                frameT = seconds;
            }
        }
        const auto c0 = std::chrono::steady_clock::now();
        if (!err) FrameToWorld(have ? &frame : nullptr, prd->layerRect.left - prd->outRect.left, prd->layerRect.top - prd->outRect.top, outW, fmt);
        {
            // timings in the log: every slow render, and an average every 60 renders
            const double copyMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
            static std::mutex statMutex;
            static double sumFrame = 0, sumCopy = 0;
            static int count = 0;
            std::lock_guard<std::mutex> lk(statMutex);
            sumFrame += frameMs; sumCopy += copyMs; ++count;
            char b[200];
            if (frameMs + copyMs > 100) {
                std::snprintf(b, sizeof b, "slow render: t=%.3f s %dx%d, rive %.0f ms, copy to After Effects %.0f ms", frameT, w, h, frameMs, copyMs);
                rv::logLine(b);
            }
            if (count >= 60) {
                std::snprintf(b, sizeof b, "last %d renders: rive %.1f ms, copy to After Effects %.1f ms on average (%dx%d)", count, sumFrame / count, sumCopy / count, w, h);
                rv::logLine(b);
                sumFrame = sumCopy = 0; count = 0;
            }
        }
        if (!err && id > 0 && !cancelled) setStatus(id, have ? "" : problem);
        if (!err && cancelled) err = PF_Interrupt_CANCEL;
    }
    if (inW) ERR2(extra->cb->checkin_layer_pixels(in_data->effect_ref, RV_CHECKOUT_INPUT));
    return err;
}

// ---------------------------------------------------------------------------------------------- entry
extern "C" DllExport PF_Err PluginDataEntryFunction2(PF_PluginDataPtr inPtr, PF_PluginDataCB2 inPluginDataCallBackPtr,
                                                     SPBasicSuite* inSPBasicSuitePtr, const char* inHostName,
                                                     const char* inHostVersion) {
    PF_Err result = PF_Err_INVALID_CALLBACK;
    result = PF_REGISTER_EFFECT_EXT2(inPtr, inPluginDataCallBackPtr, RV_NAME, RV_MATCH_NAME, RV_CATEGORY, AE_RESERVED_INFO, "EffectMain",
                                     RV_SUPPORT_URL);
    return result;
}

extern "C" DllExport PF_Err EffectMain(PF_Cmd cmd, PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output,
                                       void* extra) {
    PF_Err err = PF_Err_NONE;
    try {
        switch (cmd) {
            case PF_Cmd_ABOUT: err = About(in_data, out_data); break;
            case PF_Cmd_GLOBAL_SETUP: err = GlobalSetup(in_data, out_data); break;
            case PF_Cmd_GLOBAL_SETDOWN: err = GlobalSetdown(in_data, out_data); break;
            case PF_Cmd_PARAMS_SETUP: err = ParamsSetup(in_data, out_data); break;
            case PF_Cmd_UPDATE_PARAMS_UI: err = UpdateParamsUI(in_data, out_data, params); break;
            case PF_Cmd_USER_CHANGED_PARAM: err = UserChangedParam(in_data, out_data, params, reinterpret_cast<const PF_UserChangedParamExtra*>(extra)); break;
            case PF_Cmd_SMART_PRE_RENDER: err = PreRender(in_data, out_data, reinterpret_cast<PF_PreRenderExtra*>(extra)); break;
            case PF_Cmd_SMART_RENDER: err = SmartRender(in_data, out_data, reinterpret_cast<PF_SmartRenderExtra*>(extra)); break;
            default: break;
        }
    } catch (...) {
        err = PF_Err_INTERNAL_STRUCT_DAMAGED;
        rv::logLine("C++ exception caught in EffectMain, cmd " + std::to_string((int)cmd));
    }
    return err;
}
