#pragma once
/// @file
///
/// The CSS `cursor` of the document under the pointer, for Preview. \ref
/// donner::editor::DocumentCursorHost is the part that depends on the platform.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGDocument.h"

namespace donner::editor {

/// A window that can show a cursor of a document as its pointer.
class DocumentCursorHost {
public:
  /// Destructor.
  virtual ~DocumentCursorHost() = default;

  /**
   * Show a cursor of a document until the window gets another one.
   *
   * @param cursor Cursor to show. Its keyword applies if it has no image that fits.
   * @return False if the window cannot change its pointer.
   */
  [[nodiscard]] virtual bool showDocumentCursor(const svg::ResolvedCursor& cursor) = 0;

  /// Whether the window still shows the cursor from the last \ref showDocumentCursor.
  [[nodiscard]] virtual bool showsDocumentCursor() const = 0;
};

/// Keeps the pointer of a window the same as the CSS `cursor` of a document.
class PreviewCursor {
public:
  /// Everything that the cursor depends on. While it stays the same, \ref update does not read the
  /// document.
  struct Query {
    Vector2d documentPoint;          //!< Position of the pointer in document coordinates.
    std::uint64_t frameVersion = 0;  //!< Changes whenever the document or its animation does.
    double deviceScaleFactor = 1.0;  //!< Pixels that a cursor image has for each CSS pixel.

    /// Compare all values.
    bool operator==(const Query&) const = default;
  };

  /**
   * Show the cursor at a position. Call this in each frame in which the document is free to read,
   * because the document can change or move under a pointer that rests.
   *
   * @param document Document under the pointer.
   * @param query Position of the pointer, and the state of the document.
   * @param host Window that shows the cursor.
   * @return False if \p host cannot show it.
   */
  [[nodiscard]] bool update(const svg::SVGDocument& document, const Query& query,
                            DocumentCursorHost& host);

private:
  std::optional<Query> query_;
  std::optional<svg::Cursor> cursor_;
  svg::ResolvedCursor resolved_;
};

/// Pixels of a cursor image with one pixel for each CSS pixel, for a native window.
struct DocumentCursorImage {
  int width = 0;                    //!< Width in pixels.
  int height = 0;                   //!< Height in pixels.
  int hotspotX = 0;                 //!< Horizontal position of the hot spot, inside the image.
  int hotspotY = 0;                 //!< Vertical position of the hot spot, inside the image.
  std::vector<unsigned char> rgba;  //!< RGBA with straight alpha, without padding.
};

/**
 * Scale a cursor image by its resolution.
 *
 * @param image Image with one or more pixels for each CSS pixel.
 * @return The image, or no value if it is larger than \ref
 *   donner::svg::CursorLoader::kMaximumCursorImageDimension CSS pixels.
 */
[[nodiscard]] std::optional<DocumentCursorImage> ScaleDocumentCursorImage(
    const svg::ResolvedCursorImage& image);

/**
 * Write a cursor as a value of the CSS `cursor` property, for a browser. An image becomes a `data:`
 * URL, so the browser loads nothing.
 *
 * @param cursor Cursor of a document.
 * @return The image, if it has one that fits, and the keyword.
 */
[[nodiscard]] std::string DocumentCursorCss(const svg::ResolvedCursor& cursor);

}  // namespace donner::editor
