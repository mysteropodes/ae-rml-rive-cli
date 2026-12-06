#pragma once
#include "RvCore.h"
namespace rv {
// A .riv played in process by rive-runtime and drawn by the Rive Renderer (RvRive.mm).
std::shared_ptr<Source> openRivFile(const std::string& path);
}
