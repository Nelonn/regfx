#include <stb_rect_pack.h>
#include <regfx/core.hpp>
#include <util.hpp>
#include <vec.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <variant>
#include <cstdlib>

namespace regfx {

auto regfx_tan(float x) -> float {
  return tanf(x);
}

auto regfx_cos(float x) -> float {
  return cosf(x);
}

auto regfx_sin(float x) -> float {
  return sinf(x);
}

inline auto regfx_sqrt(float x) -> float {
  return sqrtf(x);
}

inline auto regfx_abs(float x) -> float {
  return fabsf(x);
}

#if !defined(_WIN32)
struct Header {
  void* base_ptr;
  size_t total_size;
};
#endif

auto SystemAllocator::allocate(size_t size, size_t alignment) -> void* {
  if (size == 0) return nullptr;
  alignment = regfx::normalize_alignment(alignment);
#if defined(_WIN32)
  void* ptr = _aligned_malloc(size, alignment);
  if (!ptr) {
    return nullptr;
  }
  return ptr;
#else
  size_t header_size = sizeof(Header);
  size_t total_size = header_size + size + alignment - 1;

  void* base_ptr = ::malloc(total_size);
  if (!base_ptr) {
    return nullptr;
  }

  uintptr_t data_addr = reinterpret_cast<uintptr_t>(base_ptr) + header_size;
  uintptr_t aligned_addr = (data_addr + alignment - 1) & ~(alignment - 1);

  Header* header = reinterpret_cast<Header*>(aligned_addr - header_size);
  header->base_ptr = base_ptr;
  header->total_size = total_size;

  return reinterpret_cast<void*>(aligned_addr);
#endif
}

auto SystemAllocator::reallocate(void* original, size_t size, size_t alignment) -> void* {
  if (size == 0) {
    free(original);
    return nullptr;
  }
  if (original == nullptr) {
    return allocate(size, alignment);
  }
  alignment = regfx::normalize_alignment(alignment);
#if defined(_WIN32)
  return _aligned_realloc(original, size, alignment);
#else
  Header* header = reinterpret_cast<Header*>(
      reinterpret_cast<uintptr_t>(original) - sizeof(Header)
  );
  uintptr_t base_addr = reinterpret_cast<uintptr_t>(header->base_ptr);
  uintptr_t data_addr = reinterpret_cast<uintptr_t>(original);
  size_t original_size = header->total_size - (data_addr - base_addr);

  void* new_ptr = allocate(size, alignment);
  if (new_ptr != nullptr) {
    std::memcpy(new_ptr, original, std::min(original_size, size));
    free(original);
  }
  return new_ptr;
#endif
}

void SystemAllocator::free(void* mem) {
  if (mem == nullptr) return;
#if defined(_WIN32)
  _aligned_free(mem);
#else
  Header* header = reinterpret_cast<Header*>(
      reinterpret_cast<uintptr_t>(mem) - sizeof(Header)
  );
  ::free(header->base_ptr);
#endif
}

} // namespace regfx
