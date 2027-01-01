#pragma once
/// @file

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "donner/base/EcsRegistry_fwd.h"
#include "donner/base/StringUtils.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"

namespace donner::svg::components {

/** Bounds dynamic payload retained while parsing one untrusted SVG document. */
class ParsedPayloadResourceBudget {
public:
  /// Independently attributed parsed payload categories.
  enum class Category {
    Attribute,      ///< Parsed XML attribute representations.
    Stylesheet,     ///< Parsed stylesheet representations.
    ProjectedText,  ///< SVG text projected from the XML tree.
    StylePayload,   ///< Expanded complex style property representations.
  };

  /// Local ceiling for all retained parsed payloads.
  struct Limits {
    /// Maximum aggregate bytes retained across payload categories.
    std::size_t maximumRetainedBytes = 64 * 1024 * 1024;
  };

  /// Current category bytes and cumulative admission failures.
  struct SecurityStats {
    std::size_t retainedBytes = 0;         ///< Aggregate payload bytes currently reserved.
    std::size_t attributeBytes = 0;        ///< Bytes attributed to XML attributes.
    std::size_t stylesheetBytes = 0;       ///< Bytes attributed to stylesheets.
    std::size_t projectedTextBytes = 0;    ///< Bytes attributed to projected SVG text.
    std::size_t rejectedReservations = 0;  ///< Number of failed or unrepresentable requests.
    bool rejected = false;                 ///< Whether any request was rejected.
  };

  ParsedPayloadResourceBudget() = default;
  /// Current local retained-byte ceiling for recovery-policy checks.
  std::size_t maximumRetainedBytes() const { return limits_.maximumRetainedBytes; }

  /// Owning identity of the shared family envelope used by this local budget.
  std::shared_ptr<DocumentResourceFamilyBudget> familyBudget() const { return family_; }

  /// Create a payload budget with a local ceiling and optional shared family budget.
  /// @param limits Local retained-byte limit.
  /// @param family Shared document resource budget, or null for local accounting only.
  explicit ParsedPayloadResourceBudget(
      Limits limits, std::shared_ptr<DocumentResourceFamilyBudget> family = nullptr)
      : limits_(limits), family_(std::move(family)) {}
  ~ParsedPayloadResourceBudget() {
    if (family_) {
      family_->release(DocumentResourceFamilyBudget::Kind::ParsedPayload, stats_.retainedBytes);
    }
  }

  ParsedPayloadResourceBudget(const ParsedPayloadResourceBudget&) = delete;
  ParsedPayloadResourceBudget& operator=(const ParsedPayloadResourceBudget&) = delete;
  /// Transfer reservations without releasing the shared family's retained bytes.
  /// @param other Budget whose reservations are moved into this object.
  ParsedPayloadResourceBudget(ParsedPayloadResourceBudget&& other) noexcept
      : limits_(other.limits_),
        stats_(other.stats_),
        family_(std::move(other.family_)),
        reservations_(std::move(other.reservations_)),
        refusedContents_(std::move(other.refusedContents_)),
        contentsOverOtherLimit_(std::move(other.contentsOverOtherLimit_)) {
    other.stats_.retainedBytes = 0;
    other.stats_.attributeBytes = 0;
    other.stats_.stylesheetBytes = 0;
    other.stats_.projectedTextBytes = 0;
  }
  ParsedPayloadResourceBudget& operator=(ParsedPayloadResourceBudget&&) = delete;

  /// Return whether replacing one entity/category reservation would fit the local envelope.
  bool canReserve(Entity entity, std::size_t bytes, Category category) const {
    const std::size_t index = static_cast<std::size_t>(category);
    if (index >= reservations_.size()) {
      return false;
    }
    const std::size_t previous = reservedBytes(reservations_[index], entity);
    if (previous > stats_.retainedBytes) {
      return false;
    }
    const std::size_t retainedWithoutPrevious = stats_.retainedBytes - previous;
    if (retainedWithoutPrevious > limits_.maximumRetainedBytes ||
        bytes > limits_.maximumRetainedBytes - retainedWithoutPrevious) {
      return false;
    }
    if (bytes <= previous) {
      return true;
    }
    const std::size_t additional = bytes - previous;
    return family_ == nullptr ||
           family_->canReserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, additional);
  }

  /// Atomically replace one entity/category reservation. If there is no room, see
  /// \ref recordRefusal.
  bool reserve(Entity entity, std::size_t bytes, Category category) {
    changed_ = true;
    if (!canReserve(entity, bytes, category)) {
      recordRefusal(entity, category);
      return false;
    }

    const std::size_t index = static_cast<std::size_t>(category);
    auto& categoryReservations = reservations_[index];
    const std::size_t previous = reservedBytes(categoryReservations, entity);
    if (bytes > previous) {
      const std::size_t additional = bytes - previous;
      if (family_ &&
          !family_->reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, additional)) {
        recordRefusal(entity, category);
        return false;
      }
      stats_.retainedBytes += additional;
      categoryBytes(category) += additional;
    } else {
      const std::size_t released = previous - bytes;
      stats_.retainedBytes -= released;
      categoryBytes(category) -= released;
      if (family_) {
        family_->release(DocumentResourceFamilyBudget::Kind::ParsedPayload, released);
      }
    }

    if (bytes == 0) {
      categoryReservations.erase(entity);
    } else {
      categoryReservations.insert_or_assign(entity, bytes);
      if (isForContents(category)) {
        forgetRefusedContents(entity);
      }
    }
    return true;
  }

  /// Current reserved bytes for one entity in \p category, or 0 if unreserved.
  [[nodiscard]] std::size_t reservedBytes(Entity entity, Category category) const {
    const std::size_t index = static_cast<std::size_t>(category);
    if (index >= reservations_.size()) {
      return 0;
    }
    return reservedBytes(reservations_[index], entity);
  }

  /// Whether \p entity has reserved bytes in any category.
  [[nodiscard]] bool hasReservation(Entity entity) const {
    return std::ranges::any_of(reservations_, [entity](const Reservations& reservations) {
      return reservations.contains(entity);
    });
  }

  /// Whether bytes of an entity were reserved or released since \ref clearChanged. This includes a
  /// reservation of the bytes that the entity had before, as for an element that moves.
  [[nodiscard]] bool hasChanged() const { return changed_; }

  /// Let \ref hasChanged report later changes only.
  void clearChanged() { changed_ = false; }

  /// The elements whose text or style sheet found no room, or whose style sheet has too many parts,
  /// in the document or removed from it. An element stays here until it reserves bytes for contents
  /// or is destroyed.
  [[nodiscard]] const std::unordered_set<Entity>& refusedContents() const UTILS_LIFETIME_BOUND {
    return refusedContents_;
  }

  /// Remove \p entity from \ref refusedContents, before its contents are read again.
  void forgetRefusedContents(Entity entity) {
    refusedContents_.erase(entity);
    contentsOverOtherLimit_.erase(entity);
  }

  /// Whether \ref noteContentsOverOtherLimit was called for \p entity since its last refusal.
  [[nodiscard]] bool areContentsOverOtherLimit(Entity entity) const {
    return contentsOverOtherLimit_.contains(entity);
  }

  /// Record that the contents of \p entity, which is in \ref refusedContents, are also over a limit
  /// that does not depend on free bytes, such as the number of parts.
  void noteContentsOverOtherLimit(Entity entity) { contentsOverOtherLimit_.insert(entity); }

  /// Forget \ref noteContentsOverOtherLimit when the nodes in \p entity change.
  void forgetOtherLimit(Entity entity) { contentsOverOtherLimit_.erase(entity); }

  /// Add \p copy to \ref refusedContents if \p source is there.
  void copyRefusedContents(Entity source, Entity copy) {
    if (refusedContents_.contains(source)) {
      refusedContents_.insert(copy);
    }
  }

  /// Release every parsed-payload reservation owned by one entity.
  void release(Entity entity) {
    forgetRefusedContents(entity);
    for (std::size_t index = 0; index < reservations_.size(); ++index) {
      release(entity, static_cast<Category>(index));
    }
  }

  /// Add an unowned reservation for callers whose payload has no document entity.
  bool reserve(std::size_t bytes, Category category) {
    if (stats_.retainedBytes > limits_.maximumRetainedBytes ||
        bytes > limits_.maximumRetainedBytes - stats_.retainedBytes ||
        (family_ && !family_->reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, bytes))) {
      ++stats_.rejectedReservations;
      stats_.rejected = true;
      return false;
    }

    stats_.retainedBytes += bytes;
    switch (category) {
      case Category::Attribute:
      case Category::StylePayload: stats_.attributeBytes += bytes; break;
      case Category::Stylesheet: stats_.stylesheetBytes += bytes; break;
      case Category::ProjectedText: stats_.projectedTextBytes += bytes; break;
    }
    return true;
  }

  /// Record a rejected representation whose size cannot safely be expressed or retained.
  void recordRejection() {
    ++stats_.rejectedReservations;
    stats_.rejected = true;
  }

  /// Record that there is no room for the bytes of \p entity in \p category. If the category is for
  /// contents, this releases their bytes, and the caller must remove the contents that are in use.
  void recordRefusal(Entity entity, Category category) {
    recordRejection();
    if (isForContents(category)) {
      release(entity, category);
      refusedContents_.insert(entity);
      contentsOverOtherLimit_.erase(entity);
    }
  }

  /// Current category accounting and cumulative rejection state.
  const SecurityStats& securityStats() const { return stats_; }

  /// Reservation entries examined by reservation lookups so far, so a test can check that the
  /// lookup cost per element does not grow with the document.
  [[nodiscard]] std::uint64_t lookupProbesForTesting() const { return lookupProbes_; }

  /// Bytes attributed per source byte of object-expanding attributes.
  static constexpr std::size_t kAttributeBytesPerSourceByte = 64;
  /// Bytes attributed per byte of opaque `data:` URL attribute values.
  static constexpr std::size_t kAttributeBytesPerOpaqueDataByte = 4;
  /// Fixed overhead attributed per parsed attribute.
  static constexpr std::size_t kBytesPerAttribute = 128;

  /// Return whether \p value begins with a `data:` URI scheme after ASCII whitespace.
  /// @param value Attribute value text to inspect.
  static bool isDataUrlValue(std::string_view value) {
    constexpr std::string_view kDataPrefix = "data:";
    return StringUtils::StartsWith<StringComparison::IgnoreCase>(StringUtils::TrimWhitespace(value),
                                                                 kDataPrefix);
  }

  /// Estimate dynamic representation bytes retained by parsed SVG attributes.
  /// @param sourceBytes Bytes of attribute names and values that may expand into objects.
  /// @param opaqueDataBytes Bytes of opaque `data:` URL attribute values retained linearly.
  /// @param attributeCount Number of attributes on the element.
  static std::optional<std::size_t> estimateAttributeBytes(std::size_t sourceBytes,
                                                           std::size_t opaqueDataBytes,
                                                           std::size_t attributeCount) {
    constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
    if (sourceBytes > kMaximum / kAttributeBytesPerSourceByte ||
        opaqueDataBytes > kMaximum / kAttributeBytesPerOpaqueDataByte) {
      return std::nullopt;
    }
    const std::size_t expandingBytes = sourceBytes * kAttributeBytesPerSourceByte;
    const std::size_t opaqueBytes = opaqueDataBytes * kAttributeBytesPerOpaqueDataByte;
    if (opaqueBytes > kMaximum - expandingBytes) {
      return std::nullopt;
    }
    const std::size_t valueBytes = expandingBytes + opaqueBytes;
    if (attributeCount > (kMaximum - valueBytes) / kBytesPerAttribute) {
      return std::nullopt;
    }
    return valueBytes + attributeCount * kBytesPerAttribute;
  }

  /// Estimate dynamic representation bytes retained by parsed SVG attributes.
  /// @param sourceBytes Total bytes of attribute names and values.
  /// @param attributeCount Number of attributes on the element.
  static std::optional<std::size_t> estimateAttributeBytes(std::size_t sourceBytes,
                                                           std::size_t attributeCount) {
    return estimateAttributeBytes(sourceBytes, /*opaqueDataBytes=*/0, attributeCount);
  }

  /// Estimate dynamic bytes retained for projected text or stylesheet source content.
  static std::optional<std::size_t> estimateProjectedContentBytes(std::size_t contentBytes,
                                                                  std::size_t chunkCount) {
    constexpr std::size_t kEstimatedBytesPerChunk = 64;
    constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
    if (chunkCount > kMaximum / kEstimatedBytesPerChunk) {
      return std::nullopt;
    }
    const std::size_t chunkBytes = chunkCount * kEstimatedBytesPerChunk;
    if (contentBytes > kMaximum - chunkBytes) {
      return std::nullopt;
    }
    return contentBytes + chunkBytes;
  }

  /// Estimate total retained payload bytes for a parsed stylesheet and its selector caches.
  static std::optional<std::size_t> estimateStylesheetBytes(std::size_t projectedSourceBytes,
                                                            std::size_t componentValues,
                                                            std::size_t declarations,
                                                            std::size_t rules,
                                                            std::size_t selectorCacheBytes) {
    constexpr std::size_t kEstimatedBytesPerComponentValue = 64;
    constexpr std::size_t kEstimatedBytesPerDeclaration = 128;
    constexpr std::size_t kEstimatedBytesPerRule = 128;
    constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
    if (componentValues > kMaximum / kEstimatedBytesPerComponentValue ||
        declarations > kMaximum / kEstimatedBytesPerDeclaration ||
        rules > kMaximum / kEstimatedBytesPerRule) {
      return std::nullopt;
    }
    std::size_t total = projectedSourceBytes;
    const auto addChecked = [&](std::size_t value) {
      if (value > kMaximum - total) {
        return false;
      }
      total += value;
      return true;
    };
    if (!addChecked(componentValues * kEstimatedBytesPerComponentValue) ||
        !addChecked(declarations * kEstimatedBytesPerDeclaration) ||
        !addChecked(rules * kEstimatedBytesPerRule) || !addChecked(selectorCacheBytes)) {
      return std::nullopt;
    }
    return total;
  }

  /// Conservative pre-parse bound for raw CSS plus all parser-retained representations.
  static std::optional<std::size_t> estimateStylesheetPreflightBytes(
      std::size_t sourceBytes, std::size_t projectedSourceBytes) {
    // INVARIANT: Cap the allowance for the parsed representation, or opaque payload bytes multiply
    // it without bound. Every retained component value, declaration and rule needs at least one
    // source byte, but a single string token may contain most of a stylesheet, such as an embedded
    // font data URL. The CSS parser limits the number of those objects separately.
    constexpr std::size_t kMaximumRepresentationBytesPerSourceByte = 512;
    constexpr std::size_t kMaximumParsedRepresentationBytes = 8 * 1024 * 1024;
    constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
    const std::size_t representationBytes =
        sourceBytes > kMaximumParsedRepresentationBytes / kMaximumRepresentationBytesPerSourceByte
            ? kMaximumParsedRepresentationBytes
            : sourceBytes * kMaximumRepresentationBytesPerSourceByte;
    if (projectedSourceBytes > kMaximum - representationBytes) {
      return std::nullopt;
    }
    return projectedSourceBytes + representationBytes;
  }

private:
  /// One reservation per element with parsed attributes, so lookups must not scan the table.
  using Reservations = std::unordered_map<Entity, std::size_t>;

  /// Whether \p category is for texts or style sheets.
  static bool isForContents(Category category) {
    return category == Category::Stylesheet || category == Category::ProjectedText;
  }

  void release(Entity entity, Category category) {
    auto& categoryReservations = reservations_[static_cast<std::size_t>(category)];
    if (auto it = categoryReservations.find(entity); it != categoryReservations.end()) {
      const std::size_t bytes = it->second;
      stats_.retainedBytes -= bytes;
      categoryBytes(category) -= bytes;
      if (family_) {
        family_->release(DocumentResourceFamilyBudget::Kind::ParsedPayload, bytes);
      }
      categoryReservations.erase(it);
      changed_ = true;
    }
  }

  std::size_t reservedBytes(const Reservations& reservations, Entity entity) const {
    if (reservations.bucket_count() != 0) {
      lookupProbes_ += reservations.bucket_size(reservations.bucket(entity));
    }
    const auto it = reservations.find(entity);
    return it != reservations.end() ? it->second : 0;
  }

  std::size_t& categoryBytes(Category category) {
    switch (category) {
      case Category::Attribute:
      case Category::StylePayload: return stats_.attributeBytes;
      case Category::Stylesheet: return stats_.stylesheetBytes;
      case Category::ProjectedText: return stats_.projectedTextBytes;
    }
    return stats_.retainedBytes;
  }

  Limits limits_;
  SecurityStats stats_;
  std::shared_ptr<DocumentResourceFamilyBudget> family_;
  std::array<Reservations, 4> reservations_;
  mutable std::uint64_t lookupProbes_ = 0;
  /// See \ref refusedContents.
  // INVARIANT: An element in here has no text or style sheet in use and no bytes for them. So the
  // division of the budget removes nothing from it, and reads its nodes once there is room.
  std::unordered_set<Entity> refusedContents_;
  std::unordered_set<Entity> contentsOverOtherLimit_;  ///< See \ref noteContentsOverOtherLimit.
  bool changed_ = true;                                ///< See \ref hasChanged.
};

}  // namespace donner::svg::components
