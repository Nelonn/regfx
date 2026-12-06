// OpenFontFile: the bytes of a font file as a read-only mapping. The platform headers stay in
// this file.

#include <ftmgr_internal.hpp>
#include <utf8_path.hpp>

#include <fstream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace regfx {

namespace {

auto ReadFontFile(const std::filesystem::path& path) -> FontData {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return {};
  const auto size = static_cast<size_t>(file.tellg());
  if (size == 0) return {};
  auto bytes = std::make_shared<std::vector<uint8_t>>(size);
  file.seekg(0);
  file.read(reinterpret_cast<char*>(bytes->data()), static_cast<std::streamsize>(size));
  if (!file) return {};
  FontData data;
  data.bytes = bytes->data();
  data.size = size;
  data.owner = std::move(bytes);
  return data;
}

} // namespace

auto OpenFontFile(std::string_view utf8_path) -> FontData {
  const std::filesystem::path path = Utf8Path(utf8_path);
#if defined(_WIN32)
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return ReadFontFile(path);
  FontData data;
  LARGE_INTEGER size = {};
  if (GetFileSizeEx(file, &size) && size.QuadPart > 0) {
    if (const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
      if (void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) {
        data.bytes = static_cast<const uint8_t*>(view);
        data.size = static_cast<size_t>(size.QuadPart);
        data.owner = std::shared_ptr<const void>(view, [](const void* p) { UnmapViewOfFile(p); });
      }
      CloseHandle(mapping); // the view keeps the mapping
    }
  }
  CloseHandle(file);
  return data ? data : ReadFontFile(path);
#elif defined(__unix__) || defined(__APPLE__)
  FontData data;
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  struct stat st = {};
  if (::fstat(fd, &st) == 0 && st.st_size > 0) {
    const auto size = static_cast<size_t>(st.st_size);
    void* view = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (view != MAP_FAILED) {
      data.bytes = static_cast<const uint8_t*>(view);
      data.size = size;
      data.owner = std::shared_ptr<const void>(view, [size](const void* p) { ::munmap(const_cast<void*>(p), size); });
    }
  }
  ::close(fd);
  return data ? data : ReadFontFile(path);
#else
  return ReadFontFile(path);
#endif
}

} // namespace regfx
