#pragma once
/// @file
/// \ref donner::PngDecoder, which decodes a PNG image one row at a time.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <variant>

namespace donner {

/**
 * Decodes PNG images to RGBA. The input may come from an untrusted source.
 *
 * The caller first reads the image's \ref Size, decides whether it accepts an image that large, and
 * then provides the output buffer. \ref Decode allocates only two rows and the state of zlib, so
 * the buffer that the caller admitted is the only memory that grows with the area of the image.
 *
 * Checksums are not verified, and color profiles and gamma are ignored. So is a transparency chunk
 * that is misplaced, repeated or does not fit the format. The chunks of pixel data may have others
 * between them. A file without its end chunk is rejected, even if it has all pixels.
 */
class PngDecoder {
public:
  /// Largest accepted width or height, in pixels.
  static constexpr std::uint32_t kMaxDimension = 1u << 24;

  /// Why an image was rejected.
  enum class Error : std::uint8_t {
    NotPng,                //!< The data does not start with the PNG signature.
    InvalidChunk,          //!< A chunk is missing, misplaced or longer than the data.
    UnknownCriticalChunk,  //!< An unknown chunk is marked as necessary to show the image.
    InvalidHeader,         //!< The size or the format is not a valid one.
    InvalidPalette,        //!< The palette is missing, repeated or has an invalid length.
    InvalidImageData,      //!< The pixel data is malformed or ends before the last row.
    OutputSizeMismatch,    //!< The output buffer does not have the size of the image.
    OutOfMemory,           //!< zlib could not allocate its state.
  };

  /// Dimensions of an image, in pixels. Neither is zero or more than \ref kMaxDimension.
  struct Size {
    std::uint32_t width = 0;   //!< Pixels per row.
    std::uint32_t height = 0;  //!< Number of rows.

    /// Equality operator.
    bool operator==(const Size&) const = default;
  };

  /**
   * Reads the size of an image without decoding pixels. Also validates the chunks before the pixel
   * data, and that no later chunk is longer than the data. Whether there is an end chunk is only
   * checked by \ref Decode.
   *
   * @param encoded The PNG file.
   * @return The size, or why the image is rejected.
   */
  [[nodiscard]] static std::variant<Size, Error> ReadSize(std::span<const std::uint8_t> encoded);

  /**
   * Decodes an image to tightly packed RGBA with 8 bits per channel and unpremultiplied alpha.
   * Samples of 16 bits keep their high byte, and a palette index past the end of the palette is
   * opaque black. Compressed data after the last row is ignored.
   *
   * @param encoded The PNG file.
   * @param rgba Receives the pixels: exactly `width * height * 4` bytes for the size from
   *   \ref ReadSize. Its contents are unspecified after an error.
   * @param workingBytesForTesting If not null, receives the bytes that decoding allocated.
   * @return Why the image is rejected, or null on success.
   */
  [[nodiscard]] static std::optional<Error> Decode(std::span<const std::uint8_t> encoded,
                                                   std::span<std::uint8_t> rgba,
                                                   std::size_t* workingBytesForTesting = nullptr);
};

/// Prints \p error for diagnostics and test failure output.
inline std::ostream& operator<<(std::ostream& os, PngDecoder::Error error) {
  switch (error) {
    case PngDecoder::Error::NotPng: return os << "NotPng";
    case PngDecoder::Error::InvalidChunk: return os << "InvalidChunk";
    case PngDecoder::Error::UnknownCriticalChunk: return os << "UnknownCriticalChunk";
    case PngDecoder::Error::InvalidHeader: return os << "InvalidHeader";
    case PngDecoder::Error::InvalidPalette: return os << "InvalidPalette";
    case PngDecoder::Error::InvalidImageData: return os << "InvalidImageData";
    case PngDecoder::Error::OutputSizeMismatch: return os << "OutputSizeMismatch";
    case PngDecoder::Error::OutOfMemory: return os << "OutOfMemory";
  }
  return os << "PngDecoder::Error(" << static_cast<unsigned>(error) << ")";
}

/// Prints \p size for diagnostics and test failure output.
inline std::ostream& operator<<(std::ostream& os, const PngDecoder::Size& size) {
  return os << size.width << "x" << size.height;
}

}  // namespace donner
