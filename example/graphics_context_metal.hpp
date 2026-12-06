#pragma once
#include "graphics_context.hpp"

auto CreateMetalGraphicsContext() -> std::unique_ptr<GraphicsContext>;
