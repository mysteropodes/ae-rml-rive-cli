// Rive Player — After Effects SmartFX effect that renders a Rive CLI project in a layer, with keyable time and
// view model properties.
#pragma once

#define RV_NAME         "Rive Player"
#define RV_MATCH_NAME   "RIVE RivePlayer"
#define RV_CATEGORY     "Rive"
#define RV_SUPPORT_URL  "https://rive.app"
#define RV_DESCRIPTION  "Renders a Rive project in the layer: keyable time and view model properties."

#define RV_MAJOR_VERSION   0
#define RV_MINOR_VERSION   1
#define RV_BUG_VERSION     1
#define RV_STAGE_VERSION   PF_Stage_DEVELOP
#define RV_BUILD_VERSION   1

// MUST match the PiPL (build.sh derives it from here through flagcheck).
// NON_PARAM_VARY: with "Layer time" on, the picture changes with time while no parameter is keyed.
// No SUPPORTS_THREADED_RENDERING: one CLI session per project, frames are served one at a time.
#define RV_OUT_FLAGS   (PF_OutFlag_DEEP_COLOR_AWARE | PF_OutFlag_NON_PARAM_VARY | PF_OutFlag_SEND_UPDATE_PARAMS_UI)
#define RV_OUT_FLAGS2  (PF_OutFlag2_SUPPORTS_SMART_RENDER | PF_OutFlag2_FLOAT_COLOR_AWARE)

#define RV_NUM_NUMBERS 12
#define RV_NUM_BOOLS 6
#define RV_NUM_COLORS 4

enum {
    RV_PARAM_INPUT = 0,
    RV_PARAM_SOURCE,        // registry id (integer, scriptable), 0 = nothing
    RV_PARAM_LOAD,          // "Load Rive project…" button
    RV_PARAM_ARTBOARD,      // 0 = the file's default artboard, n = its n-th artboard (the name shows in the label)
    RV_PARAM_LAYER_TIME,    // on: the Rive time is the layer's time; off: the "Time" parameter
    RV_PARAM_TIME,          // seconds, keyable: this is the retiming handle
    RV_PARAM_ALPHA,         // transparent background (two passes) or opaque (one pass, faster)
    RV_PARAM_LIVE,          // on: a changed value is applied to the running state (fast edit) instead of replaying from 0
    RV_PARAM_VM_START,      // start of the collapsible "View Model" group (no value)
    RV_PARAM_N1,
    RV_PARAM_N12 = RV_PARAM_N1 + RV_NUM_NUMBERS - 1,
    RV_PARAM_B1,
    RV_PARAM_B6 = RV_PARAM_B1 + RV_NUM_BOOLS - 1,
    RV_PARAM_C1,
    RV_PARAM_C4 = RV_PARAM_C1 + RV_NUM_COLORS - 1,
    RV_PARAM_VM_END,
    RV_NUM_PARAMS
};

// Disk ids: never reorder, only append.
enum {
    RV_ID_SOURCE = 1,
    RV_ID_LOAD = 2,
    RV_ID_LAYER_TIME = 3,
    RV_ID_TIME = 4,
    RV_ID_ALPHA = 5,
    RV_ID_ARTBOARD = 6,
    RV_ID_LIVE = 9,
    RV_ID_VM_START = 7,
    RV_ID_VM_END = 8,
    RV_ID_N1 = 10,   // .. 21
    RV_ID_B1 = 30,   // .. 35
    RV_ID_C1 = 40    // .. 43
};

enum { RV_CHECKOUT_INPUT = 1 };
