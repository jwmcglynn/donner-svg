#pragma once
/// @file

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::svg::components {

class StyleResourceBudget;
class CustomPropertyMap;

/** Shared retained-byte account for immutable computed-style records in one document. */
class RetainedStyleBytes {
public:
  /**
   * Create an account with a document-local limit and optional document-family envelope.
   * @param limit Maximum retained computed-style bytes in this document.
   * @param family Optional shared envelope for this document family.
   */
  explicit RetainedStyleBytes(std::size_t limit,
                              std::shared_ptr<DocumentResourceFamilyBudget> family = nullptr)
      : limit_(limit), family_(std::move(family)) {}

  /** Return whether a reservation fits without changing counters or refusal state. */
  [[nodiscard]] bool canReserve(std::size_t bytes) const {
    const std::size_t current = retainedBytes_.load(std::memory_order_relaxed);
    return current <= limit_ && bytes <= limit_ - current &&
           (!family_ ||
            family_->canReserve(DocumentResourceFamilyBudget::Kind::ComputedStyle, bytes));
  }

  /** Reserve bytes for one newly created record. */
  [[nodiscard]] bool reserve(std::size_t bytes) {
    std::size_t current = retainedBytes_.load(std::memory_order_relaxed);
    do {
      if (current > limit_ || bytes > limit_ - current) {
        return false;
      }
    } while (
        !retainedBytes_.compare_exchange_weak(current, current + bytes, std::memory_order_relaxed));
    if (family_ && !family_->reserve(DocumentResourceFamilyBudget::Kind::ComputedStyle, bytes)) {
      retainedBytes_.fetch_sub(bytes, std::memory_order_relaxed);
      return false;
    }
    return true;
  }

  /** Release bytes when the last reference to a charged record is destroyed. */
  void release(std::size_t bytes) {
    if (family_) {
      family_->release(DocumentResourceFamilyBudget::Kind::ComputedStyle, bytes);
    }
    std::size_t current = retainedBytes_.load(std::memory_order_relaxed);
    do {
      UTILS_RELEASE_ASSERT_MSG(current >= bytes, "Retained style byte underflow");
    } while (
        !retainedBytes_.compare_exchange_weak(current, current - bytes, std::memory_order_relaxed));
  }

  /// Non-latching admission for one worker's maximum temporary memory footprint.
  [[nodiscard]] bool tryReservePreparation(std::size_t bytes) {
    constexpr auto limit = DocumentResourceFamilyBudget::kMaximumStylePreparationBytes;
    auto current = preparationBytes_.load(std::memory_order_relaxed);
    do {
      if (bytes > limit - current) {
        return false;
      }
    } while (!preparationBytes_.compare_exchange_weak(current, current + bytes,
                                                      std::memory_order_relaxed));
    if (family_ && !family_->tryReserveStylePreparation(bytes)) {
      preparationBytes_.fetch_sub(bytes, std::memory_order_relaxed);
      return false;
    }
    return true;
  }

  /// Release a worker's temporary memory reservation independently of logical record charges.
  void releasePreparation(std::size_t bytes) {
    auto current = preparationBytes_.load(std::memory_order_relaxed);
    do {
      UTILS_RELEASE_ASSERT(bytes <= current);
    } while (!preparationBytes_.compare_exchange_weak(current, current - bytes,
                                                      std::memory_order_relaxed));
    if (family_) {
      family_->releaseStylePreparation(bytes);
    }
  }

  /// Current retained bytes.
  [[nodiscard]] std::size_t retainedBytes() const {
    return retainedBytes_.load(std::memory_order_relaxed);
  }

private:
  std::atomic<std::size_t> retainedBytes_ = 0;
  std::atomic<std::size_t> preparationBytes_ = 0;
  std::size_t limit_;
  std::shared_ptr<DocumentResourceFamilyBudget> family_;
};

/// Final resource opacities for this style instance, including explicit parent inheritance.
struct ComputedResourceOpacities {
  double stopOpacity = 1;             ///< Final gradient stop opacity.
  double floodOpacity = 1;            ///< Final filter flood opacity.
  css::Specificity stopSpecificity;   ///< Winning stop-opacity cascade priority.
  css::Specificity floodSpecificity;  ///< Winning flood-opacity cascade priority.

  /// Equality operator.
  bool operator==(const ComputedResourceOpacities&) const = default;
};

/// Pre-resolution local stroke and spacing lengths preserved so an animated declaring element
/// still samples its own font-relative base while descendants inherit resolved pixel lengths.
struct UnresolvedStrokeAndSpacing {
  std::optional<Lengthd> strokeWidth;              ///< Local font-relative `stroke-width`.
  std::optional<Lengthd> strokeDashoffset;         ///< Local font-relative `stroke-dashoffset`.
  std::optional<StrokeDasharray> strokeDasharray;  ///< Local `stroke-dasharray` with font units.
  std::optional<Lengthd> letterSpacing;            ///< Local font-relative `letter-spacing`.
  std::optional<Lengthd> wordSpacing;              ///< Local font-relative `word-spacing`.

  /// Exact retained byte charge for this struct, its dasharray vector, and any math trees.
  [[nodiscard]] std::size_t retainedBytes() const {
    const auto add = [](std::size_t& total, std::size_t bytes) {
      total = bytes > std::numeric_limits<std::size_t>::max() - total
                  ? std::numeric_limits<std::size_t>::max()
                  : total + bytes;
    };
    const auto addLength = [&](std::size_t& total, const std::optional<Lengthd>& length) {
      if (length && length->mathExpr) {
        add(total, length->mathExpr->allocatedBytes());
      }
    };
    std::size_t total = sizeof(UnresolvedStrokeAndSpacing);
    addLength(total, strokeWidth);
    addLength(total, strokeDashoffset);
    addLength(total, letterSpacing);
    addLength(total, wordSpacing);
    if (strokeDasharray) {
      const std::size_t cap = strokeDasharray->capacity();
      add(total, cap > std::numeric_limits<std::size_t>::max() / sizeof(Lengthd)
                     ? std::numeric_limits<std::size_t>::max()
                     : cap * sizeof(Lengthd));
      for (const Lengthd& dash : *strokeDasharray) {
        if (dash.mathExpr) {
          add(total, dash.mathExpr->allocatedBytes());
        }
      }
    }
    return total;
  }
};

/**
 * An element's computed style: the result of the `style=""` attribute, presentation attributes,
 * the CSS stylesheets and inheritance from the parent. A record is built once and never changes
 * after it is stored, so a \ref ComputedStyleComponent and any snapshot that holds it can share it.
 */
struct ComputedStyle {
  /// An empty style, for an element without local declarations.
  ComputedStyle() = default;

  /**
   * A style that starts from an element's local declarations.
   * @param local Presentation attributes and `style=""` declarations of the element.
   */
  explicit ComputedStyle(const PropertyRegistry& local) : properties(local) {}

  ~ComputedStyle() {
    if (retainedStyleBytes_ && chargedBytes_ != 0) {
      retainedStyleBytes_->release(chargedBytes_);
    }
  }

  /** Copy style values without copying the source record's lifetime charge. */
  ComputedStyle(const ComputedStyle& other)
      : properties(other.properties),
        resourceOpacities(other.resourceOpacities),
        customProperties(other.customProperties),
        unresolvedAnimationBases(other.unresolvedAnimationBases),
        isRefused(other.isRefused),
        hasOnlyInitialValues(other.hasOnlyInitialValues) {}
  ComputedStyle& operator=(const ComputedStyle&) = delete;
  ComputedStyle(ComputedStyle&&) = delete;
  ComputedStyle& operator=(ComputedStyle&&) = delete;

  /// The computed style properties.
  PropertyRegistry properties;
  /// Document-local origin for a canonical record, or its dense index while speculative.
  /// Worker caches ignore this field when choosing a bucket.
  std::uint32_t cachePlacement = 0;
  /// Absent for manually constructed styles; the cascade always populates it.
  std::optional<ComputedResourceOpacities> resourceOpacities;
  /// Null when no computed custom values are present. Shared maps own their own charges.
  std::shared_ptr<const CustomPropertyMap> customProperties;
  /// Null unless this record declared local font-relative stroke or spacing lengths.
  std::shared_ptr<const UnresolvedStrokeAndSpacing> unresolvedAnimationBases;
  /// Whether a limit was reached before this record was complete, so that it can lack values. The
  /// element is still drawn, without the mask, the clip path, the opacity, the filter or the
  /// `display: none` of the declarations that it lost. Two things take that into account and hide
  /// their elements: the masks around it, and a `<clipPath>` or `<mask>` that is placed by a box
  /// with this element in it.
  bool isRefused = false;
  /// Whether a limit refused the whole record. It then lost the mask, the clip path and the opacity
  /// of the element too, so do not draw the element or its content.
  bool hasOnlyInitialValues = false;

private:
  friend class StyleResourceBudget;

  /** Attach this record's only lifetime charge to its document account. */
  [[nodiscard]] bool retainBytes(const std::shared_ptr<RetainedStyleBytes>& account,
                                 std::size_t bytes) {
    if (retainedStyleBytes_) {
      return false;
    }
    if (bytes != 0 && !account->reserve(bytes)) {
      return false;
    }
    retainedStyleBytes_ = account;
    chargedBytes_ = bytes;
    return true;
  }

  std::shared_ptr<RetainedStyleBytes> retainedStyleBytes_;
  std::size_t chargedBytes_ = 0;
};

/**
 * Holds an element's computed style, which is a combination of the `style=""` attribute, the CSS
 * stylesheet, and the CSS cascade where properties are inherited from the parent. The style is a
 * shared immutable \ref ComputedStyle record, read through const accessors.
 */
struct ComputedStyleComponent {
  /// Small pages keep the storage of a document with few elements, such as an icon or each
  /// externally referenced document, to one 64-entry page, while paged storage keeps every
  /// component at a stable address as the storage grows.
  static constexpr std::size_t page_size = 64;

  /// Computed properties, or null while the style is not computed.
  [[nodiscard]] const PropertyRegistry* properties() const {
    return style ? &style->properties : nullptr;
  }

  /// Whether the style is computed and lacks a value because of a limit.
  [[nodiscard]] bool isRefused() const { return style && style->isRefused; }

  /// Final resource opacities, or null while the style is not computed or for a manually
  /// constructed style without them.
  [[nodiscard]] const ComputedResourceOpacities* resourceOpacities() const {
    return style && style->resourceOpacities ? &*style->resourceOpacities : nullptr;
  }

  /// The computed style record, or null while the style is not computed. Records are shared and
  /// immutable: computing a style again stores a new record.
  std::shared_ptr<const ComputedStyle> style;
  bool externalFill = false;    ///< Ordinary fill inherited from the scoped external-use host.
  bool externalStroke = false;  ///< Ordinary stroke inherited from the scoped external-use host.
};

/// Whether `display: contents` takes the box of \p entity away. Its content is still shown, but its
/// transform, position, size and viewport have no effect. False while its style is not computed.
[[nodiscard]] inline bool HasDisplayContents(const Registry& registry, Entity entity) {
  const auto* style = registry.try_get<ComputedStyleComponent>(entity);
  return style && style->properties() &&
         style->properties()->display.get().value() == Display::Contents;
}

class DocumentLayerOrder;

/// Computed CSS property overrides for `::first-line` and `::first-letter` pseudo-elements
/// originating on a `<text>` element. Attached only when at least one matching rule applies.
struct ComputedTextPseudoStylesComponent {
  /// Allowed properties specified by matching `::first-line` rules.
  std::shared_ptr<const PropertyRegistry> firstLine;
  /// Allowed properties specified by matching `::first-letter` rules.
  std::shared_ptr<const PropertyRegistry> firstLetter;
  /// Unresolved allowed declarations for `::first-line`, used to re-resolve relative font and
  /// inherited values against `<use>` occurrence styles.
  std::shared_ptr<const PropertyRegistry> firstLineRaw;
  /// Unresolved allowed declarations for `::first-letter`, used to re-resolve relative font and
  /// inherited values against `<use>` occurrence styles.
  std::shared_ptr<const PropertyRegistry> firstLetterRaw;
  /// Shared retained-byte budget account for per-span merged pseudo-element snapshots.
  std::shared_ptr<RetainedStyleBytes> retainedStyleBytes;
  /// Frozen document `@layer` order captured when these pseudo-element styles were computed,
  /// reused by `<use>` occurrence replays without rebuilding the layer tree per span.
  std::shared_ptr<const DocumentLayerOrder> documentLayerOrder;
};

// A stored record may be shared by other entities and by render snapshots, so nothing reachable
// from a component may give mutable access to it.
static_assert(
    std::is_same_v<decltype(ComputedStyleComponent::style), std::shared_ptr<const ComputedStyle>>,
    "Computed style records are shared and must stay immutable");
static_assert(std::is_same_v<decltype(std::declval<ComputedStyleComponent&>().properties()),
                             const PropertyRegistry*>,
              "Computed properties are read through a const accessor");

}  // namespace donner::svg::components

DONNER_DECLARE_ECS_STORAGE_EXTERN(::donner::svg::components::ComputedStyleComponent)
