#include "formats/iam_dialog.h"

#include <cstddef>
#include <cstring>
#include <string>

#include "core/orig_addr.h"
#include "core/text.h"
#include "formats/camera_record.h"

namespace omikron::formats {

namespace {

#pragma pack(push, 1)
struct DialogHeaderDisk {
  int16_t ownerTagId;       // +0x00
  int16_t entryCount;       // +0x02
  int16_t cameraCount;      // +0x04
  int16_t cameraCountCopy;  // +0x06, duplicate
};
struct DialogEntryDisk {
  uint32_t visibility[4];   // +0x00, relocations relative to the record start
  uint32_t choice[4];       // +0x10
  uint32_t text;            // +0x20
  int16_t nextEntryId[4];   // +0x24
  int16_t id;               // +0x2C
  char voice[10];           // +0x2E
  int16_t menuCameras[2];   // +0x38
  int16_t lineCameras[2];   // +0x3C
};
#pragma pack(pop)
static_assert(sizeof(DialogHeaderDisk) == 8);
static_assert(sizeof(DialogEntryDisk) == 0x40);
static_assert(offsetof(DialogEntryDisk, text) == 0x20);
static_assert(offsetof(DialogEntryDisk, nextEntryId) == 0x24);
static_assert(offsetof(DialogEntryDisk, voice) == 0x2E);
static_assert(offsetof(DialogEntryDisk, menuCameras) == 0x38);

constexpr size_t kTextStringCount = 6;

}  // namespace

Result<Dialog> parseDialog(std::span<const uint8_t> record) {
  ORIG_ADDR(0x00401800);  // LoadDialogFile

  if (record.size() < sizeof(DialogHeaderDisk)) return fail("DIALOG: record too short");
  DialogHeaderDisk header;
  std::memcpy(&header, record.data(), sizeof(header));
  if (header.entryCount < 0 || header.cameraCount < 0) return fail("DIALOG: negative counts");
  if (header.cameraCountCopy != header.cameraCount) {
    return fail("DIALOG: camera count duplicate differs");  // Deviation: the original does not check
  }

  const size_t entriesAt = sizeof(DialogHeaderDisk);
  const size_t camerasAt = entriesAt + size_t{static_cast<uint16_t>(header.entryCount)} * sizeof(DialogEntryDisk);
  const size_t end = camerasAt + size_t{static_cast<uint16_t>(header.cameraCount)} * kCameraRecordSize;
  if (end > record.size()) return fail("DIALOG: entries or cameras out of record");

  Dialog dialog;
  dialog.ownerTagId = header.ownerTagId;
  dialog.record.assign(record.begin(), record.end());

  // The original relocates these offsets to pointers on load; they stay offsets here.
  auto checkOffset = [&](uint32_t offset) { return offset == 0 || offset < record.size(); };

  dialog.entries.resize(static_cast<size_t>(header.entryCount));
  for (size_t i = 0; i < dialog.entries.size(); ++i) {
    DialogEntryDisk d;
    std::memcpy(&d, record.data() + entriesAt + i * sizeof(d), sizeof(d));
    DialogEntry& e = dialog.entries[i];
    for (int k = 0; k < 4; ++k) {
      if (!checkOffset(d.visibility[k]) || !checkOffset(d.choice[k])) {
        return fail("DIALOG: entry " + std::to_string(i) + ": script out of record");
      }
      e.visibilityScript[k] = d.visibility[k];
      e.choiceScript[k] = d.choice[k];
      e.nextEntryId[k] = d.nextEntryId[k];
    }
    e.id = d.id;
    e.voice = fixedFieldToUtf8(d.voice, sizeof(d.voice));
    for (int k = 0; k < 2; ++k) {
      e.menuCameras[k] = d.menuCameras[k];
      e.lineCameras[k] = d.lineCameras[k];
    }

    // Six consecutive NUL-terminated strings.
    if (d.text != 0) {
      size_t at = d.text;
      for (size_t s = 0; s < kTextStringCount; ++s) {
        size_t stop = at;
        while (stop < record.size() && record[stop] != 0) ++stop;
        if (stop >= record.size()) return fail("DIALOG: entry " + std::to_string(i) + ": unterminated text");
        e.textRaw[s].assign(reinterpret_cast<const char*>(record.data()) + at, stop - at);
        e.text[s] = cp1252ToUtf8(e.textRaw[s]);
        at = stop + 1;
      }
    }
  }

  dialog.cameras.resize(static_cast<size_t>(header.cameraCount));
  for (size_t i = 0; i < dialog.cameras.size(); ++i) {
    auto camera = parseCameraRecord(record.subspan(camerasAt + i * kCameraRecordSize, kCameraRecordSize));
    if (!camera) return fail(camera.error());
    dialog.cameras[i] = camera.value();
  }
  return dialog;
}

}  // namespace omikron::formats
