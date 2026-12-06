#pragma once
#include <string>
namespace rv {
// Modal picker (UI thread only): a Rive CLI project folder, or its rive.yaml. "" when cancelled.
std::string pickProject();
}
