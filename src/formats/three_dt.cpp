#include "formats/three_dt.h"

#include <algorithm>
#include <string>

#include "core/orig_addr.h"
#include "formats/lzss.h"

namespace omikron::formats {

// The name cache, material assignment and index rewriting are not done here.
Result<ThreeDt> decodeThreeDt(std::span<const TextureDescriptor> descriptors,
                              std::span<const uint8_t> data) {
  ORIG_ADDR(0x004a6cf0);  // Load3DOTexturesAndPalettes (stream parsing only)

  ThreeDt result;
  result.textures.reserve(descriptors.size());
  size_t pos = 0;

  for (size_t i = 0; i < descriptors.size(); ++i) {
    const TextureDescriptor& d = descriptors[i];
    const std::string where = "3DT: texture " + std::to_string(i) + ": ";

    const size_t paletteBytes = d.paletteBytes();
    if (data.size() - pos < paletteBytes) return fail(where + "truncated palette");
    DecodedTexture t;
    t.descriptor = d;
    t.palette.assign(data.begin() + pos, data.begin() + pos + paletteBytes);
    pos += paletteBytes;

    if (data.size() - pos < d.dataSize) return fail(where + "truncated data");
    const auto block = data.subspan(pos, d.dataSize);
    pos += d.dataSize;

    t.indices.resize(d.pixelCount());
    if (d.isRaw()) {
      std::copy(block.begin(), block.end(), t.indices.begin());
    } else {
      const auto written = decompressLzss(block, t.indices);
      if (!written) return fail(where + written.error());
      if (written.value() != t.indices.size()) {
        return fail(where + std::to_string(written.value()) + " bytes decompressed instead of " +
                    std::to_string(t.indices.size()));
      }
      t.wasCompressed = true;
    }
    result.textures.push_back(std::move(t));
  }

  result.trailingBytes = data.size() - pos;
  return result;
}

}  // namespace omikron::formats
