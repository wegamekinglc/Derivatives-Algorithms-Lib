//
// Created by wegam on 2023/1/24.
//

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/utilities/exceptions.hpp>

using namespace Dal;

namespace Dal {
    class ThreadPoolTestAccess_ {
    public:
        static void SetBeforeWorkerClaimHook(ThreadPool_* threadPool, void (*hook)()) {
            threadPool->beforeWorkerClaimHookForTesting_.store(hook, std::memory_order_release);
        }
    };
} // namespace Dal

namespace {

    std::promise<void>* workerReadyToClaim = nullptr;
    const std::shared_future<void>* releaseWorkerClaim = nullptr;

    void PauseWorkerBeforeClaim() {
        workerReadyToClaim->set_value();
        releaseWorkerClaim->wait();
    }

    int SetThreadCountEnvironmentRaw(const char* value) {
#ifdef _WIN32
        return static_cast<int>(_putenv_s("DAL_NUM_THREADS", value));
#else
        return setenv("DAL_NUM_THREADS", value, 1);
#endif
    }

    int ClearThreadCountEnvironmentRaw() {
#ifdef _WIN32
        return static_cast<int>(_putenv_s("DAL_NUM_THREADS", ""));
#else
        return unsetenv("DAL_NUM_THREADS");
#endif
    }

    // RAII save/restore of DAL_NUM_THREADS. Every test in this binary shares the process and the
    // ThreadPool_ singleton, so an override left behind by a failing assertion would silently
    // change the thread count other tests observe.
    class ScopedThreadCountEnvironment_ {
        bool hadValue_;
        std::string savedValue_;

    public:
        explicit ScopedThreadCountEnvironment_(const char* value) {
            const char* current = std::getenv("DAL_NUM_THREADS");
            hadValue_ = current != nullptr;
            if (hadValue_)
                savedValue_ = current;
            EXPECT_EQ(SetThreadCountEnvironmentRaw(value), 0);
        }

        ~ScopedThreadCountEnvironment_() {
            if (hadValue_)
                SetThreadCountEnvironmentRaw(savedValue_.c_str());
            else
                ClearThreadCountEnvironmentRaw();
        }
    };

    size_t ExpectedThreadCount(size_t requested) {
        const size_t hardware = std::max(1u, std::thread::hardware_concurrency());
        return std::min(requested, hardware);
    }

    // Bounded poll for Stop() having begun teardown (active_ flips false under the same critical
    // section that latches stopping_). Used only where no task future can observe the transition;
    // the timeout turns a production deadlock into a test failure instead of an infinite spin.
    bool WaitUntilPoolInactive(ThreadPool_* threadPool, std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (threadPool->IsActive()) {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }

} // namespace

TEST(ConcurrencyTest, TestThreadPoolStartsLazily) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();

    ASSERT_FALSE(threadPool->IsActive());
    ASSERT_GE(threadPool->NumThreads(), 1u);
    ASSERT_FALSE(threadPool->IsActive());

    auto future = threadPool->SpawnTask([]() { return true; });
    ASSERT_TRUE(threadPool->IsActive());
    threadPool->ActiveWait(future);
    ASSERT_TRUE(future.get());

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}

TEST(ConcurrencyTest, TestThreadPoolStartStopLifecycle) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    constexpr size_t requested = 3;

    for (int iteration = 0; iteration < 3; ++iteration) {
        threadPool->Start(requested, true);
        ASSERT_TRUE(threadPool->IsActive());
        ASSERT_EQ(threadPool->NumThreads(), ExpectedThreadCount(requested));

        std::atomic<int> completed{0};
        std::vector<TaskHandle_> futures;
        for (int task = 0; task < 8; ++task) {
            futures.push_back(threadPool->SpawnTask([&completed]() {
                ++completed;
                return true;
            }));
        }
        for (auto& future : futures) {
            threadPool->ActiveWait(future);
            ASSERT_TRUE(future.get());
        }
        ASSERT_EQ(completed.load(), 8);

        threadPool->Stop();
        ASSERT_FALSE(threadPool->IsActive());
    }
}

TEST(ConcurrencyTest, TestThreadPoolUsesEnvironmentLimit) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Stop();

    const char* preexisting = std::getenv("DAL_NUM_THREADS");
    const std::string preexistingValue = preexisting != nullptr ? preexisting : "";
    {
        const ScopedThreadCountEnvironment_ envOverride("2");
        threadPool->Start(0, true);
        ASSERT_EQ(threadPool->NumThreads(), ExpectedThreadCount(2));
        threadPool->Stop();
    }
    ASSERT_FALSE(threadPool->IsActive());

    // The guard must restore the exact prior environment, whatever the outcome above.
    const char* restored = std::getenv("DAL_NUM_THREADS");
    if (preexisting != nullptr) {
        ASSERT_TRUE(restored != nullptr);
        ASSERT_STREQ(restored, preexistingValue.c_str());
    } else {
        ASSERT_TRUE(restored == nullptr || restored[0] == '\0');
    }
}

TEST(ConcurrencyTest, TestThreadPoolTaskCannotStopOrRestartPool) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(1, true);

    auto stopFuture = threadPool->SpawnTask([threadPool]() {
        threadPool->Stop();
        return true;
    });
    threadPool->ActiveWait(stopFuture);
    ASSERT_THROW(stopFuture.get(), Dal::Exception_);
    ASSERT_TRUE(threadPool->IsActive());

    auto restartFuture = threadPool->SpawnTask([threadPool]() {
        threadPool->Start(1, true);
        return true;
    });
    threadPool->ActiveWait(restartFuture);
    ASSERT_THROW(restartFuture.get(), Dal::Exception_);
    ASSERT_TRUE(threadPool->IsActive());

    threadPool->Stop();
}

TEST(ConcurrencyTest, TestThreadPoolStopDrainsClaimedCallerAndCancelsQueuedTasks) {
    using namespace std::chrono_literals;

    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(1, true);

    std::promise<void> taskClaimed;
    std::promise<void> releaseTask;
    const std::shared_future<void> release = releaseTask.get_future().share();
    std::atomic<int> sentinelRuns{0};

    auto claimed = threadPool->SpawnTask([&]() {
        taskClaimed.set_value();
        release.wait();
        return true;
    });
    auto cancelled = threadPool->SpawnTask([&]() {
        ++sentinelRuns;
        return true;
    });
    auto waiter = std::async(std::launch::async, [&]() { return threadPool->ActiveWait(claimed); });
    // The caller in `waiter` pops tasks FIFO, so it claims `claimed` and sets taskClaimed.
    // Bounded waits act as the hang guard throughout: a broken handshake fails within seconds.
    ASSERT_EQ(taskClaimed.get_future().wait_for(10s), std::future_status::ready)
        << "caller never claimed the first queued task";

    auto stopper = std::async(std::launch::async, [threadPool]() { threadPool->Stop(); });
    // The claimed task is still blocked on `release`, so Stop() must stay blocked waiting for its
    // active caller to drain. Stop() can never complete here, so this bounded negative wait cannot
    // false-fail the way an IsActive() spin + wait_for(0s) instant check could mis-order.
    ASSERT_EQ(stopper.wait_for(50ms), std::future_status::timeout)
        << "Stop() returned while a claimed caller task was still blocked";

    releaseTask.set_value();
    ASSERT_TRUE(waiter.get());
    stopper.get();

    bool queuedTaskWasCancelled = false;
    try {
        static_cast<void>(cancelled.get());
    } catch (const std::future_error& error) {
        queuedTaskWasCancelled = error.code() == std::make_error_code(std::future_errc::broken_promise);
    }

    threadPool->Start(1, true);
    auto restarted = threadPool->SpawnTask([&]() {
        ++sentinelRuns;
        return true;
    });
    ASSERT_TRUE(threadPool->ActiveWait(restarted));
    ASSERT_TRUE(restarted.get());
    threadPool->Stop();

    ASSERT_TRUE(queuedTaskWasCancelled);
    ASSERT_EQ(sentinelRuns.load(), 1);
}

TEST(ConcurrencyTest, TestThreadPoolStopPreventsWorkerClaimAfterStoppingBegins) {
    if (ExpectedThreadCount(2) < 2)
        GTEST_SKIP() << "requires one pool worker in addition to the caller";

    ASSERT_EXIT(
        {
            using namespace std::chrono_literals;

            ThreadPool_* threadPool = ThreadPool_::GetInstance();
            threadPool->Start(2, true);
            std::promise<void> workerAtClaim;
            std::promise<void> releaseWorker;
            const std::shared_future<void> release = releaseWorker.get_future().share();
            workerReadyToClaim = &workerAtClaim;
            releaseWorkerClaim = &release;
            ThreadPoolTestAccess_::SetBeforeWorkerClaimHook(threadPool, &PauseWorkerBeforeClaim);

            std::atomic<int> taskRuns{0};
            auto unclaimed = threadPool->SpawnTask([&]() {
                ++taskRuns;
                return true;
            });
            // Bounded waits replace the old 2s watchdog thread and the IsActive() spin: the worker
            // is parked before its claim and no other thread pops, so `unclaimed` becomes ready
            // only when Stop() clears the queue and breaks the task promise. That makes the future
            // itself a deterministic "stop has begun" handshake.
            if (workerAtClaim.get_future().wait_for(10s) != std::future_status::ready)
                std::_Exit(45);

            std::thread stopper([threadPool]() { threadPool->Stop(); });
            if (unclaimed.wait_for(10s) != std::future_status::ready)
                std::_Exit(46);

            bool taskWasCancelledBeforeWorkerRelease = false;
            try {
                static_cast<void>(unclaimed.get());
            } catch (const std::future_error& error) {
                taskWasCancelledBeforeWorkerRelease = error.code() == std::make_error_code(std::future_errc::broken_promise);
            }
            releaseWorker.set_value();
            stopper.join();
            std::_Exit(taskWasCancelledBeforeWorkerRelease && taskRuns.load() == 0 ? 0 : 43);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(ConcurrencyTest, TestThreadPoolStopCancelsQueueBeforeDrainingNestedCallerWait) {
    ASSERT_EXIT(
        {
            using namespace std::chrono_literals;

            ThreadPool_* threadPool = ThreadPool_::GetInstance();
            threadPool->Start(1, true);
            std::promise<void> outerClaimed;
            std::promise<void> allowNestedWait;
            const std::shared_future<void> nestedWaitAllowed = allowNestedWait.get_future().share();
            TaskHandle_ nested;

            auto outer = threadPool->SpawnTask([&]() {
                outerClaimed.set_value();
                nestedWaitAllowed.wait();
                const bool nestedWasRun = threadPool->ActiveWait(nested);
                bool nestedWasCancelled = false;
                try {
                    static_cast<void>(nested.get());
                } catch (const std::future_error& error) {
                    nestedWasCancelled = error.code() == std::make_error_code(std::future_errc::broken_promise);
                }
                return !nestedWasRun && nestedWasCancelled;
            });
            nested = threadPool->SpawnTask([]() { return true; });

            auto caller = std::async(std::launch::async, [&]() { return threadPool->ActiveWait(outer); });
            if (outerClaimed.get_future().wait_for(10s) != std::future_status::ready)
                std::_Exit(45);

            std::thread stopper([threadPool]() { threadPool->Stop(); });
            // The caller is busy running `outer` and a 1-thread pool has no workers, so `nested`
            // becomes ready only when Stop() clears the queue. Waiting on the future is the
            // deterministic "stop has begun" handshake; no watchdog or IsActive() spin is needed.
            if (nested.wait_for(10s) != std::future_status::ready)
                std::_Exit(46);

            allowNestedWait.set_value();
            stopper.join();
            const bool callerRanTask = caller.get();
            const bool outerObservedCancellation = outer.get();
            std::_Exit(callerRanTask && outerObservedCancellation ? 0 : 43);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(ConcurrencyTest, TestThreadPoolStopCancelsQueueBeforeJoiningNestedWorkerWait) {
    if (ExpectedThreadCount(2) < 2)
        GTEST_SKIP() << "requires one pool worker in addition to the caller";

    ASSERT_EXIT(
        {
            using namespace std::chrono_literals;

            ThreadPool_* threadPool = ThreadPool_::GetInstance();
            threadPool->Start(2, true);
            std::promise<void> outerClaimed;
            std::promise<void> allowNestedWait;
            const std::shared_future<void> nestedWaitAllowed = allowNestedWait.get_future().share();
            TaskHandle_ nested;
            std::atomic<int> nestedRuns{0};

            auto outer = threadPool->SpawnTask([&]() {
                outerClaimed.set_value();
                nestedWaitAllowed.wait();
                const bool nestedWasRun = threadPool->ActiveWait(nested);
                bool nestedWasCancelled = false;
                try {
                    static_cast<void>(nested.get());
                } catch (const std::future_error& error) {
                    nestedWasCancelled = error.code() == std::make_error_code(std::future_errc::broken_promise);
                }
                return !nestedWasRun && nestedWasCancelled && nestedRuns.load() == 0;
            });
            if (outerClaimed.get_future().wait_for(10s) != std::future_status::ready)
                std::_Exit(45);
            nested = threadPool->SpawnTask([&]() {
                ++nestedRuns;
                return true;
            });

            std::thread stopper([threadPool]() { threadPool->Stop(); });
            // The single worker is busy running `outer`, so `nested` becomes ready only when
            // Stop() clears the queue: a deterministic "stop has begun" handshake that replaces
            // the old watchdog thread and IsActive() spin.
            if (nested.wait_for(10s) != std::future_status::ready)
                std::_Exit(46);

            allowNestedWait.set_value();
            stopper.join();
            const bool outerObservedCancellation = outer.get();
            std::_Exit(outerObservedCancellation ? 0 : 43);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(ConcurrencyTest, TestThreadPoolStopAllowsNestedQueriesAndRejectsSubmission) {
    if (ExpectedThreadCount(2) < 2)
        GTEST_SKIP() << "requires one pool worker in addition to the caller";

    ASSERT_EXIT(
        {
            using namespace std::chrono_literals;

            ThreadPool_* threadPool = ThreadPool_::GetInstance();
            threadPool->Start(2, true);
            std::promise<void> taskStarted;
            std::promise<void> releasePromise;
            std::shared_future<void> releaseTask = releasePromise.get_future().share();

            auto task = threadPool->SpawnTask([&]() {
                taskStarted.set_value();
                releaseTask.wait();
                const size_t count = threadPool->NumThreads();
                const bool active = threadPool->IsActive();
                bool submissionRejected = false;
                try {
                    threadPool->SpawnTask([]() { return true; });
                } catch (const Dal::Exception_&) {
                    submissionRejected = true;
                }
                return count == 2 && !active && submissionRejected;
            });

            if (taskStarted.get_future().wait_for(10s) != std::future_status::ready)
                std::_Exit(45);
            std::thread stopper([threadPool]() { threadPool->Stop(); });
            // No task future can observe stopping_ here (the probing task is itself blocked), so
            // poll IsActive() with a bounded timeout instead of an unbounded yield spin; the
            // timeout, not a watchdog thread, is the hang guard.
            if (!WaitUntilPoolInactive(threadPool, 10s))
                std::_Exit(46);
            releasePromise.set_value();
            stopper.join();
            const bool taskResult = task.get();
            std::_Exit(taskResult ? 0 : 43);
        },
        ::testing::ExitedWithCode(0), "");
}

TEST(ConcurrencyTest, TestThreadPoolHighThroughputBurstsAndReuse) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(ExpectedThreadCount(4), true);
    ASSERT_TRUE(threadPool->IsActive());

    for (int round = 0; round < 3; ++round) {
        constexpr int TASK_COUNT = 512;
        std::atomic<int> sum{0};
        std::vector<TaskHandle_> futures;
        futures.reserve(TASK_COUNT);
        for (int i = 1; i <= TASK_COUNT; ++i) {
            futures.push_back(threadPool->SpawnTask([&sum, i]() {
                sum.fetch_add(i, std::memory_order_relaxed);
                return true;
            }));
        }
        for (auto& future : futures) {
            threadPool->ActiveWait(future);
            ASSERT_TRUE(future.get());
        }
        ASSERT_EQ(sum.load(std::memory_order_acquire), TASK_COUNT * (TASK_COUNT + 1) / 2);
    }

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}

TEST(ConcurrencyTest, TestThreadPoolWorkerWakesAfterCallerStealsQueuedTask) {
    if (ExpectedThreadCount(2) < 2)
        GTEST_SKIP() << "requires one pool worker in addition to the caller";

    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(2, true);
    ASSERT_EQ(threadPool->NumThreads(), 2u);

    for (int round = 0; round < 32; ++round) {
        if ((round & 7) == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto stolen = threadPool->SpawnTask([]() { return true; });
        threadPool->ActiveWait(stolen);
        ASSERT_TRUE(stolen.get());

        std::atomic<size_t> workerId{0};
        auto followUp = threadPool->SpawnTask([&workerId]() {
            workerId.store(ThreadPool_::ThreadNum(), std::memory_order_release);
            return true;
        });
        ASSERT_EQ(followUp.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        ASSERT_TRUE(followUp.get());
        ASSERT_NE(workerId.load(std::memory_order_acquire), 0u);
    }

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}

namespace {
    void VerifyParallelForRange(ThreadPool_* threadPool, size_t count, size_t grain) {
        std::vector<std::atomic<int>> hits(count);
        for (auto& h : hits)
            h.store(0, std::memory_order_relaxed);
        threadPool->ParallelFor(
            count,
            [&](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i)
                    hits[i].fetch_add(1, std::memory_order_relaxed);
            },
            grain);
        for (size_t i = 0; i < count; ++i)
            ASSERT_EQ(hits[i].load(std::memory_order_relaxed), 1) << "count=" << count << " grain=" << grain << " i=" << i;
    }

    size_t ParallelRangeSum(ThreadPool_* threadPool, size_t count) {
        std::atomic<size_t> acc{0};
        threadPool->ParallelFor(
            count,
            [&](size_t b, size_t e) {
                for (size_t i = b; i < e; ++i)
                    acc.fetch_add(i + 1, std::memory_order_relaxed);
            },
            1);
        return acc.load();
    }
} // namespace

TEST(ConcurrencyTest, TestParallelForCountsAndGrains) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Stop();

    // count=0 and count=1 work without forcing pool activation.
    std::atomic<int> calls{0};
    threadPool->ParallelFor(0, [&](size_t, size_t) { ++calls; });
    ASSERT_EQ(calls.load(), 0);
    ASSERT_FALSE(threadPool->IsActive());
    threadPool->ParallelFor(1, [&](size_t begin, size_t end) {
        ASSERT_EQ(begin, 0u);
        ASSERT_EQ(end, 1u);
        ++calls;
    });
    ASSERT_EQ(calls.load(), 1);
    ASSERT_FALSE(threadPool->IsActive());

    threadPool->Start(ExpectedThreadCount(4), true);

    // Covers auto-grain and explicit grain sizes across small and large ranges.
    for (const size_t count : {size_t{2}, size_t{7}, size_t{64}, size_t{4097}})
        for (const size_t grain : {size_t{0}, size_t{1}, size_t{13}})
            VerifyParallelForRange(threadPool, count, grain);

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}

TEST(ConcurrencyTest, TestParallelForEngineAndNestedExecution) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(ExpectedThreadCount(4), true);

    // Propagates AAD engine selection to every worker.
    {
        const AAD::EngineScope_ aadetScope("AADET");
        std::atomic<int> mismatches{0};
        threadPool->ParallelFor(
            256,
            [&](size_t begin, size_t end) {
                if (AAD::CurrentEngine() != "AADET")
                    mismatches.fetch_add(1, std::memory_order_relaxed);
                (void)begin;
                (void)end;
            },
            1);
        ASSERT_EQ(mismatches.load(), 0);
    }

    // Nested ParallelFor inside ParallelFor and inside SpawnTask must never deadlock.
    std::atomic<size_t> nestedSum{0};
    threadPool->ParallelFor(
        16,
        [&](size_t outerBegin, size_t outerEnd) {
            for (size_t o = outerBegin; o < outerEnd; ++o) {
                threadPool->ParallelFor(
                    8,
                    [&](size_t innerBegin, size_t innerEnd) {
                        for (size_t i = innerBegin; i < innerEnd; ++i)
                            nestedSum.fetch_add(o * 8 + i + 1, std::memory_order_relaxed);
                    },
                    1);
            }
        },
        1);
    ASSERT_EQ(nestedSum.load(), size_t{128 * 129 / 2});

    auto nestedTask = threadPool->SpawnTask([threadPool]() { return ParallelRangeSum(threadPool, 32) == 32 * 33 / 2; });
    threadPool->ActiveWait(nestedTask);
    ASSERT_TRUE(nestedTask.get());

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}

TEST(ConcurrencyTest, TestParallelForConcurrentCallersAndExceptions) {
    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(ExpectedThreadCount(4), true);

    // Concurrent external callers invoking ParallelFor simultaneously.
    std::vector<std::future<size_t>> callers;
    for (int c = 0; c < 4; ++c)
        callers.push_back(std::async(std::launch::async, [threadPool]() { return ParallelRangeSum(threadPool, 512); }));
    for (auto& fut : callers)
        ASSERT_EQ(fut.get(), size_t{512 * 513 / 2});

    // Exceptions propagate cleanly and leave the pool reusable.
    ASSERT_THROW(threadPool->ParallelFor(
                     128,
                     [](size_t b, size_t e) {
                         for (size_t i = b; i < e; ++i)
                             if (i == 42)
                                 THROW("parallel_for boom");
                     },
                     1),
                 Dal::Exception_);
    std::atomic<size_t> afterErr{0};
    threadPool->ParallelFor(64, [&](size_t b, size_t e) { afterErr.fetch_add(e - b, std::memory_order_relaxed); }, 1);
    ASSERT_EQ(afterErr.load(), 64u);

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}

TEST(ConcurrencyTest, TestParallelForCompletesWhenBackgroundWorkersAreBlocked) {
    if (ExpectedThreadCount(2) < 2)
        GTEST_SKIP() << "requires one pool worker in addition to the caller";

    ThreadPool_* threadPool = ThreadPool_::GetInstance();
    threadPool->Start(2, true);
    std::promise<void> started, release;
    auto blocker = threadPool->SpawnTask([&started, resume = release.get_future()]() {
        started.set_value();
        resume.wait();
        return true;
    });
    started.get_future().get();

    // The sole background worker is blocked until `release` is signaled AFTER ParallelFor returns;
    // the caller must reclaim unclaimed job entries and complete without deadlocking.
    std::atomic<size_t> sum{0};
    threadPool->ParallelFor(
        128,
        [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i)
                sum.fetch_add(i + 1, std::memory_order_relaxed);
        },
        1);
    release.set_value();
    ASSERT_TRUE(blocker.get());
    ASSERT_EQ(sum.load(), size_t{128 * 129 / 2});

    threadPool->Stop();
    ASSERT_FALSE(threadPool->IsActive());
}
