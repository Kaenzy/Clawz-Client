#pragma once
#include <cstdint>
#include <functional>

// Center Crosshair: runs the vanilla crosshair draw with the UI matrix shifted to the exact screen centre
// (or plainly when the module is off). uiCtx / control = HudCursorRenderer::render's 2nd and 4th arguments.
void CenterCrosshairCall(const std::function<void()>& draw, uintptr_t uiCtx, uintptr_t control);
