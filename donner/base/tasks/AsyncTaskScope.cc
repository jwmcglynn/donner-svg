#include "donner/base/tasks/AsyncTaskScope.h"

#if DONNER_THREADING_ENABLED

namespace donner::tasks {

AsyncTaskScope::AsyncTaskScope(TaskScheduler& scheduler)
    : scheduler_(scheduler),
      link_{.counter = &count_, .parker = nullptr, .asyncScope = this, .stop = &stop_} {
  scheduler_.assertSeededOwner();
  if (TaskScheduler::adoptedOnThread_ != nullptr) {
    TaskScheduler::recordAdoptedBirth(link_);
  }
  scheduler_.liveScopes_.fetch_add(1, std::memory_order_relaxed);
}

AsyncTaskScope::~AsyncTaskScope() {
  UTILS_RELEASE_ASSERT_MSG(
      joinCompleted_ && (count_.load(std::memory_order_relaxed) & kCountMask) == 0,
      "An AsyncTaskScope must be joined before destruction");
  scheduler_.liveScopes_.fetch_sub(1, std::memory_order_relaxed);
}

void AsyncTaskScope::assertCanSpawn() const {
  // INVARIANT: A running task of the scope keeps the count above zero, so it may still spawn while
  // the join is registered or suspended. At zero the assertion must fail, because the joined scope
  // can be destroyed at any time.
  UTILS_RELEASE_ASSERT_MSG(!joinStarted_.load(std::memory_order_relaxed) ||
                               (count_.load(std::memory_order_relaxed) & kCountMask) != 0,
                           "An AsyncTaskScope cannot be reopened after join");
}

bool AsyncTaskScope::JoinAwaitable::await_suspend(std::coroutine_handle<> handle) noexcept {
  UTILS_RELEASE_ASSERT_MSG(!scope_.joinStarted_.exchange(true, std::memory_order_relaxed),
                           "An AsyncTaskScope may be joined only once");
  TaskScheduler& scheduler = scope_.scheduler_;
  if (scheduler.seeded_) {
    // INVARIANT: A seeded scheduler has no worker that could finish this join, so suspending here
    // would hang.
    scheduler.drainSeededUntil(scope_.count_);
    return false;
  }
  SchedulerTestHooks* const hooks = scheduler.testHooks_;
  resumption_.handle = handle;
  scope_.waiting_ = &resumption_;

  std::uint64_t observed = scope_.count_.load(std::memory_order_acquire);
  if ((observed & kCountMask) != 0) {
    scheduler.hook(SchedulerStep::AsyncJoinBeforeRegister, 0);
  }
  while ((observed & kCountMask) != 0) {
    if (scope_.count_.compare_exchange_strong(
            observed, observed | kJoinFlag, std::memory_order_acq_rel, std::memory_order_acquire)) {
      // INVARIANT: The finisher can now resume and destroy the awaiting frame, so touch neither
      // this awaiter nor the scope. The hooks pointer was copied for that reason.
      if (hooks != nullptr) {
        hooks->at(SchedulerStep::AsyncJoinRegistered, 0);
      }
      return true;
    }
  }
  return false;
}

void AsyncTaskScope::finish(std::size_t workerIndex) {
  TaskScheduler& scheduler = scheduler_;
  const std::uint64_t before = count_.fetch_sub(1, std::memory_order_acq_rel);
  UTILS_RELEASE_ASSERT_MSG((before & kCountMask) != 0, "A scope's task count went below zero");
  if ((before & kCountMask) == 1) {
    scheduler.hook(SchedulerStep::AsyncJoinFinisherAfterDecrement, workerIndex);
  }
  if (before == (kJoinFlag | 1)) {
    // INVARIANT: The acquire half of the decrement pairs with the release that sets the join flag,
    // which publishes the pointer and the frame contents. The scope lives until the resumption is
    // enqueued; do not touch it after that.
    CoroutineResumption& resumption = *waiting_;
    scheduler.hook(SchedulerStep::AsyncJoinBeforeEnqueue, workerIndex);
    scheduler.enqueueResumption(resumption);
  }
}

}  // namespace donner::tasks

#endif  // DONNER_THREADING_ENABLED
