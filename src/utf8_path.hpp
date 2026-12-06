#pragma once

// File paths cross the API of regfx as UTF-8 strings, whatever the narrow encoding of the
// platform is (on Windows it is the ANSI code page, which most paths do not survive).

#include <filesystem>
#include <string>
#include <string_view>

namespace regfx {

inline auto Utf8Path(std::string_view utf8) -> std::filesystem::path {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

inline auto PathUtf8(const std::filesystem::path& path) -> std::string {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

} // namespace regfx
