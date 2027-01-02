#include "donner/engine/editor/ImGuiSoftwareRasterizer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "donner/svg/renderer/RendererImageIO.h"

namespace donner::engine {

namespace {

float EdgeFunction(float ax, float ay, float bx, float by, float cx, float cy) {
  return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

void UnpackImCol32(ImU32 col, float& r, float& g, float& b, float& a) {
  r = static_cast<float>((col >> IM_COL32_R_SHIFT) & 0xFFu) / 255.0f;
  g = static_cast<float>((col >> IM_COL32_G_SHIFT) & 0xFFu) / 255.0f;
  b = static_cast<float>((col >> IM_COL32_B_SHIFT) & 0xFFu) / 255.0f;
  a = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0f;
}

}  // namespace

ImTextureID ImGuiSoftwareRasterizer::registerTexture(ImTextureID existingId, RgbaImageView image) {
  if (!image.valid()) {
    return 0;
  }
  uintptr_t id = static_cast<uintptr_t>(existingId);
  if (id == 0) {
    id = nextTextureId_++;
  }
  StoredTexture& tex = textures_[id];
  tex.width = image.width;
  tex.height = image.height;
  const size_t bytes = static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4u;
  tex.pixels.assign(image.pixels, image.pixels + bytes);
  return static_cast<ImTextureID>(id);
}

ImTextureID ImGuiSoftwareRasterizer::bindFontAtlas(ImFontAtlas& atlas) {
  unsigned char* pixels = nullptr;
  int w = 0;
  int h = 0;
  atlas.GetTexDataAsRGBA32(&pixels, &w, &h);
  const ImTextureID id = registerTexture(0, RgbaImageView{w, h, pixels});
  atlas.SetTexID(id);
  return id;
}

void ImGuiSoftwareRasterizer::clearTextures() {
  textures_.clear();
  nextTextureId_ = 1;
}

std::vector<uint8_t> ImGuiSoftwareRasterizer::rasterize(const ImDrawData& drawData, int width,
                                                        int height) const {
  const int w = std::max(1, width);
  const int h = std::max(1, height);
  std::vector<uint8_t> fb(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);
  for (int i = 0; i < w * h; ++i) {
    fb[static_cast<size_t>(i) * 4u + 0u] = 17u;
    fb[static_cast<size_t>(i) * 4u + 1u] = 18u;
    fb[static_cast<size_t>(i) * 4u + 2u] = 21u;
    fb[static_cast<size_t>(i) * 4u + 3u] = 255u;
  }

  const float clipOffX = drawData.DisplayPos.x;
  const float clipOffY = drawData.DisplayPos.y;

  for (int listIdx = 0; listIdx < drawData.CmdListsCount; ++listIdx) {
    const ImDrawList* list = drawData.CmdLists[listIdx];
    const ImDrawVert* vtxBuf = list->VtxBuffer.Data;
    const ImDrawIdx* idxBuf = list->IdxBuffer.Data;

    for (int cmdIdx = 0; cmdIdx < list->CmdBuffer.Size; ++cmdIdx) {
      const ImDrawCmd& cmd = list->CmdBuffer[cmdIdx];
      if (cmd.UserCallback != nullptr || cmd.ElemCount == 0u) {
        continue;
      }

      const int clipX0 = std::max(0, static_cast<int>(std::floor(cmd.ClipRect.x - clipOffX)));
      const int clipY0 = std::max(0, static_cast<int>(std::floor(cmd.ClipRect.y - clipOffY)));
      const int clipX1 = std::min(w, static_cast<int>(std::ceil(cmd.ClipRect.z - clipOffX)));
      const int clipY1 = std::min(h, static_cast<int>(std::ceil(cmd.ClipRect.w - clipOffY)));
      if (clipX1 <= clipX0 || clipY1 <= clipY0) {
        continue;
      }

      const StoredTexture* tex = nullptr;
      const auto texIt = textures_.find(static_cast<uintptr_t>(cmd.GetTexID()));
      if (texIt != textures_.end() && texIt->second.width > 0 && texIt->second.height > 0) {
        tex = &texIt->second;
      }

      for (unsigned int elem = 0; elem + 2u < cmd.ElemCount; elem += 3u) {
        const ImDrawVert& v0 = vtxBuf[cmd.VtxOffset + idxBuf[cmd.IdxOffset + elem + 0u]];
        const ImDrawVert& v1 = vtxBuf[cmd.VtxOffset + idxBuf[cmd.IdxOffset + elem + 1u]];
        const ImDrawVert& v2 = vtxBuf[cmd.VtxOffset + idxBuf[cmd.IdxOffset + elem + 2u]];

        const float x0 = v0.pos.x - clipOffX;
        const float y0 = v0.pos.y - clipOffY;
        const float x1 = v1.pos.x - clipOffX;
        const float y1 = v1.pos.y - clipOffY;
        const float x2 = v2.pos.x - clipOffX;
        const float y2 = v2.pos.y - clipOffY;

        float area = EdgeFunction(x0, y0, x1, y1, x2, y2);
        if (std::abs(area) < 1e-5f) {
          continue;
        }
        const float invArea = 1.0f / area;
        const float sign = area >= 0.0f ? 1.0f : -1.0f;

        const int minX = std::max(clipX0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
        const int maxX = std::min(clipX1 - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
        const int minY = std::max(clipY0, static_cast<int>(std::floor(std::min({y0, y1, y2}))));
        const int maxY = std::min(clipY1 - 1, static_cast<int>(std::ceil(std::max({y0, y1, y2}))));
        if (minX > maxX || minY > maxY) {
          continue;
        }

        float r0 = 1.0f, g0 = 1.0f, b0 = 1.0f, a0 = 1.0f;
        float r1 = 1.0f, g1 = 1.0f, b1 = 1.0f, a1 = 1.0f;
        float r2 = 1.0f, g2 = 1.0f, b2 = 1.0f, a2 = 1.0f;
        UnpackImCol32(v0.col, r0, g0, b0, a0);
        UnpackImCol32(v1.col, r1, g1, b1, a1);
        UnpackImCol32(v2.col, r2, g2, b2, a2);

        for (int py = minY; py <= maxY; ++py) {
          const float fy = static_cast<float>(py) + 0.5f;
          for (int px = minX; px <= maxX; ++px) {
            const float fx = static_cast<float>(px) + 0.5f;
            const float w0 = EdgeFunction(x1, y1, x2, y2, fx, fy);
            const float w1 = EdgeFunction(x2, y2, x0, y0, fx, fy);
            const float w2 = EdgeFunction(x0, y0, x1, y1, fx, fy);
            if (w0 * sign < -1e-4f || w1 * sign < -1e-4f || w2 * sign < -1e-4f) {
              continue;
            }
            const float b0w = w0 * invArea;
            const float b1w = w1 * invArea;
            const float b2w = w2 * invArea;

            float sr = r0 * b0w + r1 * b1w + r2 * b2w;
            float sg = g0 * b0w + g1 * b1w + g2 * b2w;
            float sb = b0 * b0w + b1 * b1w + b2 * b2w;
            float sa = a0 * b0w + a1 * b1w + a2 * b2w;

            if (tex != nullptr) {
              const float u = std::clamp(v0.uv.x * b0w + v1.uv.x * b1w + v2.uv.x * b2w, 0.0f, 1.0f);
              const float v = std::clamp(v0.uv.y * b0w + v1.uv.y * b1w + v2.uv.y * b2w, 0.0f, 1.0f);
              const int tx =
                  std::clamp(static_cast<int>(u * static_cast<float>(tex->width - 1) + 0.5f), 0,
                             tex->width - 1);
              const int ty =
                  std::clamp(static_cast<int>(v * static_cast<float>(tex->height - 1) + 0.5f), 0,
                             tex->height - 1);
              const size_t tIdx = (static_cast<size_t>(ty) * static_cast<size_t>(tex->width) +
                                   static_cast<size_t>(tx)) *
                                  4u;
              sr *= static_cast<float>(tex->pixels[tIdx + 0u]) / 255.0f;
              sg *= static_cast<float>(tex->pixels[tIdx + 1u]) / 255.0f;
              sb *= static_cast<float>(tex->pixels[tIdx + 2u]) / 255.0f;
              sa *= static_cast<float>(tex->pixels[tIdx + 3u]) / 255.0f;
            }

            if (sa <= 0.001f) {
              continue;
            }
            const size_t dst =
                (static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 4u;
            const float invA = 1.0f - sa;
            fb[dst + 0u] = static_cast<uint8_t>(std::clamp(
                sr * 255.0f * sa + static_cast<float>(fb[dst + 0u]) * invA, 0.0f, 255.0f));
            fb[dst + 1u] = static_cast<uint8_t>(std::clamp(
                sg * 255.0f * sa + static_cast<float>(fb[dst + 1u]) * invA, 0.0f, 255.0f));
            fb[dst + 2u] = static_cast<uint8_t>(std::clamp(
                sb * 255.0f * sa + static_cast<float>(fb[dst + 2u]) * invA, 0.0f, 255.0f));
            fb[dst + 3u] = 255u;
          }
        }
      }
    }
  }

  return fb;
}

EditorStatus ImGuiSoftwareRasterizer::writePng(const ImDrawData& drawData, int width, int height,
                                               const std::filesystem::path& outputPath) const {
  std::error_code ec;
  if (outputPath.has_parent_path()) {
    std::filesystem::create_directories(outputPath.parent_path(), ec);
    if (ec) {
      return Unexpected(
          EditorError{EditorErrorCode::IoError, "Failed to create PNG output directory"});
    }
  }
  const std::vector<uint8_t> rgba = rasterize(drawData, width, height);
  const std::string pathStr = outputPath.string();
  if (!svg::RendererImageIO::writeRgbaPixelsToPngFile(pathStr.c_str(), rgba, width, height)) {
    return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to encode PNG: " + pathStr});
  }
  return {};
}

}  // namespace donner::engine
