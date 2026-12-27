//
// Created by wegam on 2021/7/18.
//

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <functional>
#include <limits>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

#include <dal/concurrency/threadpool.hpp>
#include <dal/platform/strict.hpp>

namespace Dal {
    namespace {
        inline void CpuRelax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
            _mm_pause();
#else
            std::this_thread::yield();
#endif
        }
    } // namespace

    ThreadPool_ ThreadPool_::instance_;
    thread_local size_t ThreadPool_::tlsNum_ = 0;
    thread_local bool ThreadPool_::tlsExecutingTask_ = false;

    ThreadPool_::ThreadPool_()
        : threadCount_(DefaultThreadCount()), cachedThreadCount_(threadCount_), queuedCount_(0), generation_(0), activeCallers_(0),
          sleepingWorkers_(0), pendingWakeups_(0), active_(false), cachedActive_(false), stopping_(false),
          beforeWorkerClaimHookForTesting_(nullptr) {}

    size_t ThreadPool_::NumThreads() const noexcept { return cachedThreadCount_.load(std::memory_order_acquire); }

    bool ThreadPool_::IsActive() const noexcept { return cachedActive_.load(std::memory_order_acquire); }

    size_t ThreadPool_::DefaultThreadCount() {
        const size_t hardware = std::max(1u, std::thread::hardware_concurrency());
        const char* configured = std::getenv("DAL_NUM_THREADS");
        if (configured == nullptr || configured[0] == '\0')
            return hardware;

        char* end = nullptr;
        errno = 0;
        const unsigned long long parsed = std::strtoull(configured, &end, 10);
        if (errno != 0 || end == configured || *end != '\0' || parsed == 0)
            return hardware;
        if (parsed > static_cast<unsigned long long>(std::numeric_limits<size_t>::max()))
            return hardware;
        return std::min(static_cast<size_t>(parsed), hardware);
    }

    void ThreadPool_::SpinWaitForWork() const noexcept {
        constexpr int SPIN_ITERS = 256;
        for (int i = 0; i < SPIN_ITERS; ++i) {
            if (queuedCount_.load(std::memory_order_acquire) != 0 || !cachedActive_.load(std::memory_order_acquire))
                return;
            CpuRelax();
        }
    }

    bool ThreadPool_::WaitForWorkLocked(std::unique_lock<std::mutex>& lock) {
        while (active_ && !stopping_ && taskQueue_.empty()) {
            ++sleepingWorkers_;
            workCondition_.wait(lock, [this]() { return !active_ || stopping_ || !taskQueue_.empty(); });
            --sleepingWorkers_;
            if (pendingWakeups_ > 0)
                --pendingWakeups_;
        }
        return active_ && !stopping_;
    }

    bool ThreadPool_::ClaimNextTask(Task_* task) {
        if (beforeWorkerClaimHookForTesting_.load(std::memory_order_relaxed) == nullptr &&
            queuedCount_.load(std::memory_order_acquire) == 0)
            SpinWaitForWork();
        std::unique_lock<std::mutex> lock(lifecycleMutex_);
        while (WaitForWorkLocked(lock)) {
            const auto beforeClaim = beforeWorkerClaimHookForTesting_.load(std::memory_order_acquire);
            if (beforeClaim != nullptr) {
                lock.unlock();
                beforeClaim();
                lock.lock();
                if (!active_ || stopping_)
                    return false;
                if (taskQueue_.empty())
                    continue;
            }
            *task = std::move(taskQueue_.front());
            taskQueue_.pop_front();
            queuedCount_.store(taskQueue_.size(), std::memory_order_release);
            return true;
        }
        return false;
    }

    void ThreadPool_::ThreadFunc(const size_t& num) {
        tlsNum_ = num;
        Task_ task;
        while (ClaimNextTask(&task))
            RunTask(task);
        tlsNum_ = 0;
    }

    void ThreadPool_::RunTask(Task_& task) {
        const bool wasExecutingTask = tlsExecutingTask_;
        tlsExecutingTask_ = true;
        try {
            task();
        } catch (...) {
            tlsExecutingTask_ = wasExecutingTask;
            throw;
        }
        tlsExecutingTask_ = wasExecutingTask;
    }

    void ThreadPool_::SubmitTask(Task_ task) {
        bool notify = false;
        {
            std::unique_lock<std::mutex> lock(lifecycleMutex_);
            REQUIRE(!stopping_, "cannot submit a task while the thread pool is stopping");
            if (!active_)
                StartLocked(lock, threadCount_);
            taskQueue_.push_back(std::move(task));
            queuedCount_.store(taskQueue_.size(), std::memory_order_release);
            if (sleepingWorkers_ > pendingWakeups_) {
                ++pendingWakeups_;
                notify = true;
            }
        }
        if (notify)
            workCondition_.notify_one();
    }

    void ThreadPool_::StartLocked(std::unique_lock<std::mutex>& lock, size_t nThreads) {
        REQUIRE(lock.owns_lock(), "thread pool lifecycle lock must be held when starting");
        REQUIRE(activeCallers_ == 0, "a new thread pool generation cannot start while caller tasks are active");
        ++generation_;
        active_ = true;
        cachedActive_.store(true, std::memory_order_release);
        try {
            threads_.reserve(nThreads - 1);
            for (size_t i = 0; i < nThreads - 1; ++i)
                threads_.emplace_back(&ThreadPool_::ThreadFunc, this, i + 1);
        } catch (...) {
            TearDownWorkersLocked(lock, false);
            throw;
        }
    }

    void ThreadPool_::TearDownWorkersLocked(std::unique_lock<std::mutex>& lock, bool waitForCallers) {
        active_ = false;
        cachedActive_.store(false, std::memory_order_release);
        stopping_ = true;
        std::vector<std::thread> threads;
        threads.swap(threads_);
        std::deque<Task_> cancelled;
        taskQueue_.swap(cancelled);
        queuedCount_.store(0, std::memory_order_release);
        pendingWakeups_ = 0;
        workCondition_.notify_all();
        lock.unlock();
        cancelled.clear();
        std::for_each(threads.begin(), threads.end(), std::mem_fn(&std::thread::join));
        lock.lock();
        if (waitForCallers)
            lifecycleCondition_.wait(lock, [this]() { return activeCallers_ == 0; });
        stopping_ = false;
        lifecycleCondition_.notify_all();
    }

    void ThreadPool_::StopLocked(std::unique_lock<std::mutex>& lock) {
        REQUIRE(lock.owns_lock(), "thread pool lifecycle lock must be held when stopping");
        if (!active_)
            return;

        TearDownWorkersLocked(lock, true);
    }

    void ThreadPool_::Start(size_t nThreads, bool restart) {
        REQUIRE(!tlsExecutingTask_, "a thread pool task cannot start or restart the pool");
        const size_t requested = nThreads == 0 ? DefaultThreadCount() : nThreads;
        const size_t hardware = std::max(1u, std::thread::hardware_concurrency());
        const size_t normalized = std::min(requested, hardware);

        std::lock_guard<std::mutex> transitionLock(transitionMutex_);
        std::unique_lock<std::mutex> lock(lifecycleMutex_);
        lifecycleCondition_.wait(lock, [this]() { return !stopping_; });
        if (active_ && !restart)
            return;
        if (active_)
            StopLocked(lock);
        threadCount_ = normalized;
        cachedThreadCount_.store(normalized, std::memory_order_release);
        StartLocked(lock, threadCount_);
    }

    void ThreadPool_::Stop() {
        REQUIRE(!tlsExecutingTask_, "a thread pool task cannot stop the pool");
        std::lock_guard<std::mutex> transitionLock(transitionMutex_);
        std::unique_lock<std::mutex> lock(lifecycleMutex_);
        lifecycleCondition_.wait(lock, [this]() { return !stopping_; });
        StopLocked(lock);
    }

    bool ThreadPool_::ActiveWait(const TaskHandle_& f) {
        Task_ t;
        bool b = false;
        while (f.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            bool popped = false;
            size_t generation = 0;
            if (queuedCount_.load(std::memory_order_acquire) != 0) {
                std::lock_guard<std::mutex> lock(lifecycleMutex_);
                if (active_ && !stopping_ && !taskQueue_.empty()) {
                    t = std::move(taskQueue_.front());
                    taskQueue_.pop_front();
                    queuedCount_.store(taskQueue_.size(), std::memory_order_release);
                    generation = generation_;
                    ++activeCallers_;
                    popped = true;
                }
            }
            if (popped) {
                ActiveCallerGuard_ callerGuard(this, generation);
                RunTask(t);
                b = true;
            } else
                f.wait();
        }
        return b;
    }

    void ThreadPool_::ReleaseActiveCaller(size_t generation) {
        bool notifyStop = false;
        {
            std::lock_guard<std::mutex> lock(lifecycleMutex_);
            REQUIRE(generation == generation_, "caller task belongs to a stale thread pool generation");
            REQUIRE(activeCallers_ > 0, "thread pool caller task accounting underflow");
            --activeCallers_;
            notifyStop = stopping_ && activeCallers_ == 0;
        }
        if (notifyStop)
            lifecycleCondition_.notify_all();
    }
} // namespace Dal
