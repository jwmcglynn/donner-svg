#pragma once
/// @file

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/FileOffset.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/css/Stylesheet.h"
#include "donner/svg/components/style/RuleIndex.h"
#include "donner/svg/components/style/SelectorDependencySummary.h"

namespace donner::svg::components {

/// Maps a contiguous span of parsed CSS text back to the SVG document source.
struct StylesheetSourceMapSegment {
  std::size_t cssStartOffset = 0;  ///< First local CSS byte covered by this segment.
  std::size_t cssEndOffset = 0;    ///< First local CSS byte after this segment.
  FileOffset documentStartOffset{
      FileOffset::Offset(0)};  ///< Document source offset for \ref cssStartOffset.

  /// Equality operator.
  bool operator==(const StylesheetSourceMapSegment& other) const = default;
};

/// Source map for stylesheet text produced by concatenating `<style>` text/CDATA children.
class StylesheetSourceMap {
public:
  /**
   * Add one local-CSS to document-source mapping segment.
   *
   * @param cssStartOffset First local CSS byte covered by this segment.
   * @param cssEndOffset First local CSS byte after this segment.
   * @param documentStartOffset Document source offset for \p cssStartOffset.
   */
  void addSegment(std::size_t cssStartOffset, std::size_t cssEndOffset,
                  FileOffset documentStartOffset);

  /**
   * Record the length of the concatenated CSS text this map describes.
   *
   * Point diagnostics at the end of the last mapped segment map to that segment's end only when
   * it is also the end of the stylesheet; a later chunk without source provenance makes that point
   * unmappable instead.
   *
   * @param cssLength Length in bytes of the concatenated CSS text.
   */
  void setCssLength(std::size_t cssLength) { cssLength_ = cssLength; }

  /**
   * Return true when no local CSS offsets can be mapped to document source.
   */
  bool empty() const { return segments_.empty(); }

  /**
   * Map a local CSS source range back to the SVG document source.
   *
   * @param localRange Range in the parsed CSS string.
   * @return Document source range, or \c std::nullopt when either endpoint is unmappable.
   */
  std::optional<SourceRange> mapToDocumentSource(const SourceRange& localRange) const;

  /**
   * Map a point diagnostic, preferring the next chunk at a shared CSS boundary. The stylesheet
   * end maps to the end of the last segment only when \ref setCssLength recorded that the last
   * segment reaches it.
   *
   * @param localOffset Point in the parsed CSS string.
   * @return Document offset, or nullopt when no source segment covers the point.
   */
  std::optional<FileOffset> mapPointToDocumentSource(FileOffset localOffset) const;

  /**
   * Map a document source offset back to this stylesheet's local CSS offset.
   *
   * @param documentOffset Offset in the SVG document source.
   * @return Local CSS offset, or \c std::nullopt if \p documentOffset is outside this stylesheet.
   */
  std::optional<std::size_t> mapToLocalCssOffset(std::size_t documentOffset) const;

  /// Length of the CSS text that \ref setCssLength recorded.
  std::optional<std::size_t> cssLength() const { return cssLength_; }

  /**
   * Get the stored mapping segments.
   */
  std::span<const StylesheetSourceMapSegment> segments() const UTILS_LIFETIME_BOUND {
    return segments_;
  }

private:
  std::optional<FileOffset> mapOffset(const FileOffset& localOffset) const;

  std::vector<StylesheetSourceMapSegment> segments_;
  std::optional<std::size_t> cssLength_;  ///< Concatenated CSS length, when recorded.
};

/// Identifies a successful import occurrence in an imports-first flattened list.
struct StylesheetImportOrigin {
  std::size_t importIndex;  ///< Index in the importing sheet's retained import stream.
  std::optional<std::size_t> parentEntry;  ///< Flattened parent, or the root stylesheet.
};

/**
 * Data for a \ref xml_style element.
 *
 * See https://www.w3.org/TR/SVG2/styling.html#StyleElement
 */
struct StylesheetComponent {
  css::Stylesheet stylesheet;  ///< The parsed stylesheet from the \ref xml_style element.
  RcString text;               ///< The raw CSS text of the \ref xml_style element. The
                               ///< \ref stylesheet is parsed from it, except with \ref ownRules.
  RcString type;               ///< The type attribute of the \ref xml_style element.
  RcString media;              ///< The media attribute, changed through \ref setMedia.

  /// Where the parser found \ref text in the document source. Edits do not change it, so use
  /// \ref FindStylesheetPositions to find the text in the source of a document that can change.
  StylesheetSourceMap sourceMap;

  /// True if this is a user agent stylesheet, which is defined by the SVG specification and applied
  /// by default by the document. If set, this component is attached to an \ref xml_svg element
  /// instead. The stylesheet within is applied at lower priority, and should be considered a
  /// constant for Donner (it can be overridden, but the base style cannot be changed by the user).
  bool isUserAgentStylesheet = false;

  /// True if this stylesheet was linked from a document-level `<?xml-stylesheet?>` processing
  /// instruction or an XHTML-namespace `<link rel="stylesheet">` element rather than an SVG
  /// `<style>` element.
  bool isDocumentLinkedStylesheet = false;

  /// True if the document's user turned this stylesheet off with \ref SVGStyleElement::setDisabled.
  /// Belongs to the current \ref text: a stylesheet with other text starts enabled.
  bool disabled = false;

  /**
   * Stylesheets loaded through `@import`, flattened in cascade order: each imported sheet follows
   * the sheets it imports, and all of them precede \ref stylesheet's own rules. Populated by
   * \ref ResourceManagerContext::loadStylesheetImports when the document is prepared for
   * rendering, and cleared whenever \ref stylesheet is reparsed. Imported rules have no document
   * source provenance, so source-mapped editor queries consider only \ref stylesheet.
   */
  std::vector<css::Stylesheet> importedStylesheets;

  /// Positions of successful loads in their original import streams.
  std::vector<StylesheetImportOrigin> importOrigins;

  /// The rules that \ref withRules set, which are used instead of \ref text, or nullopt.
  const std::optional<RcString>& ownRules() const UTILS_LIFETIME_BOUND { return ownRules_; }

  /// Identity of the contents: changes when \ref stylesheet is set, but not when an import is
  /// loaded. 0 if there are no contents.
  std::uint64_t contentId() const { return contentId_; }

  /**
   * Returns this stylesheet with other rules than those in \ref text, which stays the same. The
   * next parse of the text ends this.
   *
   * @param rules CSS text of the rules.
   */
  StylesheetComponent withRules(const RcStringOrRef& rules) const;

  /// Whether a limit dropped rules of this stylesheet or of its imports, or a whole import. Those
  /// of \ref text stay lost with other rules from \ref withRules, whose author may not know them.
  bool lacksRules() const {
    return textLacksRules_ || importsLackRules_ || stylesheet.securityStats().rejected;
  }

  /// Candidate-rule index of \ref stylesheet, rebuilt whenever it or its imports change.
  RuleIndex ruleIndex;

  /// Identity of this revision of the document and imported rules.
  std::uint64_t contentRevision() const { return contentRevision_; }

  /// Candidate-rule index of each sheet in \ref importedStylesheets, in the same order.
  std::vector<RuleIndex> importedRuleIndexes;

  /// Which elements a change to each id, class and attribute name named by \ref stylesheet or
  /// \ref importedStylesheets can restyle, rebuilt whenever they change.
  SelectorDependencySummary dependencySummary;

  /// Bytes retained by \ref ruleIndex, \ref importedRuleIndexes and \ref dependencySummary,
  /// charged with the stylesheet.
  std::size_t selectorCacheBytes() const;

  /// Font faces of \ref importedStylesheets followed by \ref stylesheet, populated only when
  /// imports contributed any; see \ref cascadeFontFaces().
  std::vector<css::FontFace> combinedFontFaces;

  /// Resource-manager generation for which \ref importedStylesheets was resolved, or nullopt when
  /// the imports of the current \ref stylesheet have not been resolved yet.
  std::optional<std::uint64_t> importGeneration;

  /// Font faces contributed by this active CSS sheet, including imported ones.
  std::span<const css::FontFace> cascadeFontFaces() const UTILS_LIFETIME_BOUND {
    if (!isActive()) {
      return {};
    }
    return combinedFontFaces.empty() ? stylesheet.fontFaces()
                                     : std::span<const css::FontFace>(combinedFontFaces);
  }

  /**
   * Install the resolved imports of \ref stylesheet, updating the selector-dependency caches so
   * that imported selectors also invalidate styles.
   *
   * @param imported Imported stylesheets in cascade order.
   * @param generation Resource-manager generation the imports were resolved for.
   * @param origins Original positions of the successful imports, parallel to \p imported.
   * @param lackRules Whether a limit left out an import or a part of one, see \ref lacksRules.
   */
  void setImportedStylesheets(std::vector<css::Stylesheet>&& imported, std::uint64_t generation,
                              std::vector<StylesheetImportOrigin> origins = {},
                              bool lackRules = false);

  /**
   * Returns true if the \ref xml_style element has either no `type` attribute, or if it has been
   * manually set to "text/css".
   */
  bool isCssType() const { return type.empty() || type.equalsIgnoreCase("text/css"); }

  /**
   * Returns true if this stylesheet takes part in the cascade: its rules, font faces, imports and
   * selector dependencies apply. It does not if it is \ref disabled or if its \ref media
   * attribute does not match. Use \ref isCssType instead to ask whether \ref text is CSS, for
   * example before parsing it or mapping its rules to the document source.
   */
  bool isActive() const { return isCssType() && !disabled && mediaMatches_; }

  /// Environment that the stylesheet's media conditions were last evaluated against.
  const css::MediaEnvironment& mediaEnvironment() const UTILS_LIFETIME_BOUND {
    return mediaEnvironment_;
  }

  /**
   * Set the media attribute of the \ref xml_style element.
   *
   * @param value Media query list.
   * @return True if the rules that apply may have changed.
   */
  bool setMedia(const RcString& value);

  /**
   * Reevaluate the media conditions of the stylesheet and its imports, without parsing it again. If
   * other `@import` rules apply than before, its imports are resolved again before the next render.
   *
   * @param environment Environment to evaluate against.
   * @return True if the rules that apply may have changed.
   */
  bool applyMediaEnvironment(const css::MediaEnvironment& environment);

  /// Returns a stylesheet with the attributes and environment of this one but no contents, into
  /// which replacement contents can be parsed.
  StylesheetComponent withoutContents() const;

  /**
   * Returns true if this stylesheet contains an attribute selector that could match an attribute
   * with the given local name, meaning writing that attribute can change which elements the
   * stylesheet matches.
   *
   * Deliberately per-name rather than a single "uses any attribute selector" flag: the user agent
   * stylesheet always contains one (`*[xml|space=preserve]`), so a single flag would be set for
   * every document.
   *
   * @param localName Attribute local name, compared case-insensitively to over-approximate.
   */
  bool usesAttributeInSelector(std::string_view localName) const {
    if (!isActive()) {
      return false;
    }
    return dependencySummary.usesAttribute(localName);
  }

  /**
   * Parse the contents of the \ref xml_style element.
   *
   * @param str The contents of the \ref xml_style element.
   */
  void parseStylesheet(const RcStringOrRef& str);

  /**
   * Parse the contents of the \ref xml_style element with source provenance.
   *
   * @param str The contents of the \ref xml_style element.
   * @param sourceMap Source map for local CSS offsets in \p str.
   */
  void parseStylesheet(const RcStringOrRef& str, StylesheetSourceMap sourceMap);
  /**
   * Parse stylesheet contents while collecting CSS-local diagnostics.
   *
   * @param str Stylesheet contents.
   * @param sourceMap Source provenance for the retained stylesheet.
   * @param warnings Bounded sink receiving recoverable CSS diagnostics.
   */
  void parseStylesheet(const RcStringOrRef& str, StylesheetSourceMap sourceMap,
                       ParseWarningSink& warnings);

  /**
   * Install a prepared rule-window splice from the previous projection, when supported.
   * @param previous Previous projection.
   * @param updatedText New CSS text.
   * @param offset Local CSS byte offset of the edit.
   * @param removedLength Old byte count.
   * @param insertedLength New byte count.
   * @param changed Optional verified rule ranges, set only when the splice succeeds.
   * @return True when the splice was installed, false when a full parse is needed.
   */
  bool applyTextEdit(const StylesheetComponent& previous, std::string_view updatedText,
                     std::size_t offset, std::size_t removedLength, std::size_t insertedLength,
                     css::EditedRuleWindow* changed = nullptr);

private:
  void installParsedStylesheet(const RcStringOrRef& str, StylesheetSourceMap newSourceMap,
                               css::Stylesheet parsed);

  /// Recompute the dependency summary and the rule indexes from \ref stylesheet and
  /// \ref importedStylesheets.
  void rebuildSelectorCaches();

  /// Update \ref combinedFontFaces from \ref importedStylesheets and \ref stylesheet.
  void combineFontFaces();

  /// Discard the resolved imports, so that they are resolved again before the next render.
  void resetImports();

  css::MediaEnvironment mediaEnvironment_;
  bool mediaMatches_ = true;  ///< Whether \ref media matches \ref mediaEnvironment_.

  std::uint64_t contentRevision_ = 0;
  std::uint64_t contentId_ = 0;       ///< See \ref contentId.
  std::optional<RcString> ownRules_;  ///< See \ref ownRules.
  bool textLacksRules_ = false;       ///< Whether a limit dropped rules of \ref text.
  bool importsLackRules_ = false;     ///< Whether a limit left out a part of the current imports.
};

/**
 * Find the text of a `<style>` element in the document source.
 *
 * @param node The `<style>` element.
 * @return The places of its direct text and CDATA children. Text that the source writes in another
 *   way, such as with an entity reference, has no place.
 */
StylesheetSourceMap ReadStylesheetPositions(const xml::XMLNode& node);

/**
 * Find the text of \p stylesheet in the document source.
 *
 * If the source can change, the nodes of the text know where they are in it now. Nothing is stored
 * in the stylesheet, so no edit has to update it. Otherwise this is where the parser found the
 * text.
 *
 * @param registry Registry of the document.
 * @param entity Entity of \p stylesheet.
 * @param stylesheet Stylesheet of a `<style>` element.
 * @return The places of the text, or an empty map if it is not in the document source.
 */
StylesheetSourceMap FindStylesheetPositions(Registry& registry, Entity entity,
                                            const StylesheetComponent& stylesheet);

}  // namespace donner::svg::components
