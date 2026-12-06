#include "exec.hpp"

#include <stdexcept>
#include <iostream>

#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <poll.h>
#include <cerrno>
#elif defined(_WIN32)
#include <Windows.h>
#include <vector>
#include <string>
#endif

namespace exec {

auto exec(const std::string& cmd, std::span<const std::string> args) -> ExecResult {
#if defined(__linux__) || defined(__APPLE__)
  int stdout_pipe[2];
  int stderr_pipe[2];

  if (pipe(stdout_pipe) == -1 || pipe(stderr_pipe) == -1) {
    throw std::runtime_error("Failed to create pipes");
  }

  pid_t pid = fork();
  if (pid == -1) {
    close(stdout_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);
    throw std::runtime_error("Failed to fork");
  }

  if (pid == 0) { // Child process
    close(stdout_pipe[0]);
    close(stderr_pipe[0]);

    dup2(stdout_pipe[1], STDOUT_FILENO);
    dup2(stderr_pipe[1], STDERR_FILENO);

    close(stdout_pipe[1]);
    close(stderr_pipe[1]);

    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(cmd.c_str()));
    for (const auto& arg : args) {
      argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    execvp(argv[0], argv.data());

    std::cerr << "Failed to execute command: " << cmd << std::endl;
    exit(EXIT_FAILURE);
  } else { // Parent process
    close(stdout_pipe[1]);
    close(stderr_pipe[1]);

    std::vector<OutputEntry> result;

    struct pollfd fds[2];
    fds[0].fd = stdout_pipe[0];
    fds[0].events = POLLIN;
    fds[1].fd = stderr_pipe[0];
    fds[1].events = POLLIN;

    char buffer[4096];
    bool stdout_open = true;
    bool stderr_open = true;

    while (stdout_open || stderr_open) {
      int poll_result = poll(fds, 2, -1);

      if (poll_result == -1) {
        if (errno == EINTR) continue; // Interrupted by signal, retry
        break; // Real error
      }

      // Check stdout
      if (stdout_open && (fds[0].revents & (POLLIN | POLLHUP))) {
        if (fds[0].revents & POLLIN) {
          ssize_t bytes_read = read(stdout_pipe[0], buffer, sizeof(buffer) - 1);
          if (bytes_read > 0) {
            buffer[bytes_read] = '\0';
            result.emplace_back(OutputEntry{
              .type = ST_STDOUT,
              .content = {buffer, static_cast<size_t>(bytes_read)},
            });
          } else if (bytes_read == 0 || (bytes_read == -1 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            // EOF or real error
            stdout_open = false;
          }
        } else if (fds[0].revents & POLLHUP) {
          // Pipe closed
          stdout_open = false;
        }
      }

      // Check stderr
      if (stderr_open && (fds[1].revents & (POLLIN | POLLHUP))) {
        if (fds[1].revents & POLLIN) {
          ssize_t bytes_read = read(stderr_pipe[0], buffer, sizeof(buffer) - 1);
          if (bytes_read > 0) {
            buffer[bytes_read] = '\0';
            result.emplace_back(OutputEntry{
              .type = ST_STDERR,
              .content = {buffer, static_cast<size_t>(bytes_read)},
            });
          } else if (bytes_read == 0 || (bytes_read == -1 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            // EOF or real error
            stderr_open = false;
          }
        } else if (fds[1].revents & POLLHUP) {
          // Pipe closed
          stderr_open = false;
        }
      }

      // Update poll descriptors for next iteration
      if (!stdout_open) {
        fds[0].fd = -1;
        fds[0].events = 0;
      }
      if (!stderr_open) {
        fds[1].fd = -1;
        fds[1].events = 0;
      }

      // Clear revents for next poll
      fds[0].revents = 0;
      fds[1].revents = 0;
    }

    close(stdout_pipe[0]);
    close(stderr_pipe[0]);

    int status;
    waitpid(pid, &status, 0);

    // Process exit status
    ExecResult exec_result;
    exec_result.output = std::move(result);

    if (WIFEXITED(status)) {
      // Process exited normally
      exec_result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
      // Process was terminated by signal
      exec_result.exit_code = -1; // or 128 + signal number by convention
      exec_result.signal_number = WTERMSIG(status);
    } else {
      // Should not happen with waitpid, but just in case
      exec_result.exit_code = -1;
    }

    return exec_result;
  }
#elif defined(_WIN32)
  SECURITY_ATTRIBUTES sa;
  sa.nLength = sizeof(SECURITY_ATTRIBUTES);
  sa.bInheritHandle = TRUE;
  sa.lpSecurityDescriptor = nullptr;

  HANDLE stdout_read = nullptr;
  HANDLE stdout_write = nullptr;
  HANDLE stderr_read = nullptr;
  HANDLE stderr_write = nullptr;

  if (!CreatePipe(&stdout_read, &stdout_write, &sa, 0)) {
    throw std::runtime_error("Failed to create stdout pipe");
  }
  if (!SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0)) {
    CloseHandle(stdout_read);
    CloseHandle(stdout_write);
    throw std::runtime_error("Failed to set stdout handle information");
  }

  if (!CreatePipe(&stderr_read, &stderr_write, &sa, 0)) {
    CloseHandle(stdout_read);
    CloseHandle(stdout_write);
    throw std::runtime_error("Failed to create stderr pipe");
  }
  if (!SetHandleInformation(stderr_read, HANDLE_FLAG_INHERIT, 0)) {
    CloseHandle(stdout_read);
    CloseHandle(stdout_write);
    CloseHandle(stderr_read);
    CloseHandle(stderr_write);
    throw std::runtime_error("Failed to set stderr handle information");
  }

  PROCESS_INFORMATION pi;
  STARTUPINFOA si;
  ZeroMemory(&pi, sizeof(PROCESS_INFORMATION));
  ZeroMemory(&si, sizeof(STARTUPINFOA));
  si.cb = sizeof(STARTUPINFOA);
  si.hStdOutput = stdout_write;
  si.hStdError = stderr_write;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.dwFlags |= STARTF_USESTDHANDLES;

  // Build command line
  std::string cmdline = cmd;
  for (const auto& arg : args) {
    cmdline += " ";
    // Quote argument if it contains spaces
    if (arg.find(' ') != std::string::npos) {
      cmdline += "\"" + arg + "\"";
    } else {
      cmdline += arg;
    }
  }

  if (!CreateProcessA(
        NULL,
        const_cast<char*>(cmdline.c_str()),
        NULL,
        NULL,
        TRUE,
        0,
        NULL,
        NULL,
        &si,
        &pi)) {
    CloseHandle(stdout_read);
    CloseHandle(stdout_write);
    CloseHandle(stderr_read);
    CloseHandle(stderr_write);
    throw std::runtime_error("Failed to create process");
  }

  CloseHandle(stdout_write);
  CloseHandle(stderr_write);

  std::vector<OutputEntry> result;
  char buffer[4096];
  DWORD bytes_read;
  bool stdout_open = true;
  bool stderr_open = true;

  while (stdout_open || stderr_open) {
    // Try to read from stdout
    if (stdout_open) {
      DWORD available = 0;
      if (PeekNamedPipe(stdout_read, NULL, 0, NULL, &available, NULL) && available > 0) {
        if (ReadFile(stdout_read, buffer, sizeof(buffer) - 1, &bytes_read, NULL) && bytes_read > 0) {
          buffer[bytes_read] = '\0';
          result.emplace_back(OutputEntry{
            .type = ST_STDOUT,
            .content = {buffer, static_cast<size_t>(bytes_read)},
          });
        } else {
          stdout_open = false;
        }
      }
    }

    // Try to read from stderr
    if (stderr_open) {
      DWORD available = 0;
      if (PeekNamedPipe(stderr_read, NULL, 0, NULL, &available, NULL) && available > 0) {
        if (ReadFile(stderr_read, buffer, sizeof(buffer) - 1, &bytes_read, NULL) && bytes_read > 0) {
          buffer[bytes_read] = '\0';
          result.emplace_back(OutputEntry{
            .type = ST_STDERR,
            .content = {buffer, static_cast<size_t>(bytes_read)},
          });
        } else {
          stderr_open = false;
        }
      }
    }

    // Check if process has exited
    DWORD exit_code;
    if (GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code != STILL_ACTIVE) {
      // Process finished, do final reads
      while (PeekNamedPipe(stdout_read, NULL, 0, NULL, &bytes_read, NULL) && bytes_read > 0) {
        if (ReadFile(stdout_read, buffer, sizeof(buffer) - 1, &bytes_read, NULL) && bytes_read > 0) {
          buffer[bytes_read] = '\0';
          result.emplace_back(OutputEntry{
            .type = ST_STDOUT,
            .content = {buffer, static_cast<size_t>(bytes_read)},
          });
        } else {
          break;
        }
      }
      while (PeekNamedPipe(stderr_read, NULL, 0, NULL, &bytes_read, NULL) && bytes_read > 0) {
        if (ReadFile(stderr_read, buffer, sizeof(buffer) - 1, &bytes_read, NULL) && bytes_read > 0) {
          buffer[bytes_read] = '\0';
          result.emplace_back(OutputEntry{
            .type = ST_STDERR,
            .content = {buffer, static_cast<size_t>(bytes_read)},
          });
        } else {
          break;
        }
      }
      break;
    }

    Sleep(10); // Small delay to avoid busy-waiting
  }

  WaitForSingleObject(pi.hProcess, INFINITE);

  DWORD exit_code;
  GetExitCodeProcess(pi.hProcess, &exit_code);

  CloseHandle(stdout_read);
  CloseHandle(stderr_read);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);

  ExecResult exec_result;
  exec_result.output = std::move(result);
  exec_result.exit_code = static_cast<int>(exit_code);

  return exec_result;
#else
  return ExecResult{{}, -1, {}};
#endif
}

}
