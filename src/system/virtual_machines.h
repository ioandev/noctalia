#pragma once

#include <string>
#include <string_view>
#include <vector>

// The virtual machines of libvirt's user session, as virsh tells them.
namespace virtual_machines {

  struct Machine {
    std::string name;  // what libvirt calls it
    std::string title; // what its window calls it; the name when it has no title of its own
    bool operator==(const Machine&) const = default;
  };

  // Prints them, in the form parse() reads.
  [[nodiscard]] std::vector<std::string> listCommand();
  [[nodiscard]] std::vector<Machine> parse(std::string_view output);

  // Starts a machine when it is off, then hands it to `opener`, a program that shows its window.
  [[nodiscard]] std::vector<std::string> openCommand(const std::string& opener, const std::string& name);

  // The title virt-manager gives the window of a machine, and whether a title is that.
  [[nodiscard]] std::string windowTitle(const Machine& machine);
  [[nodiscard]] bool isWindowOf(const Machine& machine, std::string_view title);

} // namespace virtual_machines
