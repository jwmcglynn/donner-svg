#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/svg/resources/tests/ImageFuzzerUtils.h"

namespace donner::svg::tests {
namespace {

/// Most pixels that one file stores one by one, which bounds its size. Longer images consist of
/// long runs, stored as copies of earlier pixels.
constexpr int kMaximumStoredPixels = kProductionBudget ? 1 << 20 : 1 << 16;

/// A straight-alpha RGBA pixel.
using Rgba = std::array<std::uint8_t, 4>;

/// Collects fields of varying width, the lowest bit first, as a lossless image stores them.
class BitWriter {
public:
  /// Appends the low \p count bits of \p value, whose other bits are 0.
  void write(std::uint32_t value, int count) {
    bits_ |= std::uint64_t{value} << bitCount_;
    bitCount_ += count;
    while (bitCount_ >= 8) {
      data_.push_back(static_cast<std::uint8_t>(bits_));
      bits_ >>= 8;
      bitCount_ -= 8;
    }
  }

  /// Returns everything written, padded to whole bytes.
  std::vector<std::uint8_t> finish() {
    if (bitCount_ > 0) {
      data_.push_back(static_cast<std::uint8_t>(bits_));
    }
    return std::move(data_);
  }

private:
  std::vector<std::uint8_t> data_;
  std::uint64_t bits_ = 0;
  int bitCount_ = 0;
};

/// The values that a prefix code has to encode, as far as they matter: up to three of them.
class SymbolSet {
public:
  /// Adds \p symbol.
  void add(int symbol) {
    if (symbols_.size() <= 2 &&
        std::find(symbols_.begin(), symbols_.end(), symbol) == symbols_.end()) {
      symbols_.insert(std::upper_bound(symbols_.begin(), symbols_.end(), symbol), symbol);
    }
  }

  /// The symbols in ascending order. More than two only say that there are more than two.
  [[nodiscard]] const std::vector<int>& symbols() const UTILS_LIFETIME_BOUND { return symbols_; }

private:
  std::vector<int> symbols_;
};

/// One of the five prefix codes of a lossless image. A code of one or two symbols takes no bits or
/// one bit per symbol. Any other code gives every symbol of its alphabet nearly the same length:
/// 8 bits for 256 symbols, and 8 bits for 232 of 280 symbols and 9 bits for the rest.
class PrefixCode {
public:
  static constexpr int kChannelSymbols = 256;
  /// Symbols for green values and for the lengths of copies.
  static constexpr int kGreenSymbols = 280;

  /// Writes the code for \p used, a part of an alphabet of \p alphabetSize symbols.
  PrefixCode(BitWriter& writer, const SymbolSet& used, int alphabetSize)
      : writer_(writer), symbols_(used.symbols()), alphabetSize_(alphabetSize) {
    if (symbols_.empty()) {
      symbols_.push_back(0);
    }
    isSimple_ = symbols_.size() <= 2 && symbols_.back() < kChannelSymbols;
    if (isSimple_) {
      writer_.write(1, 1);
      writer_.write(static_cast<std::uint32_t>(symbols_.size() - 1), 1);
      writer_.write(1, 1);  // The first symbol takes 8 bits, not one.
      for (const int symbol : symbols_) {
        writer_.write(static_cast<std::uint32_t>(symbol), 8);
      }
      return;
    }

    writer_.write(0, 1);
    // The lengths of the codes that encode the lengths 8 and 9, which are the 12th and the 13th to
    // store: one bit if both are used, and any length if only one is.
    const bool usesNineBits = alphabetSize_ == kGreenSymbols;
    const int storedLengths = usesNineBits ? 13 : 12;
    writer_.write(static_cast<std::uint32_t>(storedLengths - 4), 4);
    for (int i = 0; i < storedLengths; ++i) {
      writer_.write(i >= 11 ? 1 : 0, 3);
    }
    writer_.write(0, 1);  // A length for every symbol of the alphabet follows.
    if (usesNineBits) {
      for (int symbol = 0; symbol < alphabetSize_; ++symbol) {
        writer_.write(symbol >= kEightBitGreenSymbols ? 1 : 0, 1);
      }
    }
  }

  /// Writes \p symbol.
  void write(int symbol) {
    if (isSimple_) {
      if (symbols_.size() == 2) {
        writer_.write(symbol == symbols_[1] ? 1 : 0, 1);
      }
    } else if (alphabetSize_ == kChannelSymbols || symbol < kEightBitGreenSymbols) {
      writeReversed(symbol, 8);
    } else {
      writeReversed(2 * kEightBitGreenSymbols + symbol - kEightBitGreenSymbols, 9);
    }
  }

private:
  static constexpr int kEightBitGreenSymbols = 232;

  /// Writes \p code with its highest bit first, as prefix codes are stored.
  void writeReversed(int code, int count) {
    std::uint32_t reversed = 0;
    for (int i = 0; i < count; ++i) {
      reversed = reversed << 1 | (static_cast<std::uint32_t>(code >> i) & 1u);
    }
    writer_.write(reversed, count);
  }

  BitWriter& writer_;
  std::vector<int> symbols_;
  int alphabetSize_;
  bool isSimple_ = false;
};

/// A pixel of a lossless image, or several that repeat earlier ones.
struct PixelRun {
  std::size_t position = 0;
  /// Pixels to copy, or 0 to store the pixel at \ref position.
  int copyLength = 0;
  /// Whether to copy from the row above instead of from the pixel before.
  bool copyFromAbove = false;
};

/// Splits \p pixels, in rows of \p width, into stored pixels and, if \p useCopies, copies.
std::vector<PixelRun> FindRuns(const std::vector<Rgba>& pixels, int width, bool useCopies) {
  constexpr int kLongestCopy = 4096;
  const auto matchLength = [&](std::size_t position, std::size_t distance) {
    int length = 0;
    if (position >= distance) {
      while (length < kLongestCopy && position < pixels.size() &&
             pixels[position] == pixels[position - distance]) {
        ++length;
        ++position;
      }
    }
    return length;
  };

  std::vector<PixelRun> runs;
  for (std::size_t position = 0; position < pixels.size();) {
    PixelRun run{.position = position};
    if (useCopies) {
      const int fromBefore = matchLength(position, 1);
      const int fromAbove = matchLength(position, static_cast<std::size_t>(width));
      run.copyFromAbove = fromAbove > fromBefore;
      run.copyLength = std::max(fromBefore, fromAbove);
      if (run.copyLength < 3) {
        run.copyLength = 0;
      }
    }
    runs.push_back(run);
    position += static_cast<std::size_t>(std::max(run.copyLength, 1));
  }
  return runs;
}

/// Writes \p pixels, in rows of \p width, in the format of a lossless WebP image, without the
/// header that gives its size.
void WriteLosslessImage(BitWriter& writer, std::vector<Rgba> pixels, int width, bool subtractGreen,
                        bool useCopies) {
  if (subtractGreen) {
    writer.write(1, 1);
    writer.write(2, 2);
    for (Rgba& pixel : pixels) {
      pixel[0] = static_cast<std::uint8_t>(pixel[0] - pixel[1]);
      pixel[2] = static_cast<std::uint8_t>(pixel[2] - pixel[1]);
    }
  }
  writer.write(0, 3);  // No further transform, no color cache, one group of prefix codes.

  const std::vector<PixelRun> runs = FindRuns(pixels, width, useCopies);
  std::array<SymbolSet, 4> used;
  for (const PixelRun& run : runs) {
    if (run.copyLength > 0) {
      used[1].add(PrefixCode::kChannelSymbols);
      continue;
    }
    for (std::size_t channel = 0; channel < 4; ++channel) {
      used[channel].add(pixels[run.position][channel]);
    }
  }
  PrefixCode green(writer, used[1], PrefixCode::kGreenSymbols);
  PrefixCode red(writer, used[0], PrefixCode::kChannelSymbols);
  PrefixCode blue(writer, used[2], PrefixCode::kChannelSymbols);
  PrefixCode alpha(writer, used[3], PrefixCode::kChannelSymbols);
  // The code for distances: the symbols 0, for the row above, and 1, for the pixel before.
  SymbolSet distances;
  distances.add(0);
  distances.add(1);
  PrefixCode distance(writer, distances, PrefixCode::kChannelSymbols);

  for (const PixelRun& run : runs) {
    if (run.copyLength == 0) {
      const Rgba& pixel = pixels[run.position];
      green.write(pixel[1]);
      red.write(pixel[0]);
      blue.write(pixel[2]);
      alpha.write(pixel[3]);
      continue;
    }
    // The symbol gives the two highest bits of the length less one, the bits after it the others.
    const int value = run.copyLength - 1;
    int extraBits = 0;
    while (value >> extraBits > 3) {
      ++extraBits;
    }
    const int symbol = value < 4 ? value : 2 * extraBits + (value >> extraBits);
    green.write(PrefixCode::kChannelSymbols + symbol);
    writer.write(static_cast<std::uint32_t>(value & ((1 << extraBits) - 1)), extraBits);
    distance.write(run.copyFromAbove ? 0 : 1);
  }
}

/// Writes the binary arithmetic code of VP8 for a key frame without any residual, whose macroblocks
/// all predict their pixels from the average of their neighbors. The first one has none and so is
/// medium gray, and all others follow.
std::vector<std::uint8_t> EncodeGrayMacroblocks(int count) {
  // The state after the header, the same for every image: no segments, loop filter or quantizer
  // changes, and none of the 1056 flags that would replace a probability. Their own probabilities
  // are a large table that only this header needs, so the result stands here instead.
  std::vector<std::uint8_t> data(4);
  std::uint32_t range = 192;
  std::uint32_t low = 0xc2c0;
  int bitsUntilByte = 5;
  const auto write = [&](bool bit, std::uint32_t probability) {
    const std::uint32_t split = 1 + ((range - 1) * probability >> 8);
    if (bit) {
      low += split;
      range -= split;
    } else {
      range = split;
    }
    while (range < 128) {
      range <<= 1;
      if ((low & 0x80000000u) != 0) {
        std::size_t last = data.size() - 1;
        while (data[last] == 255) {
          data[last--] = 0;
        }
        ++data[last];
      }
      low <<= 1;
      if (--bitsUntilByte == 0) {
        data.push_back(static_cast<std::uint8_t>(low >> 24));
        low &= 0xffffff;
        bitsUntilByte = 8;
      }
    }
  };
  for (int i = 0; i < count; ++i) {
    write(true, 1);     // No residual.
    write(true, 145);   // One prediction for the whole macroblock,
    write(false, 156);  // which is the average.
    write(false, 163);
    write(false, 142);  // The same for the colors.
  }
  for (int i = 0; i < 32; ++i) {
    write(false, 128);
  }
  return data;
}

/// The color of every pixel from \ref EncodeGrayMacroblocks: a luma of 128 out of the range from 16
/// to 235, which is 130.4 out of 255, without any chroma.
constexpr std::uint8_t kGray = 130;

/// What the fields of one frame mean, or of a still image, which covers the canvas.
struct Frame {
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
  bool blend = false;
  bool clearAfter = false;
  std::uint32_t delayMs = 0;
  /// Bytes of the image, its alpha included.
  std::size_t encodedBytes = 0;
  std::vector<Rgba> pixels;
};

/// A file and what it shows.
struct WebpFile {
  FileBuilder file;
  int width = 0;
  int height = 0;
  std::optional<std::uint16_t> loopCount;
  std::vector<Frame> frames;

  [[nodiscard]] std::size_t canvasBytes() const {
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  }
};

/// Builds a valid file from fuzz input. Without any input left, every choice is the first one, so
/// that the file still becomes complete.
class WebpGenerator {
public:
  explicit WebpGenerator(FuzzedDataProvider& provider) : provider_(provider) {}

  WebpFile generate() {
    const int container = integer(0, 2);
    webp_.width = ConsumeImageSide(provider_);
    webp_.height = ConsumeImageSide(provider_);
    pattern_ = PatternGenerator(static_cast<std::uint32_t>(integer(0, 65535)));

    const std::size_t riff = beginChunk("RIFF");
    webp_.file.append("WEBP");
    if (container == 0) {
      writeStill(/*allowAlphaChunk=*/false);
    } else {
      writeExtended(/*animated=*/container == 2);
    }
    // The loader and the animation limits count decoded bytes per encoded byte.
    const int padding = integer(0, 2);
    const std::size_t paddedSize =
        webp_.canvasBytes() *
        (padding == 2 ? webp_.frames.size() : static_cast<std::size_t>(padding)) /
        ImageLoader::kMaximumDecodedBytesPerInputByte;
    if (webp_.file.size() + kChunkHeaderBytes < paddedSize) {
      const std::size_t chunk = beginChunk("PAD ");
      webp_.file.fill(paddedSize - webp_.file.size(), 0);
      endChunk(chunk);
    }
    endChunk(riff);
    return std::move(webp_);
  }

private:
  static constexpr std::size_t kChunkHeaderBytes = 8;
  static constexpr std::uint32_t kAnimationFlag = 0x02;
  static constexpr std::uint32_t kXmpFlag = 0x04;
  static constexpr std::uint32_t kExifFlag = 0x08;
  static constexpr std::uint32_t kAlphaFlag = 0x10;
  static constexpr std::uint32_t kColorProfileFlag = 0x20;

  int integer(int minimum, int maximum) {
    return provider_.ConsumeIntegralInRange<int>(minimum, maximum);
  }

  /// Writes the header of a chunk and returns where its content starts.
  std::size_t beginChunk(std::string_view name) {
    webp_.file.append(name);
    webp_.file.littleEndian(0, 4);
    return webp_.file.size();
  }

  /// Ends the chunk whose content starts at \p start.
  void endChunk(std::size_t start) {
    const std::size_t size = webp_.file.size() - start;
    webp_.file.patchLittleEndian(start - 4, static_cast<std::uint32_t>(size), 4);
    webp_.file.fill(size % 2, 0);
  }

  /// Writes a chunk that does not change any pixel, of up to 300 bytes.
  void writeOtherChunk(std::string_view name) {
    const int size = integer(0, 300);
    const std::size_t chunk = beginChunk(name);
    webp_.file.appendPattern(pattern_, static_cast<std::size_t>(size));
    endChunk(chunk);
  }

  void writeUnknownChunkOrNot() {
    if (provider_.ConsumeBool()) {
      writeOtherChunk("ODD ");
    }
  }

  void writeExtended(bool animated) {
    const int metadata = integer(0, 7);
    const std::size_t header = beginChunk("VP8X");
    webp_.file.byte(0);
    webp_.file.littleEndian(0, 3);
    webp_.file.littleEndian(static_cast<std::uint32_t>(webp_.width - 1), 3);
    webp_.file.littleEndian(static_cast<std::uint32_t>(webp_.height - 1), 3);
    endChunk(header);
    if ((metadata & 1) != 0) {
      flags_ |= kColorProfileFlag;
      writeOtherChunk("ICCP");
    }
    if (animated) {
      writeAnimation();
    } else {
      writeUnknownChunkOrNot();
      writeStill(/*allowAlphaChunk=*/true);
    }
    if ((metadata & 2) != 0) {
      flags_ |= kExifFlag;
      writeOtherChunk("EXIF");
    }
    if ((metadata & 4) != 0) {
      flags_ |= kXmpFlag;
      writeOtherChunk("XMP ");
    }
    webp_.file.patchLittleEndian(header, flags_, 1);
  }

  void writeStill(bool allowAlphaChunk) {
    Frame frame{.width = webp_.width, .height = webp_.height};
    writeImage(frame, allowAlphaChunk);
    webp_.frames.push_back(std::move(frame));
  }

  void writeAnimation() {
    flags_ |= kAnimationFlag;
    const int frameCount =
        std::min(integer(1, 8), static_cast<int>(std::max<std::size_t>(
                                    1, kMaximumDecodedImageBytes / webp_.canvasBytes())));
    const int plays = integer(0, 65535);
    if (plays != 1) {
      webp_.loopCount = static_cast<std::uint16_t>(plays == 0 ? 0 : plays - 1);
    }
    const std::size_t chunk = beginChunk("ANIM");
    // The background color, which this decoder and browsers do not draw.
    webp_.file.littleEndian(provider_.ConsumeIntegral<std::uint32_t>(), 4);
    webp_.file.littleEndian(static_cast<std::uint32_t>(plays), 2);
    endChunk(chunk);
    for (int i = 0; i < frameCount; ++i) {
      writeFrame();
    }
  }

  void writeFrame() {
    Frame frame{.width = webp_.width, .height = webp_.height};
    if (!provider_.ConsumeBool()) {
      frame.left = 2 * integer(0, (webp_.width - 1) / 2);
      frame.top = 2 * integer(0, (webp_.height - 1) / 2);
      frame.width = integer(1, webp_.width - frame.left);
      frame.height = integer(1, webp_.height - frame.top);
    }
    const bool shortDelay = provider_.ConsumeBool();
    frame.delayMs = static_cast<std::uint32_t>(integer(0, shortDelay ? 20 : 300'000));
    frame.blend = provider_.ConsumeBool();
    frame.clearAfter = provider_.ConsumeBool();

    const std::size_t chunk = beginChunk("ANMF");
    for (const int value : {frame.left / 2, frame.top / 2, frame.width - 1, frame.height - 1}) {
      webp_.file.littleEndian(static_cast<std::uint32_t>(value), 3);
    }
    webp_.file.littleEndian(frame.delayMs, 3);
    webp_.file.byte((frame.blend ? 0u : 2u) | (frame.clearAfter ? 1u : 0u));
    writeImage(frame, /*allowAlphaChunk=*/true);
    writeUnknownChunkOrNot();
    endChunk(chunk);
    writeUnknownChunkOrNot();
    webp_.frames.push_back(std::move(frame));
  }

  /// Whether to store \p count pixels compactly: if \p wanted, or if there are too many otherwise.
  bool storeCompactly(bool wanted, std::size_t count) {
    if (wanted || count > storedPixelsLeft_) {
      return true;
    }
    storedPixelsLeft_ -= std::min(storedPixelsLeft_ - 1, count);
    return false;
  }

  /// Chooses the pixels of a \p width x \p height image: runs of a few colors or of any color, with
  /// all rows alike or not.
  std::vector<Rgba> choosePixels(int width, int height, bool opaque) {
    const int colorCount = integer(0, 16);
    const auto maximumRun = static_cast<std::uint32_t>(integer(1, 1000));
    const bool sameRows = provider_.ConsumeBool();
    std::vector<Rgba> colors(static_cast<std::size_t>(colorCount));
    std::generate(colors.begin(), colors.end(), [this] { return anyColor(); });

    const std::size_t rowSize = static_cast<std::size_t>(width);
    const std::size_t count = sameRows ? rowSize : rowSize * static_cast<std::size_t>(height);
    const std::size_t minimumRun = 1 + count / storedPixelsLeft_;
    std::vector<Rgba> pixels;
    pixels.reserve(rowSize * static_cast<std::size_t>(height));
    std::size_t runs = 0;
    while (pixels.size() < count) {
      Rgba color = colors.empty() ? anyColor()
                                  : colors[pattern_.below(static_cast<std::uint32_t>(colorCount))];
      if (opaque) {
        color[3] = 255;
      }
      pixels.insert(pixels.end(),
                    std::min(minimumRun + pattern_.below(maximumRun), count - pixels.size()),
                    color);
      ++runs;
    }
    storedPixelsLeft_ -= std::min(storedPixelsLeft_ - 1, runs);
    for (int row = 1; sameRows && row < height; ++row) {
      for (std::size_t column = 0; column < rowSize; ++column) {
        pixels.push_back(pixels[column]);
      }
    }
    return pixels;
  }

  Rgba anyColor() {
    Rgba color;
    std::generate(color.begin(), color.end(), [this] { return pattern_.byte(); });
    return color;
  }

  /// Writes the image of \p frame: lossless, or lossy with or without an alpha chunk before it.
  void writeImage(Frame& frame, bool allowAlphaChunk) {
    const std::size_t start = webp_.file.size();
    const int kind = integer(0, allowAlphaChunk ? 2 : 1);
    const std::size_t count =
        static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    if (kind == 0) {
      const bool opaque = provider_.ConsumeBool();
      frame.pixels = choosePixels(frame.width, frame.height, opaque);
      const bool subtractGreen = provider_.ConsumeBool();
      const bool useCopies = storeCompactly(provider_.ConsumeBool(), count);
      writeLosslessChunk(frame, subtractGreen, useCopies);
    } else if (kind == 1) {
      frame.pixels.assign(count, Rgba{kGray, kGray, kGray, 255});
      writeLossyChunk(frame);
    } else {
      flags_ |= kAlphaFlag;
      frame.pixels = choosePixels(frame.width, frame.height, /*opaque=*/false);
      for (Rgba& pixel : frame.pixels) {
        pixel = {kGray, kGray, kGray, pixel[3]};
      }
      const int filter = integer(0, 3);
      const bool compressed = storeCompactly(provider_.ConsumeBool(), count);
      writeAlphaChunk(frame, filter, compressed);
      writeLossyChunk(frame);
    }
    frame.encodedBytes = webp_.file.size() - start;
  }

  void writeLosslessChunk(const Frame& frame, bool subtractGreen, bool useCopies) {
    const bool transparent = std::any_of(frame.pixels.begin(), frame.pixels.end(),
                                         [](const Rgba& pixel) { return pixel[3] != 255; });
    if (transparent) {
      flags_ |= kAlphaFlag;
    }
    const std::size_t chunk = beginChunk("VP8L");
    webp_.file.byte(0x2f);
    webp_.file.littleEndian(static_cast<std::uint32_t>(frame.width - 1) |
                                static_cast<std::uint32_t>(frame.height - 1) << 14 |
                                (transparent ? 1u << 28 : 0u),
                            4);
    BitWriter writer;
    WriteLosslessImage(writer, frame.pixels, frame.width, subtractGreen, useCopies);
    webp_.file.append(writer.finish());
    endChunk(chunk);
  }

  /// Writes the alpha of \p frame, each value less a prediction from its neighbors: none, the value
  /// to the left, the value above, or a gradient.
  void writeAlphaChunk(const Frame& frame, int filter, bool compressed) {
    const auto width = static_cast<std::size_t>(frame.width);
    std::vector<std::uint8_t> filtered(frame.pixels.size());
    for (std::size_t i = 0; i < filtered.size(); ++i) {
      const auto alphaBefore = [&](std::size_t distance) {
        return static_cast<int>(frame.pixels[i - distance][3]);
      };
      int prediction = 0;
      if (filter == 0 || i == 0) {
        prediction = 0;
      } else if (i < width) {
        prediction = alphaBefore(1);
      } else if (i % width == 0 || filter == 2) {
        prediction = alphaBefore(width);
      } else if (filter == 1) {
        prediction = alphaBefore(1);
      } else {
        prediction =
            std::clamp(alphaBefore(1) + alphaBefore(width) - alphaBefore(width + 1), 0, 255);
      }
      filtered[i] = static_cast<std::uint8_t>(alphaBefore(0) - prediction);
    }

    const std::size_t chunk = beginChunk("ALPH");
    webp_.file.byte(static_cast<std::uint32_t>(filter << 2 | (compressed ? 1 : 0)));
    if (compressed) {
      std::vector<Rgba> pixels(filtered.size());
      std::transform(filtered.begin(), filtered.end(), pixels.begin(),
                     [](std::uint8_t value) { return Rgba{0, value, 0, 0}; });
      BitWriter writer;
      WriteLosslessImage(writer, std::move(pixels), frame.width, /*subtractGreen=*/false,
                         /*useCopies=*/true);
      filtered = writer.finish();
    }
    webp_.file.append(filtered);
    endChunk(chunk);
  }

  void writeLossyChunk(const Frame& frame) {
    const std::vector<std::uint8_t> macroblocks =
        EncodeGrayMacroblocks(((frame.width + 15) / 16) * ((frame.height + 15) / 16));
    const std::size_t chunk = beginChunk("VP8 ");
    // A key frame to show, and the size of its first partition.
    webp_.file.littleEndian(static_cast<std::uint32_t>(macroblocks.size() << 5) | 1u << 4, 3);
    webp_.file.append(std::array<std::uint8_t, 3>{0x9d, 0x01, 0x2a});
    webp_.file.littleEndian(static_cast<std::uint32_t>(frame.width), 2);
    webp_.file.littleEndian(static_cast<std::uint32_t>(frame.height), 2);
    webp_.file.append(macroblocks);
    webp_.file.fill(2, 0);  // The partition for the residual, which is not read.
    endChunk(chunk);
  }

  FuzzedDataProvider& provider_;
  WebpFile webp_;
  PatternGenerator pattern_{0};
  std::uint32_t flags_ = 0;
  std::size_t storedPixelsLeft_ = kMaximumStoredPixels;
};

/// Checks the frames of an animation in order. Each one is compared with what the specification
/// makes of the canvas before it, so that rounding does not add up over the frames.
class WebpChecker {
public:
  explicit WebpChecker(const WebpFile& webp UTILS_LIFETIME_BOUND)
      : webp_(webp), canvas_(webp.canvasBytes()) {}

  /// Checks \p canvas, which shows the next frame.
  void checkNext(const std::vector<std::uint8_t>& canvas) {
    if (nextFrame_ > 0 && webp_.frames[nextFrame_ - 1].clearAfter) {
      const Frame& previous = webp_.frames[nextFrame_ - 1];
      for (int row = 0; row < previous.height; ++row) {
        std::memset(canvas_.data() + offset(previous, 0, row), 0,
                    static_cast<std::size_t>(previous.width) * 4);
      }
    }
    const Frame& frame = webp_.frames[nextFrame_];
    for (int row = 0; row < frame.height; ++row) {
      for (int column = 0; column < frame.width; ++column) {
        const std::size_t at = offset(frame, column, row);
        const Rgba& source =
            frame.pixels[static_cast<std::size_t>(row) * static_cast<std::size_t>(frame.width) +
                         static_cast<std::size_t>(column)];
        if (frame.blend) {
          checkBlended(source, std::span(canvas_).subspan(at, 4), std::span(canvas).subspan(at, 4),
                       frame.left + column, frame.top + row);
        } else {
          std::copy(source.begin(), source.end(),
                    canvas_.begin() + static_cast<std::ptrdiff_t>(at));
        }
      }
    }
    checkEqual(canvas);
    canvas_ = canvas;
    ++nextFrame_;
  }

private:
  [[nodiscard]] std::size_t offset(const Frame& frame, int column, int row) const {
    return (static_cast<std::size_t>(frame.top + row) * static_cast<std::size_t>(webp_.width) +
            static_cast<std::size_t>(frame.left + column)) *
           4;
  }

  /// Requires \p actual to be \p source blended over \p canvas, up to the rounding of each value,
  /// and stores it there. The format defines the new alpha as `A = As + Ad * (1 - As / 255)` and
  /// each color as `(Cs * As + Cd * Ad * (1 - As / 255)) / A`.
  void checkBlended(const Rgba& source, std::span<std::uint8_t> canvas,
                    std::span<const std::uint8_t> actual, int x, int y) const {
    const int sourceWeight = source[3] * 255;
    const int canvasWeight = canvas[3] * (255 - source[3]);
    const int weight = sourceWeight + canvasWeight;  // 255 times the new alpha.
    bool matches = std::abs(actual[3] * 255 - weight) < 255;
    for (std::size_t channel = 0; channel < 3 && actual[3] != 0; ++channel) {
      const int sum = source[channel] * sourceWeight + canvas[channel] * canvasWeight;
      matches = matches && std::abs(actual[channel] * weight - sum) < weight;
    }
    if (!matches) {
      const auto rounded = [weight](int sum) {
        return static_cast<std::uint8_t>(weight > 0 ? (sum + weight / 2) / weight : 0);
      };
      Rgba expected{};
      for (std::size_t channel = 0; channel < 3; ++channel) {
        expected[channel] =
            rounded(source[channel] * sourceWeight + canvas[channel] * canvasWeight);
      }
      expected[3] = static_cast<std::uint8_t>((weight + 127) / 255);
      FailPixel(nextFrame_, x, y, actual, expected);
    }
    std::copy(actual.begin(), actual.end(), canvas.begin());
  }

  /// Requires \p canvas to look like the expected one. The color of a pixel without any alpha does
  /// not matter.
  void checkEqual(const std::vector<std::uint8_t>& canvas) const {
    if (canvas == canvas_) {
      return;
    }
    UTILS_RELEASE_ASSERT_MSG(canvas.size() == canvas_.size(), "Wrong canvas size");
    for (std::size_t at = 0; at < canvas.size(); at += 4) {
      const std::span<const std::uint8_t> actual = std::span(canvas).subspan(at, 4);
      const std::span<const std::uint8_t> expected = std::span(canvas_).subspan(at, 4);
      if (actual[3] != expected[3] ||
          (actual[3] != 0 && !std::equal(actual.begin(), actual.end(), expected.begin()))) {
        const auto pixel = static_cast<int>(at / 4);
        FailPixel(nextFrame_, pixel % webp_.width, pixel / webp_.width, actual, expected);
      }
    }
  }

  const WebpFile& webp_;
  std::vector<std::uint8_t> canvas_;
  std::size_t nextFrame_ = 0;
};

/// Checks both loads of a valid file against the frames that it was built from.
void CheckValidFile(const WebpFile& webp, const std::array<LoadedImage, 2>& loads,
                    std::size_t fileBytes, bool animationRefused) {
  const std::optional<ImageResource>& image = loads[0].image;
  if (!image) {
    return;
  }
  UTILS_RELEASE_ASSERT_MSG(image->width == webp.width && image->height == webp.height,
                           "Wrong dimensions");
  WebpChecker(webp).checkNext(image->data);
  if (animationRefused) {
    return;
  }

  std::vector<FrameCost> costs;
  for (const Frame& frame : webp.frames) {
    // A frame counts its canvas, or 128 times its encoded size if that is more.
    costs.push_back({.storedDelayMs = frame.delayMs,
                     .workBytes = std::max(std::uint64_t{webp.canvasBytes()},
                                           std::uint64_t{frame.encodedBytes} * 128)});
  }
  CheckTiming(loads[0], costs, fileBytes, webp.loopCount);
  WebpChecker checker(webp);
  CheckPlayback(loads, [&](std::size_t /*frame*/, const std::vector<std::uint8_t>& canvas) {
    checker.checkNext(canvas);
  });
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
///
/// Builds a WebP file from the input and checks every frame against the pixels that went into it.
/// With faults, only what holds for any file is checked.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider provider(data, size);
  const WebpFile webp = WebpGenerator(provider).generate();
  const std::vector<std::uint8_t> bytes = InjectFaults(provider, webp.file);
  const LoadBudget budget = ConsumeLoadBudget(provider, bytes.size(), webp.canvasBytes());

  if (bytes == webp.file.bytes()) {
    const std::array<LoadedImage, 2> loads = LoadImageTwice(bytes, budget, webp.canvasBytes());
    CheckValidFile(webp, loads, bytes.size(), budget.refuseAnimation);
  } else {
    CheckPlayback(LoadImageTwice(bytes, budget, std::nullopt), {});
  }
  return 0;
}

}  // namespace donner::svg::tests
