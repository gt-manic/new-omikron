#include "game/async_files.h"

#include <cctype>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// `OpenAsyncFile`: type from the extension (after the last dot past the last slash), case-insensitive; unknown or none is 0.
int typeOf(const std::string& path) {
  size_t dot = std::string::npos;
  for (size_t i = 0; i < path.size(); ++i) {
    if (path[i] == '/' || path[i] == '\\') dot = std::string::npos;
    if (path[i] == '.') dot = i + 1;
  }
  if (dot == std::string::npos) return AsyncFiles::kType3do;
  std::string ext = path.substr(dot);
  for (char& c : ext) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (ext == "3DT") return AsyncFiles::kType3dt;
  if (ext == "ADP") return AsyncFiles::kTypeAdp;
  return AsyncFiles::kType3do;
}

}  // namespace

void AsyncFiles::setChunkSize(uint32_t mode) {
  ORIG_ADDR(0x0041eff0);  // SetAsyncLoadChunkSize
  mode_ = mode;
  if (mode == 1) chunk_ = 0x20000;
  else if (mode == 2) chunk_ = 0x10000;
}

void AsyncFiles::closeFile() {
  if (open_ && cancelled_) {
    const Callback cancelled = cancelled_;  // the current request will not finish
    cancelled_ = {};
    done_ = {};
    cancelled();
  }
  done_ = {};
  cancelled_ = {};
  open_ = false;
}

// The request count is cleared even with no file open.
void AsyncFiles::cleanup() {
  ORIG_ADDR(0x0041ebd0);  // CleanupAsyncFile
  if (open_) {
    closeFile();
    remaining_ = 0;
    type_ = kTypeNone;
  }
  queued_ = 0;
}

// The read index is not cleared (`ProcessAsyncLoad` does it).
void AsyncFiles::reset() {
  ORIG_ADDR(0x0041ef50);  // ResetAsyncFileSystem
  closeFile();
  remaining_ = 0;
  queued_ = 0;
  type_ = kTypeNone;
}

// Async branch of `Load3DSceneFile` (0x44ea10) and `LoadMusicStreamFile` (0x42bfd0). Outside mode 0, `ProcessAsyncLoad`
// only clears the read index; in mode 0 it reads everything at once and the callback runs here. A missing or empty file
// queues nothing and clears the state.
bool AsyncFiles::queueFile(const std::string& path, Callback done, Callback cancelled) {
  ORIG_ADDR(0x0041f060);  // OpenAsyncFile
  cleanup();
  const uint32_t size = fileSize ? fileSize(path) : 0;
  if (size == 0) {
    remaining_ = 0;
    queued_ = 0;
    type_ = kTypeNone;
    return false;
  }
  open_ = true;
  type_ = typeOf(path);
  ORIG_ADDR(0x0041ec20);  // QueueAsyncLoad
  size_ = size;
  queued_ = 1;
  done_ = std::move(done);
  cancelled_ = std::move(cancelled);
  ORIG_ADDR(0x0041ecb0);  // ProcessAsyncLoad
  readIndex_ = 0;
  remaining_ = 0;
  if (mode_ == 0) {  // synchronous read of `ProcessAsyncLoad`
    readIndex_ = 1;
    const Callback finished = done_;
    done_ = {};
    cancelled_ = {};
    if (finished) finished();
  }
  return true;
}

// One action per call: take the next request if the previous one is done, then read a chunk if more than one remains
// (signed `>`), or the rest followed by the callback. Seek requests (null destination) only serve async texture loads,
// which the game never does.
void AsyncFiles::loadDuringFrame() {
  ORIG_ADDR(0x0041f320);  // Async_LoadDuringFrame
  if (remaining_ == 0 && readIndex_ >= queued_) return;
  ++pumps_;
  if (remaining_ == 0) {
    ++readIndex_;
    remaining_ = size_;
  }
  if (!open_) return;  // "Async_LoadDuringFrame Error": nothing to read
  if (static_cast<int32_t>(remaining_) > static_cast<int32_t>(chunk_)) {
    remaining_ -= chunk_;
    return;
  }
  remaining_ = 0;
  const Callback finished = done_;
  done_ = {};
  cancelled_ = {};
  if (finished) finished();  // `Load3DSceneWithTextures` / `LaunchMusicStreamFromPath` start with `ResetAsyncFileSystem`
}

bool AsyncFiles::complete() {
  ORIG_ADDR(0x0041efa0);  // IsAsyncFileLoadComplete
  if (!open_) return true;
  if (remaining_ == 0 && readIndex_ == queued_) {
    open_ = false;
    done_ = {};
    cancelled_ = {};
    return true;
  }
  return false;
}

int AsyncFiles::framesLeft() const {
  if (!open_ || chunk_ == 0) return 0;
  const uint32_t left = remaining_ != 0 ? remaining_ : (readIndex_ < queued_ ? size_ : 0);
  return static_cast<int>((left + chunk_ - 1) / chunk_);
}

}  // namespace omikron::game
