#include "system/virtual_machines.h"

#include <algorithm>

namespace virtual_machines {

  namespace {
    constexpr std::string_view kConnection = "${VM_CONSOLE_URI:-qemu:///session}";
  } // namespace

  std::vector<std::string> listCommand() {
    return {
        "sh", "-c",
        "export LC_ALL=C; u=\""
            + std::string(kConnection)
            + "\"; "
              "virsh -q -c \"$u\" list --all --name | while IFS= read -r n; do [ -n \"$n\" ] && "
              "printf '%s\\t%s\\n' \"$n\" \"$(virsh -q -c \"$u\" desc --title \"$n\" 2>/dev/null </dev/null | head -n "
              "1)\"; done"
    };
  }

  std::vector<Machine> parse(std::string_view output) {
    std::vector<Machine> machines;
    while (!output.empty()) {
      const std::size_t end = std::min(output.find('\n'), output.size());
      const std::string_view line = output.substr(0, end);
      output.remove_prefix(std::min(end + 1, output.size()));
      const std::size_t tab = line.find('\t');
      if (tab == 0 || tab == std::string_view::npos) {
        continue;
      }
      Machine machine{.name = std::string(line.substr(0, tab)), .title = std::string(line.substr(tab + 1))};
      if (machine.title.empty() || machine.title.starts_with("No title for domain")) {
        machine.title = machine.name;
      }
      machines.push_back(std::move(machine));
    }
    std::ranges::sort(machines, {}, &Machine::title);
    return machines;
  }

  std::vector<std::string> openCommand(const std::string& opener, const std::string& name) {
    return {
        "sh", "-c",   "virsh -q -c \"" + std::string(kConnection) + R"(" start "$2" >/dev/null 2>&1; exec "$1" "$2")",
        "sh", opener, name
    };
  }

  std::string windowTitle(const Machine& machine) { return machine.title + " on QEMU/KVM"; }

  bool isWindowOf(const Machine& machine, std::string_view title) {
    // While the machine holds the pointer, the title starts with how to get it back.
    constexpr std::string_view kGrabbed = " pointer. ";
    if (const std::size_t at = title.find(kGrabbed); title.starts_with("Press ") && at != std::string_view::npos) {
      title.remove_prefix(at + kGrabbed.size());
    }
    return title.starts_with(windowTitle(machine));
  }

} // namespace virtual_machines
