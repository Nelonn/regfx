#pragma once

#include <string>
#include <span>
#include <cstdint>
#include <vector>
#include <optional>

namespace exec {

enum StreamType : uint8_t {
  ST_STDOUT = 0,
  ST_STDERR = 1,
};

struct OutputEntry {
  StreamType type;
  std::string content;
};

struct ExecResult {
  std::vector<OutputEntry> output;
  int exit_code;
  std::optional<int> signal_number; // Present if terminated by signal
};

auto exec(const std::string& cmd, std::span<const std::string> args) -> ExecResult;

} // namespace exec
