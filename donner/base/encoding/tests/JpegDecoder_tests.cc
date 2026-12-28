/// @file
/// Tests of \ref donner::JpegDecoder. The files are built from their segments, so that the expected
/// pixels follow from the formulas of the format. The textured ones were made with the encoder of
/// libjpeg-turbo 3.2.0, and their expected pixels are those of its decoder.

#include "donner/base/encoding/JpegDecoder.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"

namespace donner {
namespace {

using testing::AllOf;
using testing::Each;
using testing::ElementsAreArray;
using testing::Eq;
using testing::Field;
using testing::Optional;
using testing::VariantWith;

using Bytes = std::vector<std::uint8_t>;
using Error = JpegDecoder::Error;
using Header = JpegDecoder::Header;

constexpr std::uint64_t kNoMemoryLimit = std::numeric_limits<std::uint64_t>::max();

Bytes Join(std::initializer_list<Bytes> parts) {
  Bytes result;
  for (const Bytes& part : parts) {
    result.insert(result.end(), part.begin(), part.end());
  }
  return result;
}

const Bytes kStart = {0xFF, 0xD8};
const Bytes kEnd = {0xFF, 0xD9};

constexpr std::uint8_t kBaseline = 0xC0;
constexpr std::uint8_t kExtendedSequential = 0xC1;
constexpr std::uint8_t kProgressive = 0xC2;

/// A marker, the length of the parameters, and the parameters.
Bytes Segment(std::uint8_t marker, const Bytes& parameters) {
  const std::size_t length = parameters.size() + 2;
  return Join({{0xFF, marker,  //
                static_cast<std::uint8_t>(length >> 8), static_cast<std::uint8_t>(length & 0xFF)},
               parameters});
}

struct FrameComponent {
  std::uint8_t id = 1;
  int horizontalSampling = 1;
  int verticalSampling = 1;
};

/// A frame header with 8 bits per sample. All components use the quantization table 0.
Bytes Frame(std::uint8_t marker, int width, int height,
            const std::vector<FrameComponent>& components) {
  Bytes parameters = {8,
                      static_cast<std::uint8_t>(height >> 8),
                      static_cast<std::uint8_t>(height & 0xFF),
                      static_cast<std::uint8_t>(width >> 8),
                      static_cast<std::uint8_t>(width & 0xFF),
                      static_cast<std::uint8_t>(components.size())};
  for (const FrameComponent& component : components) {
    parameters.push_back(component.id);
    parameters.push_back(
        static_cast<std::uint8_t>(component.horizontalSampling * 16 + component.verticalSampling));
    parameters.push_back(0);
  }
  return Segment(marker, parameters);
}

/// Quantization table 0, with the same \p step for all coefficients.
Bytes QuantizationTable(std::uint8_t step) {
  Bytes parameters(65, step);
  parameters[0] = 0;
  return Segment(0xDB, parameters);
}

/// With this step, the first coefficient is the difference of a block's samples from 128.
const Bytes kStep8 = QuantizationTable(8);

/// Largest number of bits of a coefficient in \ref HuffmanTables.
constexpr int kMaxAcBits = 10;

/// Huffman tables 0. In the first one, the code of a symbol is its value in 4 bits. In the second
/// one, the code for `zeros` and `bits` is `zeros * 11 + bits` in 8 bits. So in both, zero bits
/// have a meaning: "no difference", and "no more coefficients in this block".
Bytes HuffmanTables() {
  constexpr std::uint8_t kDcSymbols = 12;
  Bytes parameters = {0x00, 0, 0, 0, kDcSymbols, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  for (std::uint8_t bits = 0; bits < kDcSymbols; ++bits) {
    parameters.push_back(bits);
  }
  constexpr std::uint8_t kAcSymbols = 16 * (kMaxAcBits + 1);
  const Bytes acHeader = {0x10, 0, 0, 0, 0, 0, 0, 0, kAcSymbols, 0, 0, 0, 0, 0, 0, 0, 0};
  parameters.insert(parameters.end(), acHeader.begin(), acHeader.end());
  for (int zeros = 0; zeros < 16; ++zeros) {
    for (int bits = 0; bits <= kMaxAcBits; ++bits) {
      parameters.push_back(static_cast<std::uint8_t>(zeros * 16 + bits));
    }
  }
  return Segment(0xC4, parameters);
}

const Bytes kHuffman = HuffmanTables();

/// The part of a scan header that selects coefficients and their bits.
struct ScanRange {
  int start = 0;
  int end = 63;
  int highBit = 0;
  int lowBit = 0;
};

Bytes ScanHeader(const Bytes& componentIds, ScanRange range = {}) {
  Bytes parameters = {static_cast<std::uint8_t>(componentIds.size())};
  for (const std::uint8_t id : componentIds) {
    parameters.push_back(id);
    parameters.push_back(0);
  }
  parameters.push_back(static_cast<std::uint8_t>(range.start));
  parameters.push_back(static_cast<std::uint8_t>(range.end));
  parameters.push_back(static_cast<std::uint8_t>(range.highBit * 16 + range.lowBit));
  return Segment(0xDA, parameters);
}

Bytes RestartInterval(std::uint8_t units) {
  return Segment(0xDD, {0, units});
}

Bytes AdobeSegment(std::uint8_t transform) {
  return Segment(0xEE, {'A', 'd', 'o', 'b', 'e', 0, 100, 0, 0, 0, 0, transform});
}

Bytes JfifSegment() {
  return Segment(0xE0, {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
}

/// Writes image data with the codes of \ref HuffmanTables.
class EntropyWriter {
public:
  EntropyWriter& bits(int value, int count) {
    for (int bit = count - 1; bit >= 0; --bit) {
      bits_.push_back(((value >> bit) & 1) != 0);
    }
    return *this;
  }

  /// First coefficient, as the difference from the previous block.
  EntropyWriter& dc(int difference) {
    const int count = BitCount(difference);
    return bits(count, 4).magnitude(difference, count);
  }

  /// Skips \p zeros coefficients, at most 15, and writes the next one.
  EntropyWriter& ac(int zeros, int value) {
    const int count = BitCount(value);
    return bits(zeros * (kMaxAcBits + 1) + count, 8).magnitude(value, count);
  }

  /// Skips 16 coefficients.
  EntropyWriter& sixteenZeros() { return ac(15, 0); }

  EntropyWriter& endOfBlock() { return ac(0, 0); }

  /// Progressive only: this and the next blocks, \p blocks in total, have no more new coefficients.
  EntropyWriter& endOfBand(int blocks) {
    const int extraBits = BitCount(blocks) - 1;
    return ac(extraBits, 0).bits(blocks - (1 << extraBits), extraBits);
  }

  /// A block of samples that differ from 128 by the sum of all \p difference values so far.
  EntropyWriter& flat(int difference) { return dc(difference).endOfBlock(); }

  /// Fills the last byte with ones, and returns the bytes with a zero after each 0xFF.
  Bytes finish() const {
    std::vector<bool> padded = bits_;
    while (padded.size() % 8 != 0) {
      padded.push_back(true);
    }
    Bytes result;
    for (std::size_t i = 0; i < padded.size(); i += 8) {
      int byte = 0;
      for (std::size_t bit = 0; bit < 8; ++bit) {
        byte = byte * 2 + (padded[i + bit] ? 1 : 0);
      }
      result.push_back(static_cast<std::uint8_t>(byte));
      if (byte == 0xFF) {
        result.push_back(0);
      }
    }
    return result;
  }

private:
  static int BitCount(int value) { return std::bit_width(static_cast<unsigned>(std::abs(value))); }

  EntropyWriter& magnitude(int value, int count) {
    return bits(value >= 0 ? value : value + (1 << count) - 1, count);
  }

  std::vector<bool> bits_;
};

/// Image data of blocks in one color component each. Every value is the difference of the samples
/// from 128, and \p componentCount components take turns.
Bytes FlatBlocks(const std::vector<int>& values, std::size_t componentCount = 1) {
  EntropyWriter writer;
  for (std::size_t i = 0; i < values.size(); ++i) {
    writer.flat(i < componentCount ? values[i] : values[i] - values[i - componentCount]);
  }
  return writer.finish();
}

using Rgb = std::array<int, 3>;

struct Image {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  Bytes rgba;

  Rgb pixel(std::size_t x, std::size_t y) const {
    const std::size_t offset = (y * width + x) * 4;
    return {rgba.at(offset), rgba.at(offset + 1), rgba.at(offset + 2)};
  }

  friend std::ostream& operator<<(std::ostream& os, const Image& image) {
    os << image.width << "x" << image.height << " pixels, first row:";
    for (std::size_t x = 0; x < image.width; ++x) {
      const Rgb color = image.pixel(x, 0);
      os << " (" << color[0] << ", " << color[1] << ", " << color[2] << ")";
    }
    return os;
  }
};

using Result = std::variant<Image, Error>;

/// Decodes like a caller that admits \p maxOutputBytes. The output buffer has the value \p fill
/// before.
Result Decode(const Bytes& file, std::uint8_t fill = 0x5A,
              std::uint64_t maxOutputBytes = 1024 * 1024) {
  const std::variant<Header, Error> header = JpegDecoder::ReadHeader(file);
  if (const Error* error = std::get_if<Error>(&header)) {
    return *error;
  }
  const Header& info = std::get<Header>(header);
  if (info.outputBytes() > maxOutputBytes) {
    return Error::OutputSizeMismatch;
  }
  Image image{info.width, info.height, Bytes(static_cast<std::size_t>(info.outputBytes()), fill)};
  if (const std::optional<Error> error = JpegDecoder::Decode(file, image.rgba, info.workingBytes)) {
    EXPECT_THAT(image.rgba, Each(fill)) << "The output changed although decoding failed";
    return *error;
  }
  return image;
}

/// Decodes a valid file, see \ref Decode.
Image DecodeImage(const Bytes& file, std::uint8_t fill = 0x5A,
                  std::uint64_t maxOutputBytes = 1024 * 1024) {
  Result result = Decode(file, fill, maxOutputBytes);
  if (const Error* error = std::get_if<Error>(&result)) {
    ADD_FAILURE() << "Rejected: " << *error;
    return {};
  }
  return std::get<Image>(std::move(result));
}

/// Returns an opaque image whose colors are those of \p colorAt.
template <typename ColorAt>
Image MakeImage(std::uint32_t width, std::uint32_t height, ColorAt colorAt) {
  Image image{width, height, {}};
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      for (const int channel : colorAt(x, y)) {
        image.rgba.push_back(static_cast<std::uint8_t>(channel));
      }
      image.rgba.push_back(255);
    }
  }
  return image;
}

Image SolidImage(std::uint32_t width, std::uint32_t height, const Rgb& color) {
  return MakeImage(width, height, [&](std::uint32_t, std::uint32_t) { return color; });
}

svg::RendererBitmap ToBitmap(const Image& image) {
  return {.dimensions = Vector2i(static_cast<int>(image.width), static_cast<int>(image.height)),
          .pixels = image.rgba,
          .rowBytes = std::size_t{image.width} * 4,
          .alphaType = svg::AlphaType::Unpremultiplied};
}

/// Expects that two opaque images are the same. A failure writes both, and their difference, to the
/// test outputs.
void ExpectSameImage(const Image& actual, const Image& expected) {
  const testing::TestInfo& test = *testing::UnitTest::GetInstance()->current_test_info();
  editor::tests::CompareBitmapToBitmap(ToBitmap(actual), ToBitmap(expected),
                                       std::string(test.test_suite_name()) + "_" + test.name(),
                                       editor::tests::PixelmatchIdentityParams());
}

Rgb Gray(int value) {
  return {value, value, value};
}

const std::vector<FrameComponent> kGray = {{1}};
const std::vector<FrameComponent> kYCbCr = {{1}, {2}, {3}};
const std::vector<FrameComponent> kFourComponents = {{1}, {2}, {3}, {4}};

/// Components with the names of colors, which are not converted. The first one has the largest
/// sampling factors, so that the others are scaled up.
std::vector<FrameComponent> RgbComponents(int horizontalSampling = 1, int verticalSampling = 1) {
  return {{'R', horizontalSampling, verticalSampling}, {'G'}, {'B'}};
}

const Bytes kRgbIds = {'R', 'G', 'B'};

/// A file with one scan of all \p components.
Bytes SequentialFile(int width, int height, const std::vector<FrameComponent>& components,
                     const Bytes& imageData, const Bytes& applicationData = {}) {
  Bytes ids;
  for (const FrameComponent& component : components) {
    ids.push_back(component.id);
  }
  return Join({kStart, applicationData, kStep8, kHuffman,
               Frame(kBaseline, width, height, components), ScanHeader(ids), imageData, kEnd});
}

Bytes GrayFile(int width, int height, const std::vector<int>& blocks) {
  return SequentialFile(width, height, kGray, FlatBlocks(blocks));
}

/// Sample at \p x and \p y of a block whose average is \p average, and whose only other coefficient
/// is \p coefficient at \p u and \p v. This is the formula in section A.3.3 of ITU-T T.81.
int SampleFromCoefficient(double coefficient, int u, int v, std::uint32_t x, std::uint32_t y,
                          double average = 128) {
  const auto scale = [](int frequency) { return frequency == 0 ? std::numbers::sqrt2 / 2 : 1.0; };
  const auto wave = [](int frequency, std::uint32_t position) {
    return std::cos((2 * position + 1) * frequency * std::numbers::pi / 16);
  };
  const double sample = average + coefficient * scale(u) * scale(v) / 4 * wave(u, x) * wave(v, y);
  return std::clamp(static_cast<int>(std::lround(sample)), 0, 255);
}

TEST(JpegDecoderTest, HeaderOfASequentialImage) {
  // 3 x 2 blocks of 64 samples.
  const Bytes file = Join({kStart, Frame(kBaseline, 17, 9, kGray)});
  EXPECT_THAT(
      JpegDecoder::ReadHeader(file),
      VariantWith<Header>(Header{17, 9, 3 * 2 * 64 + (17 + 3) + JpegDecoder::kFixedWorkingBytes}));
  EXPECT_THAT((Header{17, 9, 0}.outputBytes()), Eq(17u * 9u * 4u));
}

TEST(JpegDecoderTest, HeaderOfAProgressiveImage) {
  // 3 x 2 blocks of the first component, and 2 x 1 of each of the others. Each has 64 samples, 64
  // coefficients of two bytes, and a bit for each coefficient.
  const Bytes file = Join({kStart, Frame(kProgressive, 17, 9, {{1, 2, 2}, {2}, {3}})});
  EXPECT_THAT(
      JpegDecoder::ReadHeader(file),
      VariantWith<Header>(Header{
          17, 9, (3 * 2 + 2 + 2) * (64 * 3 + 8) + 3 * (17 + 3) + JpegDecoder::kFixedWorkingBytes}));
}

TEST(JpegDecoderTest, HeaderDoesNotCountBlocksThatOnlyPadTheImage) {
  // An interleaved scan has 16 blocks of the first component for this pixel.
  const Bytes file = Join({kStart, Frame(kBaseline, 1, 1, RgbComponents(4, 4))});
  EXPECT_THAT(
      JpegDecoder::ReadHeader(file),
      VariantWith<Header>(Header{1, 1, 3 * 64 + 3 * (1 + 3) + JpegDecoder::kFixedWorkingBytes}));
}

TEST(JpegDecoderTest, HeaderOfTheLargestImage) {
  const Bytes file = Join({kStart, Frame(kProgressive, 65535, 65535, kFourComponents)});
  constexpr std::uint64_t kBlocks = std::uint64_t{8192} * 8192;
  EXPECT_THAT(JpegDecoder::ReadHeader(file),
              VariantWith<Header>(Header{
                  65535, 65535,
                  4 * (kBlocks * (64 * 3 + 8) + 65535 + 3) + JpegDecoder::kFixedWorkingBytes}));
  EXPECT_THAT((Header{65535, 65535, 0}.outputBytes()), Eq(std::uint64_t{17179344900}));
}

TEST(JpegDecoderTest, HeaderEndsAtTheFrame) {
  EXPECT_THAT(JpegDecoder::ReadHeader(Join({kStart, Frame(kBaseline, 8, 8, kGray), {0xFF}})),
              VariantWith<Header>(AllOf(Field(&Header::width, 8u), Field(&Header::height, 8u))));
}

TEST(JpegDecoderTest, WorkingMemoryStaysBelowTheDocumentedLimit) {
  for (const auto& [width, height] :
       std::vector<std::pair<int, int>>{{1, 1}, {1, 1000}, {1000, 1}, {9, 9}, {1000, 999}}) {
    for (const int sampling : {1, 2, 4}) {
      SCOPED_TRACE(testing::Message() << width << "x" << height << ", sampling " << sampling);
      const Bytes file = Join({kStart, Frame(kProgressive, width, height,
                                             {{1, sampling, sampling}, {2}, {3}, {4, sampling}})});
      const std::uint64_t paddedOutput = std::uint64_t{4} * (width + 7) * (height + 7);
      EXPECT_THAT(JpegDecoder::ReadHeader(file),
                  VariantWith<Header>(Field(&Header::workingBytes,
                                            testing::Le(25 * paddedOutput / 8 + 4 * (width + 3) +
                                                        JpegDecoder::kFixedWorkingBytes))));
    }
  }
}

TEST(JpegDecoderTest, FlatBlock) {
  for (const int difference : {-128, -100, -1, 0, 1, 77, 127}) {
    SCOPED_TRACE(difference);
    ExpectSameImage(DecodeImage(GrayFile(8, 8, {difference})),
                    SolidImage(8, 8, Gray(128 + difference)));
  }
}

TEST(JpegDecoderTest, SamplesOutOfRangeAreClamped) {
  ExpectSameImage(
      DecodeImage(GrayFile(16, 8, {-1000, 1000})),
      MakeImage(16, 8, [](std::uint32_t x, std::uint32_t) { return Gray(x < 8 ? 0 : 255); }));
}

TEST(JpegDecoderTest, FlatBlockRoundsToTheNearestSample) {
  // A step of 1 is an eighth of a sample value.
  for (const auto& [coefficient, sample] :
       std::vector<std::pair<int, int>>{{3, 128}, {4, 129}, {-4, 128}, {-5, 127}, {12, 130}}) {
    SCOPED_TRACE(coefficient);
    const Bytes file = Join({kStart, QuantizationTable(1), kHuffman, Frame(kBaseline, 8, 8, kGray),
                             ScanHeader({1}), EntropyWriter().flat(coefficient).finish(), kEnd});
    ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(sample)));
  }
}

TEST(JpegDecoderTest, EachCoefficientHasItsWave) {
  // Column and row of each coefficient, along the diagonals of the block.
  std::vector<std::pair<int, int>> zigzag;
  for (int diagonal = 0; diagonal < 15; ++diagonal) {
    for (int i = 0; i <= diagonal; ++i) {
      const int u = diagonal % 2 == 0 ? i : diagonal - i;
      if (u < 8 && diagonal - u < 8) {
        zigzag.emplace_back(u, diagonal - u);
      }
    }
  }

  constexpr int kStep = 4;
  constexpr int kValue = 22;
  for (int k = 1; k < 64; ++k) {
    SCOPED_TRACE(k);
    EntropyWriter writer;
    writer.dc(0);
    int zeros = k - 1;
    for (; zeros >= 16; zeros -= 16) {
      writer.sixteenZeros();
    }
    writer.ac(zeros, kValue);
    if (k < 63) {
      writer.endOfBlock();
    }
    const Bytes file =
        Join({kStart, QuantizationTable(kStep), kHuffman, Frame(kExtendedSequential, 8, 8, kGray),
              ScanHeader({1}), writer.finish(), kEnd});

    const auto [u, v] = zigzag[static_cast<std::size_t>(k)];
    const auto colorAt = [u = u, v = v](std::uint32_t x, std::uint32_t y) {
      return Gray(SampleFromCoefficient(kStep * kValue, u, v, x, y));
    };
    ExpectSameImage(DecodeImage(file), MakeImage(8, 8, colorAt));
  }
}

TEST(JpegDecoderTest, QuantizationTablesWith8And16Bits) {
  Bytes parameters = {0x10};
  for (int i = 0; i < 64; ++i) {
    parameters.push_back(1);
    parameters.push_back(0x40);
  }
  // The second table in the segment is not used. The step of the first one is 320.
  parameters.push_back(0x01);
  parameters.insert(parameters.end(), 64, 1);
  const Bytes file =
      Join({kStart, Segment(0xDB, parameters), kHuffman, Frame(kExtendedSequential, 8, 8, kGray),
            ScanHeader({1}), EntropyWriter().flat(-2).finish(), kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(128 - 2 * 320 / 8)));
}

TEST(JpegDecoderTest, PartialBlocksAtTheRightAndBottom) {
  for (const auto& [width, height] :
       std::vector<std::pair<int, int>>{{1, 1}, {7, 3}, {8, 9}, {9, 8}, {17, 15}}) {
    SCOPED_TRACE(testing::Message() << width << "x" << height);
    const int blocksWide = (width + 7) / 8;
    std::vector<int> blocks;
    for (int i = 0; i < blocksWide * ((height + 7) / 8); ++i) {
      blocks.push_back(20 * i - 50);
    }
    const auto colorAt = [&](std::uint32_t x, std::uint32_t y) {
      return Gray(128 + blocks[y / 8 * static_cast<std::uint32_t>(blocksWide) + x / 8]);
    };
    ExpectSameImage(
        DecodeImage(GrayFile(width, height, blocks)),
        MakeImage(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), colorAt));
  }
}

struct ColorCase {
  std::string name;
  std::vector<FrameComponent> components;
  Bytes applicationData;
  std::vector<int> samples;
  Rgb expected;

  friend std::ostream& operator<<(std::ostream& os, const ColorCase& test) {
    return os << test.name;
  }
};

class JpegDecoderColorTest : public testing::TestWithParam<ColorCase> {};

TEST_P(JpegDecoderColorTest, ConvertsToRgb) {
  std::vector<int> differences;
  for (const int sample : GetParam().samples) {
    differences.push_back(sample - 128);
  }
  const Bytes file =
      SequentialFile(5, 3, GetParam().components, FlatBlocks(differences, differences.size()),
                     GetParam().applicationData);
  ExpectSameImage(DecodeImage(file), SolidImage(5, 3, GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Colors, JpegDecoderColorTest,
    testing::Values(
        ColorCase{"Gray", kGray, {}, {90}, {90, 90, 90}},
        // JFIF: 100 + 1.402 * 72, 100 - 0.34414 * -38 - 0.71414 * 72, 100 + 1.772 * -38.
        ColorCase{"YCbCr", kYCbCr, {}, {100, 90, 200}, {201, 62, 33}},
        ColorCase{"YCbCrClamped", kYCbCr, {}, {250, 255, 255}, {255, 116, 255}},
        ColorCase{"OtherNames", {{0}, {1}, {2}}, {}, {100, 90, 200}, {201, 62, 33}},
        ColorCase{"RgbNames", RgbComponents(), {}, {100, 90, 200}, {100, 90, 200}},
        ColorCase{"LowerCaseRgbNames", {{'r'}, {'g'}, {'b'}}, {}, {100, 90, 200}, {201, 62, 33}},
        ColorCase{"AdobeRgb", kYCbCr, AdobeSegment(0), {100, 90, 200}, {100, 90, 200}},
        ColorCase{"AdobeYCbCr", kYCbCr, AdobeSegment(1), {100, 90, 200}, {201, 62, 33}},
        ColorCase{"AdobeUnknownTransform", kYCbCr, AdobeSegment(7), {100, 90, 200}, {201, 62, 33}},
        // The Adobe segment takes precedence over the names of the components.
        ColorCase{"AdobeYCbCrWithRgbNames",
                  RgbComponents(),
                  AdobeSegment(1),
                  {100, 90, 200},
                  {201, 62, 33}},
        // JFIF allows only YCbCr, so it takes precedence over both.
        ColorCase{"JfifAndAdobeRgb",
                  kYCbCr,
                  Join({JfifSegment(), AdobeSegment(0)}),
                  {100, 90, 200},
                  {201, 62, 33}},
        ColorCase{
            "JfifWithRgbNames", RgbComponents(), JfifSegment(), {100, 90, 200}, {201, 62, 33}},
        // Shorter segments than those of the formats are ignored.
        ColorCase{
            "ShortJfifAndAdobeRgb",
            kYCbCr,
            Join({Segment(0xE0, {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0}), AdobeSegment(0)}),
            {100, 90, 200},
            {100, 90, 200}},
        // Inks are stored inverted: 200 * 128 / 255, 150 * 128 / 255, 100 * 128 / 255.
        ColorCase{"Cmyk", kFourComponents, AdobeSegment(0), {200, 150, 100, 128}, {100, 75, 50}},
        ColorCase{"CmykWithoutAdobe", kFourComponents, {}, {200, 150, 100, 128}, {100, 75, 50}},
        ColorCase{
            "CmykWithJfif", kFourComponents, JfifSegment(), {200, 150, 100, 128}, {100, 75, 50}},
        // The color of YCbCr is inverted: (255 - 201) * 128 / 255 and so on.
        ColorCase{"Ycck", kFourComponents, AdobeSegment(2), {100, 90, 200, 128}, {27, 97, 111}},
        ColorCase{"FourWithAnUnknownTransform",
                  kFourComponents,
                  AdobeSegment(1),
                  {100, 90, 200, 128},
                  {27, 97, 111}}),
    [](const testing::TestParamInfo<ColorCase>& info) { return info.param.name; });

/// Samples of the green component for a file in which only green is scaled up.
std::vector<int> GreenInRow(const Image& image, std::size_t y, std::size_t begin, std::size_t end) {
  std::vector<int> result;
  for (std::size_t x = begin; x < end; ++x) {
    result.push_back(image.pixel(x, y)[1]);
  }
  return result;
}

/// An interleaved image with a red component of \p horizontalSampling x \p verticalSampling, and
/// one flat green block of each of the \p green values.
Bytes ScaledGreenFile(int width, int height, int horizontalSampling, int verticalSampling,
                      const std::vector<int>& green) {
  EntropyWriter writer;
  int previous = 128;
  for (const int value : green) {
    for (int i = 0; i < horizontalSampling * verticalSampling; ++i) {
      writer.flat(0);
    }
    writer.flat(value - previous).flat(0);
    previous = value;
  }
  return SequentialFile(width, height, RgbComponents(horizontalSampling, verticalSampling),
                        writer.finish());
}

TEST(JpegDecoderTest, InterpolatesHalfWidth) {
  // The centers of the pixels are at 1/4 and 3/4 between those of the samples 28 and 228.
  const Image image = DecodeImage(ScaledGreenFile(32, 8, 2, 1, {28, 228}));
  EXPECT_THAT(GreenInRow(image, 3, 12, 20), ElementsAreArray({28, 28, 28, 78, 178, 228, 228, 228}));
}

TEST(JpegDecoderTest, InterpolatesHalfHeight) {
  const Image image = DecodeImage(ScaledGreenFile(8, 32, 1, 2, {28, 228}));
  std::vector<int> column;
  for (std::size_t y = 12; y < 20; ++y) {
    column.push_back(image.pixel(3, y)[1]);
  }
  EXPECT_THAT(column, ElementsAreArray({28, 28, 28, 78, 178, 228, 228, 228}));
}

TEST(JpegDecoderTest, InterpolatesHalfWidthAndHeight) {
  const Image image = DecodeImage(ScaledGreenFile(32, 32, 2, 2, {28, 228, 128, 64}));
  EXPECT_THAT(GreenInRow(image, 14, 14, 18), ElementsAreArray({28, 78, 178, 228}));
  // For example (9 * 28 + 3 * 228 + 3 * 128 + 64) / 16, which is 86.5.
  EXPECT_THAT(GreenInRow(image, 15, 14, 18), ElementsAreArray({53, 86, 154, 187}));
  EXPECT_THAT(GreenInRow(image, 16, 14, 18), ElementsAreArray({103, 103, 105, 105}));
  EXPECT_THAT(GreenInRow(image, 17, 14, 18), ElementsAreArray({128, 112, 80, 64}));
}

TEST(JpegDecoderTest, HalvesBetweenSamplesRoundInOppositeDirections) {
  // The values between the samples 28 and 30 are 28.5 and 29.5. As in libjpeg-turbo, the first one
  // is rounded up and the second one down, or the other way round in both directions at once.
  EXPECT_THAT(GreenInRow(DecodeImage(ScaledGreenFile(32, 8, 2, 1, {28, 30})), 0, 14, 18),
              ElementsAreArray({28, 29, 29, 30}));
  const Image half = DecodeImage(ScaledGreenFile(8, 32, 1, 2, {28, 30}));
  EXPECT_THAT(GreenInRow(half, 15, 0, 1), ElementsAreArray({29}));
  EXPECT_THAT(GreenInRow(half, 16, 0, 1), ElementsAreArray({29}));
  EXPECT_THAT(GreenInRow(DecodeImage(ScaledGreenFile(32, 32, 2, 2, {28, 30, 28, 30})), 0, 14, 18),
              ElementsAreArray({28, 28, 30, 30}));
}

TEST(JpegDecoderTest, InterpolatesTheLastPixelsOfHalfWidth) {
  // A green block with a horizontal gradient, whose last two samples are 81 and 73.
  const Bytes data = EntropyWriter().flat(0).flat(0).dc(0).ac(0, 40).endOfBlock().flat(0).finish();
  const Image image = DecodeImage(SequentialFile(16, 8, RgbComponents(2, 1), data));
  // The second to last pixel is (3 * 73 + 81) / 4, and the one before is (3 * 81 + 73) / 4.
  EXPECT_THAT(GreenInRow(image, 0, 12, 16), ElementsAreArray({85, 79, 75, 73}));
}

TEST(JpegDecoderTest, RepeatsSamplesForLargerScales) {
  for (const auto& [horizontal, vertical] :
       std::vector<std::pair<int, int>>{{3, 1}, {1, 3}, {4, 1}, {1, 4}, {3, 2}, {2, 4}, {4, 4}}) {
    SCOPED_TRACE(testing::Message() << horizontal << "x" << vertical);
    const int width = 16 * horizontal - 3;
    const int height = 16 * vertical - 2;
    const std::vector<int> green = {10, 220, 90, 150};
    const auto colorAt = [&, unitWidth = static_cast<std::uint32_t>(8 * horizontal),
                          unitHeight = static_cast<std::uint32_t>(8 * vertical)](std::uint32_t x,
                                                                                 std::uint32_t y) {
      return Rgb{128, green[y / unitHeight * 2 + x / unitWidth], 128};
    };
    ExpectSameImage(
        DecodeImage(ScaledGreenFile(width, height, horizontal, vertical, green)),
        MakeImage(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), colorAt));
  }
}

TEST(JpegDecoderTest, OrderOfBlocksForAllSamplingFactors) {
  for (int horizontal = 1; horizontal <= 4; ++horizontal) {
    for (int vertical = 1; vertical <= 4; ++vertical) {
      SCOPED_TRACE(testing::Message() << horizontal << "x" << vertical);
      // Two units next to each other. Red blocks are different, and green and blue are flat.
      EntropyWriter writer;
      std::vector<int> red;
      int previous = 0;
      for (int i = 0; i < 2 * horizontal * vertical; ++i) {
        red.push_back(6 * i - 100);
        writer.flat(red.back() - previous);
        previous = red.back();
        if (i + 1 == horizontal * vertical) {
          writer.flat(-20).flat(30);
        }
      }
      writer.flat(0).flat(0);

      const auto h = static_cast<std::uint32_t>(horizontal);
      const auto v = static_cast<std::uint32_t>(vertical);
      const auto colorAt = [&](std::uint32_t x, std::uint32_t y) {
        const std::uint32_t blockX = x / 8;
        const std::uint32_t index = blockX / h * h * v + y / 8 * h + blockX % h;
        return Rgb{128 + red[index], 108, 158};
      };
      ExpectSameImage(
          DecodeImage(SequentialFile(16 * horizontal, 8 * vertical,
                                     RgbComponents(horizontal, vertical), writer.finish())),
          MakeImage(16 * h, 8 * v, colorAt));
    }
  }
}

TEST(JpegDecoderTest, ComponentsWithDifferentSmallerAxes) {
  // Each unit has two red, two green and one blue block, and no component has the full size.
  const Bytes data = EntropyWriter().flat(10).flat(0).flat(-20).flat(0).flat(30).finish();
  const Bytes file = SequentialFile(16, 16, {{'R', 2, 1}, {'G', 1, 2}, {'B', 1, 1}}, data);
  ExpectSameImage(DecodeImage(file), SolidImage(16, 16, {138, 108, 158}));
}

TEST(JpegDecoderTest, SamplingFactorsOfAGrayImageDoNotMatter) {
  const Bytes file = SequentialFile(16, 16, {{1, 4, 3}}, FlatBlocks({10, 20, 30, 40}));
  ExpectSameImage(DecodeImage(file), DecodeImage(GrayFile(16, 16, {10, 20, 30, 40})));
}

TEST(JpegDecoderTest, SeparateScansHaveNoPadding) {
  // 17 x 9 pixels have 3 x 2 red blocks. An interleaved scan pads them to 4 x 2.
  const std::vector<FrameComponent> components = RgbComponents(2, 2);
  const Bytes interleaved = SequentialFile(17, 9, components,
                                           EntropyWriter()
                                               .flat(-60)
                                               .flat(20)
                                               .flat(60)
                                               .flat(20)  // Red: -60, -40, 20, 40.
                                               .flat(-30)
                                               .flat(7)
                                               .flat(-60)
                                               .flat(99)
                                               .flat(-19)
                                               .flat(-1)  // Red: -20, padding, 60, padding.
                                               .flat(0)
                                               .flat(0)
                                               .finish());
  const Bytes separate = Join({kStart, kStep8, kHuffman, Frame(kBaseline, 17, 9, components),
                               ScanHeader({'B'}), FlatBlocks({7, 7}),  //
                               ScanHeader({'R'}), FlatBlocks({-60, -40, -20, 20, 40, 60}),
                               ScanHeader({'G'}), FlatBlocks({-30, -30}), kEnd});
  const auto colorAt = [](std::uint32_t x, std::uint32_t y) {
    constexpr std::array<int, 6> kRed = {-60, -40, -20, 20, 40, 60};
    return Rgb{128 + kRed[y / 8 * 3 + x / 8], 98, 135};
  };
  ExpectSameImage(DecodeImage(separate), MakeImage(17, 9, colorAt));
  ExpectSameImage(DecodeImage(interleaved), MakeImage(17, 9, colorAt));
}

TEST(JpegDecoderTest, ComponentsWithTheSameName) {
  // Interleaved, a component is found by its name and position.
  const Bytes data = FlatBlocks({-28, -38, 72}, 3);
  const Image expected = DecodeImage(SequentialFile(8, 8, kYCbCr, data));
  ExpectSameImage(DecodeImage(SequentialFile(8, 8, {{1}, {1}, {1}}, data)), expected);
  ExpectSameImage(DecodeImage(SequentialFile(8, 8, {{0}, {0}, {0}}, data)), expected);
  ExpectSameImage(DecodeImage(SequentialFile(8, 8, {{1}, {2}, {2}}, data)), expected);
}

TEST(JpegDecoderTest, RestartMarkersResetThePrediction) {
  Bytes data;
  std::vector<int> blocks;
  for (std::uint8_t interval = 0; interval < 10; ++interval) {
    const int value = 10 * interval - 45;
    blocks.push_back(value);
    blocks.push_back(value + 3);
    data = Join({data, FlatBlocks({value, value + 3})});
    if (interval < 9) {
      data = Join({data, {0xFF, static_cast<std::uint8_t>(0xD0 + interval % 8)}});
    }
  }
  const Bytes file = Join({kStart, kStep8, kHuffman, RestartInterval(2),
                           Frame(kBaseline, 160, 8, kGray), ScanHeader({1}), data, kEnd});
  ExpectSameImage(DecodeImage(file), DecodeImage(GrayFile(160, 8, blocks)));
}

TEST(JpegDecoderTest, RestartIntervalsOfInterleavedUnits) {
  const Bytes unit = EntropyWriter().flat(10).flat(0).flat(-20).flat(30).finish();
  const Bytes file = Join({kStart,
                           kStep8,
                           kHuffman,
                           Frame(kBaseline, 48, 8, RgbComponents(2, 1)),
                           RestartInterval(1),
                           ScanHeader(kRgbIds),  //
                           unit,
                           {0xFF, 0xD0},
                           unit,
                           {0xFF, 0xFF, 0xD1},
                           unit,
                           {0xFF, 0xD2},
                           kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(48, 8, {138, 108, 158}));
}

TEST(JpegDecoderTest, ShortRestartIntervalContinuesAfterTheMarker) {
  // The first interval should have three blocks, but its data ends within the second.
  const Bytes file = Join({kStart,
                           kStep8,
                           kHuffman,
                           RestartInterval(3),
                           Frame(kBaseline, 48, 8, kGray),
                           ScanHeader({1}),
                           EntropyWriter().flat(40).bits(0, 6).finish(),
                           {0xFF, 0xD0},
                           FlatBlocks({-10, -20, -30}),
                           kEnd});
  const Image image = DecodeImage(file);
  ExpectSameImage(image, MakeImage(48, 8, [](std::uint32_t x, std::uint32_t) {
                    constexpr std::array<int, 6> kSamples = {168, 128, 128, 118, 108, 98};
                    return Gray(kSamples[x / 8]);
                  }));
}

TEST(JpegDecoderTest, StuffedBytes) {
  // The ten bits of the value 1023 start at a byte.
  const Bytes data = EntropyWriter().dc(8).ac(0, 1023).endOfBlock().finish();
  ASSERT_THAT(data, ElementsAreArray({0x48, 0x0A, 0xFF, 0x00, 0xC0, 0x3F}));
  const Bytes file = Join({kStart, QuantizationTable(1), kHuffman, Frame(kBaseline, 8, 8, kGray),
                           ScanHeader({1}), data, kEnd});
  const auto colorAt = [](std::uint32_t x, std::uint32_t y) {
    return Gray(SampleFromCoefficient(1023, 1, 0, x, y, 128 + 8 / 8));
  };
  ExpectSameImage(DecodeImage(file), MakeImage(8, 8, colorAt));
}

TEST(JpegDecoderTest, FillBytesBeforeMarkers) {
  const Bytes fill = {0xFF, 0xFF, 0xFF};
  const Bytes file =
      Join({kStart, fill, kStep8, fill, kHuffman, fill, Frame(kBaseline, 8, 8, kGray), fill,
            ScanHeader({1}), FlatBlocks({33}), fill, kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(161)));
}

TEST(JpegDecoderTest, IgnoresCommentsAndUnknownApplicationData) {
  // The segments contain what looks like an end marker, and a tag that is too short.
  const Bytes extra = Join({Segment(0xFE, {0xFF, 0xD9}), Segment(0xE1, {0xFF, 0xD9, 0xFF, 0xDA}),
                            Segment(0xE0, {'J', 'F'}), Segment(0xEE, {'A', 'd', 'o', 'b', 'e', 0}),
                            Segment(0xFE, {})});
  const Bytes file = Join({kStart,
                           extra,
                           kStep8,
                           kHuffman,
                           Frame(kBaseline, 8, 8, kGray),
                           extra,
                           ScanHeader({1}),
                           FlatBlocks({33}),
                           extra,
                           kEnd,
                           {1, 2, 3}});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(161)));
}

TEST(JpegDecoderTest, IgnoresTheNumberOfLinesAfterAScan) {
  for (const std::uint8_t lines : {5, 9}) {
    SCOPED_TRACE(int{lines});
    const Bytes file = Join({kStart, kStep8, kHuffman, Frame(kBaseline, 8, 5, kGray),
                             ScanHeader({1}), FlatBlocks({33}), Segment(0xDC, {0, lines}), kEnd});
    ExpectSameImage(DecodeImage(file), SolidImage(8, 5, Gray(161)));
  }
}

TEST(JpegDecoderTest, SkipsMarkersWithoutSegments) {
  // A marker for temporary use, and restart markers.
  const Bytes markers = {0xFF, 0x01, 0xFF, 0xD0, 0xFF, 0xD7, 0xFF, 0xFF, 0x01};
  const Bytes file =
      Join({kStart, markers, kStep8, markers, kHuffman, Frame(kBaseline, 8, 8, kYCbCr), markers,
            ScanHeader({1}), FlatBlocks({33}), markers, ScanHeader({2}), FlatBlocks({0}),
            ScanHeader({3}), FlatBlocks({0}), markers, kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(161)));
}

TEST(JpegDecoderTest, IgnoresTheCoefficientsAndBitsInSequentialScanHeaders) {
  for (const ScanRange& range : {ScanRange{.start = 0, .end = 0}, ScanRange{.start = 1, .end = 63},
                                 ScanRange{.lowBit = 1}, ScanRange{.highBit = 15, .lowBit = 15}}) {
    SCOPED_TRACE(testing::Message() << range.start << " to " << range.end << ", " << range.highBit
                                    << ", " << range.lowBit);
    const Bytes data = EntropyWriter().dc(10).ac(0, 5).endOfBlock().finish();
    const Bytes file = Join({kStart, kStep8, kHuffman, Frame(kBaseline, 8, 8, kGray),
                             ScanHeader({1}, range), data, kEnd});
    ExpectSameImage(DecodeImage(file), DecodeImage(SequentialFile(8, 8, kGray, data)));
  }
}

TEST(JpegDecoderTest, ProgressiveScansOnlyNeedTheTablesTheyUse) {
  // The first scan has no second table, and the second one no first table.
  const Bytes file = Join({kStart, kStep8, kHuffman, Frame(kProgressive, 8, 8, kGray),
                           Segment(0xDA, {1, 1, 0x0F, 0, 0, 0}), EntropyWriter().dc(10).finish(),
                           Segment(0xDA, {1, 1, 0xF0, 1, 63, 0}),
                           EntropyWriter().ac(0, 5).endOfBand(1).finish(), kEnd});
  const Bytes data = EntropyWriter().dc(10).ac(0, 5).endOfBlock().finish();
  ExpectSameImage(DecodeImage(file), DecodeImage(SequentialFile(8, 8, kGray, data)));
}

TEST(JpegDecoderTest, TablesApplyFromTheNextScan) {
  const Bytes file =
      Join({kStart, QuantizationTable(8), kHuffman, Frame(kBaseline, 8, 8, RgbComponents()),
            ScanHeader({'R'}), FlatBlocks({10}), QuantizationTable(16), ScanHeader({'G'}),
            FlatBlocks({10}), QuantizationTable(24), ScanHeader({'B'}), FlatBlocks({10}), kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, {138, 148, 158}));
}

TEST(JpegDecoderTest, ProgressiveComponentsKeepTheTableOfTheirFirstScan) {
  constexpr ScanRange kDc = {.start = 0, .end = 0};
  const auto dc = [] { return EntropyWriter().dc(10).finish(); };
  const Bytes file =
      Join({kStart, QuantizationTable(8), kHuffman, Frame(kProgressive, 8, 8, RgbComponents()),
            ScanHeader({'R'}, kDc), dc(), QuantizationTable(16), ScanHeader({'G'}, kDc), dc(),
            QuantizationTable(24), ScanHeader({'B'}, kDc), dc(), kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, {138, 148, 158}));
}

TEST(JpegDecoderTest, ProgressiveScansRefineCoefficients) {
  // Five blocks in a row. The values by position, in zigzag order:
  //   50, 5, -3, 0, 1, and 2 at position 20
  //   -20
  //   10, 0, 0, 1, 0, -6
  //   0
  //   7, 1
  const Bytes sequential = SequentialFile(40, 8, kGray,
                                          EntropyWriter()
                                              .dc(50)
                                              .ac(0, 5)
                                              .ac(0, -3)
                                              .ac(1, 1)
                                              .ac(15, 2)
                                              .endOfBlock()
                                              .dc(-70)
                                              .endOfBlock()
                                              .dc(30)
                                              .ac(2, 1)
                                              .ac(1, -6)
                                              .endOfBlock()
                                              .dc(-10)
                                              .endOfBlock()
                                              .dc(7)
                                              .ac(0, 1)
                                              .endOfBlock()
                                              .finish());

  // All but the last bit of the first coefficients: 25, -10, 5, 0, 3.
  const Bytes dc = Join({ScanHeader({1}, {.start = 0, .end = 0, .highBit = 0, .lowBit = 1}),
                         EntropyWriter().dc(25).dc(-35).dc(15).dc(-5).dc(3).finish()});
  const Bytes dcRefinement = Join({ScanHeader({1}, {.start = 0, .end = 0, .highBit = 1}),
                                   EntropyWriter().bits(0b00001, 5).finish()});
  // All but the last bit of positions 1 to 5. A run ends the first two blocks, and another one the
  // last two. The third block ends with its last position.
  const Bytes low =
      Join({ScanHeader({1}, {.start = 1, .end = 5, .highBit = 0, .lowBit = 1}),
            EntropyWriter().ac(0, 2).ac(0, -1).endOfBand(2).ac(4, -3).endOfBand(2).finish()});
  const Bytes high = Join(
      {ScanHeader({1}, {.start = 6, .end = 63}), EntropyWriter().ac(14, 2).endOfBand(5).finish()});
  // The last bit of positions 1 to 5. The bits of coefficients that are not new follow the code
  // that skips them.
  const Bytes lowRefinement =
      Join({ScanHeader({1}, {.start = 1, .end = 5, .highBit = 1}), EntropyWriter()
                                                                       .ac(1, 1)
                                                                       .bits(0b11, 2)
                                                                       .endOfBand(2)
                                                                       .ac(2, 1)
                                                                       .endOfBand(2)
                                                                       .bits(0, 1)
                                                                       .ac(0, 1)
                                                                       .endOfBand(1)
                                                                       .finish()});

  const Bytes start = Join({kStart, kStep8, kHuffman, Frame(kProgressive, 40, 8, kGray)});
  const Image expected = DecodeImage(sequential);
  ExpectSameImage(DecodeImage(Join({start, dc, low, high, lowRefinement, dcRefinement, kEnd})),
                  expected);
  ExpectSameImage(DecodeImage(Join({start, dc, dcRefinement, high, low, lowRefinement, kEnd})),
                  expected);
}

TEST(JpegDecoderTest, ProgressiveRefinementSkipsSixteenZeros) {
  // 5 at position 1, and 1 at position 30.
  const Bytes sequential = SequentialFile(
      8, 8, kGray, EntropyWriter().dc(0).ac(0, 5).sixteenZeros().ac(12, 1).endOfBlock().finish());
  const Bytes progressive =
      Join({kStart, kStep8, kHuffman, Frame(kProgressive, 8, 8, kGray),
            ScanHeader({1}, {.start = 1, .end = 63, .highBit = 0, .lowBit = 1}),
            EntropyWriter().ac(0, 2).endOfBand(1).finish(),
            ScanHeader({1}, {.start = 1, .end = 63, .highBit = 1}),
            EntropyWriter().sixteenZeros().bits(1, 1).ac(12, 1).endOfBand(1).finish(), kEnd});
  ExpectSameImage(DecodeImage(progressive), DecodeImage(sequential));
}

TEST(JpegDecoderTest, ProgressiveRestartEndsTheRunOfEmptyBlocks) {
  // The run in the first interval claims 20 blocks, but the interval has two.
  const Bytes file = Join({kStart,
                           kStep8,
                           kHuffman,
                           RestartInterval(2),
                           Frame(kProgressive, 32, 8, kGray),
                           ScanHeader({1}, {.start = 1, .end = 63}),
                           EntropyWriter().endOfBand(20).finish(),
                           {0xFF, 0xD0},
                           EntropyWriter().ac(0, 40).endOfBand(1).endOfBand(1).finish(),
                           kEnd});
  const auto colorAt = [](std::uint32_t x, std::uint32_t y) {
    return Gray(x / 8 == 2 ? SampleFromCoefficient(8 * 40, 1, 0, x % 8, y) : 128);
  };
  ExpectSameImage(DecodeImage(file), MakeImage(32, 8, colorAt));
}

TEST(JpegDecoderTest, ProgressiveInterleavedScanWithPadding) {
  // Red has 3 x 2 blocks, which the scan pads to 4 x 2.
  const Bytes file =
      Join({kStart, kStep8, kHuffman, Frame(kProgressive, 17, 9, RgbComponents(2, 2)),
            ScanHeader(kRgbIds, {.start = 0, .end = 0}),
            EntropyWriter()
                .dc(-60)
                .dc(20)
                .dc(60)
                .dc(20)
                .dc(-30)
                .dc(7)
                .dc(-60)
                .dc(99)
                .dc(-19)
                .dc(-1)
                .dc(0)
                .dc(0)
                .finish(),
            kEnd});
  const auto colorAt = [](std::uint32_t x, std::uint32_t y) {
    constexpr std::array<int, 6> kRed = {-60, -40, -20, 20, 40, 60};
    return Rgb{128 + kRed[y / 8 * 3 + x / 8], 98, 135};
  };
  ExpectSameImage(DecodeImage(file), MakeImage(17, 9, colorAt));
}

/// 19 x 13 pixels of noise, `cjpeg -quality 85 -grayscale`. Its codes have up to 10 bits.
constexpr std::string_view kGraySequentialFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAUDBAQEAwUEBAQFBQUGBwwIBwcHBw8LCwkMEQ8SEhEPERETFhwXExQaFRER"
    "GCEYGh0dHx8fExciJCIeJBweHx7/wAALCAANABMBAREA/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QA"
    "tRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0"
    "NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2"
    "t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/9oACAEBAAA/AO08W6lpWleDrmTVJX0OC8gg"
    "nR7uSTzLiYoI0kZTKQANq4ViyxkruIDfJ4nY2N34l+IzTwtey2aFrfJvLc2kLMYQVOSytiOSKMKmSrxIBuHI9bt/gtbe"
    "IoE1q80fXZ7m6UPM0eqQwKrjhkCOgYBSCuTknbnc2dx8/wDjB4h1PVdQlguby6uBrN7HZxJcTbo4EjLFGdUCGV18s7SS"
    "MFs8kAiz+z9rIivtT8SXVlDL9klknjtoVWNcCe3TZkq2Bm53AjBHlqAcV22reItSl1a8aDVddgjFxIoQapIMYYgn5do5"
    "IzwB1r//2Q==";

/// The same coefficients in 6 scans, `jpegtran -progressive`.
constexpr std::string_view kGrayProgressiveFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAUDBAQEAwUEBAQFBQUGBwwIBwcHBw8LCwkMEQ8SEhEPERETFhwXExQaFRER"
    "GCEYGh0dHx8fExciJCIeJBweHx7/wgALCAANABMBAREA/8QAFgABAQEAAAAAAAAAAAAAAAAABgUD/9oACAEBAAAAAbQl"
    "af1t/wD/xAAaEAADAQEBAQAAAAAAAAAAAAACAwQFAQYR/9oACAEBAAEFAq2KVGAFTojijRzYoY1nn3fDbQzrf//EACcQ"
    "AAIABQMBCQAAAAAAAAAAAAECAAMREjETITIEIkFDgaGxwdLx/9oACAEBAAY/AmM06AcA9omrHFc/kVF5TjzW0Y+CB5Rr"
    "PJnlmzSaBBDOzazhBcdhT3xEzqWQG0khRt3r9vSHpNngXHxTH//EABwQAQACAgMBAAAAAAAAAAAAAAERMQAhQWFxgf/a"
    "AAgBAQABPyFQAu6hgjwaZNJvT1wTyNryNAUi8BkWWGPJCTqvlt5BEgSjKFCJFPc0NUkFUU9vjHqJEdnUZ//aAAgBAQAA"
    "ABAz/8QAGBABAQEBAQAAAAAAAAAAAAAAAREhADH/2gAIAQEAAT8Qt5r8BUMAwRDQOUybRRgKrAFVHI0GxwgnBOBDTV1p"
    "Q7i5hkVdylI1qCHlLqA22BZJEgM4EeAQkQvhqXA97//Z";

/// The samples that `djpeg` returns for both files.
constexpr std::string_view kGrayPixels =
    "seRSsf/Wd4td1EOfHWJPRJ91P4B3adCua4CCp1NAKAAlm3F3mzG3/7vvxtPNTqA3WwIMCFZPsB5Qat7ubbudkmCLZXsE"
    "X6JblGfP5ObNfr2n96Wkn0ZgZACWQIRfnqBmcLWQzqfeXRuCAD0PA1+yX+6QW9fLgemOI4+knBBlQ7DBvYtw+arn6Llh"
    "bRAGRBcXoF+uRrfSsvn8/6913MIBSEdFRlxgkZHv+MTstOimY2lDXB6lLXhYebTm5MaObqxpO1Mpp2hQjj01WZZMvP2Z"
    "moD3nVFysnoHBD0pDVuH2d36/82Ul1x3dWMNKnU5GymIQO5piKhxgQ==";

/// 19 x 13 pixels, `cjpeg -quality 75 -sample 2x2 -restart 1B`. Its codes have up to 16 bits.
constexpr std::string_view kColorSequentialFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwc"
    "KDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy"
    "MjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAANABMDASIAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcI"
    "CQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRol"
    "JicoKSo0NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ip"
    "qrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAA"
    "AAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAECAxEEBSExBhJBUQdhcRMiMoEIFEKRobHBCSMzUvAVYnLR"
    "ChYkNOEl8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaX"
    "mJmaoqOkpaanqKmqsrO0tba3uLm6wsPExcbHyMnK0tPU1dbX2Nna4uPk5ebn6Onq8vP09fb3+Pn6/90ABAAB/9oADAMB"
    "AAIRAxEAPwDpLtv7P0NvKBU7M5AwX4+v4153bxm914Ocnk444P6//rrtfGDeTB5CjAK54rlfC0MbX6s4LEE4GeOB6VnI"
    "0if/0O1s7JEs4la3BYLySaKdI4icxlQdvfav9QaK5zc//9k=";

/// The same coefficients in 10 scans, `jpegtran -progressive`.
constexpr std::string_view kColorProgressiveFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwc"
    "KDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy"
    "MjIyMjIyMjIyMjIyMjIyMjIyMjL/wgARCAANABMDASIAAhEBAxEB/8QAFwAAAwEAAAAAAAAAAAAAAAAAAAUGAf/EABUB"
    "AQEAAAAAAAAAAAAAAAAAAAIB/9oADAMBAAIQAxAAAAFlOulRVKaG/wD/xAAcEAACAgIDAAAAAAAAAAAAAAABAgMEEiEA"
    "IiP/2gAIAQEAAQUCbzgUZzonS5oVQMzrn//EABURAQEAAAAAAAAAAAAAAAAAAAEQ/9oACAEDAQE/ASf/xAAVEQEBAAAA"
    "AAAAAAAAAAAAAAABEP/aAAgBAgEBPwFn/8QAGRAAAwADAAAAAAAAAAAAAAAAABARASEi/9oACAEBAAY/AtLHJFD/xAAb"
    "EAEAAgIDAAAAAAAAAAAAAAABACERMVFhkf/aAAgBAQABPyF5NK9ljAAbYir8RRW4sqa6J//aAAwDAQACAAMAAAAQM9//"
    "xAAUEQEAAAAAAAAAAAAAAAAAAAAQ/9oACAEDAQE/EB//xAAUEQEAAAAAAAAAAAAAAAAAAAAQ/9oACAECAQE/EB//xAAd"
    "EAEAAwABBQAAAAAAAAAAAAABABEhUXGBodHx/9oACAEBAAE/EMhVuwpz17xCdutZj5+wdCNKzBqG2QiVC0XmHEF0Hl7B"
    "n//Z";

/// The same coefficients in 11 scans, some of which add the last three bits one at a time, with a
/// restart marker after every third unit, `jpegtran -scans <script> -restart 3B`.
constexpr std::string_view kColorDeepProgressiveFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwc"
    "KDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy"
    "MjIyMjIyMjIyMjIyMjIyMjIyMjL/wgARCAANABMDASIAAhEBAxEB/8QAFgABAQEAAAAAAAAAAAAAAAAAAAQF/8QAFQEB"
    "AQAAAAAAAAAAAAAAAAAAAQD/3QAEAAP/2gAMAwEAAhADEAAAAqc62QdMF//aAAwDAQACAAMAAAAhEN//xAAbEAACAgMB"
    "AAAAAAAAAAAAAAAAAQIDECExIv/aAAgBAQABPwN+YC3MS1w//9C4q7j/xAAVEQEBAAAAAAAAAAAAAAAAAAABEP/aAAgB"
    "AgEBPwFn/8QAFREBAQAAAAAAAAAAAAAAAAAAARD/2gAIAQMBAT8BJ//EABgQAAMBAQAAAAAAAAAAAAAAAAABIRFB/9oA"
    "CAEBAAE/MuEQ5x//0IWCIuQ//8QAGxABAAICAwAAAAAAAAAAAAAAAQAhETFRYZH/2gAIAQEAAT8heTSvZYwAG2J//9BV"
    "+IorcWVNdE//2gAMAwEAAgADAAAAEDPf/8QAHRABAAMAAQUAAAAAAAAAAAAAAQARIVFxgaHR8f/aAAgBAQABPxDIVbsK"
    "c9e8QnbrWY+fsHQjSs//0MGobZCJULReYcQXQeXsGf/EABQRAQAAAAAAAAAAAAAAAAAAABD/2gAIAQIBAT8QH//EABQR"
    "AQAAAAAAAAAAAAAAAAAAABD/2gAIAQMBAT8QH//Z";

/// The RGB pixels that `djpeg` returns for the three files.
constexpr std::string_view kColorPixels =
    "hYSChoWDmpaTqaWiw7660s3JvrexraaglIuEcGdgZVtSWlBHQzYtUUQ7cWNYcmRZjX9yoJKFrqCTgoF/n56cq6ekv7u4"
    "wr25sq2pq6SejoeBgnlyfXRtWlBHQDYtSj00UEM6YVNIh3lujoBzpZeKuqyfhYSCt7a0u7e008/MyMO/pJ+braagioN9"
    "h353bWRdYFZNU0lARzoxWEtCfW9kjH5zloh7sqSXzL6xiYiGrq2rr6uovLi1tbCsnJeTnpeRfXZwdm1mUklCVEpBVUtC"
    "QTQrV0pBfnBlemxhnI6BuKqd0cO2s7Kwu7q4wb26vbm2v7q2urWxnJWPe3RueG9oc2pjW1FIU0lAal1UdWhff3Fml4l+"
    "nI6BtKaZyLqtpqWjp6aktLCtrammsq2ps66qhX54YFlTb2ZfW1JLS0E4SD41U0Y9Z1pRgHJnj4F2pZeKuKqdxriroJ+d"
    "trWzvLi1u7e0uLOvrKejk4yGa2RedWxlUEdAWU9GYFZNTkE4a15Vm42CmIp/t6mcxbeqz8G0n56cy8rIwr67w7+8sayo"
    "k46KmZKMcWpkXFNMYVhRXVNKW1FIZllQcWRbiXtwp5mOwbOmzb+y1Ma5qKelrayqs6+ssKyppqGdkYyIeHFrZF1XSUA5"
    "WVBJVkxDYFZNa15VbWBXiHpvnY+Eu62gvrCjwbOmtLOxt7a0uLSxsKypop2ZjIeDc2xmX1hSVEtEWE9ISD41TEI5W05F"
    "a15Vl4l+s6WawbOmyLqt0cO2v768wL+9vLi1rammnJeTh4J+cGljXVZQUEdAVEtETUM6W1FIbmFYf3JpppiNuKqfw7Wo"
    "xLapxLapwcC+wsG/urazp6OglI+Lg356cWpkYFlTTEM8UklCV01EcWdeg3Ztj4J5rZ+UsaOYvK6hvrCjwrSnw8LAxMPB"
    "ubWyoJyZjIeDfnl1cWpkYVpUV05HUklCVEpBa2FYd2phiXxzrZ+Ur6GW1ce6zsCzxLap";

/// 19 x 7 pixels, `cjpeg -quality 60 -sample 2x1 -optimize`.
constexpr std::string_view kColorHalfWidthFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAA0JCgsKCA0LCgsODg0PEyAVExISEyccHhcgLikxMC4pLSwzOko+MzZGNywt"
    "QFdBRkxOUlNSMj5aYVpQYEpRUk//2wBDAQ4ODhMREyYVFSZPNS01T09PT09PT09PT09PT09PT09PT09PT09PT09PT09P"
    "T09PT09PT09PT09PT09PT09PT0//wAARCAAHABMDASEAAhEBAxEB/8QAFgABAQEAAAAAAAAAAAAAAAAAAAIE/8QAHhAA"
    "AgEFAAMAAAAAAAAAAAAAAQMCAAQFESEGIkH/xAAWAQEBAQAAAAAAAAAAAAAAAAACBAX/xAAeEQACAgEFAQAAAAAAAAAA"
    "AAABAgADESExYYGhsf/aAAwDAQACEQMRAD8AnA6Zl3LZrhOwe6FMdEs8mbbk+gPOn5SbBZxwvu8DELX3Mt+1sL50YNIi"
    "JcGzSpw7Ym6KayNV+T//2Q==";

/// The pixels that `djpeg` returns for this file, as RGB.
constexpr std::string_view kColorHalfWidthPixels =
    "bH6mVW6MRG1xRG9mVXdpgpCBqZmKp4l+n390lX+CZGWDUWCHZoGcb46Jf5heqLd2pKSMlYuKjICCaXeUSFt5NlVxQ2R1"
    "YXx1lp+Kw7STy6yXmHR4hWiETUp1OUduT214X39wdo5eq6R4vYB9tFlrnkNVeoGRS1Z0MkSCRlqPZ3p+mJ19ybiA27mU"
    "t4qnkm6sU0iKOkdxU3Jqb5JykqeIxLynzZuQtmpqlEZGgoOFTlFwNj2XSlWnZ3R9kJNmxLVk4L+Mvo+7iGC5QTaFJzZf"
    "P2NHaZBhl66ezry86JSS0Vtbpy8wcG9qRENiNDaaTVKwanR9lJlj0cJj8tSWw5XEflm5NC+DGjBZLVs0YJFambiwy8TL"
    "2pqRw2NVmjgtdHFsTElkNzuWSlCkZnR1mKBl1Mpo79aTzqnKhGe5PUGKJUNlLmZBZqBtp9HFz93dxa+Yqn5hhlk8h4WG"
    "WFpzNT2FOUeEWm5lmKNnzMhn1sN+vqOycWKdMkF6G0RgHF9AVJlsmtG8zdPP15CMzFpaqTY5";

/// 7 x 19 pixels, `cjpeg -quality 50 -sample 1x2 -optimize`.
constexpr std::string_view kColorHalfHeightFile =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDABALDA4MChAODQ4SERATGCgaGBYWGDEjJR0oOjM9PDkzODdASFxOQERXRTc4"
    "UG1RV19iZ2hnPk1xeXBkeFxlZ2P/2wBDARESEhgVGC8aGi9jQjhCY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2Nj"
    "Y2NjY2NjY2NjY2NjY2NjY2NjY2P/wAARCAATAAcDARIAAhEBAxEB/8QAFgABAQEAAAAAAAAAAAAAAAAAAQAE/8QAHxAA"
    "AQMDBQAAAAAAAAAAAAAAAQACAxESFAQhMUFh/8QAFwEAAwEAAAAAAAAAAAAAAAAAAAEDBP/EAB8RAAEDAwUAAAAAAAAA"
    "AAAAAAEAAhEDISIxNGFx8P/aAAwDAQACEQMRAD8ARBHFCMSSo7aU4zA42y2eVSMFgpTJ5Q10mQSerLNp2h8oLtyKjlS1"
    "ndFVrZa+sv/Z";

/// The pixels that `djpeg` returns for this file, as RGB.
constexpr std::string_view kColorHalfHeightPixels =
    "RS07UzhvbEytjWjIr32yx4N403k7Xj4xY0RjbVCge2G4jXGioHtysH9FlGcjjWpXgGuUbG6rXnKXXHtzZoZXt54qr59k"
    "nJqneo++V4KlQ3t4Qn5cpcIqp8VrosG5jbPYc5u/XYWNVXdmfLgkhrxmk725lbbhj6TPiJCdhX1yUpo0Xplrc5evi5XQ"
    "oZHAsYeRvXpnUXtJWHVzZnClf3O7m3mrtX6DxnteeVtnd1eGeVaogWCvjHCYmn11oINXllh9jFKPfk2ec1KXcGJ8bW9h"
    "bHdPrHaNnGyUhGGXbWOIW2xzUXZkSHxmppGWmomZhoGVd4KGaYh4YI15WIuOeKSLeJ+MeZyIfJ59gaJ3hp+JhJasZK6T"
    "a6yOdqqDhq5wmLFwpaqKq5y5aLGma6yWdaZ3hqVZm6NNrZtpt4yde5jEf4+fc45tf4ZAiYM3ioFWnXGMlVjapVKqf3Ru"
    "e2M3XVEnTmxig2+qnzfmtDKsf2RrhFg7X084QnF3enK9lzXirTCof2ZsjGNFcF5IU4CGjX/M";

Bytes FromBase64(std::string_view encoded) {
  ParseResult<std::vector<std::uint8_t>> decoded = DecodeBase64Data(encoded);
  EXPECT_THAT(decoded, NoParseError());
  return decoded.hasResult() ? std::move(decoded.result()) : Bytes();
}

TEST(JpegDecoderTest, TexturedGrayImage) {
  const Bytes samples = FromBase64(kGrayPixels);
  const Image expected = MakeImage(
      19, 13, [&](std::uint32_t x, std::uint32_t y) { return Gray(samples.at(y * 19 + x)); });
  ExpectSameImage(DecodeImage(FromBase64(kGraySequentialFile)), expected);
  ExpectSameImage(DecodeImage(FromBase64(kGrayProgressiveFile)), expected);
}

/// The image whose RGB samples are \p encoded.
Image ImageFromBase64(std::uint32_t width, std::uint32_t height, std::string_view encoded) {
  const Bytes samples = FromBase64(encoded);
  return MakeImage(width, height, [&](std::uint32_t x, std::uint32_t y) {
    const std::size_t offset = (y * width + x) * 3;
    return Rgb{samples.at(offset), samples.at(offset + 1), samples.at(offset + 2)};
  });
}

TEST(JpegDecoderTest, TexturedColorImage) {
  const Image expected = ImageFromBase64(19, 13, kColorPixels);
  ExpectSameImage(DecodeImage(FromBase64(kColorSequentialFile)), expected);
  ExpectSameImage(DecodeImage(FromBase64(kColorProgressiveFile)), expected);
  ExpectSameImage(DecodeImage(FromBase64(kColorDeepProgressiveFile)), expected);
}

TEST(JpegDecoderTest, TexturedColorImagesWithHalfOfTheSamples) {
  ExpectSameImage(DecodeImage(FromBase64(kColorHalfWidthFile)),
                  ImageFromBase64(19, 7, kColorHalfWidthPixels));
  ExpectSameImage(DecodeImage(FromBase64(kColorHalfHeightFile)),
                  ImageFromBase64(7, 19, kColorHalfHeightPixels));
}

/// Files of 16 x 8 pixels that lack a part, with the colors of the left and of the right block.
struct IncompleteCase {
  std::string name;
  Bytes file;
  Rgb left;
  Rgb right;

  friend std::ostream& operator<<(std::ostream& os, const IncompleteCase& test) {
    return os << test.name;
  }
};

class JpegDecoderIncompleteTest : public testing::TestWithParam<IncompleteCase> {};

TEST_P(JpegDecoderIncompleteTest, MissingPixelsHaveAFixedValue) {
  const Image expected = MakeImage(16, 8, [](std::uint32_t x, std::uint32_t) {
    return x < 8 ? GetParam().left : GetParam().right;
  });
  for (const std::uint8_t fill : {0x00, 0x5A, 0xC3}) {
    SCOPED_TRACE(testing::Message() << "fill " << int{fill});
    ExpectSameImage(DecodeImage(GetParam().file, fill), expected);
  }
}

const Bytes kTables = Join({kStep8, kHuffman});
const Bytes kSequentialGrayFrame = Frame(kBaseline, 16, 8, kGray);
const Bytes kProgressiveGrayFrame = Frame(kProgressive, 16, 8, kGray);
const Bytes kUnknownMarker = {0xFF, 0xC8};

/// Scan of the component 1 with these Huffman tables.
Bytes ScanWithTables(std::uint8_t tables) {
  return Join({Segment(0xDA, {1, 1, tables, 0, 63, 0}), FlatBlocks({10})});
}

/// Up to the header of a scan for the first coefficients.
const Bytes kProgressiveDcFile =
    Join({kStart, kTables, kProgressiveGrayFrame, ScanHeader({1}, {.start = 0, .end = 0})});
/// Data of that scan, with samples of 138 and then 148.
const Bytes kTwoDcBlocks = EntropyWriter().dc(10).dc(10).finish();

INSTANTIATE_TEST_SUITE_P(
    Files, JpegDecoderIncompleteTest,
    testing::Values(
        IncompleteCase{"NoScan", Join({kStart, kSequentialGrayFrame, kEnd}), Gray(128), Gray(128)},
        IncompleteCase{"NothingAfterTheFrame", Join({kStart, kSequentialGrayFrame}), Gray(128),
                       Gray(128)},
        IncompleteCase{"UnknownMarkerAfterTheFrame",
                       Join({kStart, kSequentialGrayFrame, kUnknownMarker}), Gray(128), Gray(128)},
        IncompleteCase{
            "NoEndMarker",
            Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}), FlatBlocks({10, 20})}),
            Gray(138), Gray(148)},
        IncompleteCase{
            "NoDataForTheSecondBlock",
            Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}), FlatBlocks({10})}),
            Gray(138), Gray(128)},
        IncompleteCase{"DataEndsWithinTheSecondBlock",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}),
                             EntropyWriter().flat(10).dc(10).finish(), kEnd}),
                       Gray(138), Gray(128)},
        // Eight ones are not a code, but could be the start of one with 16 bits.
        IncompleteCase{"DataEndsWithinACode",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}),
                             EntropyWriter().flat(10).bits(0xFF, 8).finish(), kEnd}),
                       Gray(138), Gray(128)},
        IncompleteCase{"NoImageData",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}), kEnd}),
                       Gray(128), Gray(128)},
        IncompleteCase{"ColorWithAScanForOneComponent",
                       Join({kStart, kTables, Frame(kBaseline, 16, 8, RgbComponents()),
                             ScanHeader({'R'}), FlatBlocks({10, 20}), kEnd}),
                       Rgb{138, 128, 128}, Rgb{148, 128, 128}},
        // Says that a restart marker follows each block, but ends after the first.
        IncompleteCase{"StopsAtARestartInterval",
                       Join({kStart, kTables, kSequentialGrayFrame, RestartInterval(1),
                             ScanHeader({1}), FlatBlocks({10}), kEnd}),
                       Gray(138), Gray(128)},
        IncompleteCase{"DamagedSegmentAfterTheScan",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}),
                             FlatBlocks({10, 20}), Segment(0xC4, {0x00}), kEnd}),
                       Gray(138), Gray(148)},
        IncompleteCase{
            "ProgressiveWithoutTheFirstScan",
            Join({kStart, kTables, kProgressiveGrayFrame, ScanHeader({1}, {.start = 1, .end = 63}),
                  EntropyWriter().endOfBand(2).finish(), kEnd}),
            Gray(128), Gray(128)},
        IncompleteCase{
            "ProgressiveDataEndsWithinACode",
            Join({kStart, kTables, kProgressiveGrayFrame, ScanHeader({1}, {.start = 1, .end = 5}),
                  EntropyWriter().bits(0xFF, 8).finish(), kEnd}),
            Gray(128), Gray(128)},
        IncompleteCase{"ProgressiveWithoutScan", Join({kStart, kProgressiveGrayFrame, kEnd}),
                       Gray(128), Gray(128)},
        IncompleteCase{"ProgressiveWithAnUnknownMarker",
                       Join({kStart, kProgressiveGrayFrame, kUnknownMarker}), Gray(128), Gray(128)},
        IncompleteCase{"ProgressiveWithoutEndMarker", Join({kProgressiveDcFile, kTwoDcBlocks}),
                       Gray(138), Gray(148)},
        IncompleteCase{"ProgressiveWithAnUnknownMarkerAfterTheScan",
                       Join({kProgressiveDcFile, kTwoDcBlocks, kUnknownMarker}), Gray(138),
                       Gray(148)},
        IncompleteCase{"ProgressiveColorWithAScanForOneComponent",
                       Join({kStart, kTables, Frame(kProgressive, 16, 8, RgbComponents()),
                             ScanHeader({'R'}, {.start = 0, .end = 0}), kTwoDcBlocks}),
                       Rgb{138, 128, 128}, Rgb{148, 128, 128}},
        IncompleteCase{"ProgressiveNoDataForTheSecondBlock",
                       Join({kProgressiveDcFile, EntropyWriter().dc(10).finish()}), Gray(138),
                       Gray(128)},
        IncompleteCase{"ProgressiveNoImageData", Join({kProgressiveDcFile, kEnd}), Gray(128),
                       Gray(128)},
        // After the first scan, a broken segment ends the image.
        IncompleteCase{"BytesLikeAScanAfterTheScan",
                       Join({kStart,
                             kTables,
                             kSequentialGrayFrame,
                             ScanHeader({1}),
                             FlatBlocks({10, 20}),
                             {0xFF, 0xDA, 0, 3, 1, 1, 1, 1, 1}}),
                       Gray(138), Gray(148)},
        IncompleteCase{"ScanOfAnUnknownComponentAfterTheScan",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}),
                             FlatBlocks({10, 20}), ScanHeader({2}), FlatBlocks({30, 40}), kEnd}),
                       Gray(138), Gray(148)},
        IncompleteCase{"ScanWithoutItsTableAfterTheScan",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}),
                             FlatBlocks({10, 20}), ScanWithTables(0x11), kEnd}),
                       Gray(138), Gray(148)},
        IncompleteCase{"SegmentWithAWrongLengthAfterTheScan",
                       Join({kStart, kTables, kSequentialGrayFrame, ScanHeader({1}),
                             FlatBlocks({10, 20}), Segment(0xDD, {1}), kEnd}),
                       Gray(138), Gray(148)},
        IncompleteCase{"NumberOfLinesCutOff",
                       Join({kStart,
                             kTables,
                             kSequentialGrayFrame,
                             ScanHeader({1}),
                             FlatBlocks({10, 20}),
                             {0xFF, 0xDC, 0, 4, 0}}),
                       Gray(138), Gray(148)},
        IncompleteCase{"ScanHeaderCutOff",
                       Join({kStart,
                             kTables,
                             kSequentialGrayFrame,
                             ScanHeader({1}),
                             FlatBlocks({10, 20}),
                             {0xFF, 0xDA, 0, 8, 1, 1}}),
                       Gray(138), Gray(148)},
        IncompleteCase{"ProgressiveScanHeaderCutOff",
                       Join({kProgressiveDcFile, kTwoDcBlocks, {0xFF, 0xDA, 0, 8, 1, 1}}),
                       Gray(138), Gray(148)},
        IncompleteCase{"ProgressiveMarkerCutOff",
                       Join({kProgressiveDcFile, kTwoDcBlocks, {0xFF, 0xC4, 0}}), Gray(138),
                       Gray(148)}),
    [](const testing::TestParamInfo<IncompleteCase>& info) { return info.param.name; });

TEST(JpegDecoderTest, ProgressiveScanThatEndsWithinABlock) {
  // The code 0 stands for a value of one bit, and 10 for a block without more values. So if the
  // zero bits after the end of the data counted, they would be -1 for all remaining coefficients.
  const Bytes acTable = Segment(0xC4, Join({{0x10, 1, 1}, Bytes(14, 0), {0x01, 0x00}}));
  const Bytes start = Join({kStart, kStep8, acTable, Frame(kProgressive, 24, 8, kGray)});
  // The first block is 1, and the data for the second one ends after 1, 1.
  const Bytes data = EntropyWriter().bits(0b01, 2).bits(0b10, 2).bits(0b0101, 4).finish();
  const Image expected = DecodeImage(SequentialFile(24, 8, kGray,
                                                    EntropyWriter()
                                                        .dc(0)
                                                        .ac(0, 1)
                                                        .endOfBlock()
                                                        .dc(0)
                                                        .ac(0, 1)
                                                        .ac(0, 1)
                                                        .endOfBlock()
                                                        .flat(0)
                                                        .finish()));
  const Bytes scan = Join({ScanHeader({1}, {.start = 1, .end = 63}), data});
  ExpectSameImage(DecodeImage(Join({start, scan})), expected);
  ExpectSameImage(DecodeImage(Join({start, scan, kEnd})), expected);

  // The refinement of zeros has the same codes: one new value, with its sign.
  const Bytes refinement = Join({ScanHeader({1}, {.start = 1, .end = 63, .highBit = 1}), data});
  ExpectSameImage(DecodeImage(Join({start, refinement})), expected);
}

struct RejectedCase {
  std::string name;
  Bytes file;
  Error error;

  friend std::ostream& operator<<(std::ostream& os, const RejectedCase& test) {
    return os << test.name;
  }
};

std::string RejectedCaseName(const testing::TestParamInfo<RejectedCase>& info) {
  return info.param.name;
}

class JpegDecoderHeaderErrorTest : public testing::TestWithParam<RejectedCase> {};

TEST_P(JpegDecoderHeaderErrorTest, IsRejected) {
  EXPECT_THAT(JpegDecoder::ReadHeader(GetParam().file), VariantWith<Error>(GetParam().error));
  Bytes pixels(4);
  EXPECT_THAT(JpegDecoder::Decode(GetParam().file, pixels, kNoMemoryLimit),
              Optional(GetParam().error));
}

/// The parameters of a Huffman table segment with the table \p destination, a number of codes for
/// each of the first lengths, and the symbol 0 for all of them.
Bytes HuffmanSegment(std::uint8_t destination, Bytes counts) {
  std::size_t symbols = 0;
  for (const std::uint8_t count : counts) {
    symbols += count;
  }
  counts.resize(16);
  return Segment(0xC4, Join({{destination}, counts, Bytes(symbols, 0)}));
}

/// A frame header of 8 x 8 pixels with these parameters after the size.
Bytes FrameWithComponents(const Bytes& parameters) {
  return Segment(kBaseline, Join({{8, 0, 8, 0, 8}, parameters}));
}

const Bytes kGrayFrame = Frame(kBaseline, 8, 8, kGray);

INSTANTIATE_TEST_SUITE_P(
    Files, JpegDecoderHeaderErrorTest,
    testing::Values(
        RejectedCase{"Empty", {}, Error::NotJpeg}, RejectedCase{"OneByte", {0xFF}, Error::NotJpeg},
        RejectedCase{"Png", {0x89, 'P', 'N', 'G'}, Error::NotJpeg},
        RejectedCase{"OnlyStart", kStart, Error::InvalidSegment},
        RejectedCase{"NoFrame", Join({kStart, kStep8, kEnd}), Error::InvalidSegment},
        RejectedCase{"ScanBeforeFrame", Join({kStart, ScanHeader({1}), kGrayFrame}),
                     Error::InvalidSegment},
        RejectedCase{"SecondStart", Join({kStart, kStart, kGrayFrame}), Error::InvalidSegment},
        RejectedCase{"SegmentWithoutLength", Join({kStart, {0xFF, 0xFE, 0}}),
                     Error::InvalidSegment},
        RejectedCase{"SegmentLengthTooSmall", Join({kStart, {0xFF, 0xFE, 0, 1}, kGrayFrame}),
                     Error::InvalidSegment},
        RejectedCase{"SegmentPastTheEnd", Join({kStart, {0xFF, 0xFE, 0xFF, 0xFF}, kGrayFrame}),
                     Error::InvalidSegment},
        RejectedCase{"RestartIntervalLength", Join({kStart, Segment(0xDD, {0, 0, 1}), kGrayFrame}),
                     Error::InvalidSegment},
        // Lossless, hierarchical and arithmetic-coded frames.
        RejectedCase{"Lossless", Join({kStart, Frame(0xC3, 8, 8, kGray)}),
                     Error::UnsupportedFormat},
        RejectedCase{"Differential", Join({kStart, Frame(0xC5, 8, 8, kGray)}),
                     Error::UnsupportedFormat},
        RejectedCase{"Arithmetic", Join({kStart, Frame(0xC9, 8, 8, kGray)}),
                     Error::UnsupportedFormat},
        RejectedCase{"ProgressiveArithmetic", Join({kStart, Frame(0xCA, 8, 8, kGray)}),
                     Error::UnsupportedFormat},
        RejectedCase{"ArithmeticConditioning", Join({kStart, Segment(0xCC, {0, 0}), kGrayFrame}),
                     Error::UnsupportedFormat},
        RejectedCase{"Hierarchical", Join({kStart, Frame(0xDE, 8, 8, kGray)}),
                     Error::UnsupportedFormat},
        RejectedCase{"TwelveBits",
                     Join({kStart, Segment(kExtendedSequential, {12, 0, 8, 0, 8, 1, 1, 0x11, 0})}),
                     Error::UnsupportedFormat},
        RejectedCase{"NoComponents", Join({kStart, FrameWithComponents({0})}),
                     Error::UnsupportedFormat},
        RejectedCase{"TwoComponents", Join({kStart, Frame(kBaseline, 8, 8, {{1}, {2}})}),
                     Error::UnsupportedFormat},
        RejectedCase{"FiveComponents",
                     Join({kStart, Frame(kBaseline, 8, 8, {{1}, {2}, {3}, {4}, {5}})}),
                     Error::UnsupportedFormat},
        RejectedCase{"HeightInALaterSegment", Join({kStart, Frame(kBaseline, 8, 0, kGray)}),
                     Error::UnsupportedFormat},
        RejectedCase{"FractionalHorizontalScale",
                     Join({kStart, Frame(kBaseline, 8, 8, {{1, 3, 1}, {2, 2, 1}, {3}})}),
                     Error::UnsupportedFormat},
        RejectedCase{"FractionalVerticalScale",
                     Join({kStart, Frame(kBaseline, 8, 8, {{1, 1, 4}, {2, 1, 3}, {3}})}),
                     Error::UnsupportedFormat},
        RejectedCase{"NoWidth", Join({kStart, Frame(kBaseline, 0, 8, kGray)}), Error::InvalidFrame},
        RejectedCase{"FrameTooShort", Join({kStart, Segment(kBaseline, {8, 0, 8, 0, 8})}),
                     Error::InvalidFrame},
        RejectedCase{"FramePastTheEnd", Join({kStart, {0xFF, kBaseline, 0, 11, 8, 0, 8, 0}}),
                     Error::InvalidFrame},
        RejectedCase{"FrameWithoutItsComponents",
                     Join({kStart, FrameWithComponents({3, 1, 0x11, 0})}), Error::InvalidFrame},
        RejectedCase{"FrameWithMoreComponents",
                     Join({kStart, FrameWithComponents({1, 1, 0x11, 0, 2, 0x11, 0})}),
                     Error::InvalidFrame},
        RejectedCase{"HorizontalSamplingZero", Join({kStart, FrameWithComponents({1, 1, 0x01, 0})}),
                     Error::InvalidFrame},
        RejectedCase{"VerticalSamplingFive", Join({kStart, FrameWithComponents({1, 1, 0x15, 0})}),
                     Error::InvalidFrame},
        RejectedCase{"QuantizationTableFour", Join({kStart, FrameWithComponents({1, 1, 0x11, 4})}),
                     Error::InvalidFrame},
        RejectedCase{"TooManyHuffmanCodes", Join({kStart, HuffmanSegment(0x00, {3}), kGrayFrame}),
                     Error::InvalidHuffmanTable},
        // Two codes of one bit leave no code for more bits.
        RejectedCase{"TooManyLongHuffmanCodes",
                     Join({kStart, HuffmanSegment(0x00, {2, 0, 1}), kGrayFrame}),
                     Error::InvalidHuffmanTable},
        RejectedCase{
            "TooManyHuffmanSymbols",
            Join({kStart, HuffmanSegment(0x00, {0, 0, 0, 0, 0, 0, 0, 0, 200, 57}), kGrayFrame}),
            Error::InvalidHuffmanTable},
        RejectedCase{"HuffmanClassTwo", Join({kStart, HuffmanSegment(0x20, {1}), kGrayFrame}),
                     Error::InvalidHuffmanTable},
        RejectedCase{"HuffmanTableFour", Join({kStart, HuffmanSegment(0x04, {1}), kGrayFrame}),
                     Error::InvalidHuffmanTable},
        RejectedCase{"HuffmanTableWithoutCounts", Join({kStart, Segment(0xC4, {0x00}), kGrayFrame}),
                     Error::InvalidHuffmanTable},
        RejectedCase{"HuffmanTableWithoutSymbols",
                     Join({kStart, Segment(0xC4, Join({{0x00, 1}, Bytes(15, 0)})), kGrayFrame}),
                     Error::InvalidHuffmanTable},
        RejectedCase{"QuantizationPrecisionTwo",
                     Join({kStart, Segment(0xDB, Join({{0x20}, Bytes(192, 1)})), kGrayFrame}),
                     Error::InvalidQuantizationTable},
        RejectedCase{"QuantizationDestinationFour",
                     Join({kStart, Segment(0xDB, Join({{0x04}, Bytes(64, 1)})), kGrayFrame}),
                     Error::InvalidQuantizationTable},
        RejectedCase{"QuantizationTableTooShort",
                     Join({kStart, Segment(0xDB, Join({{0x10}, Bytes(127, 1)})), kGrayFrame}),
                     Error::InvalidQuantizationTable}),
    RejectedCaseName);

class JpegDecoderScanErrorTest : public testing::TestWithParam<RejectedCase> {};

TEST_P(JpegDecoderScanErrorTest, IsRejected) {
  EXPECT_THAT(JpegDecoder::ReadHeader(GetParam().file),
              VariantWith<Header>(Field(&Header::width, 8u)));
  EXPECT_THAT(Decode(GetParam().file), VariantWith<Error>(GetParam().error));
}

const Bytes kGrayStart = Join({kStart, kTables, kGrayFrame});
const Bytes kProgressiveStart = Join({kStart, kTables, Frame(kProgressive, 8, 8, kGray)});
const Bytes kFlatScan = Join({ScanHeader({1}), FlatBlocks({10})});

/// Progressive image data without new coefficients.
const Bytes kEmptyBand = EntropyWriter().endOfBand(1).finish();

INSTANTIATE_TEST_SUITE_P(
    Files, JpegDecoderScanErrorTest,
    testing::Values(
        RejectedCase{"DamagedTableBeforeTheScan",
                     Join({kGrayStart, HuffmanSegment(0x00, {3}), kFlatScan, kEnd}),
                     Error::InvalidHuffmanTable},
        RejectedCase{"DamagedSegmentBeforeTheScan",
                     Join({kGrayStart, {0xFF, 0xE0, 0, 0}, kFlatScan, kEnd}),
                     Error::InvalidSegment},
        RejectedCase{"ScanWithoutComponents",
                     Join({kGrayStart, Segment(0xDA, {0, 0, 63, 0}), kEnd}), Error::InvalidScan},
        RejectedCase{"ScanWithTooManyComponents", Join({kGrayStart, ScanHeader({1, 1}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ScanWithUnknownComponent", Join({kGrayStart, ScanHeader({2}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ScanWithAComponentTwice",
                     Join({kStart, kTables, Frame(kBaseline, 8, 8, kYCbCr), ScanHeader({1, 1}),
                           FlatBlocks({10, 20}, 2), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ScanWithASharedNameTwice",
                     Join({kStart, kTables, Frame(kBaseline, 8, 8, {{1}, {2}, {2}}),
                           ScanHeader({2, 2}), FlatBlocks({10, 20}, 2), kEnd}),
                     Error::InvalidScan},
        // The format requires the order of the frame.
        RejectedCase{"ScanInAnotherOrder",
                     Join({kStart, kTables, Frame(kBaseline, 8, 8, kYCbCr), ScanHeader({2, 1}),
                           FlatBlocks({10, 20}, 2), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ScanTooLong", Join({kGrayStart, Segment(0xDA, {1, 1, 0, 0, 63, 0, 0}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ScanPastTheEnd", Join({kGrayStart, {0xFF, 0xDA, 0, 8, 1, 1, 0}}),
                     Error::InvalidScan},
        RejectedCase{"FirstHuffmanTableFour", Join({kGrayStart, ScanWithTables(0x40), kEnd}),
                     Error::MissingTable},
        RejectedCase{"SecondHuffmanTableFour", Join({kGrayStart, ScanWithTables(0x04), kEnd}),
                     Error::MissingTable},
        RejectedCase{"ProgressiveFirstWithOthers",
                     Join({kProgressiveStart, ScanHeader({1}, {.start = 0, .end = 5}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ProgressiveEndBeforeStart",
                     Join({kProgressiveStart, ScanHeader({1}, {.start = 5, .end = 4}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"ProgressiveEndAfterTheBlock",
                     Join({kProgressiveStart, ScanHeader({1}, {.start = 5, .end = 64}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{
            "ProgressiveLowBitPosition",
            Join({kProgressiveStart,
                  ScanHeader({1}, {.start = 1, .end = 5, .highBit = 0, .lowBit = 14}), kEnd}),
            Error::InvalidScan},
        RejectedCase{
            "ProgressiveHighBitPosition",
            Join({kProgressiveStart,
                  ScanHeader({1}, {.start = 1, .end = 5, .highBit = 14, .lowBit = 13}), kEnd}),
            Error::InvalidScan},
        RejectedCase{"ProgressiveInterleavedCoefficients",
                     Join({kStart, kTables, Frame(kProgressive, 8, 8, kYCbCr),
                           ScanHeader({1, 2}, {.start = 1, .end = 5}), kEnd}),
                     Error::InvalidScan},
        RejectedCase{"NoQuantizationTable", Join({kStart, kHuffman, kGrayFrame, kFlatScan, kEnd}),
                     Error::MissingTable},
        RejectedCase{"NoHuffmanTables", Join({kStart, kStep8, kGrayFrame, kFlatScan, kEnd}),
                     Error::MissingTable},
        RejectedCase{"NoSecondHuffmanTable",
                     Join({kStart, kStep8, HuffmanSegment(0x00, {1}), kGrayFrame, kFlatScan, kEnd}),
                     Error::MissingTable},
        RejectedCase{"OtherHuffmanTable", Join({kGrayStart, ScanWithTables(0x11), kEnd}),
                     Error::MissingTable},
        RejectedCase{"ProgressiveWithoutHuffmanTables",
                     Join({kStart, kStep8, Frame(kProgressive, 8, 8, kGray),
                           ScanHeader({1}, {.start = 1, .end = 5}), kEmptyBand, kEnd}),
                     Error::MissingTable},
        RejectedCase{"ProgressiveWithoutQuantizationTable",
                     Join({kStart, kHuffman, Frame(kProgressive, 8, 8, kGray),
                           ScanHeader({1}, {.start = 1, .end = 5}), kEmptyBand, kEnd}),
                     Error::MissingTable},
        // The only code stands for a difference of 16 bits.
        RejectedCase{"DifferenceWithTooManyBits",
                     Join({kGrayStart,
                           Segment(0xC4, Join({{0x00, 1}, Bytes(15, 0), {16}})),
                           ScanHeader({1}),
                           {0x00, 0x00, 0x00},
                           kEnd}),
                     Error::InvalidHuffmanTable}),
    RejectedCaseName);

TEST(JpegDecoderTest, AcceptsAHuffmanCodeOfOnes) {
  // Two codes of one bit: 0 for no difference, and 1 for a difference of one bit.
  const Bytes dcTable = Segment(0xC4, Join({{0x00, 2}, Bytes(15, 0), {0, 1}}));
  const Bytes file = Join({kStart, kStep8, kHuffman, dcTable, kGrayFrame, ScanHeader({1}),
                           EntropyWriter().bits(0b11, 2).endOfBlock().finish(), kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(129)));
}

/// Adds 17 bits that do not start with a code of \ref HuffmanTables. The decoder skips as many as
/// libjpeg-turbo, and continues with the symbol 0.
EntropyWriter& AddUnknownCode(EntropyWriter& writer) {
  return writer.bits(0x1FFFF, 17);
}

TEST(JpegDecoderTest, UnknownCodesAreZero) {
  // No difference in the first block, and the end of the second one.
  EntropyWriter writer;
  AddUnknownCode(writer).endOfBlock().dc(10);
  AddUnknownCode(writer).flat(10);
  ExpectSameImage(DecodeImage(SequentialFile(24, 8, kGray, writer.finish())),
                  DecodeImage(GrayFile(24, 8, {0, 10, 20})));
}

TEST(JpegDecoderTest, UnknownCodesOfProgressiveScansAreZero) {
  constexpr ScanRange kBand = {.start = 1, .end = 5};
  constexpr ScanRange kRefinedBand = {.start = 1, .end = 5, .highBit = 1};
  const Bytes start = Join({kStart, kTables, Frame(kProgressive, 16, 8, kGray)});
  const Image expected = DecodeImage(
      SequentialFile(16, 8, kGray, EntropyWriter().flat(0).dc(0).ac(0, 1).endOfBlock().finish()));
  // Without values, the symbol ends one block.
  EntropyWriter writer;
  const Bytes data = AddUnknownCode(writer).ac(0, 1).endOfBand(1).finish();
  ExpectSameImage(DecodeImage(Join({start, ScanHeader({1}, kBand), data, kEnd})), expected);
  ExpectSameImage(DecodeImage(Join({start, ScanHeader({1}, kRefinedBand), data, kEnd})), expected);
}

TEST(JpegDecoderTest, FirstCoefficientsOutOfRangeWrap) {
  // The product with the step is 65536 + 640.
  const Bytes largeProduct = Join({kStart, QuantizationTable(64), kHuffman, kGrayFrame,
                                   ScanHeader({1}), FlatBlocks({1034}), kEnd});
  ExpectSameImage(DecodeImage(largeProduct), SolidImage(8, 8, Gray(208)));

  // The sum for the last block is 65536 + 10.
  EntropyWriter writer;
  for (int i = 0; i < 32; ++i) {
    writer.flat(2047);
  }
  const Image largeSum =
      DecodeImage(SequentialFile(33 * 8, 8, kGray, writer.flat(65546 - 32 * 2047).finish()));
  EXPECT_THAT(largeSum.pixel(33 * 8 - 1, 0), Eq(Gray(138)));

  // The difference 8 has the position 13, so it stands for 65536.
  const Bytes largeShift =
      Join({kProgressiveStart, ScanHeader({1}, {.start = 0, .end = 0, .highBit = 0, .lowBit = 13}),
            EntropyWriter().dc(8).finish(), kEnd});
  ExpectSameImage(DecodeImage(largeShift), SolidImage(8, 8, Gray(128)));
}

TEST(JpegDecoderTest, RepeatedRefinementOfTheFirstCoefficientSetsTheBitOnce) {
  const Bytes refinement = Join(
      {ScanHeader({1}, {.start = 0, .end = 0, .highBit = 1}), EntropyWriter().bits(1, 1).finish()});
  const Bytes file =
      Join({kProgressiveStart, ScanHeader({1}, {.start = 0, .end = 0, .highBit = 0, .lowBit = 1}),
            EntropyWriter().dc(5).finish(), refinement, refinement, kEnd});
  ExpectSameImage(DecodeImage(file), SolidImage(8, 8, Gray(139)));
}

TEST(JpegDecoderTest, DamagedRefinement) {
  const auto decode = [](const Bytes& data) {
    return DecodeImage(Join(
        {kProgressiveStart, ScanHeader({1}, {.start = 1, .end = 2, .highBit = 1}), data, kEnd}));
  };
  const auto sequential = [](int zeros) {
    return DecodeImage(
        SequentialFile(8, 8, kGray, EntropyWriter().dc(0).ac(zeros, 1).endOfBlock().finish()));
  };
  // The code for a value of two bits. A refinement adds one bit, so only that one follows.
  ExpectSameImage(decode(EntropyWriter().bits(2, 8).bits(1, 1).endOfBand(1).finish()),
                  sequential(0));
  // Five zeros do not fit in the two positions of the band. The value is for the next one.
  ExpectSameImage(decode(EntropyWriter().ac(5, 1).finish()), sequential(2));
}

TEST(JpegDecoderTest, RunPastTheEndOfTheBlock) {
  // 15 zeros follow position 60. The value counts for the last position.
  const auto data = [](int lastZeros) {
    return EntropyWriter()
        .dc(0)
        .sixteenZeros()
        .sixteenZeros()
        .sixteenZeros()
        .ac(11, 1)
        .ac(lastZeros, 5)
        .finish();
  };
  ExpectSameImage(DecodeImage(SequentialFile(8, 8, kGray, data(15))),
                  DecodeImage(SequentialFile(8, 8, kGray, data(2))));
}

TEST(JpegDecoderTest, LargestCoefficientsDoNotOverflow) {
  // Products wrap to 16 bits, and the sums for the columns are clamped.
  const Bytes steps = Segment(0xDB, Join({{0x10, 0, 1}, Bytes(126, 0xFF)}));
  for (const int value : {-1023, -513, 513, 1023}) {
    SCOPED_TRACE(value);
    EntropyWriter writer;
    writer.dc(0);
    for (int i = 1; i < 64; ++i) {
      writer.ac(0, i % 3 == 0 ? -value : value);
    }
    EXPECT_THAT(
        Decode(Join({kStart, steps, kHuffman, kGrayFrame, ScanHeader({1}), writer.finish(), kEnd})),
        VariantWith<Image>(Field(&Image::width, 8u)));
  }
}

TEST(JpegDecoderTest, LimitsTheScansOfASequentialImage) {
  Bytes file = kGrayStart;
  for (std::uint32_t i = 0; i < JpegDecoder::kMaxSequentialPasses; ++i) {
    file = Join({file, kFlatScan});
  }
  ExpectSameImage(DecodeImage(Join({file, kEnd})), SolidImage(8, 8, Gray(138)));
  EXPECT_THAT(Decode(Join({file, kFlatScan, kEnd})), VariantWith<Error>(Error::TooMuchWork));
}

TEST(JpegDecoderTest, LimitsTheScansOfAProgressiveImage) {
  // Each scan is 13 bytes long, but has a run of all 4096 blocks.
  const Bytes band =
      Join({ScanHeader({1}, {.start = 1, .end = 63}), EntropyWriter().endOfBand(4096).finish()});
  Bytes file = Join({kStart, kTables, Frame(kProgressive, 512, 512, kGray)});
  for (std::uint32_t i = 0; i < JpegDecoder::kMaxProgressivePasses; ++i) {
    file = Join({file, band});
  }
  ExpectSameImage(DecodeImage(Join({file, kEnd}), 0, 512 * 512 * 4),
                  SolidImage(512, 512, Gray(128)));
  EXPECT_THAT(Decode(Join({file, band, kEnd}), 0, 512 * 512 * 4),
              VariantWith<Error>(Error::TooMuchWork));
}

TEST(JpegDecoderTest, ScansDoNotVisitBlocksWithoutData) {
  // Each scan has data for at most 8 of 4096 blocks. If it visited the others, it would count as a
  // whole pass, and the image would exceed the limit.
  const std::vector<std::pair<std::string, Bytes>> scans = {
      {"first", Join({ScanHeader({1}, {.start = 0, .end = 0}), EntropyWriter().dc(0).finish()})},
      {"first, refined", Join({ScanHeader({1}, {.start = 0, .end = 0, .highBit = 1}),
                               EntropyWriter().bits(0, 8).finish()})},
      {"others", Join({ScanHeader({1}, {.start = 1, .end = 63}), kEmptyBand})},
      {"others, refined",
       Join({ScanHeader({1}, {.start = 1, .end = 63, .highBit = 1}), kEmptyBand})},
  };
  for (const auto& [name, scan] : scans) {
    SCOPED_TRACE(name);
    Bytes file = Join({kStart, kTables, Frame(kProgressive, 512, 512, kGray)});
    for (std::uint32_t i = 0; i < 2 * JpegDecoder::kMaxProgressivePasses; ++i) {
      file = Join({file, scan});
    }
    ExpectSameImage(DecodeImage(Join({file, kEnd}), 0, 512 * 512 * 4),
                    SolidImage(512, 512, Gray(128)));
  }

  Bytes sequential = Join({kStart, kTables, Frame(kBaseline, 512, 512, kGray)});
  for (std::uint32_t i = 0; i < 2 * JpegDecoder::kMaxSequentialPasses; ++i) {
    sequential = Join({sequential, ScanHeader({1}), FlatBlocks({0})});
  }
  ExpectSameImage(DecodeImage(Join({sequential, kEnd}), 0, 512 * 512 * 4),
                  SolidImage(512, 512, Gray(128)));
}

TEST(JpegDecoderTest, RestartIntervalsWithoutDataAreSkipped) {
  // Each scan has two intervals of 2048 blocks, with data for the first block of each.
  const Bytes scan =
      Join({ScanHeader({1}, {.start = 1, .end = 63}), kEmptyBand, {0xFF, 0xD0}, kEmptyBand});
  Bytes file =
      Join({kStart, kTables, Segment(0xDD, {2048 >> 8, 0}), Frame(kProgressive, 512, 512, kGray)});
  for (std::uint32_t i = 0; i < 2 * JpegDecoder::kMaxProgressivePasses; ++i) {
    file = Join({file, scan});
  }
  ExpectSameImage(DecodeImage(Join({file, kEnd}), 0, 512 * 512 * 4),
                  SolidImage(512, 512, Gray(128)));
}

TEST(JpegDecoderTest, ScansOfOneComponentCountOnlyItsBlocks) {
  // A pass is 4 red blocks, a green one and a blue one, so 128 scans of green are below the limit.
  const Bytes band = Join({ScanHeader({'G'}, {.start = 1, .end = 63}), kEmptyBand});
  Bytes file = Join({kStart, kTables, Frame(kProgressive, 16, 16, RgbComponents(2, 2))});
  for (std::uint32_t i = 0; i < 2 * JpegDecoder::kMaxProgressivePasses; ++i) {
    file = Join({file, band});
  }
  ExpectSameImage(DecodeImage(Join({file, kEnd})), SolidImage(16, 16, Gray(128)));
}

TEST(JpegDecoderTest, RejectsAnOutputBufferOfTheWrongSize) {
  const Bytes file = GrayFile(8, 8, {10});
  for (const std::size_t size : {0, 1, 8 * 8 * 4 - 1, 8 * 8 * 4 + 1}) {
    SCOPED_TRACE(size);
    Bytes pixels(size, 7);
    EXPECT_THAT(JpegDecoder::Decode(file, pixels, kNoMemoryLimit),
                Optional(Error::OutputSizeMismatch));
    EXPECT_THAT(pixels, Each(7));
  }
}

TEST(JpegDecoderTest, RejectsMoreWorkingMemoryThanAllowed) {
  const Bytes file = GrayFile(8, 8, {10});
  const std::uint64_t workingBytes = 64 + (8 + 3) + JpegDecoder::kFixedWorkingBytes;
  Bytes pixels(8 * 8 * 4);
  EXPECT_THAT(JpegDecoder::Decode(file, pixels, workingBytes - 1),
              Optional(Error::WorkingMemoryExceeded));
  EXPECT_THAT(JpegDecoder::Decode(file, pixels, workingBytes), Eq(std::nullopt));
}

/// Checks that \p file is rejected, or that it sets every pixel.
void ExpectNoDependenceOnTheBuffer(const Bytes& file) {
  constexpr std::uint64_t kMaxOutputBytes = 64 * 64 * 4;
  const Result first = Decode(file, 0x00, kMaxOutputBytes);
  const Result second = Decode(file, 0xC3, kMaxOutputBytes);
  if (const Error* error = std::get_if<Error>(&first)) {
    EXPECT_THAT(second, VariantWith<Error>(*error));
    return;
  }
  ASSERT_THAT(second, VariantWith<Image>(testing::_));
  ExpectSameImage(std::get<Image>(second), std::get<Image>(first));
}

TEST(JpegDecoderTest, FilesThatEndEarly) {
  for (const std::string_view encoded :
       {kGraySequentialFile, kGrayProgressiveFile, kColorSequentialFile, kColorProgressiveFile,
        kColorDeepProgressiveFile}) {
    const Bytes file = FromBase64(encoded);
    for (std::size_t size = 0; size < file.size(); ++size) {
      SCOPED_TRACE(testing::Message() << size << " of " << file.size() << " bytes");
      const Bytes part(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size));
      ExpectNoDependenceOnTheBuffer(part);
      ExpectNoDependenceOnTheBuffer(Join({part, kEnd}));
    }
  }
}

TEST(JpegDecoderTest, FilesThatEndAfterTheFirstScanHeaderDecode) {
  for (const std::string_view encoded :
       {kGraySequentialFile, kGrayProgressiveFile, kColorSequentialFile, kColorProgressiveFile,
        kColorDeepProgressiveFile}) {
    const Bytes file = FromBase64(encoded);
    constexpr std::array<std::uint8_t, 2> kScanMarker = {0xFF, 0xDA};
    const auto scan = std::search(file.begin(), file.end(), kScanMarker.begin(), kScanMarker.end());
    ASSERT_THAT(file.end() - scan, testing::Gt(16));
    // The marker and the largest header, which has three components.
    for (auto end = scan + 2 + 12; end != file.end(); ++end) {
      SCOPED_TRACE(testing::Message() << end - file.begin() << " of " << file.size() << " bytes");
      EXPECT_THAT(Decode(Bytes(file.begin(), end)),
                  VariantWith<Image>(AllOf(Field(&Image::width, 19u), Field(&Image::height, 13u))));
    }
  }
}

TEST(JpegDecoderTest, FilesWithADamagedByte) {
  for (const std::string_view encoded : {kColorSequentialFile, kColorDeepProgressiveFile}) {
    const Bytes file = FromBase64(encoded);
    for (std::size_t i = 0; i < file.size(); ++i) {
      for (const std::uint8_t change : {0x01, 0x80, 0xFF}) {
        SCOPED_TRACE(testing::Message() << "byte " << i << ", change " << int{change});
        Bytes damaged = file;
        damaged[i] ^= change;
        ExpectNoDependenceOnTheBuffer(damaged);
      }
    }
  }
}

}  // namespace
}  // namespace donner
