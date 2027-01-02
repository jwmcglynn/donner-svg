#include "donner/svg/components/resources/SubDocumentCache.h"

#include <utility>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/resources/SubDocumentAdmission.h"

namespace donner::svg::components {

namespace {

/// Right to parse one document, which the limits of the families of a cache already count.
struct FamilyReservation {
  bool bound;                                       ///< Whether the cache belongs to families.
  std::shared_ptr<SubDocumentAdmission> admission;  ///< Families when the parse started.
  std::unique_ptr<SubDocumentAdmission::Reservation> reservation;  ///< Place of the document.

  /// Whether the families let the cache parse a document.
  bool allowed() const { return !bound || reservation != nullptr; }

  /// Admit \p document to the families that \p current stands for now.
  bool admit(bool isBound, const std::shared_ptr<SubDocumentAdmission>& current,
             const SVGDocumentHandle& document) const {
    if (bound != isBound) {
      return false;
    }
    if (!bound) {
      return true;
    }
    return admission && current && reservation && current->admit(document, reservation.get());
  }
};

bool HasDocument(const std::optional<SVGDocumentHandle>& document) {
  return document.has_value() && *document;
}

struct DocumentFootprint {
  size_t entities;
  size_t payloadBytes;
};

DocumentFootprint MeasureDocument(const SVGDocumentHandle& document) {
  const DocumentReadAccess access(*document);
  const auto* payload = document->registry().ctx().find<ParsedPayloadResourceBudget>();
  return {document->registry().storage<Entity>().size(),
          payload ? payload->securityStats().retainedBytes : 0};
}

}  // namespace

bool SubDocumentCache::acceptsCachedDocument(const SVGDocumentHandle& document) const {
  if (!familyBound_) {
    return true;
  }
  ++cachedDocumentAdmissions_;
  return admission_ && admission_->admit(document);
}

std::vector<uint64_t> SubDocumentCache::admissionFingerprint(
    const SVGDocumentHandle& document) const {
  return admission_ ? admission_->fingerprint(document) : std::vector<uint64_t>();
}

bool SubDocumentCache::bindFamily(Registry& registry) {
  familyBound_ = true;
  ++familyBinds_;
  admission_ = SubDocumentAdmission::Bind(registry, limits_);
  if (!admission_) {
    securityStats_.rejected = true;
  }
  return admission_ != nullptr;
}

bool SubDocumentCache::admissionAvailable() const {
  if (securityStats_.rejected || cache_.size() >= limits_.maximumDocuments ||
      securityStats_.parseAttempts >= limits_.maximumParseAttempts) {
    return false;
  }
  if (rootEntityCount_ > limits_.maximumAggregateEntities ||
      securityStats_.entities > limits_.maximumAggregateEntities - rootEntityCount_) {
    return false;
  }
  return rootPayloadBytes_ <= limits_.maximumAggregatePayloadBytes &&
         securityStats_.payloadBytes <= limits_.maximumAggregatePayloadBytes - rootPayloadBytes_;
}

bool SubDocumentCache::candidateFits(size_t entityCount, size_t payloadBytes) const {
  if (cache_.size() >= limits_.maximumDocuments ||
      rootEntityCount_ > limits_.maximumAggregateEntities ||
      securityStats_.entities > limits_.maximumAggregateEntities - rootEntityCount_ ||
      rootPayloadBytes_ > limits_.maximumAggregatePayloadBytes ||
      securityStats_.payloadBytes > limits_.maximumAggregatePayloadBytes - rootPayloadBytes_) {
    return false;
  }
  const size_t retainedBefore = rootEntityCount_ + securityStats_.entities;
  const size_t payloadBefore = rootPayloadBytes_ + securityStats_.payloadBytes;
  return entityCount <= limits_.maximumAggregateEntities - retainedBefore &&
         payloadBytes <= limits_.maximumAggregatePayloadBytes - payloadBefore;
}

std::optional<SVGDocumentHandle> SubDocumentCache::getOrParse(
    const RcString& resolvedUrl, const std::vector<uint8_t>& svgContent,
    const ParseCallback& parseCallback, ParseWarningSink& warningSink) {
  if (auto it = cache_.find(resolvedUrl); it != cache_.end()) {
    if (!acceptsCachedDocument(it->second)) {
      return std::nullopt;
    }
    return it->second;
  }
  if (isRejected(resolvedUrl)) {
    ++securityStats_.negativeCacheHits;
    return std::nullopt;
  }

  if (!admissionAvailable()) {
    securityStats_.rejected = true;
    rememberRefusal(resolvedUrl);
    return std::nullopt;
  }

  if (loading_.contains(resolvedUrl)) {
    ParseDiagnostic err;
    err.reason = "Circular SVG sub-document reference detected: " + std::string(resolvedUrl);
    warningSink.add(std::move(err));
    return std::nullopt;
  }

  const FamilyReservation reservation{familyBound_, admission_,
                                      admission_ ? admission_->beginParse() : nullptr};
  if (!reservation.allowed()) {
    securityStats_.rejected = true;
    rememberRefusal(resolvedUrl);
    return std::nullopt;
  }

  ++securityStats_.parseAttempts;
  loading_.insert(resolvedUrl);
  std::optional<SVGDocumentHandle> document = parseCallback(svgContent, warningSink);
  loading_.erase(resolvedUrl);
  const bool isRefused = std::exchange(limitInParse_, false);
  if (!HasDocument(document)) {
    rememberFailedParse(resolvedUrl, isRefused);
    return std::nullopt;
  }

  const auto footprint = MeasureDocument(*document);
  if (!candidateFits(footprint.entities, footprint.payloadBytes) ||
      !reservation.admit(familyBound_, admission_, *document)) {
    securityStats_.rejected = true;
    rememberRefusal(resolvedUrl);
    return std::nullopt;
  }

  cache_.emplace(resolvedUrl, *document);
  securityStats_.documents = cache_.size();
  securityStats_.entities += footprint.entities;
  securityStats_.payloadBytes += footprint.payloadBytes;
  return document;
}

void SubDocumentCache::rememberFailure(const RcString& resolvedUrl) {
  if (cache_.contains(resolvedUrl) || isRejected(resolvedUrl)) {
    return;
  }
  if (rejected_.size() >= kMaximumRejectedEntries) {
    rejectAll_ = true;
    return;
  }
  rejected_.insert(resolvedUrl);
}

void SubDocumentCache::rememberRefusal(const RcString& resolvedUrl) {
  rememberFailure(resolvedUrl);
  if (rejected_.contains(resolvedUrl)) {
    refusedByLimit_.insert(resolvedUrl);
  }
}

void SubDocumentCache::rememberFailedParse(const RcString& resolvedUrl, bool isRefused) {
  if (isRefused) {
    rememberRefusal(resolvedUrl);
  } else {
    rememberFailure(resolvedUrl);
  }
}

bool SubDocumentCache::isRefusedByLimit(const RcString& resolvedUrl) const {
  return rejectAll_ || refusedByLimit_.contains(resolvedUrl) || cache_.contains(resolvedUrl);
}

bool SubDocumentCache::isRejected(const RcString& resolvedUrl) const {
  return rejectAll_ || rejected_.contains(resolvedUrl);
}

void SubDocumentCache::clearFailures() {
  rejected_.clear();
  refusedByLimit_.clear();
  rejectAll_ = false;
}

std::optional<SVGDocumentHandle> SubDocumentCache::get(const RcString& resolvedUrl) const {
  if (auto it = cache_.find(resolvedUrl); it != cache_.end()) {
    if (!acceptsCachedDocument(it->second)) {
      return std::nullopt;
    }
    return it->second;
  }
  return std::nullopt;
}

bool SubDocumentCache::isLoading(const RcString& resolvedUrl) const {
  return loading_.contains(resolvedUrl);
}

}  // namespace donner::svg::components
