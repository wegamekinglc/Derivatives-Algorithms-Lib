/*
 * Modified by wegamekinglc on 2021/3/10.
 * Written by Antoine Savine in 2018
 * This code is the strict IP of Antoine Savine
 * License to use and alter this code for personal and commercial applications
 * is freely granted to any person or company who purchased a copy of the book
 * Modern Computational Finance: AAD and Parallel Simulations
 * Antoine Savine
 * Wiley, 2018
 * As long as this comment is preserved at the top of the file
 */

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <dal/math/aad/engine.hpp>
#include <dal/utilities/exceptions.hpp>
#include <deque>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace Dal {
    using Task_ = std::packaged_task<bool(void)>;
    using TaskHandle_ = std::future<bool>;

    class ThreadPoolTestAccess_;

    class ThreadPool_ {
        struct ParallelJob_ {
            using InvokeFn_ = void (*)(const void* ctx, size_t begin, size_t end);
            InvokeFn_ invoke_ = nullptr;
            const void* ctx_ = nullptr;
            size_t count_ = 0;
            size_t grain_ = 1;
            AAD::EngineSelection_ engine_{};
            std::atomic<size_t> next_{0};
            std::atomic<size_t> unfinished_{0};
            std::atomic<size_t> refs_{1};
            std::atomic<bool> failed_{false};
            std::atomic<bool> callerWaiting_{false};
            std::mutex errorMutex_;
            std::exception_ptr error_;
            std::mutex waitMutex_;
            std::condition_variable waitCv_;
        };

        enum class WorkKind_ : std::uint8_t { NONE, TASK, PARALLEL_JOB };

        struct alignas(64) WorkerSlot_ {
            static constexpr size_t MAX_PARALLEL_JOBS = 32;
            std::mutex mutex_;
            std::condition_variable cv_;
            std::deque<Task_> tasks_;
            std::array<ParallelJob_*, MAX_PARALLEL_JOBS> jobs_{};
            size_t jobHead_{0};
            size_t jobCount_{0};
            std::atomic<size_t> size_{0};
            bool accepting_{false};
            bool stopping_{false};
            bool sleeping_{false};
        };

        static ThreadPool_ instance_;
        size_t maxSlots_;
        std::unique_ptr<WorkerSlot_[]> slots_;
        std::vector<std::thread> threads_;
        std::mutex lifecycleMutex_;
        std::mutex transitionMutex_;
        std::condition_variable lifecycleCondition_;
        size_t threadCount_;
        std::atomic<size_t> cachedThreadCount_;
        std::atomic<size_t> activeSlots_;
        std::atomic<uint64_t> sleepingMask_;
        size_t generation_;
        size_t activeCallers_;
        bool active_;
        std::atomic<bool> cachedActive_;
        bool stopping_;
        std::atomic<void (*)()> beforeWorkerClaimHookForTesting_;
        static thread_local size_t tlsNum_;
        static thread_local bool tlsExecutingTask_;
        static thread_local size_t tlsSubmitCursor_;

        friend class ThreadPoolTestAccess_;

        void ReleaseActiveCaller(size_t generation);
        size_t SelectSubmitSlot(size_t nSlots) const noexcept;
        bool TryPushSlot(size_t slotIdx, Task_& task);
        void SubmitTask(Task_ task);
        void SpinWaitSlot(const WorkerSlot_& slot) const noexcept;
        WorkKind_ PopFromSlotLocked(WorkerSlot_& slot, std::unique_lock<std::mutex>& lock, Task_* task, ParallelJob_** job);
        WorkKind_ TryStealFromSlot(WorkerSlot_& peer, Task_* task, ParallelJob_** job);
        WorkKind_ TryStealWork(size_t workerIdx, Task_* task, ParallelJob_** job);
        WorkKind_ PreClaimFastPath(size_t workerIdx, WorkerSlot_& own, Task_* task, ParallelJob_** job);
        void WaitForSlotWorkLocked(size_t workerIdx, WorkerSlot_& own, std::unique_lock<std::mutex>& lock);
        WorkKind_ WaitOrStealLocked(size_t workerIdx, WorkerSlot_& own, std::unique_lock<std::mutex>& lock, Task_* task, ParallelJob_** job);
        WorkKind_ ClaimNextWork(size_t workerIdx, Task_* task, ParallelJob_** job);
        bool TryPopForCaller(Task_* task, size_t* generation);
        void MarkSleeping(size_t workerIdx, bool sleeping) noexcept;
        static void DrainParallelJob(ParallelJob_* job);
        static void RunParallelJob(ParallelJob_* job, bool worker);
        static void ReleaseParallelJobRef(ParallelJob_* job) noexcept;
        bool ShouldRunParallelInline(size_t count, size_t grain, size_t* effGrain) const noexcept;
        size_t EnsureParallelSlots();
        bool TryEnqueueParallelJob(size_t slotIdx, ParallelJob_* job);
        void DispatchParallelJob(ParallelJob_* job, size_t nSlots, size_t baseSlot, size_t helpers);
        static size_t ReclaimParallelJobFromSlot(WorkerSlot_& slot, ParallelJob_* job);
        void ReclaimUnclaimedParallelJob(ParallelJob_* job, size_t nSlots, size_t baseSlot, size_t helpers);
        static void WaitForParallelJob(ParallelJob_* job);
        void ExecuteParallelFor(ParallelJob_::InvokeFn_ invoke, const void* ctx, size_t count, size_t grain);

        class ActiveCallerGuard_ {
            ThreadPool_* owner_;
            size_t generation_;

        public:
            ActiveCallerGuard_(ThreadPool_* owner, size_t generation) : owner_(owner), generation_(generation) {}
            ~ActiveCallerGuard_() { owner_->ReleaseActiveCaller(generation_); }

            ActiveCallerGuard_(const ActiveCallerGuard_&) = delete;
            ActiveCallerGuard_& operator=(const ActiveCallerGuard_&) = delete;
            ActiveCallerGuard_(ActiveCallerGuard_&&) = delete;
            ActiveCallerGuard_& operator=(ActiveCallerGuard_&&) = delete;
        };

        void ThreadFunc(const size_t& num);
        void RunTask(Task_& task);
        static size_t DefaultThreadCount();
        void StartLocked(std::unique_lock<std::mutex>& lock, size_t nThreads);
        void StopLocked(std::unique_lock<std::mutex>& lock);
        void TearDownWorkersLocked(std::unique_lock<std::mutex>& lock, bool waitForCallers);
        ThreadPool_();

    public:
        static ThreadPool_* GetInstance() { return &instance_; }

        [[nodiscard]] size_t NumThreads() const noexcept;

        [[nodiscard]] bool IsActive() const noexcept;

        [[nodiscard]] static size_t ThreadNum() { return tlsNum_; }

        void Start(size_t nThreads = 0, bool restart = false);

        ~ThreadPool_() { Stop(); }

        void Stop();

        ThreadPool_(const ThreadPool_& rhs) = delete;
        ThreadPool_& operator=(const ThreadPool_& rhs) = delete;
        ThreadPool_(ThreadPool_&& rhs) = delete;
        ThreadPool_& operator=(ThreadPool_&& rhs) = delete;

        template <class C_> TaskHandle_ SpawnTask(C_ c) {
            Task_ t([selection = AAD::CaptureEngine(), work = std::move(c)]() mutable {
                const AAD::EngineScope_ scope(selection);
                return work();
            });
            TaskHandle_ f = t.get_future();
            SubmitTask(std::move(t));
            return f;
        }

        template <class Fn_> void ParallelFor(size_t count, Fn_&& fn, size_t grain = 0) {
            using RawFn_ = std::remove_reference_t<Fn_>;
            auto* ptr = std::addressof(fn);
            ExecuteParallelFor(
                [](const void* ctx, size_t begin, size_t end) { (*static_cast<const RawFn_*>(ctx))(begin, end); },
                static_cast<const void*>(ptr), count, grain);
        }

        bool ActiveWait(const TaskHandle_& f);
    };
} // namespace Dal
