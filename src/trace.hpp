#pragma once

#if defined(REGFX_ENABLE_TRACY)
#include <tracy/Tracy.hpp>
#define RG_TRACE_SCOPE(name) ZoneScopedN(name)
#define RG_TRACE_VALUE(value) ZoneValue(static_cast<uint64_t>(value))
#else
#define RG_TRACE_SCOPE(...) do {} while (0)
#define RG_TRACE_VALUE(...) do {} while (0)
#endif
