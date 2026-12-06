#pragma once

// A tiny in-process sampling profiler for the benchmarks (Windows only): a helper thread
// suspends every other thread of the process a few thousand times per second, records its
// instruction pointer and resolves the addresses with dbghelp at the end. Needs debug info
// (build with -DCMAKE_BUILD_TYPE=RelWithDebInfo) to print function names and lines.
//
//   StackSampler s;  s.start();  ...work...  s.stop();  s.report(40);
//
// start(true) also keeps the whole call stack of every sample of the calling thread, for
// reportInclusive() (time spent under a function) and reportCallers() (who calls one).
// setPaused() leaves out what runs between the parts being measured.

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

class StackSampler {
public:
  void start(bool with_stacks = false) {
    main_thread_ = GetCurrentThreadId();
    with_stacks_ = with_stacks;
    running_ = true;
    thread_ = std::thread([this] { run(); });
  }

  /// While paused, no thread is sampled.
  void setPaused(bool paused) { paused_ = paused; }

  void stop() {
    running_ = false;
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  /// Prints the hottest functions and source lines, for the calling thread and for the rest.
  void report(size_t top) {
    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
    for (int which = 0; which < 3; which++) {
      const std::vector<DWORD64>& samples = which == 0 ? main_samples_ : (which == 1 ? other_samples_ : main_callers_);
      if (samples.empty()) continue;
      std::unordered_map<DWORD64, size_t> by_address;
      for (DWORD64 a : samples) {
        by_address[a]++;
      }
      std::map<std::string, size_t> by_function, by_line;
      for (const auto& [address, count] : by_address) {
        char buffer[sizeof(SYMBOL_INFO) + 512];
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        DWORD64 displacement = 0;
        std::string function = "?";
        if (SymFromAddr(process, address, &displacement, symbol)) {
          function = symbol->Name;
        }
        by_function[function] += count;
        IMAGEHLP_LINE64 line = {};
        line.SizeOfStruct = sizeof(line);
        DWORD line_displacement = 0;
        if (SymGetLineFromAddr64(process, address, &line_displacement, &line)) {
          std::string file = line.FileName;
          const size_t slash = file.find_last_of("\\/");
          if (slash != std::string::npos) {
            file = file.substr(slash + 1);
          }
          by_line[file + ":" + std::to_string(line.LineNumber) + "  (" + function.substr(0, 60) + ")"] += count;
        }
      }
      const double total = static_cast<double>(samples.size());
      std::printf("--- %s: %zu samples ---\n", which == 0 ? "calling thread" : (which == 1 ? "other threads" : "calling thread, by the nearest frame of this executable"),
                  samples.size());
      for (const auto* table : {&by_function, &by_line}) {
        std::vector<std::pair<size_t, std::string>> sorted;
        for (const auto& [name, count] : *table) {
          sorted.emplace_back(count, name);
        }
        std::sort(sorted.rbegin(), sorted.rend());
        std::printf(table == &by_function ? "functions:\n" : "lines:\n");
        for (size_t i = 0; i < std::min(top, sorted.size()); i++) {
          std::printf("  %5.1f%%  %s\n", 100.0 * static_cast<double>(sorted[i].first) / total, sorted[i].second.substr(0, 150).c_str());
        }
      }
    }
  }

  /// The functions the calling thread's samples were taken under, by their share of the
  /// samples (start(true) only).
  void reportInclusive(size_t top) {
    const std::vector<std::vector<std::string>> stacks = namedStacks();
    std::map<std::string, size_t> counts;
    for (const std::vector<std::string>& stack : stacks) {
      std::vector<const std::string*> seen;
      for (const std::string& function : stack) {
        if (std::none_of(seen.begin(), seen.end(), [&](const std::string* s) { return *s == function; })) {
          seen.push_back(&function);
          counts[function]++;
        }
      }
    }
    printTable("calling thread, inclusive", counts, stacks.size(), top);
  }

  /// Who calls the functions whose name contains `name`: the caller of the outermost such frame
  /// and the caller of that, by their share of all the calling thread's samples (start(true)).
  void reportCallers(std::string_view name, size_t top) {
    const std::vector<std::vector<std::string>> stacks = namedStacks();
    std::map<std::string, size_t> counts;
    for (const std::vector<std::string>& stack : stacks) {
      size_t outer = stack.size();
      for (size_t i = 0; i < stack.size(); i++) {
        if (stack[i].find(name) != std::string::npos) outer = i;
      }
      if (outer + 1 >= stack.size()) continue;
      std::string key = stack[outer + 1].substr(0, 90);
      if (outer + 2 < stack.size()) {
        key += "  <  " + stack[outer + 2].substr(0, 60);
      }
      counts[key]++;
    }
    printTable(("callers of *" + std::string(name) + "*").c_str(), counts, stacks.size(), top);
  }

private:
  static constexpr size_t MAX_FRAMES = 64;

  static auto functionName(DWORD64 address) -> std::string {
    char buffer[sizeof(SYMBOL_INFO) + 512];
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 511;
    DWORD64 displacement = 0;
    return SymFromAddr(GetCurrentProcess(), address, &displacement, symbol) ? std::string(symbol->Name) : "?";
  }

  /// The kept stacks, innermost frame first, as function names.
  auto namedStacks() -> std::vector<std::vector<std::string>> {
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    std::unordered_map<DWORD64, std::string> names;
    std::vector<std::vector<std::string>> stacks;
    std::vector<std::string> stack;
    for (DWORD64 address : main_stacks_) {
      if (address == 0) {
        stacks.push_back(std::move(stack));
        stack.clear();
        continue;
      }
      auto it = names.find(address);
      if (it == names.end()) {
        it = names.emplace(address, functionName(address)).first;
      }
      stack.push_back(it->second);
    }
    return stacks;
  }

  static void printTable(const char* title, const std::map<std::string, size_t>& counts, size_t samples, size_t top) {
    std::vector<std::pair<size_t, std::string>> sorted;
    for (const auto& [name, count] : counts) {
      sorted.emplace_back(count, name);
    }
    std::sort(sorted.rbegin(), sorted.rend());
    const double total = static_cast<double>(std::max<size_t>(samples, 1));
    std::printf("--- %s: %zu samples ---\n", title, samples);
    for (size_t i = 0; i < std::min(top, sorted.size()); i++) {
      std::printf("  %5.1f%%  %s\n", 100.0 * static_cast<double>(sorted[i].first) / total, sorted[i].second.substr(0, 150).c_str());
    }
  }

  void run() {
    // The executable's own code: a sample taken somewhere else (the driver, the runtime, the
    // kernel) is also charged to the nearest return address on the stack that points in here.
    const auto* image = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos->e_lfanew);
    const DWORD64 image_begin = reinterpret_cast<DWORD64>(image);
    const DWORD64 code_begin = image_begin + nt->OptionalHeader.BaseOfCode;
    const DWORD64 code_end = code_begin + nt->OptionalHeader.SizeOfCode;
    main_samples_.reserve(1 << 22);
    main_callers_.reserve(1 << 22);
    other_samples_.reserve(1 << 24);
    if (with_stacks_) {
      main_stacks_.reserve(1 << 23);
    }
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    std::vector<std::pair<HANDLE, bool>> threads; // handle, is the profiled (calling) thread
    unsigned round = 0;
    while (running_) {
      if (paused_) {
        std::this_thread::yield();
        continue;
      }
      // Listing the threads is slow: do it now and then, sample in between.
      if (round++ % 2000 == 0) {
        for (auto& [handle, is_main] : threads) {
          CloseHandle(handle);
        }
        threads.clear();
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 entry = {};
        entry.dwSize = sizeof(entry);
        if (Thread32First(snapshot, &entry)) {
          do {
            if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self) continue;
            const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
            if (thread) {
              threads.emplace_back(thread, entry.th32ThreadID == main_thread_);
            }
          } while (Thread32Next(snapshot, &entry));
        }
        CloseHandle(snapshot);
      }
      for (auto& [thread, is_main] : threads) {
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) continue;
        CONTEXT context = {};
        context.ContextFlags = CONTEXT_FULL;
        const bool ok = GetThreadContext(thread, &context) != 0;
        const DWORD64 rip = context.Rip;
        DWORD64 caller = 0;
        DWORD64 frames[MAX_FRAMES];
        size_t frame_count = 0;
        if (ok && is_main) {
          // Unwind to the first frame in this executable, or as far as a kept stack goes.
          for (int depth = 0; depth < 96; depth++) {
            if (context.Rip == 0) break;
            if (with_stacks_ && frame_count < MAX_FRAMES) {
              frames[frame_count++] = context.Rip;
            }
            if (!caller && context.Rip >= code_begin && context.Rip < code_end) {
              caller = context.Rip;
            }
            if (caller && (!with_stacks_ || frame_count == MAX_FRAMES)) break;
            DWORD64 base = 0;
            const PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
            if (!function) {
              // A leaf: the return address is on top of the stack.
              context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
              context.Rsp += 8;
            } else {
              void* handler_data = nullptr;
              DWORD64 establisher = 0;
              RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler_data, &establisher, nullptr);
            }
          }
        }
        ResumeThread(thread);
        // Nothing here may allocate while the thread is suspended (it may hold the heap lock):
        // the vectors are reserved up front.
        if (ok) {
          (is_main ? main_samples_ : other_samples_).push_back(rip);
        }
        if (caller) {
          main_callers_.push_back(caller);
        }
        // A stack goes in whole or not at all, and only into the room reserved for it.
        if (frame_count > 0 && main_stacks_.size() + frame_count + 1 <= main_stacks_.capacity()) {
          main_stacks_.insert(main_stacks_.end(), frames, frames + frame_count);
          main_stacks_.push_back(0);
        }
      }
      // ~10 kHz per thread.
      const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(100);
      while (std::chrono::steady_clock::now() < until) {
      }
    }
    for (auto& [handle, is_main] : threads) {
      CloseHandle(handle);
    }
  }

  std::thread thread_;
  std::atomic<bool> running_ {false};
  std::atomic<bool> paused_ {false};
  bool with_stacks_ = false;
  DWORD main_thread_ = 0;
  std::vector<DWORD64> main_samples_;
  std::vector<DWORD64> other_samples_;
  std::vector<DWORD64> main_callers_;
  std::vector<DWORD64> main_stacks_; // the frames of each sample, innermost first, then a 0
};

#endif
