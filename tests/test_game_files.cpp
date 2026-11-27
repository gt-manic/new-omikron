#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include "core/game_files.h"

namespace fs = std::filesystem;

TEST_CASE("GameFiles: paths accept / or \\ and ignore case") {
  const fs::path root = fs::temp_directory_path() / "new-omikron-test-game-files";
  fs::remove_all(root);
  fs::create_directories(root / "Meshes" / "Decors");
  {
    std::ofstream(root / "Meshes" / "Decors" / "Room.3dt", std::ios::binary) << "abc";
  }

  const omikron::GameFiles files(root);

  const auto a = files.read("MESHES/DECORS/ROOM.3DT");
  REQUIRE(a.ok());
  CHECK(a.value() == std::vector<uint8_t>{'a', 'b', 'c'});

  const auto b = files.read("meshes\\decors\\room.3dt");
  CHECK(b.ok());

  const auto names = files.list("meshes/decors");
  REQUIRE(names.ok());
  CHECK(names.value() == std::vector<std::string>{"Room.3dt"});

  CHECK_FALSE(files.read("MESHES/DECORS/ABSENT.3DT").ok());
  CHECK_FALSE(files.read("../escape").ok());

  fs::remove_all(root);
}
