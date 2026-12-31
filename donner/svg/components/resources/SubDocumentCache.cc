#include "donner/svg/components/resources/SubDocumentCache.h"

#include <algorithm>
#include <thread>
#include <utility>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/resources/SubDocumentAdmission.h"

namespace donner::svg::components {

/// The part of a reservation that threads share.
struct SubDocumentCache::ParseReservation::State {
  bool bound;
  std::shared_ptr<SubDocumentAdmission> admission;
  std::unique_ptr<SubDocumentAdmission::Reservation> reservation;
  std::vector<std::thread::id> threads;
  std::optional<std::vector<uint8_t>> content;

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

const std::vector<uint8_t>* SubDocumentCache::ParseReservation::content() const {
  return state_ && state_->content ? &*state_->content : nullptr;
}

void SubDocumentCache::ParseReservation::setContent(std::vector<uint8_t> content) {
  state_->content = std::move(content);
}

namespace {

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

  std::optional<ParseReservation> reservation = beginParse(resolvedUrl, warningSink);
  if (!reservation) {
    return std::nullopt;
  }

  loading_.insert(resolvedUrl);
  auto maybeDocument = parseCallback(svgContent, warningSink);
  loading_.erase(resolvedUrl);
  return finishParse(std::move(*reservation), std::move(maybeDocument));
}

std::optional<SubDocumentCache::ParseReservation> SubDocumentCache::beginParse(
    const RcString& resolvedUrl, ParseWarningSink& warningSink) {
  if (contains(resolvedUrl) || isRejected(resolvedUrl)) {
    return std::nullopt;
  }

  ParseReservation result;
  result.url_ = resolvedUrl;
  if (const auto it = reservations_.find(resolvedUrl); it != reservations_.end()) {
    result.state_ = it->second.lock();
  }
  // INVARIANT: Share a reservation only between threads, and only between a few. A parser that
  // draws the document again, also on a new thread, needs new attempts, or the recursion would not
  // end.
  constexpr std::size_t kMaximumThreads = 8;
  const std::thread::id thread = std::this_thread::get_id();
  if (result.state_ && result.state_->threads.size() < kMaximumThreads &&
      std::ranges::find(result.state_->threads, thread) == result.state_->threads.end()) {
    result.state_->threads.push_back(thread);
    return result;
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

  result.state_ = std::make_shared<ParseReservation::State>(ParseReservation::State{
      familyBound_, admission_, admission_ ? admission_->beginParse() : nullptr, {thread}, {}});
  if (!result.state_->allowed()) {
    securityStats_.rejected = true;
    rememberRefusal(resolvedUrl);
    return std::nullopt;
  }
  reservations_[resolvedUrl] = result.state_;
  ++securityStats_.parseAttempts;
  return result;
}

std::optional<SVGDocumentHandle> SubDocumentCache::finishParse(
    ParseReservation reservation, std::optional<SVGDocumentHandle> document) {
  const RcString& url = reservation.url_;
  const bool isRefused = std::exchange(limitInParse_, false);
  reservations_.erase(url);
  if (contains(url)) {
    return get(url);
  }
  if (!HasDocument(document)) {
    if (isRefused) {
      rememberRefusal(url);
    } else {
      rememberFailure(url);
    }
    return std::nullopt;
  }

  const auto footprint = MeasureDocument(*document);
  if (!candidateFits(footprint.entities, footprint.payloadBytes) ||
      !reservation.state_->admit(familyBound_, admission_, *document)) {
    securityStats_.rejected = true;
    rememberRefusal(url);
    return std::nullopt;
  }

  cache_.emplace(url, *document);
  securityStats_.documents = cache_.size();
  securityStats_.entities += footprint.entities;
  securityStats_.payloadBytes += footprint.payloadBytes;
  return document;
}

std::vector<SVGDocumentHandle> SubDocumentCache::documents() const {
  std::vector<SVGDocumentHandle> result;
  result.reserve(cache_.size());
  for (const auto& [url, document] : cache_) {
    result.push_back(document);
  }
  return result;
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

bool SubDocumentCache::isRefusedByLimit(const RcString& resolvedUrl) const {
  return rejectAll_ || refusedByLimit_.contains(resolvedUrl) || cache_.contains(resolvedUrl);
}

bool SubDocumentCache::isRejected(const RcString& resolvedUrl) const {
  return rejectAll_ || rejected_.contains(resolvedUrl);
}

void SubDocumentCache::endReservationSharing() {
  reservations_.clear();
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
