#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Utils.h"
#include "donner/editor/ai_import/AiImportLimits.h"

namespace donner::editor::ai_import {

struct StreamFilterSpec;

/// PDF `null` literal.
struct PdfNull {};

/// PDF name object (without leading `/`, with `#XX` escapes decoded).
struct PdfName {
  std::string value;  //!< Decoded name bytes.
};

/// PDF literal or hexadecimal string object.
struct PdfString {
  std::string value;  //!< Decoded raw string bytes.
};

/// PDF indirect object reference (`objNum gen R`).
struct PdfRef {
  std::uint32_t objNum = 0u;  //!< Object number.
  std::uint16_t gen = 0u;     //!< Generation number.

  /// Equality comparison.
  bool operator==(const PdfRef& other) const = default;
};

struct PdfValue;

/// PDF array object.
struct PdfArray {
  std::vector<PdfValue> items;  //!< Ordered elements.
};

/// PDF dictionary object preserving insertion order.
struct PdfDict {
  std::vector<std::pair<std::string, PdfValue>> entries;  //!< Key/value pairs.

  /// Return the value associated with @p key (last entry wins), or nullptr if absent.
  /// @param key Dictionary key without leading `/`.
  [[nodiscard]] const PdfValue* find(std::string_view key) const UTILS_LIFETIME_BOUND;
};

/// Tagged value type for parsed PDF objects (uses `std::variant`, never `std::any`).
struct PdfValue {
  using Storage = std::variant<PdfNull, bool, std::int64_t, double, PdfName, PdfString, PdfRef,
                               PdfArray, PdfDict>;
  Storage data = PdfNull{};  //!< Underlying PDF value.

  /// True when this value holds `PdfNull`.
  [[nodiscard]] bool isNull() const { return std::holds_alternative<PdfNull>(data); }
  /// Returns boolean value if present.
  [[nodiscard]] std::optional<bool> asBool() const;
  /// Returns exact integer value if present.
  [[nodiscard]] std::optional<std::int64_t> asInt() const;
  /// Returns numeric value (integer or real) as `double` if present.
  [[nodiscard]] std::optional<double> asDouble() const;
  /// Returns name text if present.
  [[nodiscard]] const std::string* asName() const UTILS_LIFETIME_BOUND;
  /// Returns string bytes if present.
  [[nodiscard]] const std::string* asString() const UTILS_LIFETIME_BOUND;
  /// Returns indirect reference if present.
  [[nodiscard]] const PdfRef* asRef() const UTILS_LIFETIME_BOUND;
  /// Returns array if present.
  [[nodiscard]] const PdfArray* asArray() const UTILS_LIFETIME_BOUND;
  /// Returns dictionary if present.
  [[nodiscard]] const PdfDict* asDict() const UTILS_LIFETIME_BOUND;
};

/// PDF stream object: dictionary plus raw encoded payload range or owned buffer.
struct PdfStream {
  PdfDict dict;                    //!< Stream dictionary.
  std::size_t dataOffset = 0u;     //!< Byte offset in source buffer when `ownedData` is empty.
  std::size_t dataLength = 0u;     //!< Raw byte length in source buffer.
  std::vector<uint8_t> ownedData;  //!< Non-empty for synthetic/detached streams.
  bool useOwnedData = false;       //!< True when payload lives in `ownedData`.
};

/// Parsed indirect PDF object with optional stream payload.
struct PdfObject {
  PdfValue value;                   //!< Object body (dictionary for streams).
  std::optional<PdfStream> stream;  //!< Stream payload, if any.
};

/// Normalized PDF rectangle `[llx, lly, urx, ury]`.
struct PdfRect {
  double llx = 0.0;  //!< Lower-left X.
  double lly = 0.0;  //!< Lower-left Y.
  double urx = 0.0;  //!< Upper-right X.
  double ury = 0.0;  //!< Upper-right Y.

  /// Width in PDF user units.
  [[nodiscard]] double width() const { return urx - llx; }
  /// Height in PDF user units.
  [[nodiscard]] double height() const { return ury - lly; }
};

/// Resolved page metadata for one artboard/page of a PDF-compatible `.ai` file.
struct PdfPageInfo {
  PdfDict pageDict;             //!< Page dictionary.
  PdfDict resources;            //!< Merged inherited + local `/Resources` dictionary.
  PdfRect mediaBox;             //!< Resolved `/MediaBox` (or Letter fallback).
  PdfRect cropBox;              //!< Resolved `/CropBox` intersected with `/MediaBox`.
  int rotateDegrees = 0;        //!< Normalized rotation (0, 90, 180, or 270).
  bool usedDefaultBox = false;  //!< True if neither `/MediaBox` nor `/CropBox` existed.
};

/// Token produced by the bounded PDF lexer (reused for content streams).
struct PdfToken {
  /// Lexer token classification.
  enum class Kind : std::uint8_t {
    Eof,
    NumberInt,
    NumberReal,
    Name,
    String,
    ArrayStart,
    ArrayEnd,
    DictStart,
    DictEnd,
    Keyword,
  };
  Kind kind = Kind::Eof;    //!< Token classification.
  std::int64_t intVal = 0;  //!< Value when `kind == NumberInt`.
  double realVal = 0.0;     //!< Value when `kind == NumberReal`.
  std::string text;         //!< Decoded name, string bytes, or keyword text.
  std::size_t offset = 0u;  //!< Start offset in source slice.
};

/// Stream output operator for \ref PdfToken::Kind.
inline std::ostream& operator<<(std::ostream& os, PdfToken::Kind kind) {
  switch (kind) {
    case PdfToken::Kind::Eof: return os << "Eof";
    case PdfToken::Kind::NumberInt: return os << "NumberInt";
    case PdfToken::Kind::NumberReal: return os << "NumberReal";
    case PdfToken::Kind::Name: return os << "Name";
    case PdfToken::Kind::String: return os << "String";
    case PdfToken::Kind::ArrayStart: return os << "ArrayStart";
    case PdfToken::Kind::ArrayEnd: return os << "ArrayEnd";
    case PdfToken::Kind::DictStart: return os << "DictStart";
    case PdfToken::Kind::DictEnd: return os << "DictEnd";
    case PdfToken::Kind::Keyword: return os << "Keyword";
  }
  return os << "Unknown";
}

/// Read the next PDF token starting at `*pos`, enforcing @p limits.
/// @param bytes Source byte slice.
/// @param pos Current read cursor; updated past the consumed token.
/// @param limits Untrusted-input resource limits.
[[nodiscard]] Expected<PdfToken, AiImportError> ReadNextPdfToken(std::span<const uint8_t> bytes,
                                                                 std::size_t* pos,
                                                                 const AiImportLimits& limits);

/// Parse one PDF value (scalar, name, string, indirect ref, array, or dict) from @p bytes.
/// @param bytes Source byte slice.
/// @param pos Current read cursor; updated past the parsed value.
/// @param limits Untrusted-input resource limits.
/// @param depth Current recursion depth.
[[nodiscard]] Expected<PdfValue, AiImportError> ParsePdfValueAt(std::span<const uint8_t> bytes,
                                                                std::size_t* pos,
                                                                const AiImportLimits& limits,
                                                                std::size_t depth = 0u);

/// Bounded, read-only PDF container supporting classic xref tables, xref streams,
/// hybrid `/XRefStm` trailers, and `/ObjStm` object streams.
class PdfDocument {
public:
  /// Parse and validate a PDF-compatible `.ai` byte buffer.
  /// @param bytes Full input file contents (must outlive the returned `PdfDocument`).
  /// @param limits Untrusted-input resource limits.
  [[nodiscard]] static Expected<PdfDocument, AiImportError> Parse(
      std::span<const uint8_t> bytes, const AiImportLimits& limits = {});

  /// Return the trailer `/Root` dictionary reference or direct value.
  [[nodiscard]] const PdfValue& rootValue() const UTILS_LIFETIME_BOUND { return rootValue_; }

  /// Active resource limits.
  [[nodiscard]] const AiImportLimits& limits() const UTILS_LIFETIME_BOUND { return limits_; }

  /// Resolve an indirect object number, returning nullptr if missing or invalid.
  /// @param objNum PDF object number to look up.
  [[nodiscard]] Expected<const PdfObject*, AiImportError> getObject(std::uint32_t objNum) const;

  /// Follow indirect references up to `limits.maxIndirectRefDepth`.
  /// @param value Direct value or indirect reference.
  /// @param depth Current indirect-resolution depth.
  [[nodiscard]] Expected<PdfValue, AiImportError> resolve(const PdfValue& value,
                                                          std::size_t depth = 0u) const;

  /// Resolve a value directly to a dictionary (handling indirect references and stream dicts).
  /// @param value Direct dictionary or indirect reference.
  [[nodiscard]] Expected<const PdfDict*, AiImportError> resolveDict(const PdfValue& value) const;

  /// Resolve a value directly to a `PdfStream` through indirect references.
  /// @param value Indirect reference to a stream object.
  [[nodiscard]] Expected<const PdfStream*, AiImportError> resolveStream(
      const PdfValue& value) const;

  /// Decompress and return a stream's decoded payload under the document's shared byte budget.
  /// @param stream Stream object whose bytes should be decoded.
  [[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> decodeStream(
      const PdfStream& stream) const;

  /// Decode a raster image stream, preserving a terminal `/DCTDecode` JPEG payload intact.
  /// @param stream Image XObject stream.
  /// @param isJpegOut Set true when the returned bytes are raw JPEG data.
  [[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> decodeStreamForImage(
      const PdfStream& stream, bool* isJpegOut) const;

  /// Resolve and return the document `/Root` catalog dictionary, if valid.
  [[nodiscard]] Expected<const PdfDict*, AiImportError> catalogDict() const;

  /// Return the resolved page metadata for @p pageIndex.
  /// @param pageIndex Zero-based page index.
  [[nodiscard]] Expected<PdfPageInfo, AiImportError> getPage(std::size_t pageIndex) const;

  /// Return the total number of decoded bytes consumed so far.
  [[nodiscard]] std::size_t totalDecodedBytes() const { return totalDecodedBytes_; }

private:
  struct XrefEntry {
    enum class Type : std::uint8_t { Free, Uncompressed, Compressed };
    Type type = Type::Free;
    std::uint64_t field1 = 0u;
    std::uint32_t field2 = 0u;
  };

  PdfDocument(std::span<const uint8_t> bytes, AiImportLimits limits);

  Expected<void, AiImportError> loadXrefChain(std::size_t startOffset);
  Expected<std::span<const uint8_t>, AiImportError> extractStreamRawAndFilters(
      const PdfStream& stream, std::vector<StreamFilterSpec>* filtersOut) const;
  Expected<void, AiImportError> parseClassicXref(
      std::size_t offset, std::optional<std::size_t>* prevOffset,
      std::optional<std::size_t>* hybridXrefStmOffset,
      std::unordered_set<std::uint32_t>* classicFreePlaceholders);
  Expected<void, AiImportError> parseClassicSubsection(
      std::size_t* pos, std::uint64_t firstObj, std::uint64_t count,
      std::unordered_set<std::uint32_t>* classicFreePlaceholders);
  Expected<void, AiImportError> parseXrefStream(
      std::size_t offset, std::optional<std::size_t>* prevOffset,
      const std::unordered_set<std::uint32_t>* hybridReplaceableFree);
  Expected<void, AiImportError> applyXrefStreamEntry(
      std::uint32_t objNum, std::span<const uint8_t> entryData, const std::size_t w[3],
      std::size_t offset, const std::unordered_set<std::uint32_t>* hybridReplaceableFree);
  Expected<void, AiImportError> applyXrefStreamRanges(
      std::span<const uint8_t> decoded,
      const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges, const std::size_t w[3],
      std::size_t entrySize, std::size_t offset,
      const std::unordered_set<std::uint32_t>* hybridReplaceableFree);
  Expected<void, AiImportError> parseXrefStreamRange(
      std::span<const uint8_t> decoded, const std::size_t w[3], std::size_t entrySize,
      std::uint64_t firstObj, std::uint64_t count, std::size_t offset,
      const std::unordered_set<std::uint32_t>* hybridReplaceableFree);
  Expected<void, AiImportError> parseTrailerDict(const PdfDict& trailer,
                                                 std::optional<std::size_t>* prevOffset,
                                                 std::optional<std::size_t>* hybridXrefStmOffset);
  Expected<const PdfObject*, AiImportError> getObjectForRef(const PdfRef& ref) const;
  Expected<const PdfObject*, AiImportError> parseIndirectObjectAt(
      std::size_t offset, std::uint32_t expectedObjNum) const;
  Expected<void, AiImportError> parseObjectStreamPayload(std::size_t* pos, std::uint32_t objNum,
                                                         PdfObject* object) const;
  Expected<void, AiImportError> loadObjectStream(std::uint32_t objStmNum) const;
  Expected<std::vector<uint8_t>, AiImportError> decodeObjStmBytes(std::uint32_t objStmNum,
                                                                  std::size_t* countOut,
                                                                  std::size_t* firstOut) const;
  Expected<void, AiImportError> cacheObjStmMembers(
      std::uint32_t objStmNum, std::span<const uint8_t> decoded,
      const std::vector<std::pair<std::uint32_t, std::size_t>>& entries) const;
  Expected<std::optional<PdfPageInfo>, AiImportError> findPageInKids(
      const PdfDict& dict, const PdfDict& resources, const std::optional<PdfRect>& mediaBox,
      const std::optional<PdfRect>& cropBox, int rotate, std::size_t targetIndex,
      std::size_t* seenCount, std::size_t* visitedNodes,
      std::unordered_set<std::uint32_t>* activeNodes, std::size_t depth) const;
  Expected<std::uint32_t, AiImportError> checkPageRecursion(
      const PdfValue& nodeRef, std::size_t* visitedNodes,
      std::unordered_set<std::uint32_t>* activeNodes, std::size_t depth) const;
  Expected<std::optional<PdfPageInfo>, AiImportError> findPageRecursive(
      const PdfValue& nodeRef, const PdfDict& inheritedResources,
      const std::optional<PdfRect>& inheritedMediaBox,
      const std::optional<PdfRect>& inheritedCropBox, int inheritedRotate, std::size_t targetIndex,
      std::size_t* seenCount, std::size_t* visitedNodes,
      std::unordered_set<std::uint32_t>* activeNodes, std::size_t depth) const;

  std::span<const uint8_t> bytes_;
  AiImportLimits limits_;
  PdfValue rootValue_;
  std::unordered_map<std::uint32_t, XrefEntry> xref_;
  mutable std::unordered_map<std::uint32_t, PdfObject> objectCache_;
  mutable std::unordered_set<std::uint32_t> activeObjectLoads_;
  mutable std::size_t objectLoadDepth_ = 0u;
  mutable std::unordered_set<std::uint32_t> activeObjStreams_;
  mutable std::unordered_set<std::uint32_t> loadedObjStreams_;
  mutable std::size_t loadedObjStreamObjects_ = 0u;
  mutable std::size_t totalDecodedBytes_ = 0u;
};

}  // namespace donner::editor::ai_import
