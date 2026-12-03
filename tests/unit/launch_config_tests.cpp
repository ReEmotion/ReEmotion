#include "reemotion/runtime/launch_config.hpp"
#include <cstdlib>
#include <doctest/doctest.h>
#include <fstream>

using namespace reemotion::runtime;
namespace {
struct Directory {
  std::filesystem::path path;
  Directory() {
    char name[] = "launch-config-XXXXXX";
    if (const auto *created = ::mkdtemp(name))
      path = created;
  }
  ~Directory() {
    std::error_code ec;
    if (!path.empty())
      std::filesystem::remove_all(path, ec);
  }
};
} // namespace

TEST_CASE("EE capture uses the host package directory without creating it at "
          "configuration") {
  Directory temporary;
  REQUIRE_FALSE(temporary.path.empty());
  SerialOptions options;
  auto config = LaunchConfig::create(temporary.path / "game.host.elf", options,
                                     temporary.path / "data");
  REQUIRE(config);
  CHECK(config->runtime_directory() ==
        std::filesystem::canonical(temporary.path));
  CHECK(config->execution().code_capture.directory ==
        std::filesystem::canonical(temporary.path) / "ee");
  CHECK_FALSE(
      std::filesystem::exists(config->execution().code_capture.directory));
}

TEST_CASE(
    "Launch config resolves read-only ISO media without creating storage") {
  Directory temporary;
  SerialOptions options;
  options.iso_path = temporary.path / "disc.iso";
  CHECK_FALSE(LaunchConfig::create("package.elf", options, temporary.path));
  options.iop_services = true;
  auto config = LaunchConfig::create("package.elf", options, temporary.path);
  REQUIRE(config);
  CHECK(config->execution().iso_path.is_absolute());
  CHECK_FALSE(std::filesystem::exists(options.iso_path));
}

TEST_CASE("Launch config owns settings without creating persistent storage") {
  Directory temporary;
  REQUIRE_FALSE(temporary.path.empty());
  SerialOptions options;
  options.engine = SerialEngine::interpreter;
  options.arguments = {"game", "two words", ""};
  const auto root = temporary.path / "persistent data";
  auto config = LaunchConfig::create("package.elf", options, root);
  REQUIRE(config);
  options.engine = SerialEngine::automatic;
  options.arguments.clear();
  CHECK(config->execution().engine == SerialEngine::interpreter);
  REQUIRE(config->execution().arguments.size() == 3);
  CHECK(config->execution().arguments[1] == "two words");
  CHECK(config->package_path().is_absolute());
  CHECK(config->data_directory().is_absolute());
  CHECK_FALSE(std::filesystem::exists(root));
  CHECK(config->nvram_directory() == config->data_directory());
  CHECK(config->memory_cards_directory() == config->data_directory());
  // Configuration leaves existing files in the shared directory untouched.
  const auto sentinel = temporary.path / "console.nvm";
  {
    std::ofstream stream(sentinel);
    stream << "retained";
  }
  auto again = LaunchConfig::create("package.elf", {}, temporary.path);
  REQUIRE(again);
  CHECK(again->nvram_directory() == std::filesystem::canonical(temporary.path));
  CHECK(again->nvram_directory() == again->memory_cards_directory());
  CHECK_FALSE(std::filesystem::exists(root));
  std::ifstream stream(sentinel);
  std::string content;
  stream >> content;
  CHECK(content == "retained");
}

TEST_CASE("Launch config rejects invalid settings and storage failures") {
  Directory temporary;
  REQUIRE_FALSE(temporary.path.empty());
  const auto root = temporary.path / "storage";
  CHECK_FALSE(LaunchConfig::create("", {}, root));
  CHECK_FALSE(LaunchConfig::create("package.elf", {}, ""));
  CHECK_FALSE(LaunchConfig::create("package.elf", {}, std::string("a\0b", 3)));
  SerialOptions bad;
  bad.arguments = {std::string("a\0b", 3)};
  CHECK_FALSE(LaunchConfig::create("package.elf", bad, root));
  CHECK_FALSE(std::filesystem::exists(root));
  {
    std::ofstream stream(root);
    stream << "file";
  }
  auto config = LaunchConfig::create("package.elf", {}, root);
  REQUIRE_FALSE(config);
  CHECK(bool(config.error().code));
}

TEST_CASE("Launch config owns optional host window settings") {
  Directory temporary;
  REQUIRE_FALSE(temporary.path.empty());
  reemotion::host::WindowOptions window;
  window.enabled = true;
  window.title = "Window shell";
  const auto root = temporary.path / "missing storage";
  auto config = LaunchConfig::create("", {}, root, window);
  REQUIRE(config);
  window.title.clear();
  CHECK(config->window().enabled);
  CHECK(config->window().title == "Window shell");
  CHECK(config->package_path().empty());
  CHECK_FALSE(std::filesystem::exists(root));
  window = config->window();
  window.width = 0;
  CHECK_FALSE(LaunchConfig::create("", {}, root, window));
}
