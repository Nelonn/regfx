#pragma once
#include "graphics_context.hpp"

auto CreateDX12GraphicsContext(const GraphicsOptions& options) -> std::unique_ptr<GraphicsContext>;
