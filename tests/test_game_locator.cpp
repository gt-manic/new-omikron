#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include "core/game_locator.h"
#include "game/engine_settings.h"

namespace fs = std::filesystem;

namespace {

void writeFile(const fs::path& path, const char* text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

// A minimal install: the two files `isGameInstall` requires, in mixed case like an install copied from Windows.
void makeInstall(const fs::path& dir) {
  writeFile(dir / "Iam" / "Start", "");
  writeFile(dir / "Iam" / "GLOBAL", "");
}

}  // namespace

TEST_CASE("Game locator: libraries from libraryfolders.vdf, new and old format") {
  const char* current = R"("libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
		"label"		""
		"apps"
		{
			"228980"		"0"
		}
	}
	"1"
	{
		"path"		"D:\\SteamLibrary"
	}
})";
  CHECK(omikron::parseSteamLibraryFolders(current) == std::vector<fs::path>{"C:\\Program Files (x86)\\Steam", "D:\\SteamLibrary"});
  const char* old = "\"LibraryFolders\"\n{\n\t\"TimeNextStatsReport\"\t\t\"1600000000\"\n\t\"1\"\t\t\"/home/joueur/Jeux/Steam\" // commentaire\n}\n";
  CHECK(omikron::parseSteamLibraryFolders(old) == std::vector<fs::path>{"/home/joueur/Jeux/Steam"});
  CHECK(omikron::parseSteamLibraryFolders("").empty());
}

TEST_CASE("Game locator: name and folder of an appmanifest") {
  const auto manifest = omikron::parseSteamAppManifest("\"AppState\"\n{\n\t\"appid\"\t\t\"1\"\n\t\"name\"\t\t\"Omikron: The Nomad Soul\"\n\t\"installdir\"\t\t\"Omikron The Nomad Soul\"\n"
                                                       "\t\"UserConfig\"\n\t{\n\t\t\"name\"\t\t\"autre\"\n\t}\n}\n");
  REQUIRE(manifest);
  CHECK(manifest->name == "Omikron: The Nomad Soul");
  CHECK(manifest->installDir == "Omikron The Nomad Soul");
  CHECK_FALSE(omikron::parseSteamAppManifest("\"AppState\" { \"name\" \"sans dossier\" }"));
}

TEST_CASE("Game locator: an install in the chosen folder or one of its subfolders") {
  const fs::path root = fs::temp_directory_path() / "new-omikron-test-game-locator";
  fs::remove_all(root);
  makeInstall(root / "GOG Games" / "Omikron - The Nomad Soul");
  fs::create_directories(root / "GOG Games" / "Autre jeu");
  writeFile(root / "Incomplet" / "IAM" / "START", "");

  CHECK(omikron::isGameInstall(root / "GOG Games" / "Omikron - The Nomad Soul"));
  CHECK_FALSE(omikron::isGameInstall(root / "Incomplet"));
  CHECK_FALSE(omikron::isGameInstall(root / "absent"));
  CHECK(omikron::findGameInstallIn(root / "GOG Games") == root / "GOG Games" / "Omikron - The Nomad Soul");
  CHECK(omikron::findGameInstallIn(root / "GOG Games" / "Omikron - The Nomad Soul") == root / "GOG Games" / "Omikron - The Nomad Soul");
  CHECK_FALSE(omikron::findGameInstallIn(root));  // two levels down: not searched
  fs::remove_all(root);
}

TEST_CASE("Game locator: an install next to the executable, its AppImage or its .app bundle") {
  const fs::path root = fs::temp_directory_path() / "new-omikron-test-game-locator-exe";
  fs::remove_all(root);
  const fs::path game = root / "Omikron";
  makeInstall(game);
  const fs::path resources = game / "new-omikron.app" / "Contents" / "Resources";
  fs::create_directories(resources);
  fs::create_directories(root / "mount");

  // SDL's base path ends with a separator; the candidates are folders, without it.
  CHECK(omikron::executableGameDirCandidates(game / "", {}) == std::vector<fs::path>{game});
  CHECK(omikron::executableGameDirCandidates(resources / "", {}) == std::vector<fs::path>{resources, game});
  CHECK(omikron::executableGameDirCandidates(root / "mount" / "", game / "new-omikron.AppImage") == std::vector<fs::path>{game, root / "mount"});
  CHECK(omikron::executableGameDirCandidates({}, {}).empty());

  CHECK(omikron::gameInstallNextToExecutable(game / "", {}) == game);
  CHECK(omikron::gameInstallNextToExecutable(resources / "", {}) == game);
  CHECK(omikron::gameInstallNextToExecutable(root / "mount" / "", game / "new-omikron.AppImage") == game);
  CHECK_FALSE(omikron::gameInstallNextToExecutable(root / "mount" / "", {}));
  CHECK_FALSE(omikron::gameInstallNextToExecutable(root / "", {}));  // subfolders are not searched
  fs::remove_all(root);
}

TEST_CASE("Game locator: the libraries of a Steam install") {
  const fs::path root = fs::temp_directory_path() / "new-omikron-test-game-locator-steam";
  fs::remove_all(root);
  const fs::path steam = root / "Steam", library = root / "SteamLibrary";
  // Steam doubles the backslashes of Windows paths (`\\`: KeyValues escaping).
  const auto quoted = [](const fs::path& p) {
    std::string out;
    for (const char c : omikron::pathToUtf8(p)) out += c == '\\' ? std::string("\\\\") : std::string(1, c);
    return "\"" + out + "\"";
  };
  writeFile(steam / "steamapps" / "libraryfolders.vdf", ("\"libraryfolders\" { \"0\" { \"path\" " + quoted(steam) + " } \"1\" { \"path\" " + quoted(library) + " } }").c_str());
  writeFile(steam / "steamapps" / "appmanifest_10.acf", "\"AppState\" { \"name\" \"Autre jeu\" \"installdir\" \"Autre\" }");
  makeInstall(steam / "steamapps" / "common" / "Autre");
  writeFile(library / "steamapps" / "appmanifest_20.acf", "\"AppState\" { \"name\" \"Omikron: The Nomad Soul\" \"installdir\" \"Omikron\" }");
  makeInstall(library / "steamapps" / "common" / "Omikron");

  CHECK(omikron::steamGameInstalls(steam) == std::vector<fs::path>{library / "steamapps" / "common" / "Omikron"});
  CHECK(omikron::steamGameInstalls(root / "absent").empty());
  fs::remove_all(root);
}

TEST_CASE("Game locator: UTF-8 paths") {
  const fs::path p = omikron::pathFromUtf8("Jeux/Omikron é");
  CHECK(omikron::pathToUtf8(p) == "Jeux/Omikron é");
}

TEST_CASE("engine.ini: the remembered game folder, read to the end of the line") {
  omikron::game::EngineSettings s;
  CHECK(s.serialize().find("game_dir") == std::string::npos);  // not known yet: no line
  s.gameDir = "C:\\Jeux\\Omikron #1";
  CHECK(omikron::game::EngineSettings::parse(s.serialize()) == s);
  CHECK(omikron::game::EngineSettings::parse("game_dir =  /home/joueur/Omikron  \n# game_dir = autre\n").gameDir == "/home/joueur/Omikron");
}

TEST_CASE("engine.ini: the window state at launch (last F11 state)") {
  omikron::game::EngineSettings s;
  CHECK_FALSE(s.fullscreen);  // windowed by default
  s.fullscreen = true;
  CHECK(omikron::game::EngineSettings::parse(s.serialize()) == s);
  CHECK(omikron::game::EngineSettings::parse("fullscreen = on  # off | on\n").fullscreen);
  CHECK_FALSE(omikron::game::EngineSettings::parse("fullscreen = yes\n").fullscreen);  // invalid: the default stays
}
