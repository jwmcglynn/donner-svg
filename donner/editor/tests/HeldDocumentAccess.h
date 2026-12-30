#pragma once
/// @file

#include <atomic>
#include <future>
#include <thread>

#include "donner/svg/SVGDocument.h"

namespace donner::editor::tests {

/**
 * Holds read access to a document on another thread, as a render does while it reads the document.
 *
 * Call \ref letEnd directly before the edit. From then on the access ends as soon as the edit waits
 * for it, so an edit that waits always continues. An edit that does not wait finds the document in
 * use until \ref release.
 *
 * No clock is used. A refused attempt to get write access looks like a waiting edit for a few
 * instructions, so an edit counts as waiting only when many looks in a row see it. Ending the
 * access earlier than that cannot change the result of an edit that waits.
 */
class HeldDocumentAccess {
public:
  /// Hold read access to \p document, which nothing else may use now. Returns once it is held.
  explicit HeldDocumentAccess(const svg::SVGDocument& document) : document_(document) {
    document_.setThreadingMode(svg::ThreadingMode::ConcurrentDom);
    holder_ = std::thread([this]() {
      const svg::DocumentReadAccess access = document_.readAccess();
      held_.set_value();
      end_.get_future().wait();
    });
    held_.get_future().wait();
    watcher_ = std::thread([this]() {
      letEnd_.get_future().wait();
      endWhenAnEditWaits();
    });
  }

  /// Ends the access.
  ~HeldDocumentAccess() { release(); }

  HeldDocumentAccess(const HeldDocumentAccess&) = delete;
  HeldDocumentAccess& operator=(const HeldDocumentAccess&) = delete;

  /// Let the access end when an edit waits for it. Call it once, directly before the edit.
  void letEnd() {
    letEnd_.set_value();
    letEndCalled_ = true;
  }

  /// End the access if it is still held, and wait until both threads are done with the document.
  void release() {
    if (!holder_.joinable()) {
      return;
    }
    // The watcher stops first, so that its looks cannot get in the way of a later edit.
    stopWatching_.store(true);
    if (!letEndCalled_) {
      letEnd();
    }
    watcher_.join();
    if (!endedByWatcher_) {
      end_.set_value();
    }
    holder_.join();
  }

private:
  /// Looks in a row that must see a waiting edit.
  static constexpr int kLooks = 10000;

  void endWhenAnEditWaits() {
    int looksWithEdit = 0;
    while (!stopWatching_.load()) {
      looksWithEdit = document_.tryReadAccess().has_value() ? 0 : looksWithEdit + 1;
      if (looksWithEdit == kLooks) {
        endedByWatcher_ = true;
        end_.set_value();
        return;
      }
      std::this_thread::yield();
    }
  }

  svg::SVGDocument document_;
  std::promise<void> held_;
  std::promise<void> letEnd_;
  std::promise<void> end_;
  bool letEndCalled_ = false;    ///< Used by the thread of the test only.
  bool endedByWatcher_ = false;  ///< Read by the thread of the test after it joined the watcher.
  std::atomic<bool> stopWatching_ = false;
  std::thread holder_;
  std::thread watcher_;
};

}  // namespace donner::editor::tests
