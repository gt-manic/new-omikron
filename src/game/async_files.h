#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace omikron::game {

// The original's asynchronous file reads (`InitAsyncFileSystem` 0x41ebb0 to `Async_LoadDuringFrame` 0x41f320): the
// latency of area loads. One open file at a time (`g_pAsyncFile`), a queue of at most 64 requests (`g_pAsyncLoadRequests`).
// The engine loads everything at once; this only counts what the original reads per frame.
//
// Mode (`g_dwAsyncLoadDisabled`): 0 synchronous, 1 chunks of 128 KB, 2 chunks of 64 KB. Only two callers queue outside
// mode 0, each for a whole file with a completion callback: `Load3DSceneFile` (the `.3DO` decor of step 1 of
// `LoadSceneSlotAsync`, mode 1 from `SwitchAreaSlot`; `Load3DSceneWithTextures` then reads the textures in one go) and
// `LoadMusicStreamFile` (`TRACKS\<n>.ADP`, mode 2 from `SwitchSceneSlot` and opcode 0x67). Both go back to mode 0 right
// after queuing, so textures never use the queue. `Async_LoadDuringFrame`, at the end of `RenderGameFrame`, does ONE
// action per frame (take the next request and read its first chunk, read a chunk, or read the rest and call back): a
// request of S bytes lasts max(1, ceil(S / chunk)) frames. Steps 2 to 8 of `LoadSceneSlotAsync` wait on
// `IsAsyncFileLoadComplete`. Queuing again (`CleanupAsyncFile`) closes the current file without its callback: music
// started while a decor loads cancels it (the original then never parses that decor), and vice versa.
class AsyncFiles {
 public:
  using Callback = std::function<void()>;
  enum : int { kTypeNone = -1, kType3do = 0, kType3dt = 1, kTypeAdp = 2 };  // `g_nAsyncFileType` (from the extension)

  // Size of a game file (0: missing or empty, `OpenAsyncFile` then fails).
  std::function<uint32_t(const std::string& path)> fileSize;

  // `SetAsyncLoadChunkSize`: 1 -> 0x20000 chunks, 2 -> 0x10000; any other mode keeps the chunk size.
  void setChunkSize(uint32_t mode);
  // `GetAsyncLoadChunkSize` (0x41f020): returns the mode, despite its name.
  uint32_t mode() const { return mode_; }
  // `GetAsyncFileType` (0x41f2c0)
  int fileType() const { return type_; }
  // Queues a whole file as `Load3DSceneFile` and `LoadMusicStreamFile` do outside mode 0 (`CleanupAsyncFile`,
  // `OpenAsyncFile`, `QueueAsyncLoad`, `ProcessAsyncLoad`; the caller then sets mode 0). False if the file does not open.
  // `cancelled` is called when a later queue or a reset drops the request.
  bool queueFile(const std::string& path, Callback done, Callback cancelled = {});
  void loadDuringFrame();
  // `IsAsyncFileLoadComplete`: true if no file is open, or if everything is read (the file is then closed).
  bool complete();
  // `ResetAsyncFileSystem`, called by the completion callbacks, `StopMusicStream` and `ResetEngineAndReloadAdventureScene`.
  void reset();

  // Diagnostics: frames the current request still needs (0: none).
  int framesLeft() const;
  // Diagnostics: pump actions done (one per frame with something to read).
  uint64_t pumpCount() const { return pumps_; }

 private:
  void cleanup();
  void closeFile();

  uint32_t mode_ = 0;            // `g_dwAsyncLoadDisabled`
  uint32_t chunk_ = 0x20000;     // `g_dwAsyncLoadChunkSize`
  bool open_ = false;            // `g_pAsyncFile`
  int type_ = kTypeNone;         // `g_nAsyncFileType`
  uint32_t queued_ = 0;          // `g_dwAsyncLoadQueueCount` (0 or 1: each queue empties it first)
  uint32_t readIndex_ = 0;       // `g_nAsyncLoadReadIndex`
  uint32_t remaining_ = 0;       // `g_dwAsyncLoadBytesRemaining`
  uint32_t size_ = 0;            // size of the queued request
  Callback done_, cancelled_;    // `g_pAsyncLoadCallback` (plus the cancel diagnostic)
  uint64_t pumps_ = 0;
};

}  // namespace omikron::game
