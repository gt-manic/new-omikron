#pragma once

// GPU drawing of the 2D command list (`render/ui_command_list`): colored primitives (`Render2DQuad` blends) and image and text
// copies (`Blt` with color key), in the original's logical screen space (the `IAM\GAMES` resolution) stretched over the target.
// The software reference is `render/ui_raster`. Not yet: wireframe primitives (drawn filled); lines are 1-pixel strips.
//
// Screen noise (`Ui2dNoise` + `NoiseEffect`) alters what is ALREADY drawn: the host copies the target at the segment boundary
// (`Segment::noise`), then `drawNoise` repaints changed pixels (runs copied from elsewhere on the row, 5-6-5 OR done in the
// shader, and plain-color dots), like `render::applyNoise`.
//
// Combat-log noise (`Ui2dList::worldShift`, a `ShiftEffect`) alters the WORLD before any command: the host copies the target after
// the world scene, then `drawShift` repaints each touched pixel (a square whose four color floats carry its segments: bits of this
// pixel or its left neighbour, shifted, masked, ORed). At most four segments per pixel; further ones are lost.

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "formats/bmp.h"
#include "game/text_font.h"
#include "render/ui_command_list.h"

namespace omikron::debug {

class UiRenderer {
 public:
  bool init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, std::string* error);
  void shutdown();

  struct Sources {
    const game::TextSurface* text = nullptr;
    std::function<std::shared_ptr<const formats::Bitmap>(int image)> images;
    std::shared_ptr<const formats::Bitmap> cloud;  // cloud surface, re-uploaded every frame a command copies it
  };

  // Converts commands to vertices (logical `width` x `height`) and uploads the buffer and textures (text surface when changed,
  // images on first use). Call before the render pass.
  void upload(const render::Ui2dList& list, int width, int height, const Sources& sources);
  // Draws in a pass without Z-buffer onto the already loaded target. Without `firstRange` / `endRange`: the whole list.
  void draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, float targetWidth, float targetHeight, size_t firstRange = 0, size_t endRange = SIZE_MAX);

  // List segments in execution order: 2D draws [`firstRange`, `endRange`), then the 3D scene layer that follows (null for the last).
  // The host renders 3D scenes between segments (`RenderSceneLayerCommand`, own Z-buffer). Valid until the next `upload`.
  struct Segment {
    size_t firstRange = 0, endRange = 0;
    const render::Ui2dSceneLayer* layer = nullptr;
    // Noise following this segment: `noiseCount` vertices from `noiseFirst`; 0: none.
    const render::Ui2dNoise* noise = nullptr;
    uint32_t noiseFirst = 0, noiseCount = 0;
  };
  const std::vector<Segment>& segments() const { return segments_; }
  // True if a segment or the world has visible noise: the host then draws into a texture it can copy.
  bool hasNoise() const;
  // True if the world has combat-log noise (`drawShift`, right after the world scene).
  bool hasShift() const { return shiftCount_ > 0; }
  // Repaints world-noise pixels into `pass` (loaded target); `source`: target copy taken after the world scene.
  void drawShift(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, float targetWidth, float targetHeight, SDL_GPUTexture* source);
  // Repaints the segment's noise pixels into `pass` (loaded target); `source`: target copy taken before the pass.
  void drawNoise(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, float targetWidth, float targetHeight, SDL_GPUTexture* source, const Segment& segment);
  int logicalWidth() const { return logicalWidth_; }
  int logicalHeight() const { return logicalHeight_; }

  size_t vertexCount() const { return vertexCount_; }

 private:
  struct Range {
    int blend;                   // 0 none, 1 additive, 2 subtractive, 3 alpha
    SDL_GPUTexture* texture;     // null: colored primitive
    uint32_t first, count;
  };
  SDL_GPUGraphicsPipeline* pipeline(int blend, bool textured);
  SDL_GPUTexture* imageTexture(int image, const Sources& sources);

  SDL_GPUDevice* gpu_ = nullptr;
  SDL_GPUTextureFormat colorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
  SDL_GPUShader* vertexShader_ = nullptr;
  SDL_GPUShader* colorShader_ = nullptr;
  SDL_GPUShader* textureShader_ = nullptr;
  SDL_GPUShader* noiseShader_ = nullptr;
  SDL_GPUShader* shiftShader_ = nullptr;
  SDL_GPUGraphicsPipeline* pipelines_[6][2] = {};  // [blend][textured]; blend 4: `ui_noise`, 5: `ui_shift`
  SDL_GPUBuffer* vertexBuffer_ = nullptr;
  SDL_GPUSampler* sampler_ = nullptr;
  size_t vertexCount_ = 0;
  uint32_t shiftFirst_ = 0, shiftCount_ = 0;  // world-noise vertices
  std::vector<Range> ranges_;
  std::vector<Segment> segments_;
  int logicalWidth_ = 640, logicalHeight_ = 480;
  SDL_GPUTexture* textTexture_ = nullptr;
  int textWidth_ = 0, textHeight_ = 0;
  std::vector<uint32_t> textPixels_;  // what is on the GPU, to re-upload only on change
  std::map<int, SDL_GPUTexture*> images_;
  SDL_GPUTexture* cloudTexture_ = nullptr;
};

}  // namespace omikron::debug
