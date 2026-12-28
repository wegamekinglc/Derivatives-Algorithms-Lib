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
#if defined(__x86_64__) || defined(_M_X64)
        constexpr int kSpinIters = 4096;
        inline void CpuRelax() noexcept { _mm_pause(); }
#elif defined(__aarch64__) && !defined(_MSC_VER)
        constexpr int kSpinIters = 4096;
        inline void CpuRelax() noexcept { __asm__ __volatile__("yield" ::: "memory"); }
#else
        constexpr int kSpinIters = 64;
        inline void CpuRelax() noexcept { std::this_thread::yield(); }
#endif

        inline size_t LowestSetBit(uint64_t mask) noexcept {
            size_t bit = 0;
            while ((mask & (uint64_t{1} << bit)) == 0)
                ++bit;
            return bit;
        }
    } // namespace

    ThreadPool_ ThreadPool_::instance_;
    thread_local size_t ThreadPool_::tlsNum_ = 0;
    thread_local bool ThreadPool_::tlsExecutingTask_ = false;
    thread_local size_t ThreadPool_::tlsSubmitCursor_ = 0;

    ThreadPool_::ThreadPool_()
        : maxSlots_(std::max(1u, std::thread::hardware_concurrency())), slots_(std::make_unique<WorkerSlot_[]>(maxSlots_)),
          threadCount_(DefaultThreadCount()), cachedThreadCount_(threadCount_), activeSlots_(0), sleepingMask_(0), generation_(0),
          activeCallers_(0), active_(false), cachedActive_(false), stopping_(false), beforeWorkerClaimHookForTesting_(nullptr) {}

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

    void ThreadPool_::MarkSleeping(size_t workerIdx, bool sleeping) noexcept {
        if (workerIdx >= 64)
            return;
        const uint64_t bit = uint64_t{1} << workerIdx;
        if (sleeping)
            sleepingMask_.fetch_or(bit, std::memory_order_release);
        else
            sleepingMask_.fetch_and(~bit, std::memory_order_release);
    }

    size_t ThreadPool_::SelectSubmitSlot(size_t nSlots) const noexcept {
        if (nSlots <= 1)
            return 0;
        const uint64_t mask = sleepingMask_.load(std::memory_order_acquire);
        if (mask != 0) {
            const size_t idx = LowestSetBit(mask);
            if (idx < nSlots)
                return idx;
        }
        return ((tlsSubmitCursor_++) >> 6) % nSlots;
    }

    bool ThreadPool_::TryPushSlot(size_t slotIdx, Task_& task) {
        WorkerSlot_& slot = slots_[slotIdx];
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(slot.mutex_);
            if (!slot.accepting_)
                return false;
            slot.tasks_.push_back(std::move(task));
            slot.size_.store(slot.tasks_.size(), std::memory_order_release);
            notify = slot.sleeping_;
            if (notify)
                MarkSleeping(slotIdx, false);
        }
        if (notify)
            slot.cv_.notify_one();
        return true;
    }

    void ThreadPool_::SubmitTask(Task_ task) {
        if (cachedActive_.load(std::memory_order_acquire)) {
            const size_t nSlots = activeSlots_.load(std::memory_order_acquire);
            if (nSlots > 0 && TryPushSlot(SelectSubmitSlot(nSlots), task))
                return;
        }
        std::unique_lock<std::mutex> lock(lifecycleMutex_);
        REQUIRE(!stopping_, "cannot submit a task while the thread pool is stopping");
        if (!active_)
            StartLocked(lock, threadCount_);
        const size_t nSlots = activeSlots_.load(std::memory_order_relaxed);
        const bool pushed = TryPushSlot(SelectSubmitSlot(nSlots), task);
        REQUIRE(pushed, "thread pool slot rejected task while active");
    }

    void ThreadPool_::SpinWaitSlot(const WorkerSlot_& slot) const noexcept {
        for (int i = 0; i < kSpinIters; ++i) {
            if (slot.size_.load(std::memory_order_acquire) != 0 || !cachedActive_.load(std::memory_order_acquire))
                return;
            CpuRelax();
        }
    }

    bool ThreadPool_::PopFromSlotLocked(WorkerSlot_& slot, std::unique_lock<std::mutex>& lock, Task_* task) {
        const auto beforeClaim = beforeWorkerClaimHookForTesting_.load(std::memory_order_acquire);
        if (beforeClaim != nullptr) {
            lock.unlock();
            beforeClaim();
            lock.lock();
            if (slot.stopping_ || slot.tasks_.empty())
                return false;
        }
        *task = std::move(slot.tasks_.front());
        slot.tasks_.pop_front();
        slot.size_.store(slot.tasks_.size(), std::memory_order_release);
        return true;
    }

    bool ThreadPool_::TryStealFromSlot(WorkerSlot_& peer, Task_* task) {
        if (peer.size_.load(std::memory_order_acquire) == 0)
            return false;
        std::unique_lock<std::mutex> lock(peer.mutex_, std::try_to_lock);
        if (!lock.owns_lock() || peer.stopping_ || peer.tasks_.empty())
            return false;
        return PopFromSlotLocked(peer, lock, task);
    }

    bool ThreadPool_::TryStealTask(size_t workerIdx, Task_* task) {
        const size_t nSlots = activeSlots_.load(std::memory_order_acquire);
        for (size_t offset = 1; offset < nSlots; ++offset) {
            if (TryStealFromSlot(slots_[(workerIdx + offset) % nSlots], task))
                return true;
        }
        return false;
    }

    bool ThreadPool_::PreClaimFastPath(size_t workerIdx, WorkerSlot_& own, Task_* task) {
        if (beforeWorkerClaimHookForTesting_.load(std::memory_order_relaxed) != nullptr)
            return false;
        if (own.size_.load(std::memory_order_acquire) != 0)
            return false;
        SpinWaitSlot(own);
        if (own.size_.load(std::memory_order_acquire) != 0)
            return false;
        return TryStealTask(workerIdx, task);
    }

    void ThreadPool_::WaitForSlotWorkLocked(size_t workerIdx, WorkerSlot_& own, std::unique_lock<std::mutex>& lock) {
        own.sleeping_ = true;
        MarkSleeping(workerIdx, true);
        own.cv_.wait(lock);
        own.sleeping_ = false;
        MarkSleeping(workerIdx, false);
    }

    bool ThreadPool_::WaitOrStealLocked(size_t workerIdx, WorkerSlot_& own, std::unique_lock<std::mutex>& lock, Task_* task) {
        lock.unlock();
        if (TryStealTask(workerIdx, task))
            return true;
        lock.lock();
        if (!own.stopping_ && own.tasks_.empty())
            WaitForSlotWorkLocked(workerIdx, own, lock);
        return false;
    }

    bool ThreadPool_::ClaimNextTask(size_t workerIdx, Task_* task) {
        WorkerSlot_& own = slots_[workerIdx];
        if (PreClaimFastPath(workerIdx, own, task))
            return true;
        std::unique_lock<std::mutex> lock(own.mutex_);
        while (!own.stopping_) {
            if (!own.tasks_.empty()) {
                if (PopFromSlotLocked(own, lock, task))
                    return true;
                continue;
            }
            if (WaitOrStealLocked(workerIdx, own, lock, task))
                return true;
        }
        return false;
    }

    void ThreadPool_::ThreadFunc(const size_t& num) {
        tlsNum_ = num;
        Task_ task;
        while (ClaimNextTask(num - 1, &task))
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

    void ThreadPool_::StartLocked(std::unique_lock<std::mutex>& lock, size_t nThreads) {
        REQUIRE(lock.owns_lock(), "thread pool lifecycle lock must be held when starting");
        REQUIRE(activeCallers_ == 0, "a new thread pool generation cannot start while caller tasks are active");
        ++generation_;
        const size_t nSlots = std::max<size_t>(1, nThreads - 1);
        sleepingMask_.store(0, std::memory_order_release);
        for (size_t i = 0; i < maxSlots_; ++i) {
            std::lock_guard<std::mutex> slotLock(slots_[i].mutex_);
            slots_[i].accepting_ = i < nSlots;
            slots_[i].stopping_ = false;
            slots_[i].sleeping_ = false;
        }
        activeSlots_.store(nSlots, std::memory_order_release);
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
        std::vector<std::deque<Task_>> cancelled(maxSlots_);
        for (size_t i = 0; i < maxSlots_; ++i) {
            std::lock_guard<std::mutex> slotLock(slots_[i].mutex_);
            slots_[i].accepting_ = false;
            slots_[i].stopping_ = true;
            slots_[i].tasks_.swap(cancelled[i]);
            slots_[i].size_.store(0, std::memory_order_release);
            slots_[i].cv_.notify_all();
        }
        sleepingMask_.store(0, std::memory_order_release);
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

    bool ThreadPool_::TryPopForCaller(Task_* task, size_t* generation) {
        const size_t nSlots = activeSlots_.load(std::memory_order_acquire);
        for (size_t i = 0; i < nSlots; ++i) {
            if (slots_[i].size_.load(std::memory_order_acquire) == 0)
                continue;
            std::lock_guard<std::mutex> lock(lifecycleMutex_);
            if (!active_ || stopping_)
                return false;
            std::lock_guard<std::mutex> slotLock(slots_[i].mutex_);
            if (slots_[i].tasks_.empty())
                continue;
            *task = std::move(slots_[i].tasks_.front());
            slots_[i].tasks_.pop_front();
            slots_[i].size_.store(slots_[i].tasks_.size(), std::memory_order_release);
            *generation = generation_;
            ++activeCallers_;
            return true;
        }
        return false;
    }

    bool ThreadPool_::ActiveWait(const TaskHandle_& f) {
        Task_ t;
        bool b = false;
        while (f.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            size_t generation = 0;
            if (TryPopForCaller(&t, &generation)) {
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
