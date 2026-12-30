#include "donner/editor/ai_import/PdfStreamFilters.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace donner::editor::ai_import {
namespace {

constexpr std::size_t kExpansionRatioFloorBytes = 64u * 1024u;
constexpr std::size_t kInflateChunkBytes = 16u * 1024u;
constexpr std::size_t kMaxLzwEntries = 4'096u;
constexpr int kLzwClearCode = 256;
constexpr int kLzwEodCode = 257;
constexpr int kLzwFirstCode = 258;
constexpr int kMaxPredictorColumns = 100'000;
constexpr int kMaxPredictorColors = 16;

bool IsPdfWhitespace(uint8_t byte) {
  return byte == 0x00 || byte == '\t' || byte == '\n' || byte == '\f' || byte == '\r' ||
         byte == ' ';
}

int HexDigitValue(uint8_t byte) {
  if (byte >= '0' && byte <= '9') {
    return byte - '0';
  }
  if (byte >= 'A' && byte <= 'F') {
    return 10 + (byte - 'A');
  }
  if (byte >= 'a' && byte <= 'f') {
    return 10 + (byte - 'a');
  }
  return -1;
}

uint8_t PaethPredictor(int a, int b, int c) {
  const int p = a + b - c;
  const int pa = std::abs(p - a);
  const int pb = std::abs(p - b);
  const int pc = std::abs(p - c);
  if (pa <= pb && pa <= pc) {
    return static_cast<uint8_t>(a);
  }
  return static_cast<uint8_t>(pb <= pc ? b : c);
}

bool ExceedsExpansionRatio(std::size_t inputSize, std::size_t outputSize,
                           std::size_t maxExpansionRatio) {
  if (maxExpansionRatio == 0u || outputSize <= kExpansionRatioFloorBytes) {
    return false;
  }
  if (inputSize == 0u) {
    return true;
  }
  return outputSize / maxExpansionRatio > inputSize ||
         (outputSize / maxExpansionRatio == inputSize && outputSize % maxExpansionRatio != 0u);
}

Expected<void, AiImportError> AppendCheckedByte(std::vector<uint8_t>* output, uint8_t byte,
                                                std::size_t maxOutputBytes, std::size_t offset,
                                                const char* message) {
  if (output->size() >= maxOutputBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded, message, offset});
  }
  output->push_back(byte);
  return {};
}

Expected<void, AiImportError> ApplyPredictorIfRequested(std::vector<uint8_t>* buffer,
                                                        const PredictorParams& params,
                                                        std::size_t maxOutputBytes) {
  if (params.predictor <= 1) {
    return {};
  }
  auto unpredicted = ApplyPdfPredictor(*buffer, params, maxOutputBytes);
  if (!unpredicted) {
    return Unexpected(unpredicted.error());
  }
  *buffer = std::move(*unpredicted);
  return {};
}

bool IsAsciiHexName(std::string_view name) {
  return name == "ASCIIHexDecode" || name == "AHx";
}

bool IsAscii85Name(std::string_view name) {
  return name == "ASCII85Decode" || name == "A85";
}

bool IsFlateName(std::string_view name) {
  return name == "FlateDecode" || name == "Fl";
}

bool IsLzwName(std::string_view name) {
  return name == "LZWDecode" || name == "LZW";
}

Expected<std::vector<uint8_t>, AiImportError> DecodeSingleFilter(std::span<const uint8_t> input,
                                                                 const StreamFilterSpec& filter,
                                                                 std::size_t maxOutputBytes,
                                                                 std::size_t maxExpansionRatio) {
  if (IsAsciiHexName(filter.name)) {
    return DecodeAsciiHex(input, maxOutputBytes);
  }
  if (IsAscii85Name(filter.name)) {
    return DecodeAscii85(input, maxOutputBytes);
  }
  Expected<std::vector<uint8_t>, AiImportError> decoded = Unexpected(
      AiImportError{AiImportErrorCode::UnsupportedFilter, "Unsupported PDF stream filter", 0u});
  if (IsFlateName(filter.name)) {
    decoded = DecodeFlate(input, maxOutputBytes, maxExpansionRatio);
  } else if (IsLzwName(filter.name)) {
    decoded = DecodeLzw(input, maxOutputBytes, filter.params.earlyChange, maxExpansionRatio);
  } else {
    return decoded;
  }
  if (!decoded) {
    return decoded;
  }
  if (auto ok = ApplyPredictorIfRequested(&*decoded, filter.params, maxOutputBytes); !ok) {
    return Unexpected(ok.error());
  }
  return decoded;
}

void ApplyTiffRow8(uint8_t* row, std::size_t rowLen, std::size_t colors) {
  for (std::size_t i = colors; i < rowLen; ++i) {
    row[i] = static_cast<uint8_t>(row[i] + row[i - colors]);
  }
}

void ApplyTiffRow16(uint8_t* row, std::size_t rowLen, std::size_t colors) {
  const std::size_t stride = colors * 2u;
  for (std::size_t i = stride; i + 1u < rowLen; i += 2u) {
    const std::uint16_t cur =
        static_cast<std::uint16_t>((static_cast<unsigned>(row[i]) << 8u) | row[i + 1u]);
    const std::uint16_t prev = static_cast<std::uint16_t>(
        (static_cast<unsigned>(row[i - stride]) << 8u) | row[i - stride + 1u]);
    const std::uint16_t sum = static_cast<std::uint16_t>(cur + prev);
    row[i] = static_cast<uint8_t>(sum >> 8u);
    row[i + 1u] = static_cast<uint8_t>(sum & 0xFFu);
  }
}

uint8_t ReadPackedSample(const uint8_t* row, std::size_t sampleIdx, int bitsPerComponent) {
  const std::size_t bitPos = sampleIdx * static_cast<std::size_t>(bitsPerComponent);
  const std::size_t bytePos = bitPos / 8u;
  const int shift = 8 - bitsPerComponent - static_cast<int>(bitPos % 8u);
  const unsigned mask = (1u << bitsPerComponent) - 1u;
  return static_cast<uint8_t>((row[bytePos] >> shift) & mask);
}

void WritePackedSample(uint8_t* row, std::size_t sampleIdx, int bitsPerComponent, uint8_t value) {
  const std::size_t bitPos = sampleIdx * static_cast<std::size_t>(bitsPerComponent);
  const std::size_t bytePos = bitPos / 8u;
  const int shift = 8 - bitsPerComponent - static_cast<int>(bitPos % 8u);
  const unsigned mask = ((1u << bitsPerComponent) - 1u) << shift;
  row[bytePos] = static_cast<uint8_t>((row[bytePos] & ~mask) |
                                      ((static_cast<unsigned>(value) << shift) & mask));
}

void ApplyTiffRowPacked(uint8_t* row, std::size_t rowLen, std::size_t colors, std::size_t columns,
                        int bitsPerComponent) {
  const std::size_t availableSamples = (rowLen * 8u) / static_cast<std::size_t>(bitsPerComponent);
  const std::size_t expectedSamples = columns * colors;
  const std::size_t sampleCount = std::min(availableSamples, expectedSamples);
  const unsigned mask = (1u << bitsPerComponent) - 1u;
  for (std::size_t s = colors; s < sampleCount; ++s) {
    const unsigned cur = ReadPackedSample(row, s, bitsPerComponent);
    const unsigned prev = ReadPackedSample(row, s - colors, bitsPerComponent);
    WritePackedSample(row, s, bitsPerComponent, static_cast<uint8_t>((cur + prev) & mask));
  }
}

void ApplyTiffRow(uint8_t* row, std::size_t rowLen, std::size_t colors, std::size_t columns,
                  int bitsPerComponent) {
  if (bitsPerComponent == 8) {
    ApplyTiffRow8(row, rowLen, colors);
  } else if (bitsPerComponent == 16) {
    ApplyTiffRow16(row, rowLen, colors);
  } else {
    ApplyTiffRowPacked(row, rowLen, colors, columns, bitsPerComponent);
  }
}

Expected<std::vector<uint8_t>, AiImportError> ApplyTiffPredictor(std::span<const uint8_t> input,
                                                                 const PredictorParams& params,
                                                                 std::size_t rowBytes,
                                                                 std::size_t maxOutputBytes) {
  const int bpc = params.bitsPerComponent;
  if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Unsupported TIFF predictor bit depth", 0u});
  }
  if (input.size() > maxOutputBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Predictor output exceeds stream limit", 0u});
  }
  std::vector<uint8_t> output(input.begin(), input.end());
  const std::size_t colors = static_cast<std::size_t>(params.colors);
  const std::size_t columns = static_cast<std::size_t>(params.columns);
  const std::size_t rows =
      (output.size() / rowBytes) + ((output.size() % rowBytes != 0u) ? 1u : 0u);
  for (std::size_t r = 0u; r < rows; ++r) {
    const std::size_t rowStart = r * rowBytes;
    const std::size_t rowLen = std::min(rowBytes, output.size() - rowStart);
    ApplyTiffRow(output.data() + rowStart, rowLen, colors, columns, bpc);
  }
  return output;
}

uint8_t UnfilterPngByte(uint8_t filterType, uint8_t raw, int left, int up, int upLeft) {
  switch (filterType) {
    case 0: return raw;
    case 1: return static_cast<uint8_t>(raw + left);
    case 2: return static_cast<uint8_t>(raw + up);
    case 3: return static_cast<uint8_t>(raw + ((left + up) / 2));
    default: return static_cast<uint8_t>(raw + PaethPredictor(left, up, upLeft));
  }
}

Expected<void, AiImportError> ApplyPngRow(uint8_t filterType, const uint8_t* srcRow,
                                          uint8_t* dstRow, const uint8_t* prevRow,
                                          std::size_t rowBytes, std::size_t bytesPerPixel,
                                          std::size_t srcStart) {
  if (filterType > 4u) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Invalid PNG predictor filter byte", srcStart});
  }
  for (std::size_t i = 0u; i < rowBytes; ++i) {
    const bool hasLeft = i >= bytesPerPixel;
    const int left = hasLeft ? dstRow[i - bytesPerPixel] : 0;
    const int up = prevRow != nullptr ? prevRow[i] : 0;
    const int upLeft = (prevRow != nullptr && hasLeft) ? prevRow[i - bytesPerPixel] : 0;
    dstRow[i] = UnfilterPngByte(filterType, srcRow[i], left, up, upLeft);
  }
  return {};
}

Expected<std::vector<uint8_t>, AiImportError> ApplyPngPredictor(std::span<const uint8_t> input,
                                                                std::size_t bytesPerPixel,
                                                                std::size_t rowBytes,
                                                                std::size_t maxOutputBytes) {
  if (rowBytes == std::numeric_limits<std::size_t>::max()) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded, "Row size overflow", 0u});
  }
  const std::size_t srcRowBytes = rowBytes + 1u;
  if (input.size() % srcRowBytes != 0u) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "PNG predictor stream length is not a multiple of row stride",
                                    0u});
  }
  const std::size_t rowCount = input.size() / srcRowBytes;
  if (rowCount > maxOutputBytes / rowBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PNG predictor output exceeds stream limit", 0u});
  }
  std::vector<uint8_t> output(rowCount * rowBytes, 0u);
  for (std::size_t r = 0u; r < rowCount; ++r) {
    const std::size_t srcStart = r * srcRowBytes;
    const uint8_t* prevRow = r > 0u ? output.data() + (r - 1u) * rowBytes : nullptr;
    auto ok = ApplyPngRow(input[srcStart], input.data() + srcStart + 1u,
                          output.data() + r * rowBytes, prevRow, rowBytes, bytesPerPixel, srcStart);
    if (!ok) {
      return Unexpected(ok.error());
    }
  }
  return output;
}

class LzwBitReader {
public:
  explicit LzwBitReader(std::span<const uint8_t> input) : input_(input) {}

  int readBits(int width) {
    while (bitCount_ < width && pos_ < input_.size()) {
      bitBuffer_ = (bitBuffer_ << 8u) | input_[pos_++];
      bitCount_ += 8;
    }
    if (bitCount_ < width) {
      return -1;
    }
    const int shift = bitCount_ - width;
    const uint32_t mask = (1u << static_cast<unsigned>(width)) - 1u;
    const uint32_t code = (bitBuffer_ >> shift) & mask;
    bitCount_ -= width;
    bitBuffer_ =
        bitCount_ == 0 ? 0u : (bitBuffer_ & ((1u << static_cast<unsigned>(bitCount_)) - 1u));
    return static_cast<int>(code);
  }

private:
  std::span<const uint8_t> input_;
  std::size_t pos_ = 0u;
  uint32_t bitBuffer_ = 0u;
  int bitCount_ = 0;
};

struct LzwEntry {
  int16_t prefix = -1;
  uint8_t byte = 0u;
};

struct LzwState {
  std::vector<LzwEntry> dict = std::vector<LzwEntry>(kMaxLzwEntries);
  std::array<uint8_t, kMaxLzwEntries> scratch{};
  std::size_t nextCode = kLzwFirstCode;
  int codeWidth = 9;
  int prevCode = -1;
};

void ResetLzwState(LzwState* state) {
  for (int i = 0; i < 256; ++i) {
    state->dict[static_cast<std::size_t>(i)] =
        LzwEntry{.prefix = -1, .byte = static_cast<uint8_t>(i)};
  }
  state->nextCode = kLzwFirstCode;
  state->codeWidth = 9;
  state->prevCode = -1;
}

Expected<int, AiImportError> ResolveLzwDecodeCode(const LzwState& state, int code,
                                                  bool* appendSelfFirst) {
  *appendSelfFirst = false;
  if (code < static_cast<int>(state.nextCode)) {
    return code;
  }
  if (state.prevCode < 0 || code != static_cast<int>(state.nextCode)) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Invalid code in LZWDecode stream", 0u});
  }
  *appendSelfFirst = true;
  return state.prevCode;
}

Expected<std::size_t, AiImportError> WalkLzwChain(const LzwState& state, int decodeCode,
                                                  std::array<uint8_t, kMaxLzwEntries>* scratch) {
  std::size_t length = 0u;
  int walk = decodeCode;
  while (walk >= 0) {
    if (walk >= static_cast<int>(state.nextCode) || length >= kMaxLzwEntries) {
      return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                      "Corrupt dictionary chain in LZWDecode stream", 0u});
    }
    (*scratch)[length++] = state.dict[static_cast<std::size_t>(walk)].byte;
    walk = state.dict[static_cast<std::size_t>(walk)].prefix;
  }
  return length;
}

Expected<uint8_t, AiImportError> EmitLzwCode(const LzwState& state, int code,
                                             std::vector<uint8_t>* output,
                                             std::array<uint8_t, kMaxLzwEntries>* scratch,
                                             std::size_t maxOutputBytes, std::size_t inputSize,
                                             std::size_t maxExpansionRatio) {
  bool appendSelfFirst = false;
  auto decodeCode = ResolveLzwDecodeCode(state, code, &appendSelfFirst);
  if (!decodeCode) {
    return Unexpected(decodeCode.error());
  }
  auto length = WalkLzwChain(state, *decodeCode, scratch);
  if (!length) {
    return Unexpected(length.error());
  }
  const uint8_t firstByte = (*scratch)[*length - 1u];
  const std::size_t emitLen = *length + (appendSelfFirst ? 1u : 0u);
  if (emitLen > maxOutputBytes || output->size() > maxOutputBytes - emitLen) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "LZWDecode output exceeds stream limit", 0u});
  }
  for (std::size_t i = *length; i > 0u; --i) {
    output->push_back((*scratch)[i - 1u]);
  }
  if (appendSelfFirst) {
    output->push_back(firstByte);
  }
  if (ExceedsExpansionRatio(inputSize, output->size(), maxExpansionRatio)) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "LZWDecode expansion ratio exceeds limit", 0u});
  }
  return firstByte;
}

void RecordLzwEntry(LzwState* state, uint8_t firstByte, int code, int earlyChange) {
  if (state->prevCode >= 0 && state->nextCode < kMaxLzwEntries) {
    state->dict[state->nextCode] =
        LzwEntry{.prefix = static_cast<int16_t>(state->prevCode), .byte = firstByte};
    ++state->nextCode;
    const std::size_t threshold = (std::size_t{1} << static_cast<unsigned>(state->codeWidth)) -
                                  static_cast<std::size_t>(earlyChange);
    if (state->nextCode >= threshold && state->codeWidth < 12) {
      ++state->codeWidth;
    }
  }
  state->prevCode = code;
}

Expected<void, AiImportError> FlushAscii85Group(const std::array<uint8_t, 5>& group,
                                                std::size_t groupLen, std::size_t emitCount,
                                                std::vector<uint8_t>* output,
                                                std::size_t maxOutputBytes, std::size_t offset) {
  uint64_t value = 0u;
  for (std::size_t j = 0u; j < 5u; ++j) {
    value = value * 85u + (j < groupLen ? group[j] : 84u);
  }
  if (value > std::numeric_limits<uint32_t>::max()) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "ASCII85Decode tuple overflows 32 bits", offset});
  }
  if (emitCount > maxOutputBytes || output->size() > maxOutputBytes - emitCount) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "ASCII85Decode output exceeds stream limit", offset});
  }
  const uint32_t word = static_cast<uint32_t>(value);
  for (std::size_t j = 0u; j < emitCount; ++j) {
    output->push_back(static_cast<uint8_t>((word >> (24u - j * 8u)) & 0xFFu));
  }
  return {};
}

Expected<void, AiImportError> FinishAscii85Tuple(const std::array<uint8_t, 5>& group,
                                                 std::size_t groupLen, std::vector<uint8_t>* output,
                                                 std::size_t maxOutputBytes, std::size_t offset) {
  if (groupLen == 1u) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Invalid single-character trailing ASCII85Decode tuple",
                                    offset});
  }
  if (groupLen > 1u) {
    return FlushAscii85Group(group, groupLen, groupLen - 1u, output, maxOutputBytes, offset);
  }
  return {};
}

Expected<void, AiImportError> AppendAscii85ZeroTuple(std::size_t groupLen,
                                                     std::vector<uint8_t>* output,
                                                     std::size_t maxOutputBytes,
                                                     std::size_t offset) {
  if (groupLen != 0u) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "ASCII85Decode 'z' shortcut inside partial tuple", offset});
  }
  if (4u > maxOutputBytes || output->size() > maxOutputBytes - 4u) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "ASCII85Decode output exceeds stream limit", offset});
  }
  output->insert(output->end(), 4u, 0u);
  return {};
}

Expected<void, AiImportError> CheckFlateEndAtLimit(z_stream* stream,
                                                   std::array<uint8_t, kInflateChunkBytes>* chunk) {
  stream->next_out = chunk->data();
  stream->avail_out = 1u;
  const int rc = inflate(stream, Z_NO_FLUSH);
  const std::size_t produced = 1u - stream->avail_out;
  inflateEnd(stream);
  if (rc == Z_STREAM_END && produced == 0u) {
    return {};
  }
  if (rc != Z_OK && rc != Z_STREAM_END) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Failed to decompress FlateDecode stream", 0u});
  }
  return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                  "FlateDecode output exceeds stream limit", 0u});
}

Expected<int, AiImportError> InflateOneChunk(z_stream* stream, std::size_t inputSize,
                                             std::size_t maxOutputBytes,
                                             std::size_t maxExpansionRatio,
                                             std::array<uint8_t, kInflateChunkBytes>* chunk,
                                             std::vector<uint8_t>* output) {
  const uInt toRead = static_cast<uInt>(std::min(maxOutputBytes - output->size(), chunk->size()));
  stream->next_out = chunk->data();
  stream->avail_out = toRead;
  const int rc = inflate(stream, Z_NO_FLUSH);
  const std::size_t produced = static_cast<std::size_t>(toRead - stream->avail_out);
  if (produced > 0u) {
    output->insert(output->end(), chunk->begin(),
                   chunk->begin() + static_cast<std::ptrdiff_t>(produced));
    if (ExceedsExpansionRatio(inputSize, output->size(), maxExpansionRatio)) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "FlateDecode expansion ratio exceeds limit", 0u});
    }
  }
  if (rc != Z_OK && rc != Z_STREAM_END) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Failed to decompress FlateDecode stream", 0u});
  }
  if (rc == Z_OK && produced == 0u && stream->avail_in == 0u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::DecompressionFailed, "Truncated FlateDecode stream", 0u});
  }
  return rc;
}

bool IsValidPredictorBpc(int bpc) {
  return bpc == 1 || bpc == 2 || bpc == 4 || bpc == 8 || bpc == 16;
}

Expected<std::pair<std::size_t, std::size_t>, AiImportError> ComputePredictorGeometry(
    const PredictorParams& params, std::size_t maxOutputBytes) {
  if (params.columns <= 0 || params.columns > kMaxPredictorColumns || params.colors <= 0 ||
      params.colors > kMaxPredictorColors) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF predictor dimensions out of bounds", 0u});
  }
  if (!IsValidPredictorBpc(params.bitsPerComponent)) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Unsupported PDF predictor BitsPerComponent", 0u});
  }
  const std::uint64_t bitsPerPixel = static_cast<std::uint64_t>(params.colors) *
                                     static_cast<std::uint64_t>(params.bitsPerComponent);
  const std::uint64_t rowBits = bitsPerPixel * static_cast<std::uint64_t>(params.columns);
  const std::size_t rowBytes = static_cast<std::size_t>((rowBits + 7u) / 8u);
  const std::size_t bytesPerPixel = static_cast<std::size_t>((bitsPerPixel + 7u) / 8u);
  if (rowBytes == 0u || rowBytes > maxOutputBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF predictor row width exceeds limit", 0u});
  }
  return std::make_pair(bytesPerPixel, rowBytes);
}

std::size_t RemainingStreamBudget(const AiImportLimits& limits, const std::size_t* totalDecoded) {
  const std::size_t budgetRemaining = totalDecoded == nullptr
                                          ? limits.maxTotalDecodedBytes
                                          : (*totalDecoded < limits.maxTotalDecodedBytes
                                                 ? limits.maxTotalDecodedBytes - *totalDecoded
                                                 : 0u);
  return std::min(limits.maxStreamDecodedBytes, budgetRemaining);
}

Expected<bool, AiImportError> HandleAscii85End(std::span<const uint8_t> input, std::size_t i,
                                               const std::array<uint8_t, 5>& group,
                                               std::size_t groupLen, std::vector<uint8_t>* output,
                                               std::size_t maxOutputBytes) {
  if (i + 1u >= input.size() || input[i + 1u] != '>') {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Malformed ASCII85Decode end-of-data marker", i});
  }
  auto ok = FinishAscii85Tuple(group, groupLen, output, maxOutputBytes, i);
  return ok ? Expected<bool, AiImportError>(true) : Unexpected(ok.error());
}

Expected<bool, AiImportError> StepAscii85Byte(std::span<const uint8_t> input, std::size_t i,
                                              std::array<uint8_t, 5>* group, std::size_t* groupLen,
                                              std::vector<uint8_t>* output,
                                              std::size_t maxOutputBytes) {
  const uint8_t byte = input[i];
  if (IsPdfWhitespace(byte)) {
    return false;
  }
  if (byte == '~') {
    return HandleAscii85End(input, i, *group, *groupLen, output, maxOutputBytes);
  }
  if (byte == 'z') {
    auto ok = AppendAscii85ZeroTuple(*groupLen, output, maxOutputBytes, i);
    return ok ? Expected<bool, AiImportError>(false) : Unexpected(ok.error());
  }
  if (byte < '!' || byte > 'u') {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Invalid character in ASCII85Decode stream", i});
  }
  (*group)[(*groupLen)++] = static_cast<uint8_t>(byte - '!');
  if (*groupLen == 5u) {
    if (auto ok = FlushAscii85Group(*group, *groupLen, 4u, output, maxOutputBytes, i); !ok) {
      return Unexpected(ok.error());
    }
    *groupLen = 0u;
  }
  return false;
}

}  // namespace

Expected<std::vector<uint8_t>, AiImportError> DecodeAsciiHex(std::span<const uint8_t> input,
                                                             std::size_t maxOutputBytes) {
  std::vector<uint8_t> output;
  bool haveHighNibble = false;
  uint8_t highNibble = 0u;

  for (std::size_t i = 0u; i < input.size(); ++i) {
    const uint8_t byte = input[i];
    if (IsPdfWhitespace(byte)) {
      continue;
    }
    if (byte == '>') {
      break;
    }
    const int digit = HexDigitValue(byte);
    if (digit < 0) {
      return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                      "Invalid character in ASCIIHexDecode stream", i});
    }
    if (!haveHighNibble) {
      highNibble = static_cast<uint8_t>(digit);
      haveHighNibble = true;
      continue;
    }
    const uint8_t combined = static_cast<uint8_t>((highNibble << 4u) | static_cast<uint8_t>(digit));
    if (auto ok = AppendCheckedByte(&output, combined, maxOutputBytes, i,
                                    "ASCIIHexDecode output exceeds stream limit");
        !ok) {
      return Unexpected(ok.error());
    }
    haveHighNibble = false;
  }
  if (haveHighNibble) {
    if (auto ok = AppendCheckedByte(&output, static_cast<uint8_t>(highNibble << 4u), maxOutputBytes,
                                    input.size(), "ASCIIHexDecode output exceeds stream limit");
        !ok) {
      return Unexpected(ok.error());
    }
  }
  return output;
}

Expected<std::vector<uint8_t>, AiImportError> DecodeAscii85(std::span<const uint8_t> input,
                                                            std::size_t maxOutputBytes) {
  std::vector<uint8_t> output;
  std::array<uint8_t, 5> group{};
  std::size_t groupLen = 0u;
  for (std::size_t i = 0u; i < input.size(); ++i) {
    auto done = StepAscii85Byte(input, i, &group, &groupLen, &output, maxOutputBytes);
    if (!done.has_value()) {
      return Unexpected(done.error());
    }
    if (*done) {
      return output;
    }
  }
  if (auto ok = FinishAscii85Tuple(group, groupLen, &output, maxOutputBytes, input.size()); !ok) {
    return Unexpected(ok.error());
  }
  return output;
}

Expected<std::vector<uint8_t>, AiImportError> DecodeLzw(std::span<const uint8_t> input,
                                                        std::size_t maxOutputBytes, int earlyChange,
                                                        std::size_t maxExpansionRatio) {
  if (earlyChange != 0 && earlyChange != 1) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Invalid LZWDecode EarlyChange value", 0u});
  }
  LzwState state;
  ResetLzwState(&state);
  LzwBitReader reader(input);
  std::vector<uint8_t> output;

  while (true) {
    const int code = reader.readBits(state.codeWidth);
    if (code < 0) {
      return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                      "Truncated LZWDecode stream before end-of-data code", 0u});
    }
    if (code == kLzwEodCode) {
      break;
    }
    if (code == kLzwClearCode) {
      ResetLzwState(&state);
      continue;
    }
    auto firstByte = EmitLzwCode(state, code, &output, &state.scratch, maxOutputBytes, input.size(),
                                 maxExpansionRatio);
    if (!firstByte) {
      return Unexpected(firstByte.error());
    }
    RecordLzwEntry(&state, *firstByte, code, earlyChange);
  }
  return output;
}

Expected<std::vector<uint8_t>, AiImportError> DecodeFlate(std::span<const uint8_t> input,
                                                          std::size_t maxOutputBytes,
                                                          std::size_t maxExpansionRatio) {
  if (input.empty()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::DecompressionFailed, "Empty FlateDecode stream", 0u});
  }
  if (input.size() > std::numeric_limits<uInt>::max()) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "FlateDecode input exceeds zlib limit", 0u});
  }
  z_stream stream{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): zlib does not modify its input.
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  if (inflateInit(&stream) != Z_OK) {
    return Unexpected(AiImportError{AiImportErrorCode::DecompressionFailed,
                                    "Failed to initialize zlib inflater", 0u});
  }
  std::vector<uint8_t> output;
  std::array<uint8_t, kInflateChunkBytes> chunk{};
  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (output.size() >= maxOutputBytes) {
      if (auto ok = CheckFlateEndAtLimit(&stream, &chunk); !ok) {
        return Unexpected(ok.error());
      }
      return output;
    }
    auto nextRc =
        InflateOneChunk(&stream, input.size(), maxOutputBytes, maxExpansionRatio, &chunk, &output);
    if (!nextRc) {
      inflateEnd(&stream);
      return Unexpected(nextRc.error());
    }
    rc = *nextRc;
  }
  inflateEnd(&stream);
  return output;
}

Expected<std::vector<uint8_t>, AiImportError> ApplyPdfPredictor(std::span<const uint8_t> input,
                                                                const PredictorParams& params,
                                                                std::size_t maxOutputBytes) {
  if (params.predictor == 1) {
    if (input.size() > maxOutputBytes) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Predictor output exceeds stream limit", 0u});
    }
    return std::vector<uint8_t>(input.begin(), input.end());
  }
  auto geom = ComputePredictorGeometry(params, maxOutputBytes);
  if (!geom) {
    return Unexpected(geom.error());
  }
  if (params.predictor == 2) {
    return ApplyTiffPredictor(input, params, geom->second, maxOutputBytes);
  }
  if (params.predictor >= 10 && params.predictor <= 15) {
    return ApplyPngPredictor(input, geom->first, geom->second, maxOutputBytes);
  }
  return Unexpected(
      AiImportError{AiImportErrorCode::DecompressionFailed, "Unsupported PDF predictor value", 0u});
}

Expected<std::vector<uint8_t>, AiImportError> DecodeStreamFilterChain(
    std::span<const uint8_t> input, std::span<const StreamFilterSpec> filters,
    const AiImportLimits& limits, std::size_t* totalDecodedBytes) {
  if (filters.size() > limits.maxFilterChainLength) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF stream filter chain exceeds limit", 0u});
  }
  if (input.size() > limits.maxStreamCompressedBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF compressed stream exceeds size limit", 0u});
  }
  std::size_t perStreamCap = RemainingStreamBudget(limits, totalDecodedBytes);
  if (filters.empty()) {
    if (input.size() > perStreamCap) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "PDF stream exceeds decoded size limit", 0u});
    }
    if (totalDecodedBytes != nullptr) {
      *totalDecodedBytes += input.size();
    }
    return std::vector<uint8_t>(input.begin(), input.end());
  }

  std::vector<uint8_t> current(input.begin(), input.end());
  for (const StreamFilterSpec& spec : filters) {
    perStreamCap = RemainingStreamBudget(limits, totalDecodedBytes);
    auto next = DecodeSingleFilter(current, spec, perStreamCap, limits.maxExpansionRatio);
    if (!next) {
      return next;
    }
    if (ExceedsExpansionRatio(input.size(), next->size(), limits.maxExpansionRatio)) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "PDF filter chain expansion ratio exceeds limit", 0u});
    }
    if (totalDecodedBytes != nullptr) {
      *totalDecodedBytes += next->size();
    }
    current = std::move(*next);
  }
  return current;
}

}  // namespace donner::editor::ai_import
