#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/svg/resources/tests/ImageFuzzerUtils.h"

namespace donner::svg::tests {
namespace {

/// Most blocks of 8x8 samples in one file, which bounds the time to encode and decode it.
constexpr std::size_t kMaximumBlocks = kProductionBudget ? 1 << 16 : 5 << 12;

/// The same for a sequential file with one component and only averages, which takes less time for
/// each block. At the product's budget, this is enough for the largest image that it allows.
constexpr std::size_t kMaximumSimpleBlocks = kProductionBudget ? 1 << 18 : 5 << 12;

constexpr std::size_t kMaximumComponents = 4;

/// Quantized coefficients of 8x8 samples, in zigzag order.
using Block = std::array<std::int16_t, 64>;

/// What to multiply the coefficients of a \ref Block by.
using Quantizers = std::array<std::uint16_t, 64>;

/// What the components of a file are.
enum class ColorModel {
  Gray,
  Rgb,
  YCbCr,
  Cmyk,
  Ycck,  ///< CMYK whose first three components are converted from RGB to YCbCr.
};

/// The coding process of a file.
enum class Process {
  Baseline,
  ExtendedSequential,
  Progressive,
};

/// Which coefficients a file has.
enum class Content {
  Flat,    ///< One average for each component.
  DcOnly,  ///< An average for each block.
  Any,     ///< An average and some other coefficients for each block.
};

/// One component of an image.
struct Component {
  int id = 1;
  /// Sampling factors.
  int horizontal = 1;
  int vertical = 1;
  std::size_t quantizer = 0;
  /// Size of \ref blocks, a whole number of MCUs. Only the first \ref visibleColumns and \ref
  /// visibleRows have samples of the image.
  int columns = 0;
  int rows = 0;
  int visibleColumns = 0;
  int visibleRows = 0;
  /// Whether there is a sample for each pixel.
  bool fullResolution = true;
  /// Whether all blocks have the same average.
  bool flat = true;
  std::vector<Block> blocks;

  [[nodiscard]] const Block& block(int column, int row) const UTILS_LIFETIME_BOUND {
    return blocks[static_cast<std::size_t>(row) * static_cast<std::size_t>(columns) +
                  static_cast<std::size_t>(column)];
  }
};

/// The contents of a file, apart from how they are coded.
struct JpegImage {
  int width = 0;
  int height = 0;
  int mcuColumns = 0;
  int mcuRows = 0;
  Content content = Content::Flat;
  /// Whether there is a JFIF segment.
  bool jfif = false;
  /// The color transform of the Adobe segment, if there is one.
  std::optional<int> adobeTransform;
  /// Whether the quantizers take 16 bits each.
  bool wideQuantizers = false;
  std::vector<Quantizers> quantizers;
  std::vector<Component> components;

  [[nodiscard]] std::size_t canvasBytes() const {
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  }

  /// What the components are, by the rules of libjpeg-turbo. The formats of the segments do not
  /// cover every combination.
  [[nodiscard]] ColorModel colorModel() const {
    if (components.size() == 1) {
      return ColorModel::Gray;
    }
    if (components.size() == 4) {
      return adobeTransform.value_or(0) == 0 ? ColorModel::Cmyk : ColorModel::Ycck;
    }
    if (jfif) {
      return ColorModel::YCbCr;
    }
    if (adobeTransform) {
      return *adobeTransform == 0 ? ColorModel::Rgb : ColorModel::YCbCr;
    }
    const bool hasRgbNames =
        components[0].id == 'R' && components[1].id == 'G' && components[2].id == 'B';
    return hasRgbNames ? ColorModel::Rgb : ColorModel::YCbCr;
  }
};

/// Returns \p value divided by \p divisor, rounded up.
int DivideUp(int value, int divisor) {
  return (value + divisor - 1) / divisor;
}

/// The symbols and bits of a scan before the choice of its Huffman codes, which depends on the
/// symbols that occur.
class ScanData {
public:
  /// Tables 0 to 3 are for averages, and 16 to 19 for other coefficients, as in a table's header.
  static constexpr int kTableCount = 20;
  static constexpr int kFirstAcTable = 16;

  struct Token {
    /// Table for \ref symbol, or one of the values below.
    std::int8_t table = 0;
    std::uint8_t symbol = 0;
    /// Bits after the symbol.
    std::uint8_t bitCount = 0;
    std::uint16_t bits = 0;
  };
  static constexpr std::int8_t kOnlyBits = -1;
  static constexpr std::int8_t kRestart = -2;

  void addSymbol(int table, int symbol, int bits = 0, int bitCount = 0) {
    used_[static_cast<std::size_t>(table)].set(static_cast<std::size_t>(symbol));
    tokens_.push_back({static_cast<std::int8_t>(table), static_cast<std::uint8_t>(symbol),
                       static_cast<std::uint8_t>(bitCount), static_cast<std::uint16_t>(bits)});
  }

  /// Adds a symbol whose low four bits are the size of \p value, and then the bits of \p value.
  void addValue(int table, int highBits, int value) {
    const int size = std::bit_width(static_cast<unsigned>(std::abs(value)));
    addSymbol(table, highBits << 4 | size, value >= 0 ? value : value + (1 << size) - 1, size);
  }

  void addBit(int bit) { tokens_.push_back({kOnlyBits, 0, 1, static_cast<std::uint16_t>(bit)}); }

  void addRestart() { tokens_.push_back({kRestart, 0, 0, 0}); }

  [[nodiscard]] const std::vector<Token>& tokens() const UTILS_LIFETIME_BOUND { return tokens_; }

  /// The symbols of table \p table that occur.
  [[nodiscard]] const std::bitset<256>& used(int table) const UTILS_LIFETIME_BOUND {
    return used_[static_cast<std::size_t>(table)];
  }

private:
  std::vector<Token> tokens_;
  std::array<std::bitset<256>, kTableCount> used_;
};

/// Which part of the coefficients a scan has.
struct ScanRange {
  /// First and last coefficient.
  int first = 0;
  int last = 63;
  /// Low bits that earlier scans left out, or 0 if this is the first scan for these coefficients.
  int previousLowBit = 0;
  /// Low bits that this scan leaves out.
  int lowBit = 0;
};

/// Calls \p beginMcu and then \p visit for each MCU of a scan with one component, whose index is
/// \p index. Such an MCU is one block, and blocks outside the image are left out.
template <typename BeginMcu, typename Visit>
void VisitSeparateBlocks(const Component& component, std::size_t index, const BeginMcu& beginMcu,
                         const Visit& visit) {
  for (int row = 0; row < component.visibleRows; ++row) {
    for (int column = 0; column < component.visibleColumns; ++column) {
      beginMcu();
      visit(index, component.block(column, row));
    }
  }
}

/// Calls \p beginMcu and then \p visit with all blocks for each MCU of a scan with the components
/// \p selection, of which there are several.
template <typename BeginMcu, typename Visit>
void VisitInterleavedBlocks(const JpegImage& image, const std::vector<std::size_t>& selection,
                            const BeginMcu& beginMcu, const Visit& visit) {
  for (int mcuRow = 0; mcuRow < image.mcuRows; ++mcuRow) {
    for (int mcuColumn = 0; mcuColumn < image.mcuColumns; ++mcuColumn) {
      beginMcu();
      for (const std::size_t index : selection) {
        const Component& component = image.components[index];
        for (int row = 0; row < component.vertical; ++row) {
          for (int column = 0; column < component.horizontal; ++column) {
            visit(index, component.block(mcuColumn * component.horizontal + column,
                                         mcuRow * component.vertical + row));
          }
        }
      }
    }
  }
}

/// Calls \p visit with the component index and the block of every block of a scan with the
/// components \p selection, and \p restart after every \p interval MCUs but the last ones.
template <typename Restart, typename Visit>
void VisitBlocks(const JpegImage& image, const std::vector<std::size_t>& selection, int interval,
                 const Restart& restart, const Visit& visit) {
  int mcu = 0;
  const auto beginMcu = [&] {
    if (interval != 0 && mcu != 0 && mcu % interval == 0) {
      restart();
    }
    ++mcu;
  };
  if (selection.size() == 1) {
    VisitSeparateBlocks(image.components[selection[0]], selection[0], beginMcu, visit);
  } else {
    VisitInterleavedBlocks(image, selection, beginMcu, visit);
  }
}

/// The Huffman table of each component: 0 or 1.
using TableIds = std::array<int, kMaximumComponents>;

/// Codes whole blocks, as sequential files have them.
ScanData CodeSequentialScan(const JpegImage& image, const std::vector<std::size_t>& selection,
                            const TableIds& tables, int interval) {
  ScanData scan;
  std::array<int, kMaximumComponents> previous{};
  VisitBlocks(
      image, selection, interval,
      [&] {
        scan.addRestart();
        previous.fill(0);
      },
      [&](std::size_t component, const Block& block) {
        const int table = tables[component];
        scan.addValue(table, 0, block[0] - previous[component]);
        previous[component] = block[0];
        int zeros = 0;
        for (std::size_t i = 1; i < block.size(); ++i) {
          if (block[i] == 0) {
            ++zeros;
            continue;
          }
          for (; zeros > 15; zeros -= 16) {
            scan.addSymbol(ScanData::kFirstAcTable + table, 0xf0);
          }
          scan.addValue(ScanData::kFirstAcTable + table, zeros, block[i]);
          zeros = 0;
        }
        if (zeros > 0) {
          scan.addSymbol(ScanData::kFirstAcTable + table, 0);
        }
      });
  return scan;
}

/// Codes the averages of blocks for a progressive file, or one more bit of them.
ScanData CodeDcScan(const JpegImage& image, const std::vector<std::size_t>& selection,
                    const TableIds& tables, const ScanRange& range, int interval) {
  ScanData scan;
  std::array<int, kMaximumComponents> previous{};
  VisitBlocks(
      image, selection, interval,
      [&] {
        scan.addRestart();
        previous.fill(0);
      },
      [&](std::size_t component, const Block& block) {
        const int value = block[0] >> range.lowBit;
        if (range.previousLowBit > 0) {
          scan.addBit(value & 1);
          return;
        }
        scan.addValue(tables[component], 0, value - previous[component]);
        previous[component] = value;
      });
  return scan;
}

/// Codes a range of the other coefficients of component \p component for a progressive file, or one
/// more bit of them.
class AcScanCoder {
public:
  AcScanCoder(int table, const ScanRange& range, int maximumEndRun)
      : table_(ScanData::kFirstAcTable + table), range_(range), maximumEndRun_(maximumEndRun) {}

  ScanData code(const JpegImage& image, std::size_t component, int interval) {
    VisitBlocks(
        image, {component}, interval,
        [&] {
          writeEndRun();
          scan_.addRestart();
        },
        [&](std::size_t, const Block& block) { codeBlock(block); });
    writeEndRun();
    return std::move(scan_);
  }

private:
  [[nodiscard]] bool isRefinement() const { return range_.previousLowBit > 0; }

  /// The size of coefficient \p index without the bits that this scan leaves out.
  [[nodiscard]] int magnitude(const Block& block, int index) const {
    return std::abs(static_cast<int>(block[static_cast<std::size_t>(index)])) >> range_.lowBit;
  }

  /// Returns the last coefficient that was zero in the scans before and is not anymore, or a lower
  /// index than that of the first one if there is none.
  [[nodiscard]] int findLastNew(const Block& block) const {
    int last = range_.last;
    while (last >= range_.first &&
           (isRefinement() ? magnitude(block, last) != 1 : magnitude(block, last) == 0)) {
      --last;
    }
    return last;
  }

  void codeBlock(const Block& block) {
    const int last = findLastNew(block);
    int zeros = 0;
    std::vector<int> corrections;
    for (int i = range_.first; i <= last; ++i) {
      const int size = magnitude(block, i);
      if (size == 0) {
        if (++zeros == 16) {
          writeEndRun();
          scan_.addSymbol(table_, 0xf0);
          writeBits(corrections);
          zeros = 0;
        }
        continue;
      }
      if (isRefinement() && size > 1) {
        corrections.push_back(size & 1);
        continue;
      }
      writeEndRun();
      const bool negative = block[static_cast<std::size_t>(i)] < 0;
      if (isRefinement()) {
        scan_.addSymbol(table_, zeros << 4 | 1, negative ? 0 : 1, 1);
      } else {
        scan_.addValue(table_, zeros, negative ? -size : size);
      }
      writeBits(corrections);
      zeros = 0;
    }

    if (last < range_.last) {
      endBlock(block, last, corrections);
    }
  }

  /// Ends a block that has no new coefficient after \p last. \p corrections are the bits for old
  /// coefficients that are not written yet.
  void endBlock(const Block& block, int last, const std::vector<int>& corrections) {
    endRunCorrections_.insert(endRunCorrections_.end(), corrections.begin(), corrections.end());
    for (int i = last + 1; isRefinement() && i <= range_.last; ++i) {
      if (magnitude(block, i) > 1) {
        endRunCorrections_.push_back(magnitude(block, i) & 1);
      }
    }
    if (++endRun_ == maximumEndRun_) {
      writeEndRun();
    }
  }

  /// Writes how many blocks in a row have no further new coefficient, and the bits for their old
  /// ones.
  void writeEndRun() {
    if (endRun_ > 0) {
      const int size = std::bit_width(static_cast<unsigned>(endRun_)) - 1;
      scan_.addSymbol(table_, size << 4, endRun_ - (1 << size), size);
      endRun_ = 0;
    }
    writeBits(endRunCorrections_);
  }

  void writeBits(std::vector<int>& bits) {
    for (const int bit : bits) {
      scan_.addBit(bit);
    }
    bits.clear();
  }

  int table_;
  ScanRange range_;
  int maximumEndRun_;
  int endRun_ = 0;
  std::vector<int> endRunCorrections_;
  ScanData scan_;
};

/// A Huffman code for one symbol.
struct HuffmanCode {
  std::uint8_t symbol = 0;
  int length = 0;
  std::uint32_t code = 0;
};

/// Returns a code for each symbol in \p used, in the order of the table: \p shortCodes codes that
/// get longer one by one, if there is room, and codes of one length for the rest.
std::vector<HuffmanCode> ChooseHuffmanCodes(const std::bitset<256>& used, int shortCodes,
                                            PatternGenerator& pattern) {
  std::vector<HuffmanCode> codes;
  for (std::size_t symbol = 0; symbol < used.size(); ++symbol) {
    if (used[symbol]) {
      codes.push_back({.symbol = static_cast<std::uint8_t>(symbol)});
    }
  }
  const int count = static_cast<int>(codes.size());
  std::rotate(codes.begin(),
              codes.begin() + pattern.below(static_cast<std::uint32_t>(codes.size())), codes.end());

  // No code may consist of ones only, so that the rest needs room for one code more.
  const auto restLength = [count](int others) {
    return static_cast<int>(std::bit_width(static_cast<unsigned>(count - others)));
  };
  shortCodes = std::min(shortCodes, count);
  while (shortCodes + restLength(shortCodes) > 16) {
    --shortCodes;
  }
  std::uint32_t next = 0;
  int previousLength = 0;
  for (int i = 0; i < count; ++i) {
    HuffmanCode& code = codes[static_cast<std::size_t>(i)];
    code.length = i < shortCodes ? i + 1 : shortCodes + restLength(shortCodes);
    next <<= code.length - previousLength;
    previousLength = code.length;
    code.code = next++;
  }
  return codes;
}

/// Writes the segments of a file.
class JpegWriter {
public:
  /// \p pattern provides values without a meaning. \p fillBytes is the number of optional bytes
  /// before each marker. Joined tables of one kind share a segment.
  JpegWriter(PatternGenerator pattern, int fillBytes) : pattern_(pattern), fillBytes_(fillBytes) {
    file_.append(std::array<std::uint8_t, 1>{0xff});
    file_.byte(0xd8);
  }

  void setJoinedTables(bool joined) { joinedTables_ = joined; }
  void setShortCodes(int shortCodes) { shortCodes_ = shortCodes; }

  /// Writes the segments that say how to read the colors of \p image, if it has any.
  void writeColorSegments(const JpegImage& image) {
    if (image.jfif) {
      const std::size_t segment = beginSegment(0xe0);
      file_.append(std::string_view("JFIF\0", 5));
      file_.bigEndian(0x0102, 2);
      file_.byte(1);
      file_.bigEndian(72, 2);
      file_.bigEndian(72, 2);
      file_.byte(0);
      file_.byte(0);
      endSegment(segment);
    }
    if (image.adobeTransform) {
      const std::size_t segment = beginSegment(0xee);
      file_.append("Adobe");
      file_.bigEndian(100, 2);
      file_.bigEndian(0, 2);
      file_.bigEndian(0, 2);
      file_.byte(static_cast<std::uint32_t>(*image.adobeTransform));
      endSegment(segment);
    }
  }

  /// Writes a segment with \p size bytes that mean nothing.
  void writeOtherSegment(std::uint32_t marker, int size) {
    const std::size_t segment = beginSegment(marker);
    file_.appendPattern(pattern_, static_cast<std::size_t>(size));
    endSegment(segment);
  }

  void writeQuantizers(const JpegImage& image) {
    std::optional<std::size_t> segment;
    for (std::size_t i = 0; i < image.quantizers.size(); ++i) {
      nextTable(segment, 0xdb);
      file_.byte((image.wideQuantizers ? 0x10u : 0u) | static_cast<std::uint32_t>(i));
      for (const std::uint16_t quantizer : image.quantizers[i]) {
        file_.bigEndian(quantizer, image.wideQuantizers ? 2 : 1);
      }
    }
    endSegment(*segment);
  }

  void writeFrameHeader(const JpegImage& image, Process process) {
    const std::size_t segment = beginSegment(0xc0 + static_cast<std::uint32_t>(process));
    file_.byte(8);
    file_.bigEndian(static_cast<std::uint32_t>(image.height), 2);
    file_.bigEndian(static_cast<std::uint32_t>(image.width), 2);
    file_.byte(static_cast<std::uint32_t>(image.components.size()));
    for (const Component& component : image.components) {
      file_.byte(static_cast<std::uint32_t>(component.id));
      file_.byte(static_cast<std::uint32_t>(component.horizontal << 4 | component.vertical));
      file_.byte(static_cast<std::uint32_t>(component.quantizer));
    }
    endSegment(segment);
  }

  /// Writes \p scan with its Huffman tables, its restart interval and its header.
  void writeScan(const JpegImage& image, const ScanData& scan,
                 const std::vector<std::size_t>& selection, const TableIds& tables,
                 const ScanRange& range, int interval) {
    const std::vector<std::array<HuffmanCode, 256>> codes = writeHuffmanTables(scan);
    if (interval != interval_) {
      interval_ = interval;
      const std::size_t segment = beginSegment(0xdd);
      file_.bigEndian(static_cast<std::uint32_t>(interval), 2);
      endSegment(segment);
    }

    const std::size_t segment = beginSegment(0xda);
    file_.byte(static_cast<std::uint32_t>(selection.size()));
    for (const std::size_t index : selection) {
      file_.byte(static_cast<std::uint32_t>(image.components[index].id));
      file_.byte(static_cast<std::uint32_t>(tables[index] << 4 | tables[index]));
    }
    file_.byte(static_cast<std::uint32_t>(range.first));
    file_.byte(static_cast<std::uint32_t>(range.last));
    file_.byte(static_cast<std::uint32_t>(range.previousLowBit << 4 | range.lowBit));
    endSegment(segment);

    int restarts = 0;
    for (const ScanData::Token& token : scan.tokens()) {
      if (token.table == ScanData::kRestart) {
        finishByte();
        writeMarker(0xd0 + static_cast<std::uint32_t>(restarts++ % 8));
        continue;
      }
      if (token.table != ScanData::kOnlyBits) {
        const HuffmanCode& code = codes[static_cast<std::size_t>(token.table)][token.symbol];
        writeBits(code.code, code.length);
      }
      writeBits(token.bits, token.bitCount);
    }
    finishByte();
  }

  /// Ends the file and returns it.
  FileBuilder finish() {
    writeMarker(0xd9);
    return std::move(file_);
  }

private:
  void writeMarker(std::uint32_t marker) {
    file_.fill(static_cast<std::size_t>(1 + fillBytes_), 0xff);
    file_.byte(marker);
  }

  /// Writes a marker and the length of its segment, and returns the position of the length.
  std::size_t beginSegment(std::uint32_t marker) {
    writeMarker(marker);
    file_.bigEndian(0, 2);
    return file_.size() - 2;
  }

  void endSegment(std::size_t segment) {
    file_.patchBigEndian(segment, static_cast<std::uint32_t>(file_.size() - segment), 2);
  }

  /// Makes \p segment ready for one more table: the same segment if tables are joined.
  void nextTable(std::optional<std::size_t>& segment, std::uint32_t marker) {
    if (segment && joinedTables_) {
      return;
    }
    if (segment) {
      endSegment(*segment);
    }
    segment = beginSegment(marker);
  }

  /// Writes a Huffman table for each table that \p scan uses. Returns the codes by table and
  /// symbol.
  std::vector<std::array<HuffmanCode, 256>> writeHuffmanTables(const ScanData& scan) {
    std::vector<std::array<HuffmanCode, 256>> result(ScanData::kTableCount);
    std::optional<std::size_t> segment;
    for (int table = 0; table < ScanData::kTableCount; ++table) {
      if (scan.used(table).none()) {
        continue;
      }
      const std::vector<HuffmanCode> codes =
          ChooseHuffmanCodes(scan.used(table), shortCodes_, pattern_);
      nextTable(segment, 0xc4);
      file_.byte(static_cast<std::uint32_t>(table));
      for (int length = 1; length <= 16; ++length) {
        file_.byte(static_cast<std::uint32_t>(
            std::count_if(codes.begin(), codes.end(),
                          [length](const HuffmanCode& code) { return code.length == length; })));
      }
      for (const HuffmanCode& code : codes) {
        file_.byte(code.symbol);
        result[static_cast<std::size_t>(table)][code.symbol] = code;
      }
    }
    if (segment) {
      endSegment(*segment);
    }
    return result;
  }

  /// Writes bits of image data, the highest first. A zero follows each byte of ones, which would
  /// start a marker otherwise.
  void writeBits(std::uint32_t bits, int count) {
    bits_ = bits_ << count | bits;
    bitCount_ += count;
    while (bitCount_ >= 8) {
      bitCount_ -= 8;
      const auto byte = static_cast<std::uint8_t>(bits_ >> bitCount_);
      file_.fill(1, byte);
      if (byte == 0xff) {
        file_.fill(1, 0);
      }
    }
  }

  /// Fills the last byte of image data with ones.
  void finishByte() {
    if (bitCount_ > 0) {
      const int missing = 8 - bitCount_;
      writeBits((1u << missing) - 1, missing);
    }
  }

  FileBuilder file_;
  PatternGenerator pattern_;
  int fillBytes_;
  bool joinedTables_ = false;
  int shortCodes_ = 0;
  int interval_ = 0;
  std::uint32_t bits_ = 0;
  int bitCount_ = 0;
};

/// Builds a valid file from fuzz input. Without any input left, every choice is the first one, so
/// that the file still becomes complete.
class JpegGenerator {
public:
  explicit JpegGenerator(FuzzedDataProvider& provider) : provider_(provider) {}

  /// Chooses the size and the coefficients.
  JpegImage chooseImage() {
    JpegImage image;
    image.width = ConsumeImageSide(provider_);
    image.height = ConsumeImageSide(provider_);
    pattern_ = PatternGenerator(static_cast<std::uint32_t>(integer(0, 65535)));
    process_ = static_cast<Process>(integer(0, 2));
    constexpr std::array<std::size_t, 3> kComponentCounts = {1, 3, 4};
    image.components.resize(kComponentCounts[static_cast<std::size_t>(integer(0, 2))]);
    image.content = static_cast<Content>(integer(0, 2));
    image.jfif = provider_.ConsumeBool();
    if (const int transforms = integer(0, 4); transforms > 0) {
      // The transform 3 does not exist, but decoders accept it.
      image.adobeTransform = transforms - 1;
    }
    chooseSampling(image);
    chooseIds(image);
    chooseQuantizers(image);
    const int maximumCoefficients = image.content == Content::Any ? integer(1, 12) : 0;
    for (std::size_t i = 0; i < image.components.size(); ++i) {
      Component& component = image.components[i];
      component.quantizer = std::min(i, image.quantizers.size() - 1);
      component.flat =
          image.content == Content::Flat || (image.content == Content::DcOnly &&
                                             !component.fullResolution && provider_.ConsumeBool());
      chooseCoefficients(component, image.quantizers[component.quantizer], maximumCoefficients);
    }
    return image;
  }

  /// Writes \p image with any coding that the format allows for it.
  FileBuilder write(const JpegImage& image) {
    JpegWriter writer(pattern_, integer(0, 3));
    writer.writeColorSegments(image);
    writeOtherSegments(writer);
    const bool quantizersAfterFrame = provider_.ConsumeBool();
    writer.setJoinedTables(provider_.ConsumeBool());
    if (!quantizersAfterFrame) {
      writer.writeQuantizers(image);
    }
    writer.writeFrameHeader(image, process_);
    if (quantizersAfterFrame) {
      writer.writeQuantizers(image);
    }

    writer.setShortCodes(integer(0, 15));
    const bool separateScans = provider_.ConsumeBool();
    if (!provider_.ConsumeBool()) {
      tables_ = {0, 1, 1, 0};
    }
    sameInterval_ = provider_.ConsumeBool();
    interval_ = integer(0, 40);
    std::vector<std::vector<std::size_t>> selections(separateScans ? image.components.size() : 1);
    for (std::size_t i = 0; i < image.components.size(); ++i) {
      selections[separateScans ? i : 0].push_back(i);
    }
    if (process_ == Process::Progressive) {
      writeProgressiveScans(writer, image, selections);
    } else {
      for (const std::vector<std::size_t>& selection : selections) {
        const int interval = nextInterval();
        writer.writeScan(image, CodeSequentialScan(image, selection, tables_, interval), selection,
                         tables_, ScanRange(), interval);
      }
    }
    return writer.finish();
  }

private:
  int integer(int minimum, int maximum) {
    return provider_.ConsumeIntegralInRange<int>(minimum, maximum);
  }

  /// Writes up to two comments or application data, but none that says how to read the colors.
  void writeOtherSegments(JpegWriter& writer) {
    const int segments = integer(0, 2);
    for (int i = 0; i < segments; ++i) {
      const int kind = integer(0, 14);
      const int size = integer(0, 300);
      writer.writeOtherSegment(kind == 0    ? 0xfe
                               : kind == 14 ? 0xef
                                            : 0xe0 + static_cast<std::uint32_t>(kind),
                               size);
    }
  }

  /// Reduces the sampling factors until an MCU has at most 10 blocks, as the format requires for
  /// several components.
  static void limitMcuBlocks(std::vector<Component>& components) {
    const auto mcuBlocks = [&components] {
      int blocks = 0;
      for (const Component& component : components) {
        blocks += component.horizontal * component.vertical;
      }
      return blocks;
    };
    while (mcuBlocks() > 10) {
      for (Component& component : components) {
        component.horizontal = std::max(1, component.horizontal / 2);
        component.vertical = std::max(1, component.vertical / 2);
      }
    }
  }

  /// Chooses the sampling factors, and makes the image smaller until it has few enough blocks.
  void chooseSampling(JpegImage& image) {
    // The largest factor of a direction has to be a multiple of the others, or decoders reject the
    // file. So the factor 3 only goes together with 1.
    const bool threeWide = provider_.ConsumeBool();
    const bool threeHigh = provider_.ConsumeBool();
    const auto chooseFactor = [this](bool three) {
      if (three) {
        return provider_.ConsumeBool() ? 3 : 1;
      }
      return 1 << integer(0, 2);
    };
    for (Component& component : image.components) {
      component.horizontal = chooseFactor(threeWide);
      component.vertical = chooseFactor(threeHigh);
    }
    limitMcuBlocks(image.components);
    const bool simple = image.components.size() == 1 && process_ != Process::Progressive &&
                        image.content != Content::Any;
    while (measure(image) > (simple ? kMaximumSimpleBlocks : kMaximumBlocks)) {
      int& longerSide = image.width > image.height ? image.width : image.height;
      longerSide = DivideUp(longerSide, 2);
    }
  }

  /// Computes the sizes that follow from the dimensions and the sampling factors. Returns the
  /// number of blocks.
  static std::size_t measure(JpegImage& image) {
    int horizontal = 1;
    int vertical = 1;
    for (const Component& component : image.components) {
      horizontal = std::max(horizontal, component.horizontal);
      vertical = std::max(vertical, component.vertical);
    }
    image.mcuColumns = DivideUp(image.width, 8 * horizontal);
    image.mcuRows = DivideUp(image.height, 8 * vertical);
    std::size_t blocks = 0;
    for (Component& component : image.components) {
      component.columns = image.mcuColumns * component.horizontal;
      component.rows = image.mcuRows * component.vertical;
      component.visibleColumns =
          DivideUp(DivideUp(image.width * component.horizontal, horizontal), 8);
      component.visibleRows = DivideUp(DivideUp(image.height * component.vertical, vertical), 8);
      component.fullResolution =
          component.horizontal == horizontal && component.vertical == vertical;
      blocks +=
          static_cast<std::size_t>(component.columns) * static_cast<std::size_t>(component.rows);
    }
    return blocks;
  }

  /// Names the components: with numbers from 1 on, with letters, or with any numbers in a row.
  void chooseIds(JpegImage& image) {
    constexpr std::array<int, kMaximumComponents> kLetters = {'R', 'G', 'B', 'K'};
    const int naming = integer(0, 2);
    const int count = static_cast<int>(image.components.size());
    const int firstId = naming == 2 ? integer(0, 256 - count) : 1;
    for (std::size_t i = 0; i < image.components.size(); ++i) {
      image.components[i].id = naming == 1 ? kLetters[i] : firstId + static_cast<int>(i);
    }
  }

  void chooseQuantizers(JpegImage& image) {
    // Baseline files have only quantizers of 8 bits.
    image.wideQuantizers = process_ != Process::Baseline && provider_.ConsumeBool();
    const auto maximum = static_cast<std::uint32_t>(integer(1, image.wideQuantizers ? 65535 : 255));
    image.quantizers.resize(
        static_cast<std::size_t>(integer(1, static_cast<int>(image.components.size()))));
    for (Quantizers& quantizers : image.quantizers) {
      for (std::uint16_t& quantizer : quantizers) {
        quantizer = static_cast<std::uint16_t>(1 + pattern_.below(maximum));
      }
    }
  }

  /// Chooses averages that are whole numbers after decoding, from 0 to 255, and up to
  /// \p maximumCoefficients other coefficients for each block.
  void chooseCoefficients(Component& component, const Quantizers& quantizers,
                          int maximumCoefficients) {
    // The average of the samples of a block is an eighth of its first coefficient, plus 128.
    const int step = 8 / std::gcd(8, static_cast<int>(quantizers[0]));
    const int averageStep = quantizers[0] * step / 8;
    const int lowest = -(128 / averageStep);
    const auto choices = static_cast<std::uint32_t>(127 / averageStep - lowest + 1);
    const auto chooseAverage = [&] {
      return static_cast<std::int16_t>((static_cast<int>(pattern_.below(choices)) + lowest) * step);
    };
    std::int16_t average = chooseAverage();
    component.blocks.resize(static_cast<std::size_t>(component.columns) *
                            static_cast<std::size_t>(component.rows));
    for (Block& block : component.blocks) {
      if (!component.flat) {
        average = chooseAverage();
      }
      block[0] = average;
      if (maximumCoefficients == 0) {
        continue;
      }
      const std::uint32_t count =
          pattern_.below(static_cast<std::uint32_t>(maximumCoefficients) + 1);
      for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t index = 1 + pattern_.below(63);
        // Samples of 8 bits do not give larger products.
        const int largest = 1023 / quantizers[index];
        if (largest == 0) {
          continue;
        }
        const int size = 1 + static_cast<int>(pattern_.below(static_cast<std::uint32_t>(largest)));
        block[index] = static_cast<std::int16_t>(pattern_.below(2) != 0 ? -size : size);
      }
    }
  }

  /// The restart interval for the next scan, in MCUs, or 0 for none.
  int nextInterval() {
    if (!sameInterval_) {
      interval_ = integer(0, 40);
    }
    return interval_;
  }

  /// Writes the averages, the other coefficients in one or two bands, and then the low bits that
  /// those scans left out, one at a time.
  void writeProgressiveScans(JpegWriter& writer, const JpegImage& image,
                             const std::vector<std::vector<std::size_t>>& selections) {
    const int dcLowBits = integer(0, 2);
    const int acLowBits = integer(0, 2);
    const int split = integer(0, 62);
    const int maximumEndRun = integer(1, 0x7fff);
    const auto writeDc = [&](const ScanRange& range) {
      for (const std::vector<std::size_t>& selection : selections) {
        const int interval = nextInterval();
        writer.writeScan(image, CodeDcScan(image, selection, tables_, range, interval), selection,
                         tables_, range, interval);
      }
    };
    const auto writeAc = [&](std::size_t component, const ScanRange& range) {
      const int interval = nextInterval();
      writer.writeScan(
          image,
          AcScanCoder(tables_[component], range, maximumEndRun).code(image, component, interval),
          {component}, tables_, range, interval);
    };

    writeDc({.first = 0, .last = 0, .lowBit = dcLowBits});
    for (std::size_t i = 0; i < image.components.size(); ++i) {
      if (split > 0) {
        writeAc(i, {.first = 1, .last = split, .lowBit = acLowBits});
      }
      writeAc(i, {.first = split + 1, .last = 63, .lowBit = acLowBits});
    }
    for (int bit = dcLowBits; bit > 0; --bit) {
      writeDc({.first = 0, .last = 0, .previousLowBit = bit, .lowBit = bit - 1});
    }
    for (int bit = acLowBits; bit > 0; --bit) {
      for (std::size_t i = 0; i < image.components.size(); ++i) {
        writeAc(i, {.first = 1, .last = 63, .previousLowBit = bit, .lowBit = bit - 1});
      }
    }
  }

  FuzzedDataProvider& provider_;
  PatternGenerator pattern_{0};
  Process process_ = Process::Baseline;
  TableIds tables_{};
  bool sameInterval_ = false;
  int interval_ = 0;
};

/// Writes \p image in the plainest way: one sequential scan, without anything optional. The file
/// stays within the limit on decoded bytes per input byte. A block takes at least two bits in a
/// sequential file, and at most 1024 pixels, or 4096 decoded bytes, share an MCU. They take 9
/// blocks or more, from sampling factors like 4x1, 1x4 and 1x1.
FileBuilder WritePlainFile(const JpegImage& image) {
  JpegWriter writer(PatternGenerator(0), 0);
  writer.writeColorSegments(image);
  writer.writeQuantizers(image);
  writer.writeFrameHeader(image,
                          image.wideQuantizers ? Process::ExtendedSequential : Process::Baseline);
  std::vector<std::size_t> selection(image.components.size());
  std::iota(selection.begin(), selection.end(), std::size_t{0});
  const TableIds tables{};
  writer.writeScan(image, CodeSequentialScan(image, selection, tables, 0), selection, tables,
                   ScanRange(), 0);
  return writer.finish();
}

/// The samples of one pixel, one for each component.
using Samples = std::array<int, kMaximumComponents>;

/// Converts the first three of \p samples from YCbCr to RGB.
std::array<double, 3> RgbFromYCbCr(const Samples& samples) {
  const double blue = samples[1] - 128;
  const double red = samples[2] - 128;
  std::array<double, 3> rgb = {samples[0] + 1.402 * red,
                               samples[0] - 0.344136 * blue - 0.714136 * red,
                               samples[0] + 1.772 * blue};
  for (double& value : rgb) {
    value = std::clamp(value, 0.0, 255.0);
  }
  return rgb;
}

/// Returns the RGBA color that \p samples stand for in \p image. In a file with four components, a
/// sample of 0 is full ink, with and without an Adobe segment.
std::array<std::uint8_t, 4> ConvertColor(const JpegImage& image, const Samples& samples) {
  const ColorModel model = image.colorModel();
  std::array<double, 3> rgb{};
  if (model == ColorModel::YCbCr || model == ColorModel::Ycck) {
    rgb = RgbFromYCbCr(samples);
  } else {
    for (std::size_t i = 0; i < rgb.size(); ++i) {
      rgb[i] = samples[model == ColorModel::Gray ? 0 : i];
    }
  }

  std::array<std::uint8_t, 4> result = {0, 0, 0, 255};
  for (std::size_t i = 0; i < rgb.size(); ++i) {
    double value = rgb[i];
    if (model == ColorModel::Ycck) {
      value = 255 - value;
    }
    if (model == ColorModel::Ycck || model == ColorModel::Cmyk) {
      // Each of the two factors is the light that an ink lets through.
      value *= samples[3] / 255.0;
    }
    result[i] = static_cast<std::uint8_t>(std::lround(value));
  }
  return result;
}

/// Requires row \p y of an image to be \p expected, up to \p tolerance in each color.
void CheckRow(int y, std::span<const std::uint8_t> actual, std::span<const std::uint8_t> expected,
              int tolerance) {
  if (std::equal(actual.begin(), actual.end(), expected.begin(), expected.end())) {
    return;
  }
  for (std::size_t i = 0; i < actual.size(); ++i) {
    if (std::abs(actual[i] - expected[i]) > (i % 4 == 3 ? 0 : tolerance)) {
      const std::size_t x = i / 4;
      FailPixel(0, static_cast<int>(x), y, actual.subspan(x * 4, 4), expected.subspan(x * 4, 4));
    }
  }
}

/// Whether the coefficients alone give the color of every pixel of \p image: the average of its
/// block, without interpolation.
bool HasKnownColors(const JpegImage& image) {
  return image.content != Content::Any &&
         std::all_of(
             image.components.begin(), image.components.end(),
             [](const Component& component) { return component.fullResolution || component.flat; });
}

/// Fills \p row with the RGBA pixels of \p image in row \p blockRow of its blocks, whose colors are
/// known. All rows of pixels in a block are the same.
void FillKnownRow(const JpegImage& image, int blockRow, std::vector<std::uint8_t>& row) {
  for (int x = 0; x < image.width; x += 8) {
    Samples samples{};
    for (std::size_t i = 0; i < image.components.size(); ++i) {
      const Component& component = image.components[i];
      const Block& block = component.flat ? component.blocks[0] : component.block(x / 8, blockRow);
      samples[i] = 128 + block[0] * image.quantizers[component.quantizer][0] / 8;
    }
    const std::array<std::uint8_t, 4> color = ConvertColor(image, samples);
    for (int column = x; column < std::min(x + 8, image.width); ++column) {
      std::copy(color.begin(), color.end(), row.begin() + column * 4);
    }
  }
}

/// Fills \p row with what is known about the RGBA pixels \p actual whatever their colors are: they
/// are opaque, and gray if \p gray.
void FillUnknownRow(std::span<const std::uint8_t> actual, bool gray,
                    std::vector<std::uint8_t>& row) {
  for (std::size_t i = 0; i < actual.size(); ++i) {
    const std::size_t channel = i % 4;
    row[i] = channel == 3 ? 255 : gray ? actual[i - channel] : actual[i];
  }
}

/// Checks what the format says about the pixels: they are opaque, and they have the average of
/// their block if it has no other coefficients and the samples do not have to be interpolated.
/// Returns whether that leaves only one possible value for every pixel.
bool CheckPixels(const JpegImage& image, const std::vector<std::uint8_t>& pixels) {
  const bool colorsKnown = HasKnownColors(image);
  const ColorModel model = image.colorModel();
  // Decoders round the conversion to RGB in different ways.
  const int tolerance = model == ColorModel::Gray || model == ColorModel::Rgb ? 0 : 1;
  const std::size_t rowBytes = static_cast<std::size_t>(image.width) * 4;
  std::vector<std::uint8_t> expected(rowBytes);
  for (int y = 0; y < image.height; ++y) {
    const std::span<const std::uint8_t> actual =
        std::span(pixels).subspan(static_cast<std::size_t>(y) * rowBytes, rowBytes);
    if (!colorsKnown) {
      FillUnknownRow(actual, model == ColorModel::Gray, expected);
    } else if (y % 8 == 0) {
      FillKnownRow(image, y / 8, expected);
    }
    CheckRow(y, actual, expected, tolerance);
  }
  return colorsKnown && tolerance == 0;
}

/// Checks that \p image decodes to \p pixels from the plainest file too: the coefficients alone
/// determine the pixels, not how a file codes them.
void CheckAgainstPlainFile(const JpegImage& image, const std::vector<std::uint8_t>& pixels) {
  const FileBuilder plain = WritePlainFile(image);
  const LoadBudget budget{.documentBytes = plain.size() + kMaximumDecodedImageBytes};
  const LoadedImage loaded = LoadImage(plain.bytes(), budget);
  UTILS_RELEASE_ASSERT_MSG(loaded.image.has_value(), "Plain file rejected");
  CheckSamePixels(image.width, pixels, loaded.image->data);
}

/// Checks \p loaded, which comes from a valid file with the contents \p image.
void CheckValidFile(const JpegImage& image, const ImageResource& loaded) {
  UTILS_RELEASE_ASSERT_MSG(loaded.width == image.width && loaded.height == image.height,
                           "Wrong dimensions");
  UTILS_RELEASE_ASSERT_MSG(loaded.animation == nullptr, "Still image with an animation");
  if (!CheckPixels(image, loaded.data)) {
    CheckAgainstPlainFile(image, loaded.data);
  }
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
///
/// Builds a JPEG from the input and checks its pixels as far as the format determines them. With
/// faults, only what holds for any file is checked.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider provider(data, size);
  JpegGenerator generator(provider);
  const JpegImage image = generator.chooseImage();
  const FileBuilder file = generator.write(image);
  const std::vector<std::uint8_t> bytes = InjectFaults(provider, file);
  LoadBudget budget = ConsumeLoadBudget(provider, bytes.size(), image.canvasBytes());

  if (bytes == file.bytes()) {
    const std::array<LoadedImage, 2> loads = LoadImageTwice(bytes, budget, image.canvasBytes());
    if (loads[0].image) {
      CheckValidFile(image, *loads[0].image);
    }
  } else {
    // Pixels take time even if the data for them is missing, so that a fault may not make a large
    // image much larger.
    budget.maximumImageBytes =
        std::min(budget.maximumImageBytes,
                 std::max(ImageLoader::kMinimumDecodedImageAllowance, image.canvasBytes() * 4));
    // A fault can turn the file into another format.
    CheckPlayback(LoadImageTwice(bytes, budget, std::nullopt), {});
  }
  return 0;
}

}  // namespace donner::svg::tests
