#pragma once
/// @file
/// \ref donner::JpegDecoder, which decodes JPEG images to RGBA.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <variant>

namespace donner {

/**
 * Decodes JPEG images to opaque RGBA. The input may come from an untrusted source.
 *
 * The caller first reads the \ref Header, decides whether it accepts an image and working memory
 * that large, and then provides the output buffer. \ref Decode never allocates more than
 * \ref Header::workingBytes.
 *
 * Accepts Huffman-coded baseline, extended sequential and progressive files with 8 bits per sample
 * and one, three or four components: grayscale, YCbCr, RGB, CMYK and YCCK. Color profiles and Exif
 * orientation are ignored.
 *
 * An image that ends early still decodes: all samples that the file does not provide are 128, the
 * center of their range, and a progressive image is shown from the coefficients that arrived. After
 * the first scan, a broken segment ends the image.
 *
 * Unlike libjpeg-turbo, this has no default Huffman tables, which the frames of Motion JPEG videos
 * need, and does not look for the right place to continue if a restart marker is missing or out of
 * order.
 */
class JpegDecoder {
public:
  /**
   * Limit on the blocks that the scans of a sequential image decode, as a multiple of the blocks in
   * the image. The format codes each block once. Blocks without data are not decoded, and do not
   * count.
   */
  static constexpr std::uint32_t kMaxSequentialPasses = 4;

  /**
   * The same limit for a progressive image. Encoders visit each block about 6 times, and a scan for
   * every single coefficient would take 64.
   */
  static constexpr std::uint32_t kMaxProgressivePasses = 64;

  /// Part of \ref Header::workingBytes that does not depend on the image: tables and bookkeeping.
  static constexpr std::size_t kFixedWorkingBytes = 16 * 1024;

  /// Why an image was rejected.
  enum class Error : std::uint8_t {
    NotJpeg,              //!< The data does not start with the start-of-image marker.
    UnsupportedFormat,    //!< Arithmetic coding, lossless, hierarchical, not 8 bits per sample, no
                          //!< height in the frame header, or an unsupported component layout.
    InvalidSegment,       //!< A marker segment is misplaced, malformed or longer than the data.
    InvalidHuffmanTable,  //!< A Huffman table is malformed or has more codes than can exist.
    InvalidQuantizationTable,  //!< A quantization table is malformed.
    InvalidFrame,              //!< The frame header is malformed.
    InvalidScan,               //!< A scan header is malformed.
    MissingTable,              //!< A scan uses a table that the file has not defined.
    TooMuchWork,               //!< The scans exceed the limit on decoded blocks.
    OutputSizeMismatch,        //!< The output buffer does not have the size of the image.
    WorkingMemoryExceeded,     //!< Decoding needs more memory than allowed or addressable.
  };

  /// What a caller needs to know before it decodes an image.
  struct Header {
    std::uint32_t width = 0;   //!< Pixels per row, from 1 to 65535.
    std::uint32_t height = 0;  //!< Number of rows, from 1 to 65535.

    /**
     * Most bytes that \ref Decode allocates. For `n` components of at most `(width + 7) *
     * (height + 7)` samples each, this is one byte per sample, or 25/8 if the image is
     * progressive, plus `n * (width + 3)` and \ref kFixedWorkingBytes. So it is never more than
     * 25/8 of the output size of an image that is 7 pixels wider and higher, plus the last two
     * terms.
     */
    std::uint64_t workingBytes = 0;

    /// Size of the decoded image, in bytes.
    [[nodiscard]] std::uint64_t outputBytes() const { return std::uint64_t{width} * height * 4u; }

    /// Equality operator.
    bool operator==(const Header&) const = default;
  };

  /**
   * Reads the size of an image without decoding pixels. Also validates the segments up to and
   * including the frame header.
   *
   * @param encoded The JPEG file.
   * @return The header, or why the image is rejected.
   */
  [[nodiscard]] static std::variant<Header, Error> ReadHeader(
      std::span<const std::uint8_t> encoded);

  /**
   * Decodes an image to tightly packed RGBA with 8 bits per channel. Alpha is always 255.
   *
   * @param encoded The JPEG file.
   * @param rgba Receives the pixels: exactly \ref Header::outputBytes bytes. Unchanged after an
   *   error.
   * @param maxWorkingBytes Rejects the image if its \ref Header::workingBytes is larger.
   * @return Why the image is rejected, or null on success.
   */
  [[nodiscard]] static std::optional<Error> Decode(std::span<const std::uint8_t> encoded,
                                                   std::span<std::uint8_t> rgba,
                                                   std::uint64_t maxWorkingBytes);
};

/// Prints \p error for diagnostics and test failure output.
inline std::ostream& operator<<(std::ostream& os, JpegDecoder::Error error) {
  switch (error) {
    case JpegDecoder::Error::NotJpeg: return os << "NotJpeg";
    case JpegDecoder::Error::UnsupportedFormat: return os << "UnsupportedFormat";
    case JpegDecoder::Error::InvalidSegment: return os << "InvalidSegment";
    case JpegDecoder::Error::InvalidHuffmanTable: return os << "InvalidHuffmanTable";
    case JpegDecoder::Error::InvalidQuantizationTable: return os << "InvalidQuantizationTable";
    case JpegDecoder::Error::InvalidFrame: return os << "InvalidFrame";
    case JpegDecoder::Error::InvalidScan: return os << "InvalidScan";
    case JpegDecoder::Error::MissingTable: return os << "MissingTable";
    case JpegDecoder::Error::TooMuchWork: return os << "TooMuchWork";
    case JpegDecoder::Error::OutputSizeMismatch: return os << "OutputSizeMismatch";
    case JpegDecoder::Error::WorkingMemoryExceeded: return os << "WorkingMemoryExceeded";
  }
  return os << "JpegDecoder::Error(" << static_cast<unsigned>(error) << ")";
}

/// Prints \p header for diagnostics and test failure output.
inline std::ostream& operator<<(std::ostream& os, const JpegDecoder::Header& header) {
  return os << header.width << "x" << header.height << ", " << header.workingBytes
            << " working bytes";
}

}  // namespace donner
