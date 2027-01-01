#pragma once

#include "core/timer_manager.h"

#include <sys/types.h>
#include <vector>

// Ends programs that do not close when asked. They get a SIGTERM and two seconds to save what they
// can, then SIGKILL. Each one is held by a pidfd, so a reused pid is never hit.
class ForceClose {
public:
  ForceClose() = default;
  ~ForceClose();

  ForceClose(const ForceClose&) = delete;
  ForceClose& operator=(const ForceClose&) = delete;

  // Whether `pid` is a program of this user that stands for its own windows. An X11 bridge is not:
  // it owns the windows of every X11 program.
  [[nodiscard]] static bool allowed(pid_t pid);

  void close(const std::vector<pid_t>& pids);

private:
  void finish();

  std::vector<int> m_pidfds;
  Timer m_timer;
};
