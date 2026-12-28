/// @file
/// Builds PNG files from fuzz input, so that the fuzzer reaches the pixel data of every format. The
/// expected pixels come from the samples that a file was built from, not from the decoder.

#include <fuzzer/FuzzedDataProvider.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/encoding/PngDecoder.h"

namespace donner {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kGray = 0;
constexpr std::uint8_t kRgb = 2;
constexpr std::uint8_t kPalette = 3;
constexpr std::uint8_t kGrayAlpha = 4;
constexpr std::uint8_t kRgba = 6;

struct Format {
  std::uint8_t colorType;
  std::uint8_t bitDepth;
};

constexpr std::array<Format, 15> kFormats = {{{kGray, 1},
                                              {kGray, 2},
                                              {kGray, 4},
                                              {kGray, 8},
                                              {kGray, 16},
                                              {kRgb, 8},
                                              {kRgb, 16},
                                              {kPalette, 1},
                                              {kPalette, 2},
                                              {kPalette, 4},
                                              {kPalette, 8},
                                              {kGrayAlpha, 8},
                                              {kGrayAlpha, 16},
                                              {kRgba, 8},
                                              {kRgba, 16}}};

/// Types of chunks that the decoder does not know and has to skip.
constexpr std::array<std::string_view, 5> kUnknownAncillaryTypes = {"tEXt", "gAMA", "zzZz", "iDAT",
                                                                    "pLTE"};

/// Largest width and height. More than two tiles of an interlaced image.
constexpr std::size_t kMaxSide = 20;

/// How a file differs from a valid one.
enum class Fault : std::uint8_t {
  None,
  ShortImageData,          //!< Fewer bytes of rows than the image needs.
  InvalidFilterType,       //!< A row has a filter type that does not exist.
  TruncatedFile,           //!< The file ends early.
  UnknownCriticalChunk,    //!< A chunk that may not be skipped is unknown.
  SecondHeader,            //!< A second header chunk.
  LateTransparency,        //!< A transparency chunk after the pixel data, which has no effect.
  TruncatedCompression,    //!< The compressed data ends early. May only lose the checksum.
  DuplicateChunk,          //!< A chunk occurs twice in a row.
  SwappedChunks,           //!< Two chunks have changed places.
  CorruptByte,             //!< One byte of the file has another value.
  kMaxValue = CorruptByte  //!< For FuzzedDataProvider.
};

/// The faults with which a decoder has to reject every file.
constexpr std::array<Fault, 5> kFatalFaults = {Fault::ShortImageData, Fault::InvalidFilterType,
                                               Fault::TruncatedFile, Fault::UnknownCriticalChunk,
                                               Fault::SecondHeader};

bool AlwaysFails(Fault fault) {
  return std::find(kFatalFaults.begin(), kFatalFaults.end(), fault) != kFatalFaults.end();
}

struct ExtraChunk {
  std::string_view type;
  std::size_t position = 0;
  std::size_t size = 0;
};

/// Everything that describes a file. Consumes the integral values first, from the end of the input,
/// and then the bytes, from its start. Values that the input does not provide are zero.
struct FileSpec {
  Format format;
  std::size_t width;
  std::size_t height;
  bool interlaced;
  std::size_t paletteSize;       ///< In entries. 0 for no palette.
  bool hasTransparency;          ///< Ignored for formats with an alpha channel.
  std::size_t transparencySize;  ///< In bytes, for an image with a palette.
  bool isFirstPixelTransparent;  ///< For an image without a palette.
  int compressionLevel;
  int compressionStrategy;
  int windowBits;
  std::size_t extraRowBytes;  ///< Bytes to compress after the last row.
  std::vector<std::size_t> imageDataSizes;
  std::vector<ExtraChunk> extraChunks;
  Fault fault;
  std::uint32_t faultPosition;
  std::uint8_t faultValue;

  Bytes filterTypes;   ///< One per row, repeated as needed.
  Bytes palette;       ///< Three bytes per entry.
  Bytes transparency;  ///< Alpha per palette entry, or the transparent samples.
  Bytes samples;       ///< Two bytes per sample.

  explicit FileSpec(FuzzedDataProvider& provider) {
    format = kFormats[provider.ConsumeIntegralInRange<std::size_t>(0, kFormats.size() - 1)];
    width = provider.ConsumeIntegralInRange<std::size_t>(1, kMaxSide);
    height = provider.ConsumeIntegralInRange<std::size_t>(1, kMaxSide);
    interlaced = provider.ConsumeBool();
    if (format.colorType == kPalette) {
      paletteSize = provider.ConsumeIntegralInRange<std::size_t>(1, 256);
    } else {
      paletteSize = provider.ConsumeIntegralInRange<std::size_t>(0, 256);
    }
    hasTransparency = provider.ConsumeBool();
    transparencySize = provider.ConsumeIntegralInRange<std::size_t>(0, paletteSize);
    isFirstPixelTransparent = provider.ConsumeBool();
    compressionLevel = provider.ConsumeIntegralInRange<int>(0, 9);
    compressionStrategy = provider.ConsumeIntegralInRange<int>(Z_DEFAULT_STRATEGY, Z_FIXED);
    windowBits = provider.ConsumeIntegralInRange<int>(9, 15);
    extraRowBytes = provider.ConsumeIntegralInRange<std::size_t>(0, 1024);
    imageDataSizes.resize(provider.ConsumeIntegralInRange<std::size_t>(0, 8));
    for (std::size_t& size : imageDataSizes) {
      size = provider.ConsumeIntegralInRange<std::size_t>(0, 255);
    }
    extraChunks.resize(provider.ConsumeIntegralInRange<std::size_t>(0, 4));
    for (ExtraChunk& chunk : extraChunks) {
      chunk.type = provider.PickValueInArray(kUnknownAncillaryTypes);
      chunk.position = provider.ConsumeIntegralInRange<std::size_t>(0, 15);
      chunk.size = provider.ConsumeIntegralInRange<std::size_t>(0, 32);
    }
    fault = provider.ConsumeEnum<Fault>();
    faultPosition = provider.ConsumeIntegral<std::uint32_t>();
    faultValue = provider.ConsumeIntegral<std::uint8_t>();

    filterTypes = ConsumeExactly(provider, height);
    palette = ConsumeExactly(provider, paletteSize * 3u);
    transparency =
        ConsumeExactly(provider, format.colorType == kPalette ? transparencySize : channels() * 2u);
    samples = ConsumeExactly(provider, width * height * channels() * 2u);
  }

  std::size_t channels() const {
    switch (format.colorType) {
      case kGrayAlpha: return 2;
      case kRgb: return 3;
      case kRgba: return 4;
      default: return 1;
    }
  }

  /// Returns the sample of a channel, which is less than two to the power of the bit depth.
  std::uint32_t sample(std::size_t x, std::size_t y, std::size_t channel) const {
    const std::size_t offset = ((y * width + x) * channels() + channel) * 2u;
    const std::uint32_t value = (std::uint32_t{samples[offset]} << 8) | samples[offset + 1];
    return value & ((1u << format.bitDepth) - 1u);
  }

  /// Returns the two bytes of the transparency chunk for a channel, with bits above the bit depth.
  std::uint32_t transparentSample(std::size_t channel) const {
    const std::uint32_t value =
        (std::uint32_t{transparency[channel * 2u]} << 8) | transparency[channel * 2u + 1u];
    if (!isFirstPixelTransparent) {
      return value;
    }
    const std::uint32_t sampleMask = (1u << format.bitDepth) - 1u;
    return (value & ~sampleMask) | sample(0, 0, channel);
  }

  bool hasTransparentColor() const {
    return hasTransparency && (format.colorType == kGray || format.colorType == kRgb);
  }

private:
  static Bytes ConsumeExactly(FuzzedDataProvider& provider, std::size_t size) {
    Bytes result = provider.ConsumeBytes<std::uint8_t>(size);
    result.resize(size);
    return result;
  }
};

/// Returns the alpha of a pixel in a format without an alpha channel or palette.
std::uint8_t ColorKeyAlpha(const FileSpec& spec, std::size_t x, std::size_t y) {
  if (!spec.hasTransparentColor()) {
    return 255;
  }
  for (std::size_t channel = 0; channel < spec.channels(); ++channel) {
    if (spec.sample(x, y, channel) !=
        spec.transparentSample(channel) % (1u << spec.format.bitDepth)) {
      return 255;
    }
  }
  return 0;
}

/// Returns the color of a palette entry, or opaque black past the end of the palette.
std::array<std::uint8_t, 4> PaletteColor(const FileSpec& spec, std::size_t index) {
  if (index >= spec.paletteSize) {
    return {0, 0, 0, 255};
  }
  const bool hasAlpha = spec.hasTransparency && index < spec.transparency.size();
  return {spec.palette[index * 3u], spec.palette[index * 3u + 1u], spec.palette[index * 3u + 2u],
          hasAlpha ? spec.transparency[index] : std::uint8_t{255}};
}

std::array<std::uint8_t, 4> ExpectedPixel(const FileSpec& spec, std::size_t x, std::size_t y) {
  const auto level = [&](std::size_t channel) {
    const std::uint32_t sample = spec.sample(x, y, channel);
    const std::uint32_t maximum = (1u << spec.format.bitDepth) - 1u;
    return static_cast<std::uint8_t>(spec.format.bitDepth == 16 ? sample / 256u
                                                                : sample * 255u / maximum);
  };

  switch (spec.format.colorType) {
    case kGray: return {level(0), level(0), level(0), ColorKeyAlpha(spec, x, y)};
    case kRgb: return {level(0), level(1), level(2), ColorKeyAlpha(spec, x, y)};
    case kGrayAlpha: return {level(0), level(0), level(0), level(1)};
    case kRgba: return {level(0), level(1), level(2), level(3)};
    default: return PaletteColor(spec, spec.sample(x, y, 0));
  }
}

Bytes ExpectedPixels(const FileSpec& spec) {
  Bytes result;
  for (std::size_t y = 0; y < spec.height; ++y) {
    for (std::size_t x = 0; x < spec.width; ++x) {
      const std::array<std::uint8_t, 4> pixel = ExpectedPixel(spec, x, y);
      result.insert(result.end(), pixel.begin(), pixel.end());
    }
  }
  return result;
}

/// The pass that stores each pixel of an 8 x 8 tile, from the PNG specification.
constexpr std::array<std::string_view, 8> kAdam7Tile = {
    "16462646", "77777777", "56565656", "77777777", "36463646", "77777777", "56565656", "77777777",
};

/// Collects the filtered rows of an image.
class RowWriter {
public:
  explicit RowWriter(const FileSpec& spec) : spec_(spec) {}

  /// Adds the pixels of row \p y in the columns \p xs, which are not empty.
  void addRow(const std::vector<std::size_t>& xs, std::size_t y) {
    Bytes row;
    unsigned freeBits = 0;
    for (const std::size_t x : xs) {
      for (std::size_t channel = 0; channel < spec_.channels(); ++channel) {
        const std::uint32_t sample = spec_.sample(x, y, channel);
        if (spec_.format.bitDepth == 16) {
          row.push_back(static_cast<std::uint8_t>(sample >> 8));
          row.push_back(static_cast<std::uint8_t>(sample));
          continue;
        }
        if (freeBits == 0) {
          row.push_back(0);
          freeBits = 8;
        }
        freeBits -= spec_.format.bitDepth;
        row.back() = static_cast<std::uint8_t>(row.back() | (sample << freeBits));
      }
    }
    addFilteredRow(row);
  }

  /// Makes the next row the first one of a pass.
  void startPass() { previous_.clear(); }

  Bytes finish() { return std::move(output_); }

  /// Returns the position of the filter type of each row.
  const std::vector<std::size_t>& rowOffsets() const { return rowOffsets_; }

private:
  void addFilteredRow(const Bytes& row) {
    previous_.resize(row.size());
    const int filterType = spec_.filterTypes[rowOffsets_.size() % spec_.filterTypes.size()] % 5;
    const std::size_t distance =
        std::max<std::size_t>(spec_.channels() * spec_.format.bitDepth / 8u, 1u);

    rowOffsets_.push_back(output_.size());
    output_.push_back(static_cast<std::uint8_t>(filterType));
    for (std::size_t i = 0; i < row.size(); ++i) {
      const int left = i >= distance ? row[i - distance] : 0;
      const int up = previous_[i];
      const int upLeft = i >= distance ? previous_[i - distance] : 0;
      output_.push_back(
          static_cast<std::uint8_t>(int{row[i]} - Prediction(filterType, left, up, upLeft)));
    }
    previous_ = row;
  }

  static int Prediction(int filterType, int left, int up, int upLeft) {
    switch (filterType) {
      case 1: return left;
      case 2: return up;
      case 3: return (left + up) / 2;
      case 4: {
        int best = left;
        for (const int candidate : {up, upLeft}) {
          if (std::abs(left + up - upLeft - candidate) < std::abs(up - upLeft + left - best)) {
            best = candidate;
          }
        }
        return best;
      }
      default: return 0;
    }
  }

  const FileSpec& spec_;
  Bytes previous_;
  Bytes output_;
  std::vector<std::size_t> rowOffsets_;
};

/// Returns the filtered rows of the image, with the fault if it is in them.
Bytes BuildRows(const FileSpec& spec) {
  RowWriter writer(spec);
  for (char pass = '1'; pass <= (spec.interlaced ? '7' : '1'); ++pass) {
    writer.startPass();
    for (std::size_t y = 0; y < spec.height; ++y) {
      std::vector<std::size_t> xs;
      for (std::size_t x = 0; x < spec.width; ++x) {
        if (!spec.interlaced || kAdam7Tile[y % 8u][x % 8u] == pass) {
          xs.push_back(x);
        }
      }
      if (!xs.empty()) {
        writer.addRow(xs, y);
      }
    }
  }

  const std::vector<std::size_t> rowOffsets = writer.rowOffsets();
  Bytes rows = writer.finish();
  if (spec.fault == Fault::ShortImageData) {
    rows.resize(spec.faultPosition % rows.size());
    return rows;
  }
  if (spec.fault == Fault::InvalidFilterType) {
    rows[rowOffsets[spec.faultPosition % rowOffsets.size()]] =
        static_cast<std::uint8_t>(5 + spec.faultValue % 251);
  }
  rows.resize(rows.size() + spec.extraRowBytes, 0x5A);
  return rows;
}

Bytes Compress(const FileSpec& spec, Bytes rows) {
  z_stream stream{};
  if (deflateInit2(&stream, spec.compressionLevel, Z_DEFLATED, spec.windowBits, /*memLevel=*/8,
                   spec.compressionStrategy) != Z_OK) {
    std::abort();
  }
  Bytes result(deflateBound(&stream, static_cast<uLong>(rows.size())));
  stream.next_in = rows.data();
  stream.avail_in = static_cast<uInt>(rows.size());
  stream.next_out = result.data();
  stream.avail_out = static_cast<uInt>(result.size());
  if (deflate(&stream, Z_FINISH) != Z_STREAM_END) {
    std::abort();
  }
  result.resize(result.size() - stream.avail_out);
  deflateEnd(&stream);

  if (spec.fault == Fault::TruncatedCompression) {
    result.resize(spec.faultPosition % result.size());
  }
  return result;
}

struct Chunk {
  std::string_view type;
  Bytes data;
};

void AppendUint32(Bytes& bytes, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<std::uint8_t>(value >> shift));
  }
}

Bytes HeaderData(const FileSpec& spec) {
  Bytes result;
  AppendUint32(result, static_cast<std::uint32_t>(spec.width));
  AppendUint32(result, static_cast<std::uint32_t>(spec.height));
  result.insert(result.end(), {spec.format.bitDepth, spec.format.colorType, 0, 0,
                               static_cast<std::uint8_t>(spec.interlaced ? 1 : 0)});
  return result;
}

void AppendImageData(std::vector<Chunk>& chunks, const FileSpec& spec, const Bytes& compressed) {
  auto begin = compressed.begin();
  for (const std::size_t requestedSize : spec.imageDataSizes) {
    const auto remaining = static_cast<std::size_t>(compressed.end() - begin);
    const auto end = begin + static_cast<std::ptrdiff_t>(std::min(requestedSize, remaining));
    chunks.push_back({"IDAT", Bytes(begin, end)});
    begin = end;
  }
  chunks.push_back({"IDAT", Bytes(begin, compressed.end())});
}

/// Returns the contents of the transparency chunk of an image without a palette.
Bytes TransparentColorData(const FileSpec& spec) {
  Bytes data;
  for (std::size_t channel = 0; channel < spec.channels(); ++channel) {
    const std::uint32_t value = spec.transparentSample(channel);
    data.push_back(static_cast<std::uint8_t>(value >> 8));
    data.push_back(static_cast<std::uint8_t>(value));
  }
  return data;
}

/// Inserts \p chunk before the one at \p position, or at the end. Positions wrap around.
void InsertChunk(std::vector<Chunk>& chunks, std::size_t position, Chunk chunk) {
  const std::size_t index = position % (chunks.size() + 1u);
  chunks.insert(chunks.begin() + static_cast<std::ptrdiff_t>(index), std::move(chunk));
}

/// Adds the fault to \p chunks, which are not empty, if it is one of their number, types or order.
void ApplyChunkFault(const FileSpec& spec, std::vector<Chunk>& chunks) {
  if (spec.fault == Fault::UnknownCriticalChunk) {
    InsertChunk(chunks, spec.faultPosition, Chunk{"IDAt", {}});
  } else if (spec.fault == Fault::SecondHeader) {
    InsertChunk(chunks, spec.faultPosition, Chunk{"IHDR", HeaderData(spec)});
  } else if (spec.fault == Fault::LateTransparency) {
    chunks.push_back({"tRNS", Bytes(spec.channels() * 2u, 0)});
  } else if (spec.fault == Fault::DuplicateChunk) {
    const std::size_t position = spec.faultPosition % chunks.size();
    InsertChunk(chunks, position, chunks[position]);
  } else if (spec.fault == Fault::SwappedChunks) {
    std::swap(chunks[spec.faultPosition % chunks.size()], chunks[spec.faultValue % chunks.size()]);
  }
}

/// Returns the chunks between the header and the end of the image.
std::vector<Chunk> BuildChunks(const FileSpec& spec) {
  std::vector<Chunk> chunks;
  if (spec.paletteSize > 0) {
    chunks.push_back({"PLTE", spec.palette});
  }
  if (spec.hasTransparency && spec.format.colorType == kPalette) {
    chunks.push_back({"tRNS", spec.transparency});
  } else if (spec.hasTransparentColor()) {
    chunks.push_back({"tRNS", TransparentColorData(spec)});
  }
  AppendImageData(chunks, spec, Compress(spec, BuildRows(spec)));

  for (const ExtraChunk& extra : spec.extraChunks) {
    InsertChunk(chunks, extra.position, Chunk{extra.type, Bytes(extra.size, 0xA5)});
  }
  ApplyChunkFault(spec, chunks);
  return chunks;
}

Bytes BuildFile(const FileSpec& spec) {
  Bytes file = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  const auto append = [&file](std::string_view type, const Bytes& data) {
    AppendUint32(file, static_cast<std::uint32_t>(data.size()));
    file.insert(file.end(), type.begin(), type.end());
    file.insert(file.end(), data.begin(), data.end());
    AppendUint32(file, 0);
  };
  append("IHDR", HeaderData(spec));
  for (const Chunk& chunk : BuildChunks(spec)) {
    append(chunk.type, chunk.data);
  }
  append("IEND", {});

  if (spec.fault == Fault::TruncatedFile) {
    file.resize(spec.faultPosition % file.size());
  } else if (spec.fault == Fault::CorruptByte) {
    file[spec.faultPosition % file.size()] = spec.faultValue;
  }
  return file;
}

void Require(bool condition) {
  if (!condition) {
    std::abort();
  }
}

/// Decodes \p file, which can be any input, and checks what holds for all of them. Returns the size
/// and the pixels, or null if the decoder rejects the file.
std::optional<std::pair<PngDecoder::Size, Bytes>> CheckedDecode(const Bytes& file) {
  // A corrupt header can describe an image that is too large to decode here.
  constexpr std::uint64_t kMaxPixels = 1u << 20;
  // The state of zlib, which includes the last 32 KiB of its output.
  constexpr std::size_t kMaxZlibState = 65536;

  const std::variant<PngDecoder::Size, PngDecoder::Error> header = PngDecoder::ReadSize(file);
  if (std::holds_alternative<PngDecoder::Error>(header)) {
    Bytes pixel(4);
    Require(PngDecoder::Decode(file, pixel).has_value());
    return std::nullopt;
  }
  const PngDecoder::Size size = std::get<PngDecoder::Size>(header);
  Require(size.width > 0 && size.width <= PngDecoder::kMaxDimension);
  Require(size.height > 0 && size.height <= PngDecoder::kMaxDimension);
  if (std::uint64_t{size.width} * size.height > kMaxPixels) {
    return std::nullopt;
  }

  // Different contents before decoding show whether the decoder writes every byte.
  const std::size_t outputSize = std::size_t{size.width} * size.height * 4u;
  Bytes first(outputSize, 0x00);
  Bytes second(outputSize, 0xFF);
  std::size_t workingBytes = 0;
  const std::optional<PngDecoder::Error> error = PngDecoder::Decode(file, first, &workingBytes);
  Require(PngDecoder::Decode(file, second) == error);
  Require(workingBytes <= 2u * (1u + std::size_t{size.width} * 8u) + kMaxZlibState);

  Bytes wrongSize(outputSize + 1u);
  Require(PngDecoder::Decode(file, wrongSize).has_value());
  wrongSize.resize(outputSize - 1u);
  Require(PngDecoder::Decode(file, wrongSize).has_value());

  if (error.has_value()) {
    return std::nullopt;
  }
  Require(first == second);
  return std::pair(size, std::move(first));
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider provider(data, size);
  const FileSpec spec(provider);
  const auto decoded = CheckedDecode(BuildFile(spec));
  if (AlwaysFails(spec.fault)) {
    Require(!decoded.has_value());
  } else if (spec.fault == Fault::None || spec.fault == Fault::LateTransparency) {
    Require(decoded.has_value());
    Require(decoded->first.width == spec.width && decoded->first.height == spec.height);
    Require(decoded->second == ExpectedPixels(spec));
  }
  return 0;
}

}  // namespace donner
