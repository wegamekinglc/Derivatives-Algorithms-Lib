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
            slot.size_.store(slot.tasks_.size() + slot.jobCount_, std::memory_order_release);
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

    ThreadPool_::WorkKind_
    ThreadPool_::PopFromSlotLocked(WorkerSlot_& slot, std::unique_lock<std::mutex>& lock, Task_* task, ParallelJob_** job) {
        if (slot.jobCount_ > 0) {
            *job = slot.jobs_[slot.jobHead_];
            slot.jobHead_ = (slot.jobHead_ + 1) % WorkerSlot_::MAX_PARALLEL_JOBS;
            --slot.jobCount_;
            slot.size_.store(slot.tasks_.size() + slot.jobCount_, std::memory_order_release);
            return WorkKind_::PARALLEL_JOB;
        }
        const auto beforeClaim = beforeWorkerClaimHookForTesting_.load(std::memory_order_acquire);
        if (beforeClaim != nullptr) {
            lock.unlock();
            beforeClaim();
            lock.lock();
            if (slot.stopping_)
                return WorkKind_::NONE;
            if (slot.jobCount_ > 0) {
                *job = slot.jobs_[slot.jobHead_];
                slot.jobHead_ = (slot.jobHead_ + 1) % WorkerSlot_::MAX_PARALLEL_JOBS;
                --slot.jobCount_;
                slot.size_.store(slot.tasks_.size() + slot.jobCount_, std::memory_order_release);
                return WorkKind_::PARALLEL_JOB;
            }
            if (slot.tasks_.empty())
                return WorkKind_::NONE;
        }
        *task = std::move(slot.tasks_.front());
        slot.tasks_.pop_front();
        slot.size_.store(slot.tasks_.size() + slot.jobCount_, std::memory_order_release);
        return WorkKind_::TASK;
    }

    ThreadPool_::WorkKind_ ThreadPool_::TryStealFromSlot(WorkerSlot_& peer, Task_* task, ParallelJob_** job) {
        if (peer.size_.load(std::memory_order_acquire) == 0)
            return WorkKind_::NONE;
        std::unique_lock<std::mutex> lock(peer.mutex_, std::try_to_lock);
        if (!lock.owns_lock() || peer.stopping_ || (peer.tasks_.empty() && peer.jobCount_ == 0))
            return WorkKind_::NONE;
        return PopFromSlotLocked(peer, lock, task, job);
    }

    ThreadPool_::WorkKind_ ThreadPool_::TryStealWork(size_t workerIdx, Task_* task, ParallelJob_** job) {
        const size_t nSlots = activeSlots_.load(std::memory_order_acquire);
        for (size_t offset = 1; offset < nSlots; ++offset) {
            const WorkKind_ kind = TryStealFromSlot(slots_[(workerIdx + offset) % nSlots], task, job);
            if (kind != WorkKind_::NONE)
                return kind;
        }
        return WorkKind_::NONE;
    }

    ThreadPool_::WorkKind_ ThreadPool_::PreClaimFastPath(size_t workerIdx, WorkerSlot_& own, Task_* task, ParallelJob_** job) {
        if (beforeWorkerClaimHookForTesting_.load(std::memory_order_relaxed) != nullptr)
            return WorkKind_::NONE;
        if (own.size_.load(std::memory_order_acquire) != 0)
            return WorkKind_::NONE;
        SpinWaitSlot(own);
        if (own.size_.load(std::memory_order_acquire) != 0)
            return WorkKind_::NONE;
        return TryStealWork(workerIdx, task, job);
    }

    void ThreadPool_::WaitForSlotWorkLocked(size_t workerIdx, WorkerSlot_& own, std::unique_lock<std::mutex>& lock) {
        own.sleeping_ = true;
        MarkSleeping(workerIdx, true);
        own.cv_.wait(lock);
        own.sleeping_ = false;
        MarkSleeping(workerIdx, false);
    }

    ThreadPool_::WorkKind_
    ThreadPool_::WaitOrStealLocked(size_t workerIdx, WorkerSlot_& own, std::unique_lock<std::mutex>& lock, Task_* task, ParallelJob_** job) {
        lock.unlock();
        const WorkKind_ stolen = TryStealWork(workerIdx, task, job);
        if (stolen != WorkKind_::NONE)
            return stolen;
        lock.lock();
        if (!own.stopping_ && own.tasks_.empty() && own.jobCount_ == 0)
            WaitForSlotWorkLocked(workerIdx, own, lock);
        return WorkKind_::NONE;
    }

    ThreadPool_::WorkKind_ ThreadPool_::ClaimNextWork(size_t workerIdx, Task_* task, ParallelJob_** job) {
        WorkerSlot_& own = slots_[workerIdx];
        if (const WorkKind_ stolen = PreClaimFastPath(workerIdx, own, task, job); stolen != WorkKind_::NONE)
            return stolen;
        std::unique_lock<std::mutex> lock(own.mutex_);
        while (!own.stopping_) {
            if (!own.tasks_.empty() || own.jobCount_ > 0) {
                if (const WorkKind_ kind = PopFromSlotLocked(own, lock, task, job); kind != WorkKind_::NONE)
                    return kind;
                continue;
            }
            if (const WorkKind_ stolen = WaitOrStealLocked(workerIdx, own, lock, task, job); stolen != WorkKind_::NONE)
                return stolen;
        }
        return WorkKind_::NONE;
    }

    void ThreadPool_::ReleaseParallelJobRef(ParallelJob_* job) noexcept {
        if (job->unfinished_.fetch_sub(1, std::memory_order_seq_cst) == 1) {
            if (job->callerWaiting_.load(std::memory_order_seq_cst)) {
                std::lock_guard<std::mutex> lock(job->waitMutex_);
                job->waitCv_.notify_one();
            }
        }
        job->refs_.fetch_sub(1, std::memory_order_release);
    }

    void ThreadPool_::DrainParallelJob(ParallelJob_* job) {
        while (!job->failed_.load(std::memory_order_relaxed)) {
            const size_t begin = job->next_.fetch_add(job->grain_, std::memory_order_relaxed);
            if (begin >= job->count_)
                break;
            const size_t end = std::min(begin + job->grain_, job->count_);
            try {
                job->invoke_(job->ctx_, begin, end);
            } catch (...) {
                job->failed_.store(true, std::memory_order_relaxed);
                std::lock_guard<std::mutex> lock(job->errorMutex_);
                if (!job->error_)
                    job->error_ = std::current_exception();
                break;
            }
        }
    }

    void ThreadPool_::RunParallelJob(ParallelJob_* job, bool worker) {
        const bool wasExecuting = tlsExecutingTask_;
        tlsExecutingTask_ = true;
        try {
            if (worker) {
                const AAD::EngineScope_ scope(job->engine_);
                DrainParallelJob(job);
            } else {
                DrainParallelJob(job);
            }
        } catch (...) {
            tlsExecutingTask_ = wasExecuting;
            if (worker)
                ReleaseParallelJobRef(job);
            throw;
        }
        tlsExecutingTask_ = wasExecuting;
        if (worker)
            ReleaseParallelJobRef(job);
    }

    bool ThreadPool_::ShouldRunParallelInline(size_t count, size_t grain, size_t* effGrain) const noexcept {
        if (count <= 1 || tlsExecutingTask_)
            return true;
        const size_t nThreads = NumThreads();
        if (nThreads <= 1)
            return true;
        *effGrain = grain == 0 ? std::max<size_t>(1, (count + 4 * nThreads - 1) / (4 * nThreads)) : grain;
        return *effGrain >= count;
    }

    size_t ThreadPool_::EnsureParallelSlots() {
        if (cachedActive_.load(std::memory_order_acquire))
            return activeSlots_.load(std::memory_order_acquire);
        std::unique_lock<std::mutex> lock(lifecycleMutex_);
        REQUIRE(!stopping_, "cannot execute ParallelFor while the thread pool is stopping");
        if (!active_)
            StartLocked(lock, threadCount_);
        return activeSlots_.load(std::memory_order_relaxed);
    }

    bool ThreadPool_::TryEnqueueParallelJob(size_t slotIdx, ParallelJob_* job) {
        WorkerSlot_& slot = slots_[slotIdx];
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(slot.mutex_);
            if (!slot.accepting_ || slot.jobCount_ >= WorkerSlot_::MAX_PARALLEL_JOBS)
                return false;
            job->unfinished_.fetch_add(1, std::memory_order_relaxed);
            job->refs_.fetch_add(1, std::memory_order_relaxed);
            const size_t tail = (slot.jobHead_ + slot.jobCount_) % WorkerSlot_::MAX_PARALLEL_JOBS;
            slot.jobs_[tail] = job;
            ++slot.jobCount_;
            slot.size_.store(slot.tasks_.size() + slot.jobCount_, std::memory_order_release);
            notify = slot.sleeping_;
            if (notify)
                MarkSleeping(slotIdx, false);
        }
        if (notify)
            slot.cv_.notify_one();
        return true;
    }

    void ThreadPool_::DispatchParallelJob(ParallelJob_* job, size_t nSlots, size_t baseSlot, size_t helpers) {
        for (size_t i = 0; i < helpers; ++i)
            TryEnqueueParallelJob((baseSlot + i) % nSlots, job);
    }

    size_t ThreadPool_::ReclaimParallelJobFromSlot(WorkerSlot_& slot, ParallelJob_* job) {
        std::lock_guard<std::mutex> lock(slot.mutex_);
        for (size_t k = 0; k < slot.jobCount_; ++k) {
            const size_t pos = (slot.jobHead_ + k) % WorkerSlot_::MAX_PARALLEL_JOBS;
            if (slot.jobs_[pos] == job) {
                for (size_t m = k + 1; m < slot.jobCount_; ++m) {
                    const size_t dst = (slot.jobHead_ + m - 1) % WorkerSlot_::MAX_PARALLEL_JOBS;
                    const size_t src = (slot.jobHead_ + m) % WorkerSlot_::MAX_PARALLEL_JOBS;
                    slot.jobs_[dst] = slot.jobs_[src];
                }
                --slot.jobCount_;
                slot.size_.store(slot.tasks_.size() + slot.jobCount_, std::memory_order_release);
                return 1;
            }
        }
        return 0;
    }

    void ThreadPool_::ReclaimUnclaimedParallelJob(ParallelJob_* job, size_t nSlots, size_t baseSlot, size_t helpers) {
        // Reclaim any unclaimed job entries from slots whose workers are busy on unrelated tasks
        // so ParallelFor never deadlocks when background workers are blocked on caller progress.
        if (job->unfinished_.load(std::memory_order_acquire) == 0)
            return;
        size_t reclaimed = 0;
        for (size_t i = 0; i < helpers; ++i)
            reclaimed += ReclaimParallelJobFromSlot(slots_[(baseSlot + i) % nSlots], job);
        if (reclaimed > 0) {
            job->unfinished_.fetch_sub(reclaimed, std::memory_order_seq_cst);
            job->refs_.fetch_sub(reclaimed, std::memory_order_release);
        }
    }

    void ThreadPool_::WaitForParallelJob(ParallelJob_* job) {
        for (int spin = 0; spin < 2048 && job->unfinished_.load(std::memory_order_acquire) != 0; ++spin)
            CpuRelax();
        if (job->unfinished_.load(std::memory_order_acquire) != 0) {
            std::unique_lock<std::mutex> lock(job->waitMutex_);
            job->callerWaiting_.store(true, std::memory_order_seq_cst);
            job->waitCv_.wait(lock, [job]() { return job->unfinished_.load(std::memory_order_seq_cst) == 0; });
        }
        while (job->refs_.load(std::memory_order_acquire) != 1)
            CpuRelax();
        if (job->error_)
            std::rethrow_exception(job->error_);
    }

    void ThreadPool_::ExecuteParallelFor(ParallelJob_::InvokeFn_ invoke, const void* ctx, size_t count, size_t grain) {
        if (count == 0)
            return;
        size_t effGrain = 0;
        if (ShouldRunParallelInline(count, grain, &effGrain)) {
            invoke(ctx, 0, count);
            return;
        }
        const size_t nSlots = EnsureParallelSlots();
        if (nSlots == 0) {
            invoke(ctx, 0, count);
            return;
        }
        ParallelJob_ job;
        job.invoke_ = invoke;
        job.ctx_ = ctx;
        job.count_ = count;
        job.grain_ = effGrain;
        job.engine_ = AAD::CaptureEngine();

        const size_t maxChunks = (count + effGrain - 1) / effGrain;
        const size_t helpers = std::min(nSlots, maxChunks - 1);
        const size_t baseSlot = (tlsSubmitCursor_++) % nSlots;
        DispatchParallelJob(&job, nSlots, baseSlot, helpers);
        RunParallelJob(&job, false);
        ReclaimUnclaimedParallelJob(&job, nSlots, baseSlot, helpers);
        WaitForParallelJob(&job);
    }

    void ThreadPool_::ThreadFunc(const size_t& num) {
        tlsNum_ = num;
        Task_ task;
        ParallelJob_* job = nullptr;
        for (;;) {
            const WorkKind_ kind = ClaimNextWork(num - 1, &task, &job);
            if (kind == WorkKind_::NONE)
                break;
            if (kind == WorkKind_::PARALLEL_JOB)
                RunParallelJob(job, true);
            else
                RunTask(task);
        }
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
        std::vector<ParallelJob_*> cancelledJobs;
        for (size_t i = 0; i < maxSlots_; ++i) {
            std::lock_guard<std::mutex> slotLock(slots_[i].mutex_);
            slots_[i].accepting_ = false;
            slots_[i].stopping_ = true;
            slots_[i].tasks_.swap(cancelled[i]);
            while (slots_[i].jobCount_ > 0) {
                cancelledJobs.push_back(slots_[i].jobs_[slots_[i].jobHead_]);
                slots_[i].jobHead_ = (slots_[i].jobHead_ + 1) % WorkerSlot_::MAX_PARALLEL_JOBS;
                --slots_[i].jobCount_;
            }
            slots_[i].size_.store(0, std::memory_order_release);
            slots_[i].cv_.notify_all();
        }
        sleepingMask_.store(0, std::memory_order_release);
        lock.unlock();
        cancelled.clear();
        for (ParallelJob_* job : cancelledJobs)
            ReleaseParallelJobRef(job);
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
            slots_[i].size_.store(slots_[i].tasks_.size() + slots_[i].jobCount_, std::memory_order_release);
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
