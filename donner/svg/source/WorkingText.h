#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace donner::svg::source {

/**
 * A text with many changes that are not in the original text yet. The text is cut into pieces, so
 * a change copies the bytes near it and not everything behind it.
 *
 * The original text must stay as it is during the lifetime of this object.
 */
class WorkingText {
public:
  /// Size that a piece normally has.
  static constexpr std::size_t kPieceBytes = 16u * 1024u;

  /// An empty text.
  WorkingText() = default;

  /// Start with \p original, without a copy.
  explicit WorkingText(std::string_view original);

  /// Replace \p length bytes at \p start with \p newText. The range must be inside of the text.
  void replace(std::size_t start, std::size_t length, std::string_view newText);

  /// The \p length bytes at \p start. The range must be inside of the text.
  [[nodiscard]] std::string slice(std::size_t start, std::size_t length) const;

  /// Size in bytes.
  [[nodiscard]] std::size_t size() const { return size_; }

  /// How many bytes the changes copied.
  [[nodiscard]] std::uint64_t bytesCopied() const { return bytesCopied_; }

private:
  /// A part of the text.
  struct Piece {
    std::string_view original;  ///< Part of the original text, if there is no change in it.
    std::string changed;        ///< The text if there are changes.
    bool isChanged = false;     ///< Which of the two is used.

    [[nodiscard]] std::string_view text() const {
      return isChanged ? std::string_view(changed) : original;
    }
  };

  /// A byte in one of the pieces.
  struct Place {
    std::size_t piece = 0;   ///< Index in \ref pieces_.
    std::size_t offset = 0;  ///< Offset in the piece.
  };

  /// The place of the byte at \p offset, or the end of the last piece.
  [[nodiscard]] Place find(std::size_t offset) const;
  /// Cut the piece at \p index into pieces of \ref kPieceBytes if it is much larger.
  void splitLargePiece(std::size_t index);

  std::vector<Piece> pieces_;
  std::size_t size_ = 0;
  std::uint64_t bytesCopied_ = 0;
};

}  // namespace donner::svg::source
