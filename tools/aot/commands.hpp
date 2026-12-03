#pragma once

namespace reemotion::cli {
// Select one command per process; reusable workflows live in driver libraries.
int ir_main(int argc, char **argv);
int lower_main(int argc, char **argv);
int link_main(int argc, char **argv);
} // namespace reemotion::cli
