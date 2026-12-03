#include "commands.hpp"
#include <iostream>
#include <string_view>

namespace {
using Command = int (*)(int, char **);
Command command(std::string_view name) {
  if (name == "ir")
    return reemotion::cli::ir_main;
  if (name == "lower")
    return reemotion::cli::lower_main;
  if (name == "link")
    return reemotion::cli::link_main;
  return nullptr;
}
void usage(std::ostream &out) {
  out << "Usage: reemotion-aot <ir|lower|link> [arguments]\n"
         "  ir     Lift or inspect a standalone PS2 IR module\n"
         "  lower  Translate PS2 IR to LLVM IR or a host object\n"
         "  link   Package one host object in a ReEmotion ELF\n"
         "Aliases: reemotion-ir, reemotion-lower, reemotion-link\n";
}
} // namespace
int main(int argc, char **argv) {
  // Resolve command names from argv[0], never the symlink's destination.
  const std::string_view path(argv[0]);
  const auto separator = path.find_last_of("/\\");
  const auto name = separator == path.npos ? path : path.substr(separator + 1);
  if (name.starts_with("reemotion-"))
    if (auto selected =
            command(name.substr(std::string_view("reemotion-").size())))
      return selected(argc, argv);
  if (argc == 2 && (std::string_view(argv[1]) == "--help" ||
                    std::string_view(argv[1]) == "-h")) {
    usage(std::cout);
    return 0;
  }
  if (argc >= 2)
    if (auto selected = command(argv[1])) {
      // Keep argc/argv and their null sentinel intact for per-command parsers.
      return selected(argc - 1, argv + 1);
    }
  if (argc >= 2)
    std::cerr << "Unknown AOT command: " << argv[1] << '\n';
  usage(std::cerr);
  return 2;
}
