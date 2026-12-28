/// @file
/// Runs the PNG decoder on files that are built from fuzz input, so that the fuzzer reaches the
/// pixel data of every format.

#include <fuzzer/FuzzedDataProvider.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

#include "donner/base/encoding/PngDecoder.h"
#include "donner/base/encoding/tests/PngFuzzFile.h"

namespace donner {
namespace {

using tests::png::Bytes;
using tests::png::Fault;
using tests::png::FileSpec;

/// A side is more than two tiles of an interlaced image.
constexpr tests::png::SizeLimits kLimits = {
    .side = 20, .patternSide = 20, .storedBytes = std::numeric_limits<std::size_t>::max()};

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
  const FileSpec spec(provider, kLimits);
  const auto decoded = CheckedDecode(tests::png::BuildFile(spec));
  if (tests::png::AlwaysFails(spec.fault)) {
    Require(!decoded.has_value());
  } else if (spec.fault == Fault::None || spec.fault == Fault::LateTransparency) {
    Require(decoded.has_value());
    Require(decoded->first.width == spec.width && decoded->first.height == spec.height);
    Require(decoded->second == tests::png::ExpectedPixels(spec));
  }
  return 0;
}

}  // namespace donner
