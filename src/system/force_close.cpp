#include "system/force_close.h"

#include "core/log.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <unordered_map>

namespace {
  constexpr Logger kLog("force_close");
  constexpr std::chrono::milliseconds kGrace{2000};

  std::string readProc(pid_t pid, const char* name) {
    std::ifstream file("/proc/" + std::to_string(pid) + "/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
  }

  // The parent is the second field after the name, which is in parentheses and can hold anything.
  pid_t parentOf(pid_t pid) {
    const std::string stat = readProc(pid, "stat");
    const auto end = stat.rfind(')');
    if (end == std::string::npos || end + 4 >= stat.size()) {
      return 0;
    }
    pid_t parent = 0;
    std::from_chars(stat.data() + end + 4, stat.data() + stat.size(), parent);
    return parent;
  }

  // Browser and Electron helper processes below `roots`. Anything else a program started, such as
  // what runs in a terminal, is left to end by itself.
  std::vector<pid_t> helpersOf(const std::vector<pid_t>& roots) {
    std::unordered_map<pid_t, pid_t> parents;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
      const std::string name = it->path().filename().string();
      pid_t pid = 0;
      const auto [rest, error] = std::from_chars(name.data(), name.data() + name.size(), pid);
      if (error == std::errc{} && rest == name.data() + name.size()) {
        parents.emplace(pid, parentOf(pid));
      }
    }
    std::vector<pid_t> helpers;
    for (const auto& [pid, parent] : parents) {
      pid_t ancestor = parent;
      for (int depth = 0; depth < 16 && ancestor > 1 && !std::ranges::contains(roots, ancestor); ++depth) {
        const auto next = parents.find(ancestor);
        ancestor = next != parents.end() ? next->second : 0;
      }
      if (std::ranges::contains(roots, ancestor) && readProc(pid, "cmdline").contains("--type=")) {
        helpers.push_back(pid);
      }
    }
    return helpers;
  }

  int openPid(pid_t pid) { return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)); }

  bool signalPid(int pidfd, int signal) { return ::syscall(SYS_pidfd_send_signal, pidfd, signal, nullptr, 0) == 0; }
} // namespace

ForceClose::~ForceClose() {
  for (const int pidfd : m_pidfds) {
    ::close(pidfd);
  }
}

bool ForceClose::allowed(pid_t pid) {
  if (pid <= 1 || pid == ::getpid()) {
    return false;
  }
  struct stat info{};
  if (::stat(("/proc/" + std::to_string(pid)).c_str(), &info) != 0 || info.st_uid != ::getuid()) {
    return false;
  }
  const std::string name = readProc(pid, "comm");
  return !name.empty() && !name.starts_with("xwayland") && !name.starts_with("Xwayland");
}

void ForceClose::close(const std::vector<pid_t>& pids) {
  std::vector<pid_t> roots;
  std::ranges::copy_if(pids, std::back_inserter(roots), allowed);
  for (const pid_t helper : helpersOf(roots)) {
    if (const int pidfd = openPid(helper); pidfd >= 0) {
      m_pidfds.push_back(pidfd);
    }
  }
  for (const pid_t pid : roots) {
    if (const int pidfd = openPid(pid); pidfd >= 0) {
      kLog.info("ending process {}", pid);
      (void)signalPid(pidfd, SIGTERM);
      m_pidfds.push_back(pidfd);
    }
  }
  m_timer.start(kGrace, [this] { finish(); });
}

void ForceClose::finish() {
  for (const int pidfd : m_pidfds) {
    (void)signalPid(pidfd, SIGKILL); // fails for those that are gone, which is fine
    ::close(pidfd);
  }
  m_pidfds.clear();
}
