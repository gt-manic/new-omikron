#include <doctest/doctest.h>

#include <map>
#include <string>

#include "game/async_files.h"

using namespace omikron::game;

namespace {

struct Rig {
  AsyncFiles async;
  std::map<std::string, uint32_t> sizes;
  int done = 0, cancelled = 0;
  Rig() {
    async.fileSize = [this](const std::string& path) {
      const auto it = sizes.find(path);
      return it == sizes.end() ? 0u : it->second;
    };
  }
  // `Load3DSceneFile` outside mode 0: queue the file with a callback that resets the queue (`Load3DSceneWithTextures`), then mode 0.
  bool queue(const std::string& path) {
    const bool ok = async.queueFile(path, [this] {
      async.reset();
      ++done;
    }, [this] { ++cancelled; });
    if (ok) async.setChunkSize(0);
    return ok;
  }
  // Frames until the read ends (`Async_LoadDuringFrame` once per frame, then `IsAsyncFileLoadComplete`).
  int framesUntilComplete(int limit = 1000) {
    int frames = 0;
    while (!async.complete() && frames < limit) {
      async.loadDuringFrame();
      ++frames;
    }
    return frames;
  }
};

}  // namespace

TEST_CASE("Async files: a request lasts ceil(size / chunk) frames, at least one") {
  for (const auto& [size, frames] : std::vector<std::pair<uint32_t, int>>{{1, 1}, {0x20000, 1}, {0x20001, 2}, {0x40000, 2}, {2103652, 17}, {2099056, 17}, {200000, 2}}) {
    Rig r;
    r.sizes["MESHES\\DECORS\\X.3DO"] = size;
    r.async.setChunkSize(1);
    REQUIRE(r.queue("MESHES\\DECORS\\X.3DO"));
    CHECK(r.async.mode() == 0);  // queuing reset the mode to 0: the rest is read at once
    CHECK_FALSE(r.async.complete());
    CHECK(r.async.framesLeft() == frames);
    CHECK_MESSAGE(r.framesUntilComplete() == frames, "size " << size);
    CHECK(r.done == 1);
    CHECK(r.cancelled == 0);
    CHECK(r.async.fileType() == AsyncFiles::kTypeNone);  // `ResetAsyncFileSystem` from the callback
  }
}

TEST_CASE("Async files: mode 2 reads 64 KB chunks and the type follows the extension") {
  Rig r;
  r.sizes["TRACKS\\21.ADP"] = 4059666;
  r.async.setChunkSize(2);
  bool started = false;
  REQUIRE(r.async.queueFile("TRACKS\\21.ADP", [&] {
    r.async.reset();
    started = true;
  }));
  CHECK(r.async.fileType() == AsyncFiles::kTypeAdp);
  r.async.setChunkSize(0);
  CHECK(r.framesUntilComplete() == 62);
  CHECK(started);
}

TEST_CASE("Async files: mode 0 reads everything at once and the chunk size stays that of the last non-zero mode") {
  Rig r;
  r.sizes["A.3DO"] = 0x80000;
  REQUIRE(r.queue("A.3DO"));
  CHECK(r.done == 1);
  CHECK(r.async.complete());
  r.async.setChunkSize(2);
  r.async.setChunkSize(0);
  r.async.setChunkSize(7);  // an unknown mode keeps the 64 KB chunk
  REQUIRE(r.queue("A.3DO"));
  CHECK(r.async.framesLeft() == 8);
}

TEST_CASE("Async files: queuing again cancels the current read without its callback") {
  Rig r;
  r.sizes["MESHES\\DECORS\\ANEKBAH.3DO"] = 2099056;
  r.sizes["TRACKS\\5.ADP"] = 0x30000;
  r.async.setChunkSize(1);
  REQUIRE(r.queue("MESHES\\DECORS\\ANEKBAH.3DO"));
  for (int i = 0; i < 5; ++i) r.async.loadDuringFrame();
  r.async.setChunkSize(2);
  int music = 0;
  REQUIRE(r.async.queueFile("TRACKS\\5.ADP", [&] {
    r.async.reset();
    ++music;
  }));
  CHECK(r.cancelled == 1);  // the decor is never parsed
  CHECK(r.done == 0);
  r.async.setChunkSize(0);
  CHECK(r.framesUntilComplete() == 3);  // the decor wait becomes the music wait
  CHECK(music == 1);
  CHECK(r.done == 0);
}

TEST_CASE("Async files: a missing file queues nothing and a reset cancels") {
  Rig r;
  r.async.setChunkSize(1);
  CHECK_FALSE(r.queue("MESHES\\DECORS\\ABSENT.3DO"));
  CHECK(r.async.mode() == 1);  // `Load3DSceneFile` returns null before `SetAsyncLoadChunkSize(0)`
  CHECK(r.async.complete());
  r.sizes["B.3DO"] = 0x50000;
  REQUIRE(r.queue("B.3DO"));
  r.async.loadDuringFrame();
  r.async.reset();
  CHECK(r.cancelled == 1);
  CHECK(r.async.complete());
  r.async.loadDuringFrame();  // nothing left to read
  CHECK(r.done == 0);
}
