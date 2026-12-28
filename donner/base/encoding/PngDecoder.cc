#include "donner/base/encoding/PngDecoder.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>
#include <vector>

namespace donner {
namespace {

using Error = PngDecoder::Error;

/// One RGBA pixel.
using Pixel = std::array<std::uint8_t, 4>;

constexpr std::array<std::uint8_t, 8> kSignature = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

/// Reads a big-endian integer from the first four bytes of \p bytes.
std::uint32_t ReadUint32(std::span<const std::uint8_t> bytes) {
  return (std::uint32_t{bytes[0]} << 24) | (std::uint32_t{bytes[1]} << 16) |
         (std::uint32_t{bytes[2]} << 8) | std::uint32_t{bytes[3]};
}

/// Reads a big-endian integer from the two bytes at \p bytes.
std::uint32_t ReadUint16(const std::uint8_t* bytes) {
  return (std::uint32_t{bytes[0]} << 8) | std::uint32_t{bytes[1]};
}

/// Returns the value of the chunk type \p name as \ref ReadUint32 reads it.
constexpr std::uint32_t ChunkType(const char (&name)[5]) {
  std::uint32_t result = 0;
  for (int i = 0; i < 4; ++i) {
    result = (result << 8) | static_cast<std::uint8_t>(name[i]);
  }
  return result;
}

constexpr std::uint32_t kHeaderChunk = ChunkType("IHDR");
constexpr std::uint32_t kPaletteChunk = ChunkType("PLTE");
constexpr std::uint32_t kTransparencyChunk = ChunkType("tRNS");
constexpr std::uint32_t kImageDataChunk = ChunkType("IDAT");
constexpr std::uint32_t kImageEndChunk = ChunkType("IEND");

/// Set in the type of a chunk that a decoder may skip if it does not know it.
constexpr std::uint32_t kAncillaryBit = 1u << 29;

struct Chunk {
  std::uint32_t type = 0;
  std::span<const std::uint8_t> data;
};

/// Splits a file into chunks, up to and including the one that ends the image.
class ChunkReader {
public:
  /// Reads from \p bytes, which start at a chunk.
  explicit ChunkReader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

  /// Returns the next chunk, or null after the last one or if it does not fit in the data.
  std::optional<Chunk> next() {
    if (bytes_.size() < kPrefixSize) {
      return std::nullopt;
    }
    const std::uint32_t length = ReadUint32(bytes_);
    const std::uint32_t type = ReadUint32(bytes_.subspan(4));
    const std::size_t available = bytes_.size() - kPrefixSize;
    // INVARIANT: Compare without adding to the declared length, which can be close to the largest
    // size_t of a 32-bit target. A wrapped sum would allow reads past the end of the data.
    if (length > kMaxLength || available < kChecksumSize || length > available - kChecksumSize) {
      overrun_ = true;
      return std::nullopt;
    }

    const Chunk chunk{type, bytes_.subspan(kPrefixSize, length)};
    bytes_ = type == kImageEndChunk ? std::span<const std::uint8_t>()
                                    : bytes_.subspan(kPrefixSize + length + kChecksumSize);
    return chunk;
  }

  /// Returns true if \ref next found a chunk that does not fit in the data.
  [[nodiscard]] bool overrun() const { return overrun_; }

private:
  static constexpr std::size_t kPrefixSize = 8;  //!< The length and the type.
  static constexpr std::size_t kChecksumSize = 4;
  /// Largest four-byte integer that PNG allows.
  static constexpr std::uint32_t kMaxLength = 0x7FFFFFFF;

  std::span<const std::uint8_t> bytes_;
  bool overrun_ = false;
};

/// What the samples of a pixel are, with the values that the file uses.
enum class ColorType : std::uint8_t {
  Gray = 0,
  Rgb = 2,
  Palette = 3,
  GrayAlpha = 4,
  Rgba = 6,
};

/// Contents of the header chunk.
struct ImageHeader {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint8_t bitDepth = 0;  //!< Bits per sample.
  ColorType colorType = ColorType::Gray;
  bool interlaced = false;

  /// Returns the number of samples per pixel.
  [[nodiscard]] std::size_t channels() const {
    switch (colorType) {
      case ColorType::Gray:
      case ColorType::Palette: return 1;
      case ColorType::GrayAlpha: return 2;
      case ColorType::Rgb: return 3;
      case ColorType::Rgba: return 4;
    }
    return 0;
  }

  /// Returns the size of \p columns pixels of a row, without the filter type. Fits in 32 bits for
  /// the largest accepted width.
  [[nodiscard]] std::size_t rowBytes(std::uint32_t columns) const {
    return (std::size_t{columns} * channels() * bitDepth + 7u) / 8u;
  }

  /// Returns the distance between the bytes that a filter relates, which is at least 1.
  [[nodiscard]] std::size_t filterDistance() const {
    return std::max<std::size_t>(channels() * bitDepth / 8u, 1u);
  }
};

/// Returns true if \p colorType allows samples of \p bitDepth bits.
bool IsValidFormat(std::uint8_t colorType, std::uint8_t bitDepth) {
  // SPEC: PNG 3, section 11.2.1 (IHDR Image header), Table 12: allowed combinations of color type
  // and bit depth.
  const bool isWholeBytes = bitDepth == 8 || bitDepth == 16;
  const bool isPacked = bitDepth == 1 || bitDepth == 2 || bitDepth == 4;
  switch (colorType) {
    case 0: return isPacked || isWholeBytes;
    case 3: return isPacked || bitDepth == 8;
    case 2:
    case 4:
    case 6: return isWholeBytes;
    default: return false;
  }
}

std::optional<ImageHeader> ReadImageHeader(std::span<const std::uint8_t> data) {
  if (data.size() != 13) {
    return std::nullopt;
  }
  const std::uint32_t width = ReadUint32(data);
  const std::uint32_t height = ReadUint32(data.subspan(4));
  const std::uint8_t bitDepth = data[8];
  const std::uint8_t colorType = data[9];
  const std::uint8_t compressionMethod = data[10];
  const std::uint8_t filterMethod = data[11];
  const std::uint8_t interlaceMethod = data[12];

  const bool isValidSize = width > 0 && height > 0 && width <= PngDecoder::kMaxDimension &&
                           height <= PngDecoder::kMaxDimension;
  const bool areMethodsValid = compressionMethod == 0 && filterMethod == 0 && interlaceMethod <= 1;
  if (!isValidSize || !areMethodsValid || !IsValidFormat(colorType, bitDepth)) {
    return std::nullopt;
  }

  ImageHeader header;
  header.width = width;
  header.height = height;
  header.bitDepth = bitDepth;
  header.colorType = static_cast<ColorType>(colorType);
  header.interlaced = interlaceMethod == 1;
  return header;
}

/// What the chunks of a file say about its image.
struct ImageLayout {
  ImageHeader header;
  /// Every 8-bit index has an entry, so that no index in the pixel data needs a check.
  std::array<Pixel, 256> palette{};
  std::size_t paletteSize = 0;   //!< Number of entries that the file defines.
  bool hasPalette = false;       //!< Whether there was a palette chunk, even one without effect.
  bool hasTransparency = false;  //!< Whether there was a transparency chunk that has an effect.
  /// Samples of the color that is transparent, in an image without a palette or alpha channel.
  std::optional<std::array<std::uint32_t, 3>> transparentColor;
  /// Starts at the first chunk of pixel data.
  std::optional<ChunkReader> imageData;
};

/// Reads the palette, which an image that is not indexed only suggests and does not need.
std::optional<Error> AddPalette(std::span<const std::uint8_t> data, ImageLayout& layout) {
  if (layout.hasPalette) {
    return Error::InvalidPalette;
  }
  layout.hasPalette = true;
  if (layout.header.colorType != ColorType::Palette) {
    return std::nullopt;
  }

  if (data.size() > layout.palette.size() * 3u || data.size() % 3u != 0) {
    return Error::InvalidPalette;
  }
  // SPEC: PNG 3, section 13.1 (Error handling): an index past the end of the palette is shown as
  // opaque black.
  layout.palette.fill(Pixel{0, 0, 0, 255});
  layout.paletteSize = data.size() / 3u;
  for (std::size_t i = 0; i < layout.paletteSize; ++i) {
    layout.palette[i] = Pixel{data[i * 3u], data[i * 3u + 1u], data[i * 3u + 2u], 255};
  }
  return std::nullopt;
}

/// Reads the transparency. It has no effect if it is misplaced, repeated or does not fit the
/// format, because the image can be shown without it.
void AddTransparency(std::span<const std::uint8_t> data, ImageLayout& layout) {
  if (layout.imageData || layout.hasTransparency) {
    return;
  }

  const ImageHeader& header = layout.header;
  if (header.colorType == ColorType::Palette) {
    if (data.empty() || data.size() > layout.paletteSize) {
      return;
    }
    for (std::size_t i = 0; i < data.size(); ++i) {
      layout.palette[i][3] = data[i];
    }
    layout.hasTransparency = true;
    return;
  }

  const bool hasKey = header.colorType == ColorType::Gray || header.colorType == ColorType::Rgb;
  if (!hasKey || data.size() != header.channels() * 2u) {
    return;
  }
  std::array<std::uint32_t, 3> color{};
  for (std::size_t i = 0; i < header.channels(); ++i) {
    // SPEC: PNG 3, section 11.3.1.1 (tRNS Transparency): below 16 bits, the bits above the bit
    // depth of the image are masked to 0.
    color[i] = ReadUint16(&data[i * 2u]) & ((1u << header.bitDepth) - 1u);
  }
  layout.transparentColor = color;
  layout.hasTransparency = true;
}

/// Adds a chunk between the header and the end of the image. \p position is the reader before it
/// returned \p chunk.
std::optional<Error> AddChunk(const Chunk& chunk, const ChunkReader& position,
                              ImageLayout& layout) {
  switch (chunk.type) {
    case kHeaderChunk: return Error::InvalidChunk;
    case kPaletteChunk: return AddPalette(chunk.data, layout);
    case kTransparencyChunk: AddTransparency(chunk.data, layout); return std::nullopt;
    case kImageDataChunk:
      if (layout.header.colorType == ColorType::Palette && layout.paletteSize == 0) {
        return Error::InvalidPalette;
      }
      if (!layout.imageData) {
        layout.imageData = position;
      }
      return std::nullopt;
    default:
      return (chunk.type & kAncillaryBit) != 0 ? std::nullopt
                                               : std::optional<Error>(Error::UnknownCriticalChunk);
  }
}

/// How much of a file \ref ReadLayout interprets.
enum class LayoutExtent : std::uint8_t {
  /// The chunks up to the first one of pixel data. Later ones only have to fit in the file.
  BeforeImageData,
  WholeFile,  //!< All chunks.
};

/// Reads the chunks after the header, up to the end of the image, and adds them to \p layout.
std::optional<Error> AddChunks(ChunkReader& reader, LayoutExtent extent, ImageLayout& layout) {
  while (true) {
    const ChunkReader position = reader;
    const std::optional<Chunk> chunk = reader.next();
    const bool isPastExtent = extent == LayoutExtent::BeforeImageData && layout.imageData;
    if (!chunk) {
      return isPastExtent && !reader.overrun() ? std::nullopt
                                               : std::optional<Error>(Error::InvalidChunk);
    }
    if (chunk->type == kImageEndChunk) {
      return std::nullopt;
    }
    if (isPastExtent) {
      continue;
    }
    if (const std::optional<Error> error = AddChunk(*chunk, position, layout)) {
      return error;
    }
  }
}

std::variant<ImageLayout, Error> ReadLayout(std::span<const std::uint8_t> encoded,
                                            LayoutExtent extent) {
  if (encoded.size() < kSignature.size() ||
      !std::equal(kSignature.begin(), kSignature.end(), encoded.begin())) {
    return Error::NotPng;
  }

  ChunkReader reader(encoded.subspan(kSignature.size()));
  const std::optional<Chunk> first = reader.next();
  if (!first || first->type != kHeaderChunk) {
    return Error::InvalidChunk;
  }
  const std::optional<ImageHeader> header = ReadImageHeader(first->data);
  if (!header) {
    return Error::InvalidHeader;
  }

  ImageLayout layout;
  layout.header = *header;
  if (const std::optional<Error> error = AddChunks(reader, extent, layout)) {
    return *error;
  }
  return layout;
}

/// Decompresses the pixel data directly from the chunks that hold it.
class ImageDataReader {
public:
  /// Reads the pixel data from \p chunks, all of which are in bounds.
  explicit ImageDataReader(const ChunkReader& chunks) : chunks_(chunks) {
    stream_.zalloc = &ImageDataReader::Allocate;
    stream_.zfree = &ImageDataReader::Free;
    stream_.opaque = this;
    isInitialized_ = inflateInit(&stream_) == Z_OK;
  }

  ~ImageDataReader() {
    if (isInitialized_) {
      inflateEnd(&stream_);
    }
  }

  ImageDataReader(const ImageDataReader&) = delete;
  ImageDataReader(ImageDataReader&&) = delete;
  ImageDataReader& operator=(const ImageDataReader&) = delete;
  ImageDataReader& operator=(ImageDataReader&&) = delete;

  /// Returns false if there was not enough memory. \ref read must then not be called.
  [[nodiscard]] bool isInitialized() const { return isInitialized_; }

  /// Returns the bytes that zlib has allocated.
  [[nodiscard]] std::size_t allocatedBytes() const { return allocatedBytes_; }

  /// Fills \p output with the next bytes. An error in the data after them is not reported.
  std::optional<Error> read(std::span<std::uint8_t> output) {
    stream_.next_out = output.data();
    stream_.avail_out = static_cast<uInt>(output.size());
    while (stream_.avail_out > 0) {
      if (stream_.avail_in == 0) {
        openNextChunk();
      }
      // INVARIANT: Call zlib even without more input. It can still hold output from a run that did
      // not fit in the previous row, and it returns an error if it makes no progress.
      const int status = inflate(&stream_, Z_NO_FLUSH);
      if (stream_.avail_out > 0 && status != Z_OK) {
        return status == Z_MEM_ERROR ? Error::OutOfMemory : Error::InvalidImageData;
      }
    }
    return std::nullopt;
  }

private:
  static voidpf Allocate(voidpf opaque, uInt items, uInt size) {
    static_cast<ImageDataReader*>(opaque)->allocatedBytes_ += std::size_t{items} * size;
    return std::calloc(items, size);
  }

  static void Free(voidpf /*opaque*/, voidpf address) { std::free(address); }

  /// Makes the next chunk of pixel data that is not empty the input, if there is one.
  void openNextChunk() {
    while (const std::optional<Chunk> chunk = chunks_.next()) {
      if (chunk->type == kImageDataChunk && !chunk->data.empty()) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): zlib does not modify its input.
        stream_.next_in = const_cast<Bytef*>(chunk->data.data());
        stream_.avail_in = static_cast<uInt>(chunk->data.size());
        return;
      }
    }
  }

  ChunkReader chunks_;
  z_stream stream_{};
  std::size_t allocatedBytes_ = 0;
  bool isInitialized_ = false;
};

/// Returns whichever of the bytes \p left, \p up and \p upLeft is closest to `left + up - upLeft`.
std::uint8_t PaethPredictor(std::uint8_t left, std::uint8_t up, std::uint8_t upLeft) {
  const int estimate = int{left} + int{up} - int{upLeft};
  const int leftDistance = std::abs(estimate - int{left});
  const int upDistance = std::abs(estimate - int{up});
  const int upLeftDistance = std::abs(estimate - int{upLeft});
  // SPEC: PNG 3, section 9.4 (Filter type 4: Paeth): ties are resolved in the order left, above,
  // upper left.
  if (leftDistance <= upDistance && leftDistance <= upLeftDistance) {
    return left;
  }
  return upDistance <= upLeftDistance ? up : upLeft;
}

/// Reverses a filter for one byte, whose value the filter predicted as \p prediction.
void AddPrediction(std::uint8_t& byte, unsigned prediction) {
  byte = static_cast<std::uint8_t>(byte + prediction);
}

/// Reverses the filter that predicts the average of the bytes to the left and above. The parameters
/// are those of \ref Unfilter.
void UnfilterAverage(std::span<std::uint8_t> row, std::span<const std::uint8_t> previous,
                     std::size_t distance) {
  for (std::size_t i = 0; i < distance; ++i) {
    AddPrediction(row[i], previous[i] / 2u);
  }
  for (std::size_t i = distance; i < row.size(); ++i) {
    AddPrediction(row[i], (unsigned{row[i - distance]} + unsigned{previous[i]}) / 2u);
  }
}

/// Reverses the filter that uses \ref PaethPredictor. The parameters are those of \ref Unfilter.
void UnfilterPaeth(std::span<std::uint8_t> row, std::span<const std::uint8_t> previous,
                   std::size_t distance) {
  for (std::size_t i = 0; i < distance; ++i) {
    AddPrediction(row[i], previous[i]);
  }
  for (std::size_t i = distance; i < row.size(); ++i) {
    AddPrediction(row[i], PaethPredictor(row[i - distance], previous[i], previous[i - distance]));
  }
}

/**
 * Reverses the filter of a row in place.
 *
 * @param filterType Filter type from the file.
 * @param row The filtered row, at least \p distance bytes.
 * @param previous The row above, already unfiltered, or zeros for the first row of a pass.
 * @param distance Distance to the byte that a filter treats as the one to the left.
 * @return False if the filter type is unknown.
 */
bool Unfilter(std::uint8_t filterType, std::span<std::uint8_t> row,
              std::span<const std::uint8_t> previous, std::size_t distance) {
  switch (filterType) {
    case 0: return true;
    case 1:
      for (std::size_t i = distance; i < row.size(); ++i) {
        AddPrediction(row[i], row[i - distance]);
      }
      return true;
    case 2:
      for (std::size_t i = 0; i < row.size(); ++i) {
        AddPrediction(row[i], previous[i]);
      }
      return true;
    case 3: UnfilterAverage(row, previous, distance); return true;
    case 4: UnfilterPaeth(row, previous, distance); return true;
    default: return false;
  }
}

/// Returns sample \p index of \p row at its full precision of \p bitDepth bits.
std::uint32_t SampleAt(const std::uint8_t* row, std::size_t index, unsigned bitDepth) {
  if (bitDepth == 16) {
    return ReadUint16(row + index * 2u);
  }
  if (bitDepth == 8) {
    return row[index];
  }
  const std::size_t bit = index * bitDepth;
  const unsigned shift = 8u - bitDepth - static_cast<unsigned>(bit % 8u);
  return (unsigned{row[bit / 8u]} >> shift) & ((1u << bitDepth) - 1u);
}

/// Returns true if pixel \p index of \p row has the color that the image marks as transparent.
bool IsTransparent(const ImageLayout& layout, const std::uint8_t* row, std::size_t index) {
  if (!layout.transparentColor) {
    return false;
  }
  const std::size_t channels = layout.header.channels();
  for (std::size_t i = 0; i < channels; ++i) {
    if (SampleAt(row, index * channels + i, layout.header.bitDepth) !=
        (*layout.transparentColor)[i]) {
      return false;
    }
  }
  return true;
}

/// Writes \p count pixels to \p output, \p step bytes apart. \p pixelAt returns each of them.
template <typename PixelAt>
void WritePixels(std::uint8_t* output, std::size_t count, std::size_t step,
                 const PixelAt& pixelAt) {
  for (std::size_t i = 0; i < count; ++i) {
    const Pixel pixel = pixelAt(i);
    std::copy(pixel.begin(), pixel.end(), output + i * step);
  }
}

/**
 * Converts an unfiltered row to RGBA. Samples of 16 bits are reduced to their first byte, which is
 * the high one.
 *
 * @param layout Format of the image.
 * @param row Samples of the row.
 * @param count Number of pixels in the row.
 * @param output Receives the first pixel.
 * @param step Distance between two pixels in the output, in bytes.
 */
void WriteRow(const ImageLayout& layout, const std::uint8_t* row, std::size_t count,
              std::uint8_t* output, std::size_t step) {
  const unsigned bitDepth = layout.header.bitDepth;
  const std::size_t sampleBytes = bitDepth / 8u;

  switch (layout.header.colorType) {
    case ColorType::Gray: {
      const unsigned scale = bitDepth < 8 ? 255u / ((1u << bitDepth) - 1u) : 1u;
      WritePixels(output, count, step, [&](std::size_t i) {
        const std::uint32_t sample = SampleAt(row, i, bitDepth);
        const auto gray = static_cast<std::uint8_t>(bitDepth == 16 ? sample >> 8 : sample * scale);
        const std::uint8_t alpha = IsTransparent(layout, row, i) ? 0 : 255;
        return Pixel{gray, gray, gray, alpha};
      });
      return;
    }
    case ColorType::Palette:
      WritePixels(output, count, step,
                  [&](std::size_t i) { return layout.palette[SampleAt(row, i, bitDepth)]; });
      return;
    case ColorType::GrayAlpha:
      WritePixels(output, count, step, [&](std::size_t i) {
        const std::uint8_t* pixel = row + i * 2u * sampleBytes;
        return Pixel{pixel[0], pixel[0], pixel[0], pixel[sampleBytes]};
      });
      return;
    case ColorType::Rgb:
      WritePixels(output, count, step, [&](std::size_t i) {
        const std::uint8_t* pixel = row + i * 3u * sampleBytes;
        const std::uint8_t alpha = IsTransparent(layout, row, i) ? 0 : 255;
        return Pixel{pixel[0], pixel[sampleBytes], pixel[2u * sampleBytes], alpha};
      });
      return;
    case ColorType::Rgba:
      WritePixels(output, count, step, [&](std::size_t i) {
        const std::uint8_t* pixel = row + i * 4u * sampleBytes;
        return Pixel{pixel[0], pixel[sampleBytes], pixel[2u * sampleBytes],
                     pixel[3u * sampleBytes]};
      });
      return;
  }
}

/// The pixels that one pass over the image stores, as a grid. Each start is less than its step.
struct Pass {
  std::uint32_t xStart = 0;
  std::uint32_t yStart = 0;
  std::uint32_t xStep = 1;
  std::uint32_t yStep = 1;
};

constexpr std::array<Pass, 1> kSinglePass = {{{0, 0, 1, 1}}};
constexpr std::array<Pass, 7> kAdam7Passes = {{
    {0, 0, 8, 8},
    {4, 0, 8, 8},
    {0, 4, 4, 8},
    {2, 0, 4, 4},
    {0, 2, 2, 4},
    {1, 0, 2, 2},
    {0, 1, 1, 2},
}};

/// Returns how many of \p length positions a pass stores.
std::uint32_t PassLength(std::uint32_t length, std::uint32_t start, std::uint32_t step) {
  return (length + step - 1u - start) / step;
}

/**
 * Decodes one pass.
 *
 * @param layout Format of the image.
 * @param pass Pass to decode.
 * @param imageData Pixel data, at the first row of the pass.
 * @param rows Memory for two rows of the whole width, each with its filter type.
 * @param rgba Output for the whole image.
 */
std::optional<Error> DecodePass(const ImageLayout& layout, const Pass& pass,
                                ImageDataReader& imageData, std::span<std::uint8_t> rows,
                                std::span<std::uint8_t> rgba) {
  const ImageHeader& header = layout.header;
  const std::uint32_t columnCount = PassLength(header.width, pass.xStart, pass.xStep);
  const std::uint32_t rowCount = PassLength(header.height, pass.yStart, pass.yStep);
  if (columnCount == 0) {
    return std::nullopt;
  }

  const std::size_t rowSize = 1u + header.rowBytes(columnCount);
  std::span<std::uint8_t> current = rows.first(rowSize);
  std::span<std::uint8_t> previous = rows.last(rowSize);
  std::fill(previous.begin(), previous.end(), std::uint8_t{0});
  for (std::uint32_t row = 0; row < rowCount; ++row) {
    if (const std::optional<Error> error = imageData.read(current)) {
      return error;
    }
    if (!Unfilter(current[0], current.subspan(1), previous.subspan(1), header.filterDistance())) {
      return Error::InvalidImageData;
    }
    const std::size_t y = pass.yStart + std::size_t{row} * pass.yStep;
    const std::size_t offset = (y * header.width + pass.xStart) * 4u;
    WriteRow(layout, current.data() + 1, columnCount, rgba.data() + offset,
             std::size_t{pass.xStep} * 4u);
    std::swap(current, previous);
  }
  return std::nullopt;
}

}  // namespace

std::variant<PngDecoder::Size, PngDecoder::Error> PngDecoder::ReadSize(
    std::span<const std::uint8_t> encoded) {
  const std::variant<ImageLayout, Error> layout =
      ReadLayout(encoded, LayoutExtent::BeforeImageData);
  if (const Error* error = std::get_if<Error>(&layout)) {
    return *error;
  }
  const ImageHeader& header = std::get<ImageLayout>(layout).header;
  return Size{header.width, header.height};
}

std::optional<PngDecoder::Error> PngDecoder::Decode(std::span<const std::uint8_t> encoded,
                                                    std::span<std::uint8_t> rgba,
                                                    std::size_t* workingBytesForTesting) {
  const std::variant<ImageLayout, Error> parsed = ReadLayout(encoded, LayoutExtent::WholeFile);
  if (const Error* error = std::get_if<Error>(&parsed)) {
    return *error;
  }
  const ImageLayout& layout = std::get<ImageLayout>(parsed);
  const ImageHeader& header = layout.header;
  if (!layout.imageData) {
    return Error::InvalidChunk;
  }
  // INVARIANT: Compare in 64 bits before any allocation or write. This keeps the output in bounds,
  // and the rows no larger than what the caller admitted explains.
  if (std::uint64_t{header.width} * header.height * 4u != rgba.size()) {
    return Error::OutputSizeMismatch;
  }

  std::vector<std::uint8_t> rows((1u + header.rowBytes(header.width)) * 2u);
  ImageDataReader imageData(*layout.imageData);
  if (!imageData.isInitialized()) {
    return Error::OutOfMemory;
  }

  const std::span<const Pass> passes =
      header.interlaced ? std::span<const Pass>(kAdam7Passes) : std::span<const Pass>(kSinglePass);
  std::optional<Error> error;
  for (const Pass& pass : passes) {
    error = DecodePass(layout, pass, imageData, rows, rgba);
    if (error) {
      break;
    }
  }
  if (workingBytesForTesting != nullptr) {
    *workingBytesForTesting = rows.size() + imageData.allocatedBytes();
  }
  return error;
}

}  // namespace donner
