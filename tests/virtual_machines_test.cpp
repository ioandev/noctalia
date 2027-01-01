#include "system/virtual_machines.h"
#include "tests/test_check.h"

#include <string>
#include <vector>

int main() {
  using virtual_machines::Machine;
  const auto machines = virtual_machines::parse(
      "ubuntu\tUbuntu\nhome-server\tNo title for domain: home-server\nwin 11\t\n\nbroken line\n"
  );
  TEST_CHECK(
      machines
      == std::vector<Machine>({
          {.name = "ubuntu", .title = "Ubuntu"},
          {.name = "home-server", .title = "home-server"},
          {.name = "win 11", .title = "win 11"},
      })
  );
  TEST_CHECK(virtual_machines::parse("").empty());

  const Machine ubuntu{.name = "ubuntu", .title = "Ubuntu"};
  TEST_CHECK(virtual_machines::isWindowOf(ubuntu, "Ubuntu on QEMU/KVM User session"));
  TEST_CHECK(
      virtual_machines::isWindowOf(ubuntu, "Press Control_L+Alt_L to release pointer. Ubuntu on QEMU/KVM User session")
  );
  TEST_CHECK(!virtual_machines::isWindowOf(ubuntu, "Old Ubuntu on QEMU/KVM User session"));
  TEST_CHECK(!virtual_machines::isWindowOf(ubuntu, "Ubuntu Server on QEMU/KVM User session"));

  // A name never becomes part of the script.
  const auto command = virtual_machines::openCommand("vm-console", "a\"; rm -rf ~; \"");
  TEST_CHECK(!command.at(2).contains("rm -rf"));
  TEST_CHECK(command.back() == "a\"; rm -rf ~; \"");
  return 0;
}
