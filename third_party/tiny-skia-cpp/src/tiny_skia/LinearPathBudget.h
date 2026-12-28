#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace tiny_skia {

/// Work allowance for the analytic polygon converter. A renderer shares it between the
/// frame's drawing surfaces and mask fills. Standalone fills use a fresh allowance.
///
/// It also reports lost paths: paths that cover part of the destination, but whose coordinates the
/// scan converters cannot take, so that nothing is drawn. See \ref countLostPathsIn.
class LinearPathBudget {
 public:
  static constexpr std::size_t kMaxIntersectionChecks = 1u << 20;
  static constexpr std::size_t kMaxRowWork = 1u << 24;

  void reset() {
    intersectionChecks_ = 0;
    rowWork_ = 0;
    declined_ = 0;
  }

  /// Adds one to \p counter for each lost path from now on. \p counter must outlive this allowance
  /// and its copies; nullptr stops the count. \ref reset leaves both the counter and its value.
  void countLostPathsIn(std::uint64_t* counter) { lostPaths_ = counter; }

  /// Counts one lost path.
  void recordLostPath() {
    if (lostPaths_ != nullptr) {
      ++*lostPaths_;
    }
  }

  [[nodiscard]] std::size_t remainingChecks() const { return checkLimit_ - intersectionChecks_; }
  [[nodiscard]] std::size_t checks() const { return intersectionChecks_; }
  [[nodiscard]] std::size_t declined() const { return declined_; }

  // Only tighten the limit. Keep checks already charged when adjusting a live allowance.
  void limitChecks(std::size_t limit) {
    checkLimit_ = std::max(intersectionChecks_, std::min(checkLimit_, limit));
  }

  // After the first refusal the rest of the frame takes the existing scan converter
  // immediately. A rejected path cannot keep restarting the analytic setup work.
  [[nodiscard]] bool decline() {
    ++declined_;
    return false;
  }

  [[nodiscard]] bool reserveChecks(std::size_t count) {
    if (declined_ || count > remainingChecks()) return decline();
    intersectionChecks_ += count;
    return true;
  }

  [[nodiscard]] bool reserveRows(std::size_t work) {
    if (declined_ || work > kMaxRowWork - rowWork_) return decline();
    rowWork_ += work;
    return true;
  }

 private:
  std::size_t checkLimit_ = kMaxIntersectionChecks;
  std::size_t intersectionChecks_ = 0;
  std::size_t rowWork_ = 0;
  std::size_t declined_ = 0;
  std::uint64_t* lostPaths_ = nullptr;
};

}  // namespace tiny_skia
