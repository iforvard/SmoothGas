#pragma once

#include <windows.h>

#include "input_hook.h"

namespace SmoothGas::VehicleDetection {

bool Initialize(HMODULE module, InputHook::LogCallback logger);
void Shutdown();

}  // namespace SmoothGas::VehicleDetection
