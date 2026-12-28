#include "donner/base/encoding/JpegDecoder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace donner {
namespace {

using Error = JpegDecoder::Error;

/// Width and height of a block, in samples.
constexpr std::uint32_t kBlockSize = 8;
/// Samples or coefficients in a block.
constexpr std::size_t kBlockArea = 64;
/// Value of the samples that the file does not provide: the center of their range.
constexpr std::uint8_t kSampleCenter = 128;
constexpr std::size_t kMaxComponents = 4;
constexpr std::uint32_t kMaxSamplingFactor = 4;
/// Number of tables of each kind that a file can define at the same time.
constexpr std::size_t kTableSlots = 4;

constexpr std::uint8_t kMarkerPrefix = 0xFF;
constexpr std::uint8_t kTemporary = 0x01;
constexpr std::uint8_t kStartOfBaselineFrame = 0xC0;
constexpr std::uint8_t kStartOfSequentialFrame = 0xC1;
constexpr std::uint8_t kStartOfProgressiveFrame = 0xC2;
constexpr std::uint8_t kDefineHuffmanTables = 0xC4;
constexpr std::uint8_t kLastStartOfFrame = 0xCF;
constexpr std::uint8_t kFirstRestart = 0xD0;
constexpr std::uint8_t kLastRestart = 0xD7;
constexpr std::uint8_t kStartOfImage = 0xD8;
constexpr std::uint8_t kStartOfScan = 0xDA;
constexpr std::uint8_t kDefineQuantizationTables = 0xDB;
constexpr std::uint8_t kDefineNumberOfLines = 0xDC;
constexpr std::uint8_t kDefineRestartInterval = 0xDD;
constexpr std::uint8_t kDefineHierarchicalProgression = 0xDE;
constexpr std::uint8_t kFirstApplicationData = 0xE0;
constexpr std::uint8_t kAdobeApplicationData = 0xEE;
constexpr std::uint8_t kLastApplicationData = 0xEF;
constexpr std::uint8_t kComment = 0xFE;

/// Coefficients or dequantized coefficients of a block, in rows.
using Block = std::array<std::int16_t, kBlockArea>;

/// Divisors of the coefficients of a block, in rows.
using QuantizationTable = std::array<std::uint16_t, kBlockArea>;

/// Position in a \ref Block of each coefficient, in the zigzag order of the file.
constexpr std::array<std::uint8_t, kBlockArea> kBlockIndexFromZigzag = {
    0,  1,  8,  16, 9,  2,  3,  10,  //
    17, 24, 32, 25, 18, 11, 4,  5,   //
    12, 19, 26, 33, 40, 48, 41, 34,  //
    27, 20, 13, 6,  7,  14, 21, 28,  //
    35, 42, 49, 56, 57, 50, 43, 36,  //
    29, 22, 15, 23, 30, 37, 44, 51,  //
    58, 59, 52, 45, 38, 31, 39, 46,  //
    53, 60, 61, 54, 47, 55, 62, 63,
};

/// Returns true for the markers that separate the restart intervals of a scan.
constexpr bool IsRestartMarker(std::uint8_t marker) {
  return marker >= kFirstRestart && marker <= kLastRestart;
}

/// Returns true for the markers of the frame headers that \ref ImageReader reads.
constexpr bool IsSupportedFrameMarker(std::uint8_t marker) {
  return marker == kStartOfBaselineFrame || marker == kStartOfSequentialFrame ||
         marker == kStartOfProgressiveFrame;
}

/// Returns true for the markers of frame headers of lossless, hierarchical and arithmetic coding.
/// The marker of Huffman tables is in the same range, so callers have to check for it first.
constexpr bool IsUnsupportedFrameMarker(std::uint8_t marker) {
  return (marker > kStartOfProgressiveFrame && marker <= kLastStartOfFrame) ||
         marker == kDefineHierarchicalProgression;
}

/// Returns true for markers of segments that can precede any frame or scan header, and for those
/// that repeat the height of the image.
constexpr bool IsTableOrMiscellaneousMarker(std::uint8_t marker) {
  return marker == kDefineHuffmanTables || marker == kDefineQuantizationTables ||
         marker == kDefineRestartInterval || marker == kDefineNumberOfLines || marker == kComment ||
         (marker >= kFirstApplicationData && marker <= kLastApplicationData);
}

constexpr std::uint32_t DivideRoundingUp(std::uint32_t dividend, std::uint32_t divisor) {
  return (dividend + divisor - 1) / divisor;
}

/// Reads the parameters of a marker segment. Callers check \ref remaining before they read.
class SegmentReader {
public:
  explicit SegmentReader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

  std::size_t remaining() const { return bytes_.size(); }

  std::uint8_t readUint8() {
    const std::uint8_t value = bytes_[0];
    bytes_ = bytes_.subspan(1);
    return value;
  }

  std::uint16_t readUint16() {
    const std::uint32_t high = readUint8();
    return static_cast<std::uint16_t>((high << 8) | readUint8());
  }

  /// Reads \p count bytes. The result points into the encoded file.
  std::span<const std::uint8_t> readBytes(std::size_t count) {
    const std::span<const std::uint8_t> result = bytes_.first(count);
    bytes_ = bytes_.subspan(count);
    return result;
  }

private:
  std::span<const std::uint8_t> bytes_;
};

/// A code of a \ref HuffmanTable.
struct HuffmanCode {
  std::uint8_t length = 0;  //!< Number of bits.
  std::uint8_t symbol = 0;  //!< What the code stands for.
};

/// Decodes the symbols of a Huffman table.
class HuffmanTable {
public:
  static constexpr std::size_t kMaxCodeLength = 16;
  static constexpr std::size_t kMaxSymbols = 256;

  /**
   * Assigns codes to symbols. A table may use the code that consists of ones, which the
   * specification reserves but some encoders emit.
   *
   * @param counts Number of codes of each length from 1 to 16. The sum is at most 256.
   * @param symbols The symbols in the order of their codes, one for each code.
   * @return The table, or null if there are more codes of a length than can exist.
   */
  static std::optional<HuffmanTable> Create(std::span<const std::uint8_t> counts,
                                            std::span<const std::uint8_t> symbols) {
    HuffmanTable table;
    std::copy(symbols.begin(), symbols.end(), table.symbols_.begin());

    std::uint32_t code = 0;
    std::uint32_t index = 0;
    for (std::size_t length = 1; length <= kMaxCodeLength; ++length) {
      const std::uint32_t count = counts[length - 1];
      if (code + count > (1u << length)) {
        return std::nullopt;
      }

      table.indexOffsets_[length] = static_cast<int>(index) - static_cast<int>(code);
      if (length <= kLookupBits) {
        const std::size_t entriesPerCode = std::size_t{1} << (kLookupBits - length);
        for (std::uint32_t i = 0; i < count; ++i) {
          const HuffmanCode entry{static_cast<std::uint8_t>(length), symbols[index + i]};
          std::fill_n(
              table.lookup_.begin() + static_cast<std::ptrdiff_t>((code + i) * entriesPerCode),
              entriesPerCode, entry);
        }
      }

      code += count;
      index += count;
      table.limits_[length] = code << (kMaxCodeLength - length);
      code <<= 1;
    }
    return table;
  }

  /// Finds the code at the start of \p bits, which holds the next 16 bits of the image data. If
  /// there is none, the result is like that of libjpeg-turbo: the symbol 0 with 17 bits.
  HuffmanCode find(std::uint32_t bits) const {
    const HuffmanCode shortCode = lookup_[bits >> (kMaxCodeLength - kLookupBits)];
    if (shortCode.length != 0) {
      return shortCode;
    }
    for (std::size_t length = kLookupBits + 1; length <= kMaxCodeLength; ++length) {
      if (bits < limits_[length]) {
        // INVARIANT: Codes of each length follow the shorter ones without a gap, so the first limit
        // above the bits is that of an existing code. Otherwise this index could be out of range.
        const int index =
            static_cast<int>(bits >> (kMaxCodeLength - length)) + indexOffsets_[length];
        return {static_cast<std::uint8_t>(length), symbols_[static_cast<std::size_t>(index)]};
      }
    }
    return {static_cast<std::uint8_t>(kMaxCodeLength + 1), 0};
  }

  /// Returns true if every symbol is a number of bits up to 15, as in the tables for the first
  /// coefficient of blocks.
  bool hasOnlyBitCounts() const {
    return std::all_of(symbols_.begin(), symbols_.end(),
                       [](std::uint8_t symbol) { return symbol <= 15; });
  }

private:
  /// Codes up to this length are found with one lookup.
  static constexpr std::size_t kLookupBits = 9;

  /// The code that each sequence of \ref kLookupBits bits starts with. The length is zero if none
  /// or a longer one does.
  std::array<HuffmanCode, std::size_t{1} << kLookupBits> lookup_{};
  std::array<std::uint8_t, kMaxSymbols> symbols_{};
  /// For each length, the first 16 bits that are past the codes of this length.
  std::array<std::uint32_t, kMaxCodeLength + 1> limits_{};
  /// For each length, what to add to a code to get the index of its symbol.
  std::array<int, kMaxCodeLength + 1> indexOffsets_{};
};

/// Reads the bits of entropy-coded image data. Past the end of a segment, all bits are zero, and
/// \ref isPastEnd tells that they were read.
class EntropyReader {
public:
  /// Starts at \p position in the file \p encoded.
  EntropyReader(std::span<const std::uint8_t> encoded, std::size_t position)
      : encoded_(encoded), position_(position) {}

  /// Position in the file from which to search for the marker that ends the segment.
  std::size_t position() const { return position_; }

  /// Reads a symbol, as \ref HuffmanTable::find returns it.
  std::uint8_t readSymbol(const HuffmanTable& table) {
    ensureBits(HuffmanTable::kMaxCodeLength + 1);
    const HuffmanCode code = table.find(buffer_ >> (kBufferBits - HuffmanTable::kMaxCodeLength));
    skipBits(code.length);
    return code.symbol;
  }

  /// Reads an unsigned number of \p count bits, at most 15.
  int readBits(std::size_t count) {
    if (count == 0) {
      return 0;
    }
    ensureBits(count);
    const std::uint32_t value = buffer_ >> (kBufferBits - count);
    skipBits(count);
    return static_cast<int>(value);
  }

  /// Reads a signed number whose magnitude has exactly \p count bits, at most 15.
  int readSigned(std::size_t count) {
    if (count == 0) {
      return 0;
    }
    const int value = readBits(count);
    return value >= (1 << (count - 1)) ? value : value - ((1 << count) - 1);
  }

  /// Returns true if a result since the start of the restart interval has bits that are not in the
  /// file.
  bool isPastEnd() const { return bitCount_ < paddingBits_; }

  /// Moves past a restart marker. Returns false if a different marker or more data follows.
  bool skipRestartMarker() {
    ensureBits(kBufferBits - 8);
    if (!atMarker_ || !IsRestartMarker(encoded_[position_ + 1])) {
      return false;
    }
    position_ += 2;
    atMarker_ = false;
    buffer_ = 0;
    bitCount_ = 0;
    paddingBits_ = 0;
    return true;
  }

private:
  static constexpr std::size_t kBufferBits = 32;

  void ensureBits(std::size_t count) {
    if (bitCount_ >= count) {
      return;
    }
    while (bitCount_ <= kBufferBits - 8) {
      buffer_ |= std::uint32_t{nextByte()} << (kBufferBits - 8 - bitCount_);
      bitCount_ += 8;
    }
  }

  void skipBits(std::size_t count) {
    buffer_ <<= count;
    bitCount_ -= count;
  }

  std::uint8_t nextByte() {
    if (atMarker_ || position_ >= encoded_.size()) {
      paddingBits_ += 8;
      return 0;
    }
    const std::uint8_t byte = encoded_[position_];
    if (byte != kMarkerPrefix) {
      ++position_;
      return byte;
    }

    std::size_t next = position_ + 1;
    while (next < encoded_.size() && encoded_[next] == kMarkerPrefix) {
      ++next;
    }
    // SPEC: ITU-T T.81, section F.1.2.3 (Byte stuffing): a zero after the byte 0xFF is not part of
    // the data, and any other byte forms a marker.
    if (next < encoded_.size() && encoded_[next] != 0) {
      position_ = next - 1;
      atMarker_ = true;
      paddingBits_ += 8;
      return 0;
    }
    position_ = std::min(next + 1, encoded_.size());
    return kMarkerPrefix;
  }

  std::span<const std::uint8_t> encoded_;
  std::size_t position_;
  /// Whether \ref position_ is that of a marker.
  bool atMarker_ = false;
  /// The next bits, starting at the most significant one.
  std::uint32_t buffer_ = 0;
  std::size_t bitCount_ = 0;
  /// Zero bits added to \ref buffer_ after the last ones of the file. A scan can add them for as
  /// many blocks as the work limit allows, which needs more than 32 bits.
  std::uint64_t paddingBits_ = 0;
};

/**
 * One-dimensional inverse DCT, scaled by the square root of 8.
 *
 * The weights are those of the DCT times 4096, with the rounding of the integer DCT in the
 * reference software of the Independent JPEG Group at that precision.
 *
 * @tparam kShift Number of bits to remove from the results.
 * @param coefficients Input values, each in the range of a 16-bit integer.
 * @param offset Added to each result before the shift.
 */
template <int kShift>
std::array<int, kBlockSize> InverseDct1d(const std::array<int, kBlockSize>& coefficients,
                                         int offset) {
  constexpr std::size_t kHalf = kBlockSize / 2;
  constexpr std::array<std::array<int, kHalf>, kHalf> kOddWeights = {{
      {5683, 4816, 3219, 1131},
      {4816, -1129, -5681, -3218},
      {3219, -5681, 1132, 4816},
      {1131, -3218, 4816, -5680},
  }};

  const int sum = (coefficients[0] + coefficients[4]) * 4096 + offset;
  const int difference = (coefficients[0] - coefficients[4]) * 4096 + offset;
  const int outer = 5352 * coefficients[2] + 2217 * coefficients[6];
  const int inner = 2217 * coefficients[2] - 5350 * coefficients[6];
  const std::array<int, kHalf> even = {sum + outer, difference + inner, difference - inner,
                                       sum - outer};

  std::array<int, kBlockSize> result{};
  for (std::size_t i = 0; i < kHalf; ++i) {
    const std::array<int, kHalf>& weights = kOddWeights[i];
    const int odd = weights[0] * coefficients[1] + weights[1] * coefficients[3] +
                    weights[2] * coefficients[5] + weights[3] * coefficients[7];
    result[i] = (even[i] + odd) >> kShift;
    result[kBlockSize - 1 - i] = (even[i] - odd) >> kShift;
  }
  return result;
}

/**
 * Converts the dequantized coefficients of a block to samples.
 *
 * @param block The coefficients.
 * @param samples Receives the first sample; each following row is \p stride bytes further.
 * @param stride Distance between rows, in bytes.
 */
void InverseDct(const Block& block, std::uint8_t* samples, std::size_t stride) {
  constexpr int kColumnShift = 10;  //!< Keeps two more bits than the input.
  constexpr int kRowShift = 17;

  std::array<std::array<int, kBlockSize>, kBlockSize> rows{};
  for (std::size_t x = 0; x < kBlockSize; ++x) {
    std::array<int, kBlockSize> column{};
    bool isConstant = true;
    for (std::size_t y = 0; y < kBlockSize; ++y) {
      column[y] = block[y * kBlockSize + x];
      isConstant = isConstant && (y == 0 || column[y] == 0);
    }
    if (isConstant) {
      column.fill(column[0] * 4);
    } else {
      column = InverseDct1d<kColumnShift>(column, 1 << (kColumnShift - 1));
    }
    for (std::size_t y = 0; y < kBlockSize; ++y) {
      // INVARIANT: Damaged files can exceed the range of 16 bits, which valid ones do not. Without
      // the clamp, the sums for the rows could overflow.
      rows[y][x] = std::clamp<int>(column[y], std::numeric_limits<std::int16_t>::min(),
                                   std::numeric_limits<std::int16_t>::max());
    }
  }

  for (std::size_t y = 0; y < kBlockSize; ++y) {
    const std::array<int, kBlockSize> values =
        InverseDct1d<kRowShift>(rows[y], (kSampleCenter << kRowShift) + (1 << (kRowShift - 1)));
    for (std::size_t x = 0; x < kBlockSize; ++x) {
      samples[y * stride + x] = static_cast<std::uint8_t>(std::clamp(values[x], 0, 255));
    }
  }
}

/// A color component of the image.
struct Component {
  std::uint8_t id = 0;                   //!< Name that scan headers refer to.
  std::size_t quantizationSlot = 0;      //!< Slot of the quantization table.
  std::uint32_t horizontalSampling = 0;  //!< Horizontal sampling factor.
  std::uint32_t verticalSampling = 0;    //!< Vertical sampling factor.
  std::uint32_t horizontalScale = 0;     //!< Pixels per sample, horizontally.
  std::uint32_t verticalScale = 0;       //!< Pixels per sample, vertically.
  std::uint32_t width = 0;               //!< Samples per row, without padding.
  std::uint32_t height = 0;              //!< Rows of samples, without padding.
  std::uint32_t blocksWide = 0;          //!< Blocks per row that have at least one sample.
  std::uint32_t blocksHigh = 0;          //!< Rows of blocks that have at least one sample.

  std::vector<std::uint8_t> samples;  //!< Decoded samples of all blocks, in rows.
  /// Progressive images only: the quantized coefficients of each block.
  std::vector<Block> coefficients;
  /// Progressive images only: for each block, a bit for each zigzag index whose coefficient a scan
  /// has set to a value other than zero. The bit for the index 0 is not used.
  std::vector<std::uint64_t> nonZeroCoefficients;
  /// The quantization table, set by the first scan of the component.
  std::optional<QuantizationTable> quantization;

  /// Slot of the Huffman table for the first coefficient. Only valid if the scan needs it.
  std::size_t dcSlot = 0;
  /// Slot of the Huffman table for the other coefficients. Only valid if the scan needs it.
  std::size_t acSlot = 0;
  std::int16_t dcPrediction = 0;  //!< First coefficient of the previous block in the scan.

  std::uint64_t blockCount() const { return std::uint64_t{blocksWide} * blocksHigh; }

  std::size_t stride() const { return std::size_t{blocksWide} * kBlockSize; }

  /// Returns true unless the block only pads the image.
  bool contains(std::uint32_t blockX, std::uint32_t blockY) const {
    return blockX < blocksWide && blockY < blocksHigh;
  }

  std::uint8_t* blockSamples(std::uint32_t blockX, std::uint32_t blockY) {
    return samples.data() + blockY * kBlockSize * stride() + std::size_t{blockX} * kBlockSize;
  }

  /// Index in \ref coefficients and \ref nonZeroCoefficients.
  std::size_t blockIndex(std::uint32_t blockX, std::uint32_t blockY) const {
    return std::size_t{blockY} * blocksWide + blockX;
  }

  const std::uint8_t* sampleRow(std::uint32_t y) const { return samples.data() + y * stride(); }
};

/// Parameters of a scan. Those of the coefficients and bits are only used for progressive images,
/// and ignored in the headers of others, where some encoders write wrong values.
struct Scan {
  std::array<Component*, kMaxComponents> components{};  //!< Components in the scan.
  std::size_t componentCount = 0;                       //!< Number of \ref components.
  std::uint32_t unitsWide = 0;     //!< Groups of blocks (minimum coded units) per row.
  std::uint32_t unitsHigh = 0;     //!< Rows of units.
  std::size_t spectralStart = 0;   //!< First coefficient, in zigzag order.
  std::size_t spectralEnd = 0;     //!< Last coefficient, in zigzag order.
  bool isRefinement = false;       //!< Whether this adds a bit to values of earlier scans.
  std::uint32_t bitPosition = 0;   //!< Position of the lowest bit of the values.
  std::uint32_t restartUnits = 0;  //!< Units between restart markers, or zero.

  bool isInterleaved() const { return componentCount > 1; }

  bool contains(const Component* component) const {
    return std::find(components.begin(), components.end(), component) != components.end();
  }

  /// Blocks of \p component in each row of a unit.
  std::uint32_t unitBlocksWide(const Component& component) const {
    return isInterleaved() ? component.horizontalSampling : 1;
  }

  /// Rows of blocks of \p component in each unit.
  std::uint32_t unitBlocksHigh(const Component& component) const {
    return isInterleaved() ? component.verticalSampling : 1;
  }
};

using HuffmanTables = std::array<std::optional<HuffmanTable>, kTableSlots>;

/**
 * Decodes the blocks of one scan. All tables that the scan uses must be present.
 *
 * If the data ends early, the remaining samples of a sequential image and the remaining
 * coefficients of a progressive one keep their values. Damaged data is decoded like in
 * libjpeg-turbo, apart from the unit in which it ends, lost restart markers, and samples that are
 * far out of range.
 */
class ScanDecoder {
public:
  ScanDecoder(const Scan& scan, const HuffmanTables& dcTables, const HuffmanTables& acTables,
              EntropyReader& reader)
      : scan_(scan), dcTables_(dcTables), acTables_(acTables), reader_(reader) {}

  /// Decodes a scan of a sequential image.
  void decodeSequential() { decodeUnits(&ScanDecoder::decodeSequentialBlock); }

  /// Decodes a scan of a progressive image.
  void decodeProgressive() {
    if (scan_.spectralStart == 0) {
      decodeUnits(scan_.isRefinement ? &ScanDecoder::refineDc : &ScanDecoder::decodeDc);
    } else {
      decodeUnits(scan_.isRefinement ? &ScanDecoder::refineAc : &ScanDecoder::decodeAc);
    }
  }

  /// Number of blocks that were decoded, with padding.
  std::uint64_t visitedBlocks() const { return visitedBlocks_; }

private:
  /// Decodes a block at a position that is counted in blocks.
  using DecodeBlock = void (ScanDecoder::*)(Component&, std::uint32_t, std::uint32_t);

  void decodeUnits(DecodeBlock decodeBlock) {
    const std::uint32_t unitCount = scan_.unitsWide * scan_.unitsHigh;
    const std::uint32_t intervalUnits = scan_.restartUnits == 0 ? unitCount : scan_.restartUnits;
    for (std::uint32_t begin = 0; begin < unitCount; begin += intervalUnits) {
      if (begin != 0 && !reader_.skipRestartMarker()) {
        return;
      }
      startInterval();
      const std::uint32_t end = std::min(begin + intervalUnits, unitCount);
      for (std::uint32_t unit = begin; unit < end && !reader_.isPastEnd(); ++unit) {
        decodeUnit(decodeBlock, unit % scan_.unitsWide, unit / scan_.unitsWide);
      }
    }
  }

  /// Decodes the blocks of a unit up to the one in which the data ends.
  void decodeUnit(DecodeBlock decodeBlock, std::uint32_t unitX, std::uint32_t unitY) {
    for (std::size_t i = 0; i < scan_.componentCount; ++i) {
      Component& component = *scan_.components[i];
      const std::uint32_t blocksWide = scan_.unitBlocksWide(component);
      const std::uint32_t blocksHigh = scan_.unitBlocksHigh(component);
      for (std::uint32_t y = 0; y < blocksHigh; ++y) {
        for (std::uint32_t x = 0; x < blocksWide; ++x) {
          (this->*decodeBlock)(component, unitX * blocksWide + x, unitY * blocksHigh + y);
          ++visitedBlocks_;
          if (reader_.isPastEnd()) {
            return;
          }
        }
      }
    }
  }

  void startInterval() {
    endOfBandRun_ = 0;
    for (std::size_t i = 0; i < scan_.componentCount; ++i) {
      scan_.components[i]->dcPrediction = 0;
    }
  }

  /// Reads the first coefficient of a block. A sum that is out of range wraps to 16 bits.
  std::int16_t readDc(Component& component) {
    const std::size_t bits = reader_.readSymbol(*dcTables_[component.dcSlot]);
    component.dcPrediction =
        static_cast<std::int16_t>(component.dcPrediction + reader_.readSigned(bits));
    return component.dcPrediction;
  }

  void decodeSequentialBlock(Component& component, std::uint32_t blockX, std::uint32_t blockY) {
    const QuantizationTable& quantization = *component.quantization;
    Block block{};
    block[0] = static_cast<std::int16_t>(readDc(component) * int{quantization[0]});

    const HuffmanTable& table = *acTables_[component.acSlot];
    for (std::size_t k = 1; k < kBlockArea; ++k) {
      const std::uint8_t symbol = reader_.readSymbol(table);
      const std::size_t zeros = ZeroCount(symbol);
      const std::size_t bits = MagnitudeBits(symbol);
      if (bits == 0 && zeros != kLongZeroRun) {
        break;
      }
      k += zeros;
      if (bits != 0) {
        const std::size_t index = kBlockIndexFromZigzag[ClampToBlock(k)];
        block[index] =
            static_cast<std::int16_t>(reader_.readSigned(bits) * int{quantization[index]});
      }
    }

    // SPEC: ITU-T T.81, section A.2.4 (Completion of partial MCU): the decoder removes the samples
    // that only complete a unit.
    if (!reader_.isPastEnd() && component.contains(blockX, blockY)) {
      InverseDct(block, component.blockSamples(blockX, blockY), component.stride());
    }
  }

  void decodeDc(Component& component, std::uint32_t blockX, std::uint32_t blockY) {
    const int value = readDc(component) * (1 << scan_.bitPosition);
    if (!reader_.isPastEnd() && component.contains(blockX, blockY)) {
      component.coefficients[component.blockIndex(blockX, blockY)][0] =
          static_cast<std::int16_t>(value);
    }
  }

  void refineDc(Component& component, std::uint32_t blockX, std::uint32_t blockY) {
    const int bit = reader_.readBits(1) << scan_.bitPosition;
    if (component.contains(blockX, blockY)) {
      std::int16_t& dc = component.coefficients[component.blockIndex(blockX, blockY)][0];
      dc = static_cast<std::int16_t>(dc | bit);
    }
  }

  void decodeAc(Component& component, std::uint32_t blockX, std::uint32_t blockY) {
    if (endOfBandRun_ > 0) {
      --endOfBandRun_;
      return;
    }

    const std::size_t blockIndex = component.blockIndex(blockX, blockY);
    const HuffmanTable& table = *acTables_[component.acSlot];
    for (std::size_t k = scan_.spectralStart; k <= scan_.spectralEnd; ++k) {
      const std::uint8_t symbol = reader_.readSymbol(table);
      const std::size_t zeros = ZeroCount(symbol);
      const std::size_t bits = MagnitudeBits(symbol);
      if (bits == 0 && zeros != kLongZeroRun) {
        endOfBandRun_ = readEndOfBandRun(zeros) - 1;
        return;
      }
      const int value = reader_.readSigned(bits);
      if (reader_.isPastEnd()) {
        return;
      }
      k += zeros;
      if (bits != 0) {
        SetCoefficient(component, blockIndex, k, value * (1 << scan_.bitPosition));
      }
    }
  }

  void refineAc(Component& component, std::uint32_t blockX, std::uint32_t blockY) {
    const std::size_t blockIndex = component.blockIndex(blockX, blockY);
    Block& block = component.coefficients[blockIndex];
    const std::uint64_t& nonZero = component.nonZeroCoefficients[blockIndex];
    const int bit = 1 << scan_.bitPosition;
    std::size_t k = scan_.spectralStart;

    while (endOfBandRun_ == 0 && k <= scan_.spectralEnd) {
      const std::uint8_t symbol = reader_.readSymbol(*acTables_[component.acSlot]);
      const std::size_t zeros = ZeroCount(symbol);
      const std::size_t bits = MagnitudeBits(symbol);
      if (bits == 0 && zeros != kLongZeroRun) {
        endOfBandRun_ = readEndOfBandRun(zeros);
        break;
      }

      const int newValue = bits == 0 ? 0 : (reader_.readBits(1) != 0 ? bit : -bit);
      if (reader_.isPastEnd()) {
        return;
      }
      k = refineUpToNewValue(block, nonZero, k, zeros);
      if (newValue != 0) {
        SetCoefficient(component, blockIndex, k, newValue);
      }
      ++k;
    }

    if (endOfBandRun_ > 0) {
      refineRestOfBand(block, nonZero, k);
      --endOfBandRun_;
    }
  }

  /**
   * Refines the coefficients of a block that are not zero, up to the position of a new one.
   *
   * @param block The block.
   * @param nonZero A bit for each coefficient of the block that is not zero.
   * @param k First zigzag index.
   * @param zeros Number of zeros to skip before the position of the new coefficient.
   * @return The position, which is past the band if that has fewer zeros.
   */
  std::size_t refineUpToNewValue(Block& block, std::uint64_t nonZero, std::size_t k,
                                 std::size_t zeros) {
    for (; k <= scan_.spectralEnd; ++k) {
      if (((nonZero >> k) & 1u) != 0) {
        refineCoefficient(block[kBlockIndexFromZigzag[k]]);
      } else if (zeros > 0) {
        --zeros;
      } else {
        break;
      }
    }
    return k;
  }

  /// Refines the coefficients of \p block that are not zero, from the zigzag index \p k to the end
  /// of the band. \p nonZero has a bit for each of them.
  void refineRestOfBand(Block& block, std::uint64_t nonZero, std::size_t k) {
    // INVARIANT: A run costs a few bits for up to 32767 blocks. The work for each has to depend on
    // the coefficients that the file provides a bit for, and not on the length of the band.
    const std::uint64_t fromK = ~std::uint64_t{0} << k;
    const std::uint64_t upToEnd = ~std::uint64_t{0} >> (kBlockArea - 1 - scan_.spectralEnd);
    for (std::uint64_t rest = nonZero & fromK & upToEnd; rest != 0; rest &= rest - 1) {
      const auto index = static_cast<std::size_t>(std::countr_zero(rest));
      refineCoefficient(block[kBlockIndexFromZigzag[index]]);
    }
  }

  /// Sets the coefficient at the zigzag index \p k, or the last one if \p k is past the block.
  static void SetCoefficient(Component& component, std::size_t blockIndex, std::size_t k,
                             int value) {
    const std::size_t index = ClampToBlock(k);
    const auto coefficient = static_cast<std::int16_t>(value);
    component.coefficients[blockIndex][kBlockIndexFromZigzag[index]] = coefficient;
    const std::uint64_t mask = std::uint64_t{1} << index;
    std::uint64_t& nonZero = component.nonZeroCoefficients[blockIndex];
    nonZero = coefficient != 0 ? nonZero | mask : nonZero & ~mask;
  }

  /// Reads whether \p coefficient has the magnitude bit of this scan, and adds it unless it is set.
  /// The result is never zero.
  void refineCoefficient(std::int16_t& coefficient) {
    const int bit = 1 << scan_.bitPosition;
    if (reader_.readBits(1) != 0 && (coefficient & bit) == 0) {
      coefficient = static_cast<std::int16_t>(coefficient + (coefficient > 0 ? bit : -bit));
    }
  }

  /// Reads the number of blocks, including this one, that have no more new coefficients.
  int readEndOfBandRun(std::size_t extraBits) {
    return (1 << extraBits) + reader_.readBits(extraBits);
  }

  /// Zeros in a symbol without a value that means 16 zeros, and not the end of the block.
  static constexpr std::size_t kLongZeroRun = 15;

  /// Zeros before the coefficient that \p symbol describes.
  static std::size_t ZeroCount(std::uint8_t symbol) { return std::size_t{symbol} >> 4; }

  /// Size of the coefficient that \p symbol describes, in bits.
  static std::size_t MagnitudeBits(std::uint8_t symbol) { return std::size_t{symbol} & 15u; }

  /// Returns \p k, or the last zigzag index of a block if \p k is past it.
  static std::size_t ClampToBlock(std::size_t k) {
    // INVARIANT: A damaged run of zeros can go past the end of the block. Without the limit, this
    // would write out of bounds.
    return std::min(k, kBlockArea - 1);
  }

  const Scan& scan_;
  const HuffmanTables& dcTables_;
  const HuffmanTables& acTables_;
  EntropyReader& reader_;
  /// Blocks that are left without new coefficients in this scan.
  int endOfBandRun_ = 0;
  std::uint64_t visitedBlocks_ = 0;
};

/**
 * Interpolates \p width samples to rows of the same width at half the distance.
 *
 * The rounding of this and the next functions is that of libjpeg-turbo. For neighbors on opposite
 * sides, values halfway between two integers are rounded in opposite directions.
 *
 * @param nearRow Samples with a weight of 3/4.
 * @param farRow Samples with a weight of 1/4.
 * @param width Number of samples.
 * @param bias Added to four times each result before it is rounded down: 1 if \p farRow is above
 *   \p nearRow, and 2 if it is below.
 * @param result Receives the samples.
 */
void InterpolateVertically(const std::uint8_t* nearRow, const std::uint8_t* farRow,
                           std::size_t width, int bias, std::uint8_t* result) {
  for (std::size_t x = 0; x < width; ++x) {
    result[x] = static_cast<std::uint8_t>((3 * nearRow[x] + farRow[x] + bias) >> 2);
  }
}

/// Interpolates \p width samples to twice as many.
void InterpolateHorizontally(const std::uint8_t* row, std::size_t width, std::uint8_t* result) {
  result[0] = row[0];
  result[2 * width - 1] = row[width - 1];
  for (std::size_t x = 1; x < width; ++x) {
    const int left = row[x - 1];
    const int right = row[x];
    result[2 * x - 1] = static_cast<std::uint8_t>((3 * left + right + 2) >> 2);
    result[2 * x] = static_cast<std::uint8_t>((3 * right + left + 1) >> 2);
  }
}

/// Interpolates \p width samples to twice as many, in rows at half the distance.
void InterpolateBothWays(const std::uint8_t* nearRow, const std::uint8_t* farRow, std::size_t width,
                         std::uint8_t* result) {
  int current = 3 * nearRow[0] + farRow[0];
  result[0] = static_cast<std::uint8_t>((4 * current + 8) >> 4);
  for (std::size_t x = 1; x < width; ++x) {
    const int previous = current;
    current = 3 * nearRow[x] + farRow[x];
    result[2 * x - 1] = static_cast<std::uint8_t>((3 * previous + current + 7) >> 4);
    result[2 * x] = static_cast<std::uint8_t>((3 * current + previous + 8) >> 4);
  }
  result[2 * width - 1] = static_cast<std::uint8_t>((4 * current + 7) >> 4);
}

/**
 * Scales a row of samples to the width of the image. Components with half the width or height are
 * interpolated between the centers of the samples. If a scale is 3 or 4, samples are repeated.
 *
 * @param component The component.
 * @param y Row in the image.
 * @param buffer Used for the result, unless the component has the size of the image. Holds at least
 *   the width of the component times its horizontal scale.
 * @return The scaled row, which points into \p component or \p buffer.
 */
const std::uint8_t* ScaleRow(const Component& component, std::uint32_t y,
                             std::vector<std::uint8_t>& buffer) {
  const std::size_t width = component.width;
  const std::uint32_t horizontalScale = component.horizontalScale;
  const std::uint32_t verticalScale = component.verticalScale;
  const std::uint32_t nearY = y / verticalScale;
  const std::uint8_t* nearRow = component.sampleRow(nearY);
  if (horizontalScale == 1 && verticalScale == 1) {
    return nearRow;
  }

  if (horizontalScale > 2 || verticalScale > 2) {
    for (std::size_t x = 0; x < width; ++x) {
      std::fill_n(buffer.data() + x * horizontalScale, horizontalScale, nearRow[x]);
    }
  } else if (verticalScale == 1) {
    InterpolateHorizontally(nearRow, width, buffer.data());
  } else {
    const std::uint32_t farY = y % 2 == 0
                                   ? (nearY == 0 ? 0 : nearY - 1)
                                   : std::min<std::uint32_t>(nearY + 1, component.height - 1);
    const std::uint8_t* farRow = component.sampleRow(farY);
    if (horizontalScale == 1) {
      InterpolateVertically(nearRow, farRow, width, y % 2 == 0 ? 1 : 2, buffer.data());
    } else {
      InterpolateBothWays(nearRow, farRow, width, buffer.data());
    }
  }
  return buffer.data();
}

/// Red, green and blue.
using Rgb = std::array<std::uint8_t, 3>;

/**
 * Converts a color with full-range samples, whose blue and red differences are centered at 128. The
 * factors are those of JFIF (1.402, 0.71414, 0.34414 and 1.772) times 4096. The part of green that
 * comes from the blue difference is rounded down to a multiple of 256.
 */
Rgb RgbFromYCbCr(std::uint8_t y, std::uint8_t cb, std::uint8_t cr) {
  constexpr int kRedFromCr = 5743;
  constexpr int kGreenFromCr = 2925;
  constexpr int kGreenFromCb = 1410;
  constexpr int kBlueFromCb = 7258;

  const int luma = y * 4096 + 2048;
  const int blueDifference = cb - 128;
  const int redDifference = cr - 128;
  const int greenFromBlueDifference = ((-kGreenFromCb * blueDifference) >> 8) * 256;

  const auto toSample = [](int value) {
    return static_cast<std::uint8_t>(std::clamp(value >> 12, 0, 255));
  };
  return {toSample(luma + kRedFromCr * redDifference),
          toSample(luma - kGreenFromCr * redDifference + greenFromBlueDifference),
          toSample(luma + kBlueFromCb * blueDifference)};
}

/// Returns the product of two values that stand for 0 to 1, rounded to the nearest value.
std::uint8_t MultiplyUnit(int a, int b) {
  const int product = a * b + 128;
  return static_cast<std::uint8_t>((product + (product >> 8)) >> 8);
}

/// Fills a row of RGBA pixels with the opaque colors that \p colorAt returns for each column.
template <typename ColorAt>
void WriteRow(std::span<std::uint8_t> row, ColorAt colorAt) {
  for (std::size_t x = 0; x < row.size() / 4; ++x) {
    const Rgb color = colorAt(x);
    row[4 * x] = color[0];
    row[4 * x + 1] = color[1];
    row[4 * x + 2] = color[2];
    row[4 * x + 3] = 255;
  }
}

/// Meaning of the components of an image.
enum class ColorModel : std::uint8_t {
  Gray,
  Rgb,
  YCbCr,
  Cmyk,  ///< Zero is full ink.
  Ycck,  ///< Like \ref Cmyk, with the first three components converted from RGB to YCbCr.
};

/// The state of one image while it is read.
class ImageReader {
public:
  explicit ImageReader(std::span<const std::uint8_t> encoded) : encoded_(encoded) {}

  /// Reads the file up to and including the frame header.
  std::optional<Error> readHeader() {
    if (encoded_.size() < 2 || encoded_[0] != kMarkerPrefix || encoded_[1] != kStartOfImage) {
      return Error::NotJpeg;
    }
    position_ = 2;

    while (const std::optional<std::uint8_t> marker = nextMarker()) {
      if (IsSupportedFrameMarker(*marker)) {
        isProgressive_ = *marker == kStartOfProgressiveFrame;
        return readFrameHeader();
      }
      if (IsTableOrMiscellaneousMarker(*marker)) {
        if (const std::optional<Error> error = readTableOrMiscellaneous(*marker)) {
          return error;
        }
      } else if (IsUnsupportedFrameMarker(*marker)) {
        return Error::UnsupportedFormat;
      } else {
        return Error::InvalidSegment;
      }
    }
    return Error::InvalidSegment;
  }

  /// The result of a successful \ref readHeader.
  JpegDecoder::Header header() const { return {width_, height_, workingBytes()}; }

  /// Decodes the rest of the file after a successful \ref readHeader.
  std::optional<Error> decode(std::span<std::uint8_t> rgba) {
    allocateBuffers();

    bool hasScan = false;
    while (const std::optional<std::uint8_t> marker = nextMarker()) {
      const bool isScan = *marker == kStartOfScan;
      if (!isScan && !IsTableOrMiscellaneousMarker(*marker)) {
        break;
      }
      if (const std::optional<Error> error =
              isScan ? readScan() : readTableOrMiscellaneous(*marker)) {
        if (!hasScan || *error == Error::TooMuchWork) {
          return error;
        }
        break;
      }
      hasScan = hasScan || isScan;
    }

    if (isProgressive_) {
      reconstructSamples();
    }
    writePixels(rgba);
    return std::nullopt;
  }

private:
  std::span<Component> components() { return std::span(components_).first(componentCount_); }
  std::span<const Component> components() const {
    return std::span(components_).first(componentCount_);
  }

  std::uint64_t workingBytes() const {
    std::uint64_t result = JpegDecoder::kFixedWorkingBytes;
    for (const Component& component : components()) {
      const std::uint64_t bytesPerBlock =
          kBlockArea + (isProgressive_ ? sizeof(Block) + sizeof(std::uint64_t) : 0);
      result += component.blockCount() * bytesPerBlock + rowBufferSize();
    }
    return result;
  }

  void allocateBuffers() {
    for (Component& component : components()) {
      const std::size_t blockCount = static_cast<std::size_t>(component.blockCount());
      component.samples.resize(blockCount * kBlockArea, kSampleCenter);
      if (isProgressive_) {
        component.coefficients.resize(blockCount);
        component.nonZeroCoefficients.resize(blockCount);
      }
    }
  }

  /// Bytes in a row of a component after \ref ScaleRow, which can go past the end of the image.
  std::size_t rowBufferSize() const { return std::size_t{width_} + kMaxSamplingFactor - 1; }

  /**
   * Moves past the next marker, and past any data before it. Skips markers without a meaning
   * between segments. Among them are restart markers, because those that separate the intervals of
   * a scan are read with the scan.
   *
   * @return The marker, or null at the end of the file.
   */
  std::optional<std::uint8_t> nextMarker() {
    while (encoded_.size() - position_ >= 2) {
      const std::uint8_t code = encoded_[position_ + 1];
      if (encoded_[position_] == kMarkerPrefix && code != 0 && code != kMarkerPrefix &&
          code != kTemporary && !IsRestartMarker(code)) {
        position_ += 2;
        return code;
      }
      ++position_;
    }
    return std::nullopt;
  }

  /// Reads the length of a segment and moves past the segment. Returns its parameters, which point
  /// into the encoded file, or null if the length is invalid.
  std::optional<std::span<const std::uint8_t>> readSegment() {
    constexpr std::size_t kLengthBytes = 2;
    const std::span<const std::uint8_t> rest = encoded_.subspan(position_);
    if (rest.size() < kLengthBytes) {
      return std::nullopt;
    }
    const std::size_t length = SegmentReader(rest).readUint16();
    if (length < kLengthBytes || length > rest.size()) {
      return std::nullopt;
    }
    position_ += length;
    return rest.subspan(kLengthBytes, length - kLengthBytes);
  }

  std::optional<Error> readTableOrMiscellaneous(std::uint8_t marker) {
    const std::optional<std::span<const std::uint8_t>> segment = readSegment();
    if (!segment) {
      return Error::InvalidSegment;
    }
    switch (marker) {
      case kDefineHuffmanTables: return readHuffmanTables(SegmentReader(*segment));
      case kDefineQuantizationTables: return readQuantizationTables(SegmentReader(*segment));
      case kDefineRestartInterval:
        if (segment->size() != 2) {
          return Error::InvalidSegment;
        }
        restartInterval_ = SegmentReader(*segment).readUint16();
        return std::nullopt;
      case kFirstApplicationData: readJfifSegment(*segment); return std::nullopt;
      case kAdobeApplicationData: readAdobeSegment(*segment); return std::nullopt;
      default: return std::nullopt;
    }
  }

  /// Reads a segment that is from JFIF if it starts with that name.
  void readJfifSegment(std::span<const std::uint8_t> segment) {
    constexpr std::size_t kMinBytes = 14;
    if (segment.size() >= kMinBytes && StartsWith(segment, {'J', 'F', 'I', 'F', '\0'})) {
      hasJfif_ = true;
    }
  }

  /// Reads a segment that is from Adobe if it starts with that name.
  void readAdobeSegment(std::span<const std::uint8_t> segment) {
    constexpr std::size_t kTransformOffset = 11;
    if (segment.size() > kTransformOffset && StartsWith(segment, {'A', 'd', 'o', 'b', 'e'})) {
      adobeTransform_ = segment[kTransformOffset];
    }
  }

  static bool StartsWith(std::span<const std::uint8_t> bytes,
                         std::initializer_list<std::uint8_t> prefix) {
    return bytes.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), bytes.begin());
  }

  std::optional<Error> readHuffmanTables(SegmentReader segment) {
    constexpr std::size_t kHeaderBytes = 1 + HuffmanTable::kMaxCodeLength;
    while (segment.remaining() > 0) {
      if (segment.remaining() < kHeaderBytes) {
        return Error::InvalidHuffmanTable;
      }
      const std::uint8_t destination = segment.readUint8();
      const std::size_t tableClass = destination >> 4;
      const std::size_t slot = destination & 15u;
      const std::span<const std::uint8_t> counts = segment.readBytes(HuffmanTable::kMaxCodeLength);
      std::size_t symbolCount = 0;
      for (const std::uint8_t count : counts) {
        symbolCount += count;
      }
      if (tableClass > 1 || slot >= kTableSlots || symbolCount > HuffmanTable::kMaxSymbols ||
          symbolCount > segment.remaining()) {
        return Error::InvalidHuffmanTable;
      }

      std::optional<HuffmanTable>& table = tableClass == 0 ? dcTables_[slot] : acTables_[slot];
      table = HuffmanTable::Create(counts, segment.readBytes(symbolCount));
      if (!table) {
        return Error::InvalidHuffmanTable;
      }
    }
    return std::nullopt;
  }

  std::optional<Error> readQuantizationTables(SegmentReader segment) {
    while (segment.remaining() > 0) {
      const std::uint8_t destination = segment.readUint8();
      const std::size_t bytesPerValue = (destination >> 4) + 1u;
      const std::size_t slot = destination & 15u;
      if (bytesPerValue > 2 || slot >= kTableSlots ||
          segment.remaining() < bytesPerValue * kBlockArea) {
        return Error::InvalidQuantizationTable;
      }
      QuantizationTable& table = quantizationTables_[slot].emplace();
      for (const std::uint8_t index : kBlockIndexFromZigzag) {
        table[index] = bytesPerValue == 2 ? segment.readUint16() : segment.readUint8();
      }
    }
    return std::nullopt;
  }

  std::optional<Error> readFrameHeader() {
    constexpr std::size_t kFixedBytes = 6;
    constexpr std::size_t kBytesPerComponent = 3;
    const std::optional<std::span<const std::uint8_t>> bytes = readSegment();
    if (!bytes || bytes->size() < kFixedBytes) {
      return Error::InvalidFrame;
    }

    SegmentReader segment(*bytes);
    const std::uint8_t bitsPerSample = segment.readUint8();
    height_ = segment.readUint16();
    width_ = segment.readUint16();
    componentCount_ = segment.readUint8();
    if (bitsPerSample != 8 || !IsSupportedComponentCount(componentCount_)) {
      componentCount_ = 0;
      return Error::UnsupportedFormat;
    }
    if (width_ == 0 || segment.remaining() != componentCount_ * kBytesPerComponent) {
      return Error::InvalidFrame;
    }
    if (height_ == 0) {
      return Error::UnsupportedFormat;
    }

    if (!readFrameComponents(segment)) {
      return Error::InvalidFrame;
    }
    return layOutComponents();
  }

  static bool IsSupportedComponentCount(std::size_t count) {
    return count == 1 || count == 3 || count == 4;
  }

  /// Reads what the frame header says about each component. Returns false if a value is invalid.
  bool readFrameComponents(SegmentReader& segment) {
    for (Component& component : components()) {
      component.id = segment.readUint8();
      const std::uint8_t sampling = segment.readUint8();
      component.horizontalSampling = sampling >> 4;
      component.verticalSampling = sampling & 15u;
      component.quantizationSlot = segment.readUint8();
      if (component.horizontalSampling == 0 || component.horizontalSampling > kMaxSamplingFactor ||
          component.verticalSampling == 0 || component.verticalSampling > kMaxSamplingFactor ||
          component.quantizationSlot >= kTableSlots) {
        return false;
      }
    }
    return true;
  }

  /// Calculates the sizes of the components and of the units of interleaved scans.
  std::optional<Error> layOutComponents() {
    std::uint32_t maxHorizontalSampling = 1;
    std::uint32_t maxVerticalSampling = 1;
    for (const Component& component : components()) {
      maxHorizontalSampling = std::max(maxHorizontalSampling, component.horizontalSampling);
      maxVerticalSampling = std::max(maxVerticalSampling, component.verticalSampling);
    }

    unitsWide_ = DivideRoundingUp(width_, maxHorizontalSampling * kBlockSize);
    unitsHigh_ = DivideRoundingUp(height_, maxVerticalSampling * kBlockSize);
    for (Component& component : components()) {
      if (maxHorizontalSampling % component.horizontalSampling != 0 ||
          maxVerticalSampling % component.verticalSampling != 0) {
        return Error::UnsupportedFormat;
      }
      component.horizontalScale = maxHorizontalSampling / component.horizontalSampling;
      component.verticalScale = maxVerticalSampling / component.verticalSampling;
      component.width = DivideRoundingUp(width_, component.horizontalScale);
      component.height = DivideRoundingUp(height_, component.verticalScale);
      component.blocksWide = DivideRoundingUp(component.width, kBlockSize);
      component.blocksHigh = DivideRoundingUp(component.height, kBlockSize);
      blocksPerPass_ += std::uint64_t{unitsWide_} * unitsHigh_ * component.horizontalSampling *
                        component.verticalSampling;
    }
    return std::nullopt;
  }

  /// Reads the header of a scan and then its image data.
  std::optional<Error> readScan() {
    Scan scan;
    if (const std::optional<Error> error = readScanHeader(scan)) {
      return error;
    }
    if (const std::optional<Error> error = prepareTables(scan)) {
      return error;
    }

    EntropyReader reader(encoded_, position_);
    ScanDecoder decoder(scan, dcTables_, acTables_, reader);
    if (isProgressive_) {
      decoder.decodeProgressive();
    } else {
      decoder.decodeSequential();
    }
    position_ = reader.position();

    // INVARIANT: A few bytes are enough for a scan that visits every block of the image. A small
    // file with many scans would otherwise take almost unlimited time.
    visitedBlocks_ += decoder.visitedBlocks();
    const std::uint32_t maxPasses =
        isProgressive_ ? JpegDecoder::kMaxProgressivePasses : JpegDecoder::kMaxSequentialPasses;
    if (visitedBlocks_ > blocksPerPass_ * maxPasses) {
      return Error::TooMuchWork;
    }
    return std::nullopt;
  }

  std::optional<Error> readScanHeader(Scan& scan) {
    constexpr std::size_t kFixedBytes = 4;
    constexpr std::size_t kBytesPerComponent = 2;
    const std::optional<std::span<const std::uint8_t>> bytes = readSegment();
    if (!bytes || bytes->size() < kFixedBytes) {
      return Error::InvalidScan;
    }

    SegmentReader segment(*bytes);
    scan.componentCount = segment.readUint8();
    if (scan.componentCount == 0 || scan.componentCount > componentCount_ ||
        bytes->size() != kFixedBytes + scan.componentCount * kBytesPerComponent) {
      return Error::InvalidScan;
    }
    if (!readScanComponents(segment, scan) || (isProgressive_ && !ReadProgression(segment, scan))) {
      return Error::InvalidScan;
    }

    scan.unitsWide = scan.isInterleaved() ? unitsWide_ : scan.components[0]->blocksWide;
    scan.unitsHigh = scan.isInterleaved() ? unitsHigh_ : scan.components[0]->blocksHigh;
    scan.restartUnits = restartInterval_;
    return std::nullopt;
  }

  /// Reads the names and Huffman tables of the components in \p scan. Returns false if the frame
  /// does not have them.
  bool readScanComponents(SegmentReader& segment, Scan& scan) {
    for (std::size_t i = 0; i < scan.componentCount; ++i) {
      const std::uint8_t id = segment.readUint8();
      const std::uint8_t slots = segment.readUint8();
      Component* component = findComponent(id, i);
      if (component == nullptr || scan.contains(component)) {
        return false;
      }
      component->dcSlot = slots >> 4;
      component->acSlot = slots & 15u;
      scan.components[i] = component;
    }
    return true;
  }

  /// Reads which coefficients and bits \p scan of a progressive image provides. Returns false if
  /// they are invalid.
  static bool ReadProgression(SegmentReader& segment, Scan& scan) {
    scan.spectralStart = segment.readUint8();
    scan.spectralEnd = segment.readUint8();
    const std::uint8_t bitPositions = segment.readUint8();
    const std::uint32_t previousBitPosition = bitPositions >> 4;
    scan.isRefinement = previousBitPosition != 0;
    scan.bitPosition = bitPositions & 15u;

    // SPEC: ITU-T T.81, section B.2.3 (Scan header syntax): in Table B.3, neither bit position is
    // above 13, the last coefficient is not before the first, and it is 0 if the first is 0.
    constexpr std::uint32_t kMaxBitPosition = 13;
    return previousBitPosition <= kMaxBitPosition && scan.bitPosition <= kMaxBitPosition &&
           scan.spectralEnd < kBlockArea &&
           (scan.spectralStart == 0
                ? scan.spectralEnd == 0
                : scan.spectralStart <= scan.spectralEnd && !scan.isInterleaved());
  }

  /**
   * Finds the component that a scan header refers to. Like libjpeg-turbo, starts at the position in
   * the scan. The components of a scan are in the order of the frame, so this finds the right ones
   * if the frame has several with the same name.
   *
   * @param id Name of the component.
   * @param position Number of components before this one in the scan.
   * @return The component, or null if there is none.
   */
  Component* findComponent(std::uint8_t id, std::size_t position) {
    for (Component& component : components().subspan(position)) {
      if (component.id == id) {
        return &component;
      }
    }
    return nullptr;
  }

  /// Returns the table in \p slot, or null if there is no such table.
  static const HuffmanTable* FindTable(const HuffmanTables& tables, std::size_t slot) {
    return slot < tables.size() && tables[slot] ? &*tables[slot] : nullptr;
  }

  /// Checks that the file has defined the tables that \p scan uses, and keeps the quantization
  /// tables of components that had no scan before.
  std::optional<Error> prepareTables(const Scan& scan) {
    for (std::size_t i = 0; i < scan.componentCount; ++i) {
      Component& component = *scan.components[i];
      if (!component.quantization) {
        component.quantization = quantizationTables_[component.quantizationSlot];
      }
      if (!component.quantization) {
        return Error::MissingTable;
      }
      if (const std::optional<Error> error = checkHuffmanTables(scan, component)) {
        return error;
      }
    }
    return std::nullopt;
  }

  /// Checks the Huffman tables that \p scan uses for \p component.
  std::optional<Error> checkHuffmanTables(const Scan& scan, const Component& component) const {
    const bool usesDcTable = scan.spectralStart == 0 && !scan.isRefinement;
    const bool usesAcTable = !isProgressive_ || scan.spectralStart != 0;
    const HuffmanTable* dcTable = FindTable(dcTables_, component.dcSlot);
    if ((usesDcTable && dcTable == nullptr) ||
        (usesAcTable && FindTable(acTables_, component.acSlot) == nullptr)) {
      return Error::MissingTable;
    }
    if (usesDcTable && !dcTable->hasOnlyBitCounts()) {
      return Error::InvalidHuffmanTable;
    }
    return std::nullopt;
  }

  /// Converts the coefficients of a progressive image to samples. Those of a component without a
  /// scan are zero, which is the center of the range of a sample.
  void reconstructSamples() {
    for (Component& component : components()) {
      const QuantizationTable quantization = component.quantization.value_or(QuantizationTable{});
      for (std::uint32_t blockY = 0; blockY < component.blocksHigh; ++blockY) {
        for (std::uint32_t blockX = 0; blockX < component.blocksWide; ++blockX) {
          Block block = component.coefficients[component.blockIndex(blockX, blockY)];
          for (std::size_t i = 0; i < kBlockArea; ++i) {
            block[i] = static_cast<std::int16_t>(block[i] * int{quantization[i]});
          }
          InverseDct(block, component.blockSamples(blockX, blockY), component.stride());
        }
      }
    }
  }

  /// Returns the meaning of the components, by the rules of libjpeg-turbo.
  ColorModel colorModel() const {
    if (componentCount_ == 1) {
      return ColorModel::Gray;
    }
    constexpr std::uint8_t kNoTransform = 0;
    if (componentCount_ == 4) {
      return adobeTransform_.value_or(kNoTransform) == kNoTransform ? ColorModel::Cmyk
                                                                    : ColorModel::Ycck;
    }
    if (hasJfif_) {
      return ColorModel::YCbCr;
    }
    const bool hasRgbNames =
        components_[0].id == 'R' && components_[1].id == 'G' && components_[2].id == 'B';
    const bool isRgb = adobeTransform_ ? *adobeTransform_ == kNoTransform : hasRgbNames;
    return isRgb ? ColorModel::Rgb : ColorModel::YCbCr;
  }

  void writePixels(std::span<std::uint8_t> rgba) const {
    std::array<std::vector<std::uint8_t>, kMaxComponents> buffers;
    for (std::size_t i = 0; i < componentCount_; ++i) {
      buffers[i].resize(rowBufferSize());
    }

    const ColorModel model = colorModel();
    const std::size_t rowBytes = std::size_t{width_} * 4;
    for (std::uint32_t y = 0; y < height_; ++y) {
      std::array<const std::uint8_t*, kMaxComponents> rows{};
      for (std::size_t i = 0; i < componentCount_; ++i) {
        rows[i] = ScaleRow(components_[i], y, buffers[i]);
      }

      const std::span<std::uint8_t> row = rgba.subspan(y * rowBytes, rowBytes);
      switch (model) {
        case ColorModel::Gray:
          WriteRow(row, [&rows](std::size_t x) { return Rgb{rows[0][x], rows[0][x], rows[0][x]}; });
          break;
        case ColorModel::Rgb:
          WriteRow(row, [&rows](std::size_t x) { return Rgb{rows[0][x], rows[1][x], rows[2][x]}; });
          break;
        case ColorModel::YCbCr:
          WriteRow(row, [&rows](std::size_t x) {
            return RgbFromYCbCr(rows[0][x], rows[1][x], rows[2][x]);
          });
          break;
        case ColorModel::Cmyk:
          WriteRow(row, [&rows](std::size_t x) {
            const int black = rows[3][x];
            return Rgb{MultiplyUnit(rows[0][x], black), MultiplyUnit(rows[1][x], black),
                       MultiplyUnit(rows[2][x], black)};
          });
          break;
        case ColorModel::Ycck:
          WriteRow(row, [&rows](std::size_t x) {
            const Rgb ink = RgbFromYCbCr(rows[0][x], rows[1][x], rows[2][x]);
            const int black = rows[3][x];
            return Rgb{MultiplyUnit(255 - ink[0], black), MultiplyUnit(255 - ink[1], black),
                       MultiplyUnit(255 - ink[2], black)};
          });
          break;
      }
    }
  }

  std::span<const std::uint8_t> encoded_;
  std::size_t position_ = 0;  //!< Position in the file after the last marker segment or scan.

  bool isProgressive_ = false;
  std::uint32_t width_ = 0;
  std::uint32_t height_ = 0;
  std::uint32_t unitsWide_ = 0;  //!< Units per row of an interleaved scan.
  std::uint32_t unitsHigh_ = 0;  //!< Rows of units of an interleaved scan.
  std::array<Component, kMaxComponents> components_;
  std::size_t componentCount_ = 0;

  HuffmanTables dcTables_;
  HuffmanTables acTables_;
  std::array<std::optional<QuantizationTable>, kTableSlots> quantizationTables_;
  std::uint32_t restartInterval_ = 0;  //!< Units between restart markers, or zero.

  bool hasJfif_ = false;                        //!< Whether there is a JFIF segment.
  std::optional<std::uint8_t> adobeTransform_;  //!< Color transform of the Adobe segment.

  std::uint64_t blocksPerPass_ = 0;  //!< Blocks of all components, with padding.
  std::uint64_t visitedBlocks_ = 0;  //!< Blocks that the scans so far have visited.
};

static_assert(sizeof(ImageReader) <= JpegDecoder::kFixedWorkingBytes);

}  // namespace

std::variant<JpegDecoder::Header, JpegDecoder::Error> JpegDecoder::ReadHeader(
    std::span<const std::uint8_t> encoded) {
  const auto reader = std::make_unique<ImageReader>(encoded);
  if (const std::optional<Error> error = reader->readHeader()) {
    return *error;
  }
  return reader->header();
}

std::optional<JpegDecoder::Error> JpegDecoder::Decode(std::span<const std::uint8_t> encoded,
                                                      std::span<std::uint8_t> rgba,
                                                      std::uint64_t maxWorkingBytes) {
  const auto reader = std::make_unique<ImageReader>(encoded);
  if (const std::optional<Error> error = reader->readHeader()) {
    return error;
  }
  const Header header = reader->header();
  if (rgba.size() != header.outputBytes()) {
    return Error::OutputSizeMismatch;
  }
  // INVARIANT: The address space is a limit too. It keeps every buffer size and index of the reader
  // in the range of a 32-bit std::size_t.
  constexpr auto kAddressSpace =
      static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max());
  if (header.workingBytes > std::min(maxWorkingBytes, kAddressSpace)) {
    return Error::WorkingMemoryExceeded;
  }
  return reader->decode(rgba);
}

}  // namespace donner
