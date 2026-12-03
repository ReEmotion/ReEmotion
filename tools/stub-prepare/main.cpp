#include "reemotion/aot/stub_prepare.hpp"
#include <iostream>

int main(int argc, char **argv) {
  if (argc != 3) {
    std::cerr << "Usage: reemotion-stub-prepare <seed.bc> <template.bc>\n";
    return 2;
  }
  auto result = reemotion::aot::prepare_stub_template(argv[1], argv[2]);
  if (!result) {
    std::cerr << result.error().message << '\n';
    return 1;
  }
  return 0;
}
