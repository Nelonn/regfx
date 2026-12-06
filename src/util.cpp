#include "util.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <regfx/core.hpp>

namespace regfx {

auto calculateMipLevels(uint32_t width, uint32_t height) -> uint32_t {
  uint32_t max_size = std::max(width, height);
  return 1 + static_cast<uint32_t>(std::log2(max_size));
}

std::unique_ptr<Allocator> ALLOCATOR = std::make_unique<SystemAllocator>();

struct BlockAllocator::Block {
  size_t used = 0;
  size_t data_offset = 0;
  Block* next = nullptr;
};

struct AllocationHeader {
  size_t size = 0;
  size_t padding = 0;
};

static constexpr size_t IN_BLOCK_ALLOCATION_PADDING = SIZE_MAX;

constexpr auto align_up(size_t value, size_t alignment) -> size_t {
  return (value + alignment - 1) & ~(alignment - 1);
}

BlockAllocator::BlockAllocator(Allocator* base, size_t block_size)
  : base_allocator(base), block_size(block_size), block_count(0), head(nullptr), current(nullptr) {}

BlockAllocator::~BlockAllocator() {
  destroy();
}

auto BlockAllocator::allocate(size_t size, size_t alignment) -> void* {
  alignment = normalize_alignment(alignment);
  size_t header_size = (sizeof(AllocationHeader) + alignment - 1) & ~(alignment - 1);
  size_t total_size = size + header_size;

  if (total_size > block_size) {
    void* mem = base_allocator->allocate(total_size, alignment);
    if (!mem) return nullptr;

    uintptr_t mem_addr = reinterpret_cast<uintptr_t>(mem);
    uintptr_t aligned_addr = (mem_addr + sizeof(AllocationHeader) + alignment - 1) & ~(alignment - 1);
    size_t actual_padding = aligned_addr - mem_addr - sizeof(AllocationHeader);

    AllocationHeader* header = reinterpret_cast<AllocationHeader*>(aligned_addr - sizeof(AllocationHeader));
    header->size = size;
    header->padding = actual_padding;

    return reinterpret_cast<void*>(aligned_addr);
  }

  if (!current || current->used + total_size > block_size) {
    Block* block = head;
    while (block) {
      if (block->used + total_size <= block_size) {
        current = block;
        break;
      }
      block = block->next;
    }

    if (!current || current->used + total_size > block_size) {
      size_t block_alignment = normalize_alignment(std::max(alignof(Block), alignment));
      size_t data_offset = align_up(sizeof(Block), block_alignment);
      Block* new_block = static_cast<Block*>(base_allocator->allocate(data_offset + block_size, block_alignment));
      if (!new_block) return nullptr;

      new_block->used = 0;
      new_block->data_offset = data_offset;
      new_block->next = nullptr;

      if (!head) {
        head = new_block;
      } else {
        Block* last = head;
        while (last->next) {
          last = last->next;
        }
        last->next = new_block;
      }

      current = new_block;
      block_count++;
    }
  }

  uint8_t* block_mem = reinterpret_cast<uint8_t*>(current) + current->data_offset;
  uintptr_t current_addr = reinterpret_cast<uintptr_t>(block_mem + current->used);

  uintptr_t aligned_addr = (current_addr + sizeof(AllocationHeader) + alignment - 1) & ~(alignment - 1);
  size_t actual_padding = aligned_addr - current_addr - sizeof(AllocationHeader);

  AllocationHeader* header = reinterpret_cast<AllocationHeader*>(aligned_addr - sizeof(AllocationHeader));
  header->size = size;
  header->padding = IN_BLOCK_ALLOCATION_PADDING;

  void* result = reinterpret_cast<void*>(aligned_addr);
  current->used += actual_padding + sizeof(AllocationHeader) + size;

  return result;
}

auto BlockAllocator::reallocate(void* original, size_t size, size_t alignment) -> void* {
  if (!original) {
    return allocate(size, alignment);
  }

  if (size == 0) {
    free(original);
    return nullptr;
  }

  alignment = normalize_alignment(alignment);

  AllocationHeader* header = reinterpret_cast<AllocationHeader*>(
    static_cast<uint8_t*>(original) - sizeof(AllocationHeader)
  );

  if (size <= header->size) {
    return original;
  }

  void* new_mem = allocate(size, alignment);
  if (!new_mem) return nullptr;

  std::memcpy(new_mem, original, header->size);

  free(original);

  return new_mem;
}

void BlockAllocator::free(void* mem) {
  if (!mem) return;
  AllocationHeader* header = reinterpret_cast<AllocationHeader*>(
    static_cast<uint8_t*>(mem) - sizeof(AllocationHeader)
  );
  if (header->padding == IN_BLOCK_ALLOCATION_PADDING) return;
  void* original_mem = static_cast<uint8_t*>(mem) - sizeof(AllocationHeader) - header->padding;
  base_allocator->free(original_mem);
}

void BlockAllocator::reserveBlocks(size_t num_blocks) {
  for (size_t i = 0; i < num_blocks; ++i) {
    size_t block_alignment = normalize_alignment(alignof(std::max_align_t));
    size_t data_offset = align_up(sizeof(Block), block_alignment);
    Block* new_block = static_cast<Block*>(base_allocator->allocate(data_offset + block_size, block_alignment));
    if (!new_block) return;

    new_block->used = 0;
    new_block->data_offset = data_offset;
    new_block->next = nullptr;

    if (!head) {
      head = new_block;
      current = head;
    } else {
      Block* last = head;
      while (last->next) {
        last = last->next;
      }
      last->next = new_block;
    }

    block_count++;
  }
}

void BlockAllocator::clear() {
  Block* block = head;
  while (block) {
    block->used = 0;
    block = block->next;
  }
  current = head;
}

void BlockAllocator::destroy() {
  if (!base_allocator) return;
  Block* block = head;
  while (block) {
    Block* next = block->next;
    block->used = 0;
    block->data_offset = 0;
    block->next = nullptr;
    base_allocator->free(block);
    block = next;
  }
  head = nullptr;
  current = nullptr;
  block_size = 0;
  block_count = 0;
}

auto BlockAllocator::totalAllocated() const -> size_t {
  size_t total = 0;
  Block* block = head;
  while (block) {
    total += block->used;
    block = block->next;
  }
  return total;
}

auto BlockAllocator::blockCount() const -> size_t {
  return block_count;
}

} // namespace regfx
