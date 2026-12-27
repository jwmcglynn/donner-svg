#pragma once
/// @file
/// Builds animated WebP files for tests out of rectangles of one color.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace donner::svg::tests {

/// One frame of a \ref MakeAnimatedWebp file.
struct WebpTestFrame {
  int left = 0;  ///< Even, because the format stores half of it.
  int top = 0;   ///< See \ref left.
  int width = 1;
  int height = 1;
  std::array<std::uint8_t, 4> rgba = {0, 0, 0, 255};
  int durationMs = 100;
  bool blend = false;
  bool clearAfter = false;
  /// Chunks to use as the image data instead of a rectangle of \ref rgba.
  std::vector<std::uint8_t> imageChunks = {};
};

/// Appends the low \p bytes bytes of \p value, the lowest first.
inline void AppendLittleEndian(std::vector<std::uint8_t>& out, std::uint32_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
  }
}

/// Appends a chunk named \p name, a string of four characters, that holds \p data.
inline void AppendChunk(std::vector<std::uint8_t>& out, std::string_view name,
                        const std::vector<std::uint8_t>& data) {
  out.insert(out.end(), name.begin(), name.end());
  AppendLittleEndian(out, static_cast<std::uint32_t>(data.size()), 4);
  out.insert(out.end(), data.begin(), data.end());
  if (data.size() % 2 != 0) {
    out.push_back(0);
  }
}

/// A lossless image chunk of one color. Each channel's prefix code has a single symbol, which takes
/// no bits per pixel, so the size does not depend on the dimensions.
inline std::vector<std::uint8_t> SolidWebpChunk(int width, int height,
                                                std::array<std::uint8_t, 4> rgba) {
  std::vector<std::uint8_t> data = {0x2f};
  std::uint32_t bits = 0;
  int bitCount = 0;
  const auto write = [&](std::uint32_t value, int count) {
    for (int i = 0; i < count; ++i) {
      bits |= ((value >> i) & 1u) << bitCount;
      if (++bitCount == 8) {
        data.push_back(static_cast<std::uint8_t>(bits));
        bits = 0;
        bitCount = 0;
      }
    }
  };
  write(static_cast<std::uint32_t>(width - 1), 14);
  write(static_cast<std::uint32_t>(height - 1), 14);
  write(rgba[3] != 255 ? 1 : 0, 1);
  write(0, 3);  // Version.
  write(0, 3);  // No transform, color cache or further prefix codes.
  for (const std::uint8_t symbol : {rgba[1], rgba[0], rgba[2], rgba[3]}) {
    write(0b101, 3);  // A simple code with one symbol of eight bits.
    write(symbol, 8);
  }
  write(0b0001, 4);  // The distance code: one symbol of one bit.
  data.resize(16);
  std::vector<std::uint8_t> chunk;
  AppendChunk(chunk, "VP8L", data);
  return chunk;
}

/// \ref SolidWebpChunk with zeros after the image, which decoders ignore, so that the chunk takes
/// \p chunkBytes bytes with its header. \p chunkBytes is even.
inline std::vector<std::uint8_t> PaddedSolidWebpChunk(int width, int height,
                                                      std::array<std::uint8_t, 4> rgba,
                                                      std::size_t chunkBytes) {
  constexpr std::size_t kHeaderBytes = 8;
  const std::vector<std::uint8_t> solid = SolidWebpChunk(width, height, rgba);
  std::vector<std::uint8_t> data(solid.begin() + kHeaderBytes, solid.end());
  data.resize(chunkBytes - kHeaderBytes);
  std::vector<std::uint8_t> chunk;
  AppendChunk(chunk, "VP8L", data);
  return chunk;
}

/**
 * Builds an animated file.
 *
 * @param width Canvas width.
 * @param height Canvas height.
 * @param plays How often the animation plays, 0 for ever.
 * @param frames Frames in display order.
 * @param emptyChunksAfterFirstFrame Number of unknown chunks without data after the first frame.
 */
inline std::vector<std::uint8_t> MakeAnimatedWebp(int width, int height, std::uint16_t plays,
                                                  const std::vector<WebpTestFrame>& frames,
                                                  std::size_t emptyChunksAfterFirstFrame = 0) {
  std::vector<std::uint8_t> body = {'W', 'E', 'B', 'P'};
  std::vector<std::uint8_t> data;
  AppendLittleEndian(data, 0x12, 4);  // Animation and alpha.
  AppendLittleEndian(data, static_cast<std::uint32_t>(width - 1), 3);
  AppendLittleEndian(data, static_cast<std::uint32_t>(height - 1), 3);
  AppendChunk(body, "VP8X", data);

  data = {0, 255, 0, 255};  // An opaque green background, which is not drawn.
  AppendLittleEndian(data, plays, 2);
  AppendChunk(body, "ANIM", data);

  for (std::size_t i = 0; i < frames.size(); ++i) {
    const WebpTestFrame& frame = frames[i];
    data.clear();
    for (const int value :
         {frame.left / 2, frame.top / 2, frame.width - 1, frame.height - 1, frame.durationMs}) {
      AppendLittleEndian(data, static_cast<std::uint32_t>(value), 3);
    }
    data.push_back(static_cast<std::uint8_t>((frame.blend ? 0 : 2) | (frame.clearAfter ? 1 : 0)));
    const std::vector<std::uint8_t> image =
        frame.imageChunks.empty() ? SolidWebpChunk(frame.width, frame.height, frame.rgba)
                                  : frame.imageChunks;
    data.insert(data.end(), image.begin(), image.end());
    AppendChunk(body, "ANMF", data);
    for (std::size_t chunk = 0; i == 0 && chunk < emptyChunksAfterFirstFrame; ++chunk) {
      AppendChunk(body, "NONE", {});
    }
  }

  std::vector<std::uint8_t> file;
  AppendChunk(file, "RIFF", body);
  return file;
}

}  // namespace donner::svg::tests
