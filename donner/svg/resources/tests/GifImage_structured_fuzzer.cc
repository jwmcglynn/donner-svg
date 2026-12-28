#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/svg/resources/tests/ImageFuzzerUtils.h"

namespace donner::svg::tests {
namespace {

/// Most pixels that all frames of one file store, which bounds the time to encode and decode them.
constexpr int kMaximumStoredPixels = kProductionBudget ? 1 << 20 : 1 << 16;

/// Codes in a full LZW table, whose codes are 12 bits wide.
constexpr int kLzwTableSize = 4096;

/// What the fields of one frame mean.
struct Frame {
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
  bool interlaced = false;
  int disposal = 0;
  std::optional<int> transparentIndex;
  std::uint32_t delayMs = 0;
  /// RGB entries of the color table that the frame uses.
  std::vector<std::uint8_t> colors;
  /// Color index of each pixel, in the order in which the file stores them.
  std::vector<std::uint8_t> indices;
};

/// A file and what it shows.
struct GifFile {
  FileBuilder file;
  int width = 0;
  int height = 0;
  std::optional<std::uint16_t> loopCount;
  std::vector<Frame> frames;

  [[nodiscard]] std::size_t canvasBytes() const {
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  }
};

/// How a frame's pixels become LZW codes. Every combination gives the same pixels.
struct LzwOptions {
  int minimumCodeSize = 2;
  /// Whether the data starts with a clear code.
  bool leadingClear = true;
  /// Clear codes in a row.
  int clearRepeat = 1;
  /// Codes between two clear codes, or 0 to clear only when the table is full.
  int clearInterval = 0;
  /// Whether to go on with a full table instead of clearing it.
  bool keepFullTable = false;
  /// Longest run of pixels for one code, or 0 for no limit.
  int maximumMatch = 0;
};

/// Returns \p limit, or the largest number if it is 0, which stands for no limit.
constexpr int LimitOrLargest(int limit) {
  return limit != 0 ? limit : std::numeric_limits<int>::max();
}

/// Encodes color indices with the LZW variant of GIF.
class LzwEncoder {
public:
  explicit LzwEncoder(const LzwOptions& options)
      : options_(options), clearCode_(1 << options.minimumCodeSize), nextCode_(clearCode_ + 2) {
    firstChild_.fill(-1);
    reset();
  }

  std::vector<std::uint8_t> encode(const std::vector<std::uint8_t>& indices) {
    if (options_.leadingClear) {
      clear();
    }
    const int maximumMatch = LimitOrLargest(options_.maximumMatch);
    const int clearInterval = LimitOrLargest(options_.clearInterval);
    std::size_t position = 0;
    while (position < indices.size()) {
      int code = indices[position++];
      int length = 1;
      while (position < indices.size() && length < maximumMatch) {
        const int longer = find(code, indices[position]);
        if (longer < 0) {
          break;
        }
        code = longer;
        ++position;
        ++length;
      }
      writeCode(code);
      if (position < indices.size()) {
        define(code, indices[position]);
        const bool full = nextCode_ == kLzwTableSize;
        if (codesSinceClear_ >= clearInterval || (full && !options_.keepFullTable)) {
          clear();
        }
      }
    }
    writeBits(clearCode_ + 1);
    if (bitCount_ > 0) {
      data_.push_back(static_cast<std::uint8_t>(bits_));
    }
    return std::move(data_);
  }

private:
  void reset() {
    // Only the codes defined since the last clear code have children or are children.
    while (nextCode_ > clearCode_ + 2) {
      --nextCode_;
      const auto entry = static_cast<std::size_t>(nextCode_);
      firstChild_[entry] = -1;
      firstChild_[static_cast<std::size_t>(parent_[entry])] = -1;
    }
    codeWidth_ = options_.minimumCodeSize + 1;
    nextDecoderCode_ = clearCode_ + 2;
    codesSinceClear_ = 0;
  }

  void clear() {
    for (int i = 0; i < options_.clearRepeat; ++i) {
      writeBits(clearCode_);
      reset();
    }
  }

  /// Returns the code for the pixels of \p code followed by \p index, or -1.
  [[nodiscard]] int find(int code, std::uint8_t index) const {
    int child = firstChild_[static_cast<std::size_t>(code)];
    while (child >= 0 && index_[static_cast<std::size_t>(child)] != index) {
      child = sibling_[static_cast<std::size_t>(child)];
    }
    return child;
  }

  /// Gives the next code to the pixels of \p code followed by \p index. A decoder defines a code
  /// here even if these pixels have one already, after a match that \ref LzwOptions::maximumMatch
  /// cut short.
  void define(int code, std::uint8_t index) {
    if (nextCode_ == kLzwTableSize) {
      return;
    }
    const auto entry = static_cast<std::size_t>(nextCode_);
    const auto parent = static_cast<std::size_t>(code);
    parent_[entry] = static_cast<std::int16_t>(code);
    if (find(code, index) < 0) {
      index_[entry] = index;
      sibling_[entry] = firstChild_[parent];
      firstChild_[parent] = static_cast<std::int16_t>(nextCode_);
    }
    ++nextCode_;
  }

  /// Writes a code for pixels. A decoder defines one code for each of them but the first after a
  /// clear code, and reads wider codes as soon as the next one to define needs another bit.
  void writeCode(int code) {
    writeBits(code);
    if (codesSinceClear_++ > 0 && nextDecoderCode_ < kLzwTableSize) {
      ++nextDecoderCode_;
      if (nextDecoderCode_ == 1 << codeWidth_ && codeWidth_ < 12) {
        ++codeWidth_;
      }
    }
  }

  void writeBits(int code) {
    bits_ |= static_cast<std::uint32_t>(code) << bitCount_;
    bitCount_ += codeWidth_;
    while (bitCount_ >= 8) {
      data_.push_back(static_cast<std::uint8_t>(bits_));
      bits_ >>= 8;
      bitCount_ -= 8;
    }
  }

  LzwOptions options_;
  int clearCode_;
  int nextCode_;
  int codeWidth_ = 0;
  int nextDecoderCode_ = 0;
  int codesSinceClear_ = 0;
  std::array<std::int16_t, kLzwTableSize> parent_{};
  std::array<std::int16_t, kLzwTableSize> firstChild_{};
  std::array<std::int16_t, kLzwTableSize> sibling_{};
  std::array<std::uint8_t, kLzwTableSize> index_{};
  std::vector<std::uint8_t> data_;
  std::uint32_t bits_ = 0;
  int bitCount_ = 0;
};

/// Builds a valid file from fuzz input. Without any input left, every choice is the first one, so
/// that the file still becomes complete.
class GifGenerator {
public:
  explicit GifGenerator(FuzzedDataProvider& provider) : provider_(provider) {}

  GifFile generate() {
    gif_.width = ConsumeImageSide(provider_);
    gif_.height = ConsumeImageSide(provider_);
    const std::size_t canvasBytes = gif_.canvasBytes();
    const int frameCount = std::min(
        integer(1, 8),
        static_cast<int>(std::max<std::size_t>(1, kMaximumDecodedImageBytes / canvasBytes)));
    const bool version87 = provider_.ConsumeBool();

    writeScreen();
    const int loops = integer(0, 2);
    for (int i = 0; i < loops; ++i) {
      writeLoop();
    }
    for (int i = 0; i < frameCount; ++i) {
      writeFrame();
    }

    if (provider_.ConsumeBool()) {
      writeExtension();
    }
    // The loader and the animation limits count decoded bytes per encoded byte.
    const int padding = integer(0, 2);
    writePadding(canvasBytes * static_cast<std::size_t>(padding == 2 ? frameCount : padding) /
                 ImageLoader::kMaximumDecodedBytesPerInputByte);
    gif_.file.byte(0x3b);
    if (version87 && !hasExtension_) {
      gif_.file.patchLittleEndian(4, '7', 1);
    }
    return std::move(gif_);
  }

private:
  int integer(int minimum, int maximum) {
    return provider_.ConsumeIntegralInRange<int>(minimum, maximum);
  }

  /// Writes \p data as sub-blocks: as long as possible, all of \p size bytes, or of varying sizes.
  void writeSubBlocks(std::span<const std::uint8_t> data, int mode, int size) {
    while (!data.empty()) {
      const std::size_t length =
          std::min(data.size(), mode == 0   ? std::size_t{255}
                                : mode == 1 ? static_cast<std::size_t>(size)
                                            : std::size_t{1} + pattern_.below(255));
      gif_.file.byte(static_cast<std::uint32_t>(length));
      gif_.file.append(data.first(length));
      data = data.subspan(length);
    }
    gif_.file.byte(0);
  }

  void writeScreen() {
    const int globalTable = integer(0, 8);
    pattern_ = PatternGenerator(static_cast<std::uint32_t>(integer(0, 65535)));
    gif_.file.append("GIF89a");
    gif_.file.littleEndian(static_cast<std::uint32_t>(gif_.width), 2);
    gif_.file.littleEndian(static_cast<std::uint32_t>(gif_.height), 2);
    // The color resolution and whether the table is sorted, which do not change any pixel.
    const int otherFlags = integer(0, 15) << 3;
    gif_.file.byte(static_cast<std::uint32_t>(TableFlags(globalTable) | otherFlags));
    gif_.file.byte(static_cast<std::uint32_t>(integer(0, 255)));  // Background color index.
    gif_.file.byte(static_cast<std::uint32_t>(integer(0, 255)));  // Pixel aspect ratio.
    if (globalTable != 0) {
      globalColors_ = writeColorTable(globalTable);
    }
  }

  /// Flags for a color table of 2 to the power of \p bits entries, or for none if \p bits is 0.
  static int TableFlags(int bits) { return bits != 0 ? 0x80 | (bits - 1) : 0; }

  std::vector<std::uint8_t> writeColorTable(int bits) {
    std::vector<std::uint8_t> colors(std::size_t{3} << bits);
    std::generate(colors.begin(), colors.end(), [this] { return pattern_.byte(); });
    gif_.file.append(colors);
    return colors;
  }

  /// Writes an extension with a loop count, which replaces that of an earlier one.
  void writeLoop() {
    const bool animexts = provider_.ConsumeBool();
    const bool bufferingBefore = provider_.ConsumeBool();
    const bool bufferingAfter = provider_.ConsumeBool();
    gif_.loopCount = static_cast<std::uint16_t>(integer(0, 65535));
    beginExtension(0xff);
    gif_.file.byte(11);
    gif_.file.append(animexts ? "ANIMEXTS1.0" : "NETSCAPE2.0");
    if (bufferingBefore) {
      writeBufferingSubBlock();
    }
    gif_.file.byte(3);
    gif_.file.byte(1);
    gif_.file.littleEndian(*gif_.loopCount, 2);
    if (bufferingAfter) {
      writeBufferingSubBlock();
    }
    gif_.file.byte(0);
  }

  /// Writes how many bytes to load before the animation starts, which decoders ignore.
  void writeBufferingSubBlock() {
    gif_.file.byte(5);
    gif_.file.byte(2);
    gif_.file.littleEndian(pattern_.below(65536), 4);
  }

  void beginExtension(std::uint32_t label) {
    hasExtension_ = true;
    gif_.file.append(std::array<std::uint8_t, 1>{0x21});
    gif_.file.byte(label);
  }

  /// Writes an extension that does not change any pixel: a comment, plain text, which this decoder
  /// and browsers do not draw, an unknown label or an unknown application.
  void writeExtension() {
    const int kind = integer(0, 3);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(integer(0, 600)));
    if (kind == 0) {
      beginExtension(0xfe);
    } else if (kind == 1) {
      beginExtension(0x01);
      gif_.file.byte(12);
      gif_.file.appendPattern(pattern_, 12);
    } else if (kind == 2) {
      beginExtension(0x80 + pattern_.below(0x40));
    } else {
      beginExtension(0xff);
      gif_.file.byte(11);
      gif_.file.append("FUZZDATA1.0");
    }
    std::generate(data.begin(), data.end(), [this] { return pattern_.byte(); });
    writeSubBlocks(data, 2, 0);
  }

  void writeGraphicControl(Frame& frame) {
    frame.disposal = integer(0, 3);
    const bool transparent = provider_.ConsumeBool();
    const int transparentIndex = integer(0, 255);
    const bool userInput = provider_.ConsumeBool();
    const bool shortDelay = provider_.ConsumeBool();
    const auto delay = static_cast<std::uint32_t>(integer(0, shortDelay ? 20 : 65535));
    if (transparent) {
      frame.transparentIndex = transparentIndex;
    }
    frame.delayMs = delay * 10;
    beginExtension(0xf9);
    gif_.file.byte(4);
    gif_.file.byte(static_cast<std::uint32_t>(frame.disposal << 2 | (userInput ? 2 : 0) |
                                              (transparent ? 1 : 0)));
    gif_.file.littleEndian(delay, 2);
    gif_.file.byte(static_cast<std::uint32_t>(transparentIndex));
    gif_.file.byte(0);
  }

  /// Chooses the rectangle of \p frame. Its left top corner is on the screen, the other may not be.
  void placeFrame(Frame& frame) {
    if (provider_.ConsumeBool()) {
      frame.width = gif_.width;
      frame.height = gif_.height;
    } else {
      frame.left = integer(0, gif_.width - 1);
      frame.top = integer(0, gif_.height - 1);
      frame.width = integer(1, gif_.width - frame.left + 20);
      frame.height = integer(1, gif_.height - frame.top + 20);
    }
    frame.width = std::min(frame.width, storedPixelsLeft_);
    frame.height = std::min(frame.height, std::max(1, storedPixelsLeft_ / frame.width));
    storedPixelsLeft_ = std::max(1, storedPixelsLeft_ - frame.width * frame.height);
  }

  void writeFrame() {
    const int extensions = integer(0, 2);
    for (int i = 0; i < extensions; ++i) {
      writeExtension();
    }
    Frame frame;
    if (provider_.ConsumeBool()) {
      writeGraphicControl(frame);
      // The graphic control applies to the next image, also with an extension in between. For plain
      // text, that is what browsers do. The specification ends the scope of the graphic control
      // there, because plain text is something to draw as well.
      if (provider_.ConsumeBool()) {
        writeExtension();
      }
    }
    placeFrame(frame);
    frame.interlaced = provider_.ConsumeBool();
    const bool sorted = provider_.ConsumeBool();
    int localTable = integer(0, 8);
    if (localTable == 0 && globalColors_.empty()) {
      localTable = 1;
    }

    gif_.file.append(std::array<std::uint8_t, 1>{0x2c});
    for (const int value : {frame.left, frame.top, frame.width, frame.height}) {
      gif_.file.littleEndian(static_cast<std::uint32_t>(value), 2);
    }
    gif_.file.byte(static_cast<std::uint32_t>(TableFlags(localTable) |
                                              (frame.interlaced ? 0x40 : 0) | (sorted ? 0x20 : 0)));
    frame.colors = localTable != 0 ? writeColorTable(localTable) : globalColors_;
    writePixels(frame);
    gif_.frames.push_back(std::move(frame));
  }

  void writePixels(Frame& frame) {
    LzwOptions options;
    options.minimumCodeSize = integer(2, 8);
    int colors = 1 << options.minimumCodeSize;
    // An index without a color table entry is not drawn.
    const bool allowMissingColors = provider_.ConsumeBool();
    if (!allowMissingColors) {
      colors = std::min(colors, static_cast<int>(frame.colors.size() / 3));
    }
    colors = integer(1, colors);
    const int maximumRun = integer(1, 1000);
    frame.indices.resize(static_cast<std::size_t>(frame.width) *
                         static_cast<std::size_t>(frame.height));
    for (std::size_t i = 0; i < frame.indices.size();) {
      const std::size_t run =
          std::min(std::size_t{1} + pattern_.below(static_cast<std::uint32_t>(maximumRun)),
                   frame.indices.size() - i);
      const auto index =
          static_cast<std::uint8_t>(pattern_.below(static_cast<std::uint32_t>(colors)));
      std::fill_n(frame.indices.begin() + static_cast<std::ptrdiff_t>(i), run, index);
      i += run;
    }

    options.leadingClear = !provider_.ConsumeBool();
    options.clearRepeat = integer(1, 2);
    options.clearInterval = integer(0, kLzwTableSize);
    options.keepFullTable = provider_.ConsumeBool();
    options.maximumMatch = integer(0, 255);
    const int subBlockMode = integer(0, 2);
    const int subBlockSize = integer(1, 255);
    gif_.file.byte(static_cast<std::uint32_t>(options.minimumCodeSize));
    writeSubBlocks(LzwEncoder(options).encode(frame.indices), subBlockMode, subBlockSize);
  }

  /// Writes a comment that makes the file at least \p size bytes long.
  void writePadding(std::size_t size) {
    if (gif_.file.size() >= size) {
      return;
    }
    beginExtension(0xfe);
    while (gif_.file.size() < size) {
      gif_.file.byte(255);
      gif_.file.fill(255, 0);
    }
    gif_.file.byte(0);
  }

  FuzzedDataProvider& provider_;
  GifFile gif_;
  PatternGenerator pattern_{0};
  std::vector<std::uint8_t> globalColors_;
  int storedPixelsLeft_ = kMaximumStoredPixels;
  bool hasExtension_ = false;
};

/// Draws the frames of a file one after another, as the specification describes, starting with a
/// transparent canvas.
class GifModel {
public:
  explicit GifModel(const GifFile& gif UTILS_LIFETIME_BOUND)
      : gif_(gif), canvas_(gif.canvasBytes()) {}

  /// Draws the next frame and returns the canvas.
  const std::vector<std::uint8_t>& drawNext() UTILS_LIFETIME_BOUND {
    if (nextFrame_ > 0) {
      dispose(gif_.frames[nextFrame_ - 1]);
    }
    const Frame& frame = gif_.frames[nextFrame_++];
    if (frame.disposal == 3) {
      beforeFrame_ = canvas_;
    }
    draw(frame);
    return canvas_;
  }

private:
  [[nodiscard]] std::size_t offset(int x, int y) const {
    return (static_cast<std::size_t>(y) * static_cast<std::size_t>(gif_.width) +
            static_cast<std::size_t>(x)) *
           4;
  }

  /// Clears the rectangle of \p frame or restores what it covered.
  void dispose(const Frame& frame) {
    if (frame.disposal < 2) {
      return;
    }
    const int right = std::min(gif_.width, frame.left + frame.width);
    const int bottom = std::min(gif_.height, frame.top + frame.height);
    for (int y = frame.top; y < bottom; ++y) {
      const std::size_t begin = offset(frame.left, y);
      const std::size_t size = offset(right, y) - begin;
      if (frame.disposal == 2) {
        std::memset(canvas_.data() + begin, 0, size);
      } else {
        std::memcpy(canvas_.data() + begin, beforeFrame_.data() + begin, size);
      }
    }
  }

  void draw(const Frame& frame) {
    // First row and distance between rows of each pass over the image.
    constexpr std::array<std::array<int, 2>, 4> kInterlacedPasses = {
        {{0, 8}, {4, 8}, {2, 4}, {1, 2}}};
    constexpr std::array<std::array<int, 2>, 1> kSinglePass = {{{0, 1}}};
    std::span<const std::array<int, 2>> passes = kSinglePass;
    if (frame.interlaced) {
      passes = kInterlacedPasses;
    }
    std::size_t stored = 0;
    for (const auto& [first, step] : passes) {
      for (int row = first; row < frame.height; row += step) {
        if (frame.top + row < gif_.height) {
          drawRow(frame, frame.top + row, stored);
        }
        stored += static_cast<std::size_t>(frame.width);
      }
    }
  }

  /// Draws the pixels of \p frame from index \p stored on at row \p y of the canvas.
  void drawRow(const Frame& frame, int y, std::size_t stored) {
    const int columns = std::min(frame.width, gif_.width - frame.left);
    std::uint8_t* pixel = canvas_.data() + offset(frame.left, y);
    for (int column = 0; column < columns; ++column, pixel += 4) {
      const std::size_t index = frame.indices[stored + static_cast<std::size_t>(column)];
      const bool transparent =
          frame.transparentIndex && static_cast<std::size_t>(*frame.transparentIndex) == index;
      if (!transparent && index * 3 < frame.colors.size()) {
        std::memcpy(pixel, frame.colors.data() + index * 3, 3);
        pixel[3] = 255;
      }
    }
  }

  const GifFile& gif_;
  std::vector<std::uint8_t> canvas_;
  std::vector<std::uint8_t> beforeFrame_;
  std::size_t nextFrame_ = 0;
};

/// Requires \p canvas, frame \p frame of a file \p width pixels wide, to equal \p expected.
void CheckCanvas(std::size_t frame, int width, const std::vector<std::uint8_t>& canvas,
                 const std::vector<std::uint8_t>& expected) {
  if (canvas == expected) {
    return;
  }
  const auto difference = static_cast<std::size_t>(
      std::mismatch(canvas.begin(), canvas.end(), expected.begin(), expected.end()).first -
      canvas.begin());
  const std::size_t pixel = difference / 4;
  FailPixel(frame, static_cast<int>(pixel % static_cast<std::size_t>(width)),
            static_cast<int>(pixel / static_cast<std::size_t>(width)),
            std::span(canvas).subspan(pixel * 4, 4), std::span(expected).subspan(pixel * 4, 4));
}

/// Checks both loads of a valid file against the frames that it was built from.
void CheckValidFile(const GifFile& gif, const std::array<LoadedImage, 2>& loads,
                    std::size_t fileBytes, bool animationRefused) {
  const std::optional<ImageResource>& image = loads[0].image;
  if (!image) {
    return;
  }
  UTILS_RELEASE_ASSERT_MSG(image->width == gif.width && image->height == gif.height,
                           "Wrong dimensions");
  GifModel firstFrame(gif);
  CheckCanvas(0, gif.width, image->data, firstFrame.drawNext());
  if (animationRefused) {
    return;
  }

  std::vector<FrameCost> costs;
  for (const Frame& frame : gif.frames) {
    costs.push_back({.storedDelayMs = frame.delayMs, .workBytes = gif.canvasBytes()});
  }
  CheckTiming(loads[0], costs, fileBytes, gif.loopCount);
  GifModel model(gif);
  CheckPlayback(loads, [&](std::size_t frame, const std::vector<std::uint8_t>& canvas) {
    CheckCanvas(frame, gif.width, canvas, model.drawNext());
  });
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
///
/// Builds a GIF from the input and checks every frame against a separate model of the format. With
/// faults, only what holds for any file is checked.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider provider(data, size);
  const GifFile gif = GifGenerator(provider).generate();
  const std::vector<std::uint8_t> bytes = InjectFaults(provider, gif.file);
  const LoadBudget budget = ConsumeLoadBudget(provider, bytes.size(), gif.canvasBytes());

  if (bytes == gif.file.bytes()) {
    const std::array<LoadedImage, 2> loads = LoadImageTwice(bytes, budget, gif.canvasBytes());
    CheckValidFile(gif, loads, bytes.size(), budget.refuseAnimation);
  } else {
    CheckPlayback(LoadImageTwice(bytes, budget, std::nullopt), {});
  }
  return 0;
}

}  // namespace donner::svg::tests
