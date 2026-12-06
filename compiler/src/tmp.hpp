#pragma once

#include <filesystem>
#include <fstream>

namespace rgshader {

namespace fs = std::filesystem;

class TempFile {
private:
  fs::path file_path;
  bool is_created = false;

public:
  TempFile(std::string_view filename) {
    fs::path temp_dir = fs::temp_directory_path();
    file_path = temp_dir / filename;
    std::ofstream file(file_path);
    if (!file.is_open()) {
      throw std::runtime_error("Failed to create temporary file: " + file_path.string());
    }
    file.close();
    is_created = true;
  }

  ~TempFile() {
    if (is_created && fs::exists(file_path)) {
      try {
        fs::remove(file_path);
      } catch (...) {
      }
    }
  }

  auto path() const noexcept -> const fs::path& {
    return file_path;
  }

  auto string() const -> std::string {
    return file_path.string();
  }

  auto exists() const -> bool {
    return fs::exists(file_path);
  }

  auto getOutputStream(std::ios_base::openmode mode = std::ios_base::out) const -> std::ofstream {
    return std::ofstream(file_path, mode);
  }

  auto getInputStream(std::ios_base::openmode mode = std::ios_base::in) const -> std::ifstream {
    return std::ifstream(file_path, mode);
  }
};

}
