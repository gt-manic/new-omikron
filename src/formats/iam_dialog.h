#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/camera_record.h"

namespace omikron::formats {

// Dialogue cameras are scene camera records; `LoadDialogFile` applies the same unit conversions.
using DialogCamera = CameraRecord;

// Dialogue entry (0x40 bytes on disk). Tag scripts are offsets into `Dialog::record` (0: none), ending with opcode 0x03.
struct DialogEntry {
  uint32_t visibilityScript[4] = {};  // +0x00: visibility condition of choice i (0: always shown)
  uint32_t choiceScript[4] = {};      // +0x10: run when choice i is validated
  // +0x20: main line, labels of choices 0 to 3, follow-up line (UTF-8).
  std::string text[6];
  // Same strings as raw CP1252 bytes, as `ConfigureTextRenderer` and the byte-indexed fonts read them.
  std::string textRaw[6];
  int16_t nextEntryId[4] = {};        // +0x24: -1 = end of dialogue
  int16_t id = 0;                     // +0x2C, lookup key
  std::string voice;                  // +0x2E: hex voice name (`<name>.3dm`), empty = none
  int16_t menuCameras[2] = {};        // +0x38, +0x3A: camera ids of the "choice menu" shot
  int16_t lineCameras[2] = {};        // +0x3C, +0x3E: "line" shot
};

struct Dialog {
  int16_t ownerTagId = 0;  // +0x00, resolved to the owner object by `ResolveTaggedObjectId`
  std::vector<DialogEntry> entries;
  std::vector<DialogCamera> cameras;
  std::vector<uint8_t> record;  // record bytes, for scripts

  // Bytes from `offset` to the end of the record (a script ends with 0x03).
  std::span<const uint8_t> scriptFrom(uint32_t offset) const {
    return std::span<const uint8_t>(record).subspan(offset);
  }
};

// Decodes an `IAM\DIALOG` record (`LoadDialogFile`).
Result<Dialog> parseDialog(std::span<const uint8_t> record);

}  // namespace omikron::formats
