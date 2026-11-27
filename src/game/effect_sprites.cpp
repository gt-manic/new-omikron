#include "game/effect_sprites.h"

#include <memory>

#include "core/orig_addr.h"
#include "formats/three_do.h"

namespace omikron::game {

// Each block: three words {offset, model size, texture size}, the `.3DO`, then the `.3DT` stream.
Result<std::vector<EffectSpriteModel>> loadScxSprites(const GameFiles& files, const std::string& fileName, const formats::Scx& scx) {
  ORIG_ADDR(0x00449750);  // LoadSCXScene, sprite step
  ORIG_ADDR(0x0044ec80);  // Load3DOFileHandle
  std::vector<EffectSpriteModel> out;
  if (scx.sprites.empty()) return out;
  auto bytes = files.read("SCPTDATA/" + fileName);
  if (!bytes.ok()) return fail(bytes.error());
  const std::vector<uint8_t>& file = bytes.value();
  size_t index = 0;
  for (const formats::ScxBlock& block : scx.blocks) {
    if (block.kind != formats::ScxBlock::Kind::Sprite) continue;
    if (index >= scx.sprites.size()) break;
    if (block.dataOffset + block.size + block.extra > file.size()) return fail(fileName + ": sprite block past end of file");
    auto model = formats::parseThreeDo(std::span<const uint8_t>(file.data() + block.dataOffset, block.size));
    if (!model.ok()) return fail(fileName + ": sprite " + scx.sprites[index].name + ": " + model.error());
    auto shared = std::make_shared<formats::ThreeDoModel>(std::move(model.value()));
    shared->embeddedTextures = std::make_shared<const std::vector<uint8_t>>(file.begin() + static_cast<std::ptrdiff_t>(block.dataOffset + block.size),
                                                                             file.begin() + static_cast<std::ptrdiff_t>(block.dataOffset + block.size + block.extra));
    shared->label = fileName + ", sprite " + std::to_string(index) + " (" + scx.sprites[index].name + ")";
    EffectSpriteModel sprite;
    sprite.type = scx.sprites[index].type;
    sprite.model = std::move(shared);
    out.push_back(std::move(sprite));
    ++index;
  }
  return out;
}

}  // namespace omikron::game
