// Prints the numeric values the PiPL must carry (out flags, version) — run by build.sh.
#include "AEConfig.h"
#include "AE_Effect.h"
#include "RivePlayer.h"
#include <cstdio>
int main() {
    std::printf("RV_OUT_FLAGS=%lu\nRV_OUT_FLAGS2=%lu\nRV_VERSION=%lu\n", (unsigned long)(RV_OUT_FLAGS), (unsigned long)(RV_OUT_FLAGS2),
                (unsigned long)PF_VERSION(RV_MAJOR_VERSION, RV_MINOR_VERSION, RV_BUG_VERSION, RV_STAGE_VERSION, RV_BUILD_VERSION));
    std::printf("RV_NAME=%s\nRV_MATCH_NAME=%s\nRV_CATEGORY=%s\nRV_SUPPORT_URL=%s\n", RV_NAME, RV_MATCH_NAME, RV_CATEGORY, RV_SUPPORT_URL);
    return 0;
}
