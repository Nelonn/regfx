#pragma once
#include "graphics_context.hpp"

auto CreateGLGraphicsContext(bool es) -> std::unique_ptr<GraphicsContext>;
