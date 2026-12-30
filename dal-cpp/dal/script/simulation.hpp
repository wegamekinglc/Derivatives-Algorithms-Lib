//
// Created by wegam on 2022/11/6.
//

#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/forwardoverreverse.hpp>
#include <dal/math/aad/profiling.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/weightedroot.hpp>
#include <dal/math/buffercapacity.hpp>
#include <dal/math/random/brownianbridge.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/base.hpp>
#include <dal/model/factory.hpp>
#include <dal/script/detail/profiling.hpp>
#include <dal/script/detail/simulationobserver.hpp>
#include <dal/script/event.hpp>
#include <dal/script/jitdiagnostics.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/preparation.hpp>
#include <dal/script/weightedrisk.hpp>
#include <dal/utilities/dictionary.hpp>
#include <dal/utilities/numerics.hpp>

namespace Dal::Script {

    struct SimResults_ {
        explicit SimResults_(const Vector_<String_>& names) : aggregated_(0.0), risks_(names.size(), 0.0), names_(names) {
            for (size_t i = 0; i < names.size(); ++i)
                results_[names[i]] = i;
        }
        double aggregated_;
        Vector_<> risks_;
        Vector_<String_> names_;
        Vector_<> secondOrderRisks_;
        Vector_<> hessian_;
        Vector_<String_> secondOrderNames_;
        std::map<String_, size_t> results_;
        std::map<String_, size_t> secondOrderResults_;
        AadExecution_ aad_;

        [[nodiscard]] FORCE_INLINE double operator[](const String_& name) const {
            const auto it = results_.find(name);
            REQUIRE2(it != results_.end(), "simulation result '" + name + "' is not available", ScriptError_);
            return risks_[it->second];
        }
        [[nodiscard]] const Vector_<String_>& SecondOrderNames() const { return secondOrderNames_; }
        [[nodiscard]] FORCE_INLINE double SecondOrder(const String_& name) const {
            const auto it = secondOrderResults_.find(name);
            REQUIRE2(it != secondOrderResults_.end(), "second-order simulation result '" + name + "' is not available", ScriptError_);
            return secondOrderRisks_[it->second];
        }

        [[nodiscard]] double Hessian(const String_& first, const String_& second) const {
            const auto i = secondOrderResults_.find(first), j = secondOrderResults_.find(second);
            REQUIRE2(!hessian_.empty() && i != secondOrderResults_.end() && j != secondOrderResults_.end(),
                     "InvalidSecondOrderInput: Hessian entry is unavailable", ScriptError_);
            return hessian_[i->second * secondOrderNames_.size() + j->second];
        }
    };

    namespace Detail {
        // Prepared products lend their compiled streams; unprepared product types
        // keep an owning copy so the simulation entry remains generic.
        template <class T_, class = void> struct HasCompiledProgram_ : std::false_type {};
        template <class T_>
        struct HasCompiledProgram_<T_, std::void_t<decltype(std::declval<const T_&>().CompiledProgram(false))>> : std::true_type {};

        struct WeightedSimResults_ : SimResults_ {
            Vector_<double> componentSums_;
            WeightedSimResults_(const Vector_<String_>& names, size_t components) : SimResults_(names), componentSums_(components, 0.0) {}
        };

        // Workers omit public result metadata.
        struct AADBatchValues_ {
            double aggregated_ = 0.0;
            Vector_<> risks_;
            explicit AADBatchValues_(size_t risks) : risks_(risks, 0.0) {}
        };

        struct WeightedAADBatchValues_ : AADBatchValues_ {
            Vector_<> componentSums_;
            WeightedAADBatchValues_(size_t risks, size_t components) : AADBatchValues_(risks), componentSums_(components, 0.0) {}
        };

        // Passive batches omit model risk and axis storage.
        struct WeightedBatchValues_ {
            double aggregated_ = 0.0;
            Vector_<double> componentSums_;
            explicit WeightedBatchValues_(size_t components) : componentSums_(components, 0.0) {}
        };

        inline void ResetNumericBatch(double* batch) { *batch = 0.0; }

        inline void ResetNumericBatch(AADBatchValues_* batch) {
            batch->aggregated_ = 0.0;
            std::fill(batch->risks_.begin(), batch->risks_.end(), 0.0);
        }

        inline void ResetNumericBatch(WeightedBatchValues_* batch) {
            batch->aggregated_ = 0.0;
            std::fill(batch->componentSums_.begin(), batch->componentSums_.end(), 0.0);
        }

        inline void ResetNumericBatch(WeightedAADBatchValues_* batch) {
            ResetNumericBatch(static_cast<AADBatchValues_*>(batch));
            std::fill(batch->componentSums_.begin(), batch->componentSums_.end(), 0.0);
        }

        struct ScalarPayoffCollector_ {
            template <class T_> T_ operator()(const Vector_<T_>& values, size_t payoffIndex, const T_& zero) const {
                if constexpr (std::is_same_v<T_, AAD::Number_>)
                    return AAD::PayoffRoot(values[payoffIndex], zero);
                else
                    return values[payoffIndex];
            }
            void Seed(AAD::Number_* root) const { Adjoint(*root) = 1.0; }
            void AccumulateInput(Vector_<>* risks, size_t position, const AAD::Number_& input, size_t paths) const {
                (*risks)[position] += Adjoint(input) / static_cast<double>(paths);
            }
            template <class R_> void AccumulateInput(R_* result, size_t position, const AAD::Number_& input, size_t paths) const {
                AccumulateInput(&result->risks_, position, input, paths);
            }
            [[nodiscard]] AAD::ProfilingArrayStatistics_ WorkspaceArrays() const { return {}; }
        };

        template <class T_> class WeightedPayoffCollector_ : public ScalarPayoffCollector_ {
            const WeightedRiskPlan_& plan_;
            Vector_<double>* componentSums_;
            Vector_<T_> outputs_;

        public:
            WeightedPayoffCollector_(const WeightedRiskPlan_& plan, Vector_<double>* componentSums)
                : plan_(plan), componentSums_(componentSums), outputs_(plan.OutputAxis().size()) {}

            T_ operator()(const Vector_<T_>& values, size_t, const T_&) {
                for (size_t component = 0; component < outputs_.size(); ++component) {
                    outputs_[component] = values[plan_.OutputAxis()[component].slot_];
                    REQUIRE2(std::isfinite(Value(outputs_[component])),
                             "InvalidWeightedPayoff: non-finite component; output=" + plan_.OutputAxis()[component].id_, ScriptError_);
                }
                T_ root = [&] {
                    if constexpr (std::is_same_v<T_, AAD::Number_>)
                        return AAD::WeightedPayoffRoot(outputs_, plan_.Weights());
                    else {
                        double value = outputs_[0] * plan_.Weights()[0];
                        for (size_t component = 1; component < outputs_.size(); ++component)
                            value += outputs_[component] * plan_.Weights()[component];
                        return value;
                    }
                }();
                REQUIRE2(std::isfinite(Value(root)), "InvalidWeightedPayoff: non-finite weighted path value", ScriptError_);
                for (size_t component = 0; component < outputs_.size(); ++component)
                    (*componentSums_)[component] += Value(outputs_[component]);
                return root;
            }

            [[nodiscard]] AAD::ProfilingArrayStatistics_ WorkspaceArrays() const { return ProfileArrays(outputs_); }
        };

        struct ScalarSimulationObjective_ {
            using Result_ = SimResults_;
            using AADBatch_ = AADBatchValues_;
            using DoubleBatch_ = double;
            [[nodiscard]] Result_ MakeResult(const Vector_<String_>& names) const { return Result_(names); }
            [[nodiscard]] AADBatch_ MakeAADBatch(size_t risks) const { return AADBatch_(risks); }
            [[nodiscard]] DoubleBatch_ MakeDoubleBatch() const { return 0.0; }
            template <class R_> [[nodiscard]] ScalarPayoffCollector_ AADCollector(R_*) const { return {}; }
            [[nodiscard]] ScalarPayoffCollector_ DoubleCollector(DoubleBatch_*) const { return {}; }
            void SetDoubleValue(DoubleBatch_* batch, double value) const { *batch = value; }
            void AggregateDouble(Result_* result, const Vector_<DoubleBatch_>& batches) const { result->aggregated_ = Accumulate(batches); }
            void AccumulateDouble(Result_* result, const DoubleBatch_& batch) const { result->aggregated_ += batch; }
            template <class B_> void AccumulateComponents(Result_*, const B_&) const {}
            template <class R_> [[nodiscard]] AAD::ProfilingArrayStatistics_ ResultArrays(const R_& result) const {
                return ProfileArrays(result.risks_);
            }
            [[nodiscard]] AAD::ProfilingArrayStatistics_ DoubleArrays(const Vector_<DoubleBatch_>& batches) const { return ProfileArrays(batches); }
        };

        struct WeightedSimulationObjective_ {
            using Result_ = WeightedSimResults_;
            using AADBatch_ = WeightedAADBatchValues_;
            using DoubleBatch_ = WeightedBatchValues_;
            const WeightedRiskPlan_& plan_;
            explicit WeightedSimulationObjective_(const WeightedRiskPlan_& plan) : plan_(plan) {}
            [[nodiscard]] Result_ MakeResult(const Vector_<String_>& names) const { return Result_(names, plan_.OutputAxis().size()); }
            [[nodiscard]] AADBatch_ MakeAADBatch(size_t risks) const { return AADBatch_(risks, plan_.OutputAxis().size()); }
            [[nodiscard]] DoubleBatch_ MakeDoubleBatch() const {
                DoubleBatch_ batch(plan_.OutputAxis().size());
                constexpr size_t COMPONENT_PADDING = 64 / sizeof(double);
                // Separate chunks' frequently written component arrays.
                batch.componentSums_.reserve(batch.componentSums_.size() + COMPONENT_PADDING);
                return batch;
            }
            template <class R_> [[nodiscard]] WeightedPayoffCollector_<AAD::Number_> AADCollector(R_* result) const {
                return {plan_, &result->componentSums_};
            }
            [[nodiscard]] WeightedPayoffCollector_<double> DoubleCollector(DoubleBatch_* result) const { return {plan_, &result->componentSums_}; }
            void SetDoubleValue(DoubleBatch_* batch, double value) const { batch->aggregated_ = value; }
            void AggregateDouble(Result_* result, const Vector_<DoubleBatch_>& batches) const {
                for (const auto& batch : batches) {
                    AccumulateDouble(result, batch);
                }
            }
            void AccumulateDouble(Result_* result, const DoubleBatch_& batch) const {
                result->aggregated_ += batch.aggregated_;
                AccumulateComponents(result, batch);
            }
            template <class B_> void AccumulateComponents(Result_* result, const B_& batch) const {
                for (size_t component = 0; component < result->componentSums_.size(); ++component)
                    result->componentSums_[component] += batch.componentSums_[component];
            }
            template <class R_> [[nodiscard]] AAD::ProfilingArrayStatistics_ ResultArrays(const R_& result) const {
                return ProfileArrays(result.risks_, result.componentSums_);
            }
            [[nodiscard]] AAD::ProfilingArrayStatistics_ DoubleArrays(const Vector_<DoubleBatch_>& batches) const {
                auto arrays = ProfileArrays(batches);
                for (const auto& batch : batches)
                    arrays = JoinProfileArrays(arrays, ProfileArrays(batch.componentSums_));
                return arrays;
            }
        };

        template <class O_, class = void> struct HasNumericAADBatch_ : std::false_type {};

        template <class O_>
        struct HasNumericAADBatch_<
            O_,
            std::void_t<typename O_::AADBatch_,
                        decltype(std::declval<const O_&>().MakeAADBatch(size_t{})),
                        decltype(std::declval<const O_&>().AADCollector(std::declval<typename O_::AADBatch_*>())),
                        decltype(std::declval<const O_&>()
                                     .AADCollector(std::declval<typename O_::AADBatch_*>())
                                     .AccumulateInput(
                                         std::declval<typename O_::AADBatch_*>(), size_t{}, std::declval<const AAD::Number_&>(), size_t{})),
                        decltype(std::declval<const O_&>().ResultArrays(std::declval<const typename O_::AADBatch_&>())),
                        decltype(std::declval<const O_&>().AccumulateComponents(std::declval<typename O_::Result_*>(),
                                                                                std::declval<const typename O_::AADBatch_&>()))>> : std::true_type {};

        template <class O_, class = void> struct HasOrderedAADBatch_ : std::false_type {};

        template <class O_>
        struct HasOrderedAADBatch_<O_, std::void_t<typename O_::AADBatch_>>
            : std::bool_constant<HasNumericAADBatch_<O_>::value && (std::is_same_v<typename O_::AADBatch_, AADBatchValues_> ||
                                                                    std::is_same_v<typename O_::AADBatch_, WeightedAADBatchValues_>)> {};

        template <class O_> auto MakeAADBatchResults(size_t threads, const typename O_::Result_& values, const O_& objective) {
            const auto initialValue = [&]() -> decltype(auto) {
                if constexpr (HasNumericAADBatch_<O_>::value)
                    return objective.MakeAADBatch(values.risks_.size());
                else
                    return (values);
            };
            using B_ = std::decay_t<decltype(initialValue())>;
            return Vector_<B_>(threads, initialValue());
        }

        template <class F_> auto MakeSimulationPartials(size_t count, const F_& factory) {
            using B_ = std::decay_t<decltype(factory())>;
            Vector_<B_> batches;
            batches.reserve(count);
            for (size_t i = 0; i < count; ++i)
                batches.push_back(factory());
            return batches;
        }

        template <class O_> auto MakeDoubleBatchResults(size_t count, const O_& objective) {
            return MakeSimulationPartials(count, [&] { return objective.MakeDoubleBatch(); });
        }

        template <class O_, class = void> struct HasNumericDoubleBatch_ : std::false_type {};

        template <class O_>
        struct HasNumericDoubleBatch_<O_,
                                      std::void_t<decltype(ResetNumericBatch(std::declval<typename O_::DoubleBatch_*>())),
                                                  decltype(std::declval<const O_&>().AccumulateDouble(
                                                      std::declval<typename O_::Result_*>(), std::declval<const typename O_::DoubleBatch_&>())),
                                                  decltype(&O_::AggregateDouble)>>
            : std::bool_constant<HasNumericAADBatch_<O_>::value &&
                                 (std::is_same_v<decltype(&O_::AggregateDouble), decltype(&ScalarSimulationObjective_::AggregateDouble)> ||
                                  std::is_same_v<decltype(&O_::AggregateDouble), decltype(&WeightedSimulationObjective_::AggregateDouble)>)> {};
    } // namespace Detail

    constexpr size_t BATCH_SIZE = 8192;

    struct PathBatch_ {
        size_t firstPath_;
        size_t pathCount_;
    };

    class BatchPlan_ {
        size_t nPaths_;
        size_t batchSize_;

    public:
        BatchPlan_(size_t nPaths, size_t nThreads, size_t maxBatchSize = BATCH_SIZE) : nPaths_(nPaths), batchSize_(0) {
            REQUIRE(nThreads > 0, "number of Monte Carlo threads must be positive");
            REQUIRE(maxBatchSize > 0, "maximum Monte Carlo batch size must be positive");
            if (nPaths_ > 0) {
                const size_t pathsPerThread = nPaths_ / nThreads + static_cast<size_t>(nPaths_ % nThreads != 0);
                batchSize_ = std::min(maxBatchSize, pathsPerThread);
            }
        }

        [[nodiscard]] size_t BatchSize() const { return batchSize_; }
        [[nodiscard]] size_t PathCount() const { return nPaths_; }

        [[nodiscard]] size_t BatchCount() const {
            return batchSize_ == 0 ? 0 : nPaths_ / batchSize_ + static_cast<size_t>(nPaths_ % batchSize_ != 0);
        }

        [[nodiscard]] PathBatch_ BatchAt(size_t index) const {
            REQUIRE(index < BatchCount(), "Monte Carlo batch index is out of range");
            const size_t firstPath = index * batchSize_;
            return {firstPath, std::min(batchSize_, nPaths_ - firstPath)};
        }
    };

    namespace Detail {
        class ChunkPlan_ {
            size_t nPaths_;
            size_t chunkSize_ = 0;

        public:
            explicit ChunkPlan_(size_t nPaths) : nPaths_(nPaths) {
                if (nPaths_ == 0)
                    return;
                constexpr size_t TARGET_CHUNKS = 256, MIN_PATHS = 64, MAX_PATHS = 2048;
                const size_t target = nPaths_ / TARGET_CHUNKS + static_cast<size_t>(nPaths_ % TARGET_CHUNKS != 0);
                chunkSize_ = MIN_PATHS;
                while (chunkSize_ < target && chunkSize_ < MAX_PATHS)
                    chunkSize_ *= 2;
            }

            [[nodiscard]] size_t BatchSize() const { return chunkSize_; }
            [[nodiscard]] size_t BatchCount() const {
                return chunkSize_ == 0 ? 0 : nPaths_ / chunkSize_ + static_cast<size_t>(nPaths_ % chunkSize_ != 0);
            }
            [[nodiscard]] PathBatch_ BatchAt(size_t index) const {
                REQUIRE(index < BatchCount(), "Monte Carlo chunk index is out of range");
                const size_t first = index * chunkSize_;
                return {first, std::min(chunkSize_, nPaths_ - first)};
            }
        };

        inline size_t ChunkPartialCapacity(size_t chunks, uint64_t payloadBytes) {
            constexpr size_t MAX_SLOTS = 256;
            constexpr uint64_t MAX_BYTES = 16 * 1024 * 1024;
            const uint64_t byBytes = payloadBytes == 0 ? MAX_SLOTS : std::max(uint64_t{1}, MAX_BYTES / payloadBytes);
            return std::min(chunks, static_cast<size_t>(std::min(uint64_t{MAX_SLOTS}, byBytes)));
        }

        inline uint64_t NumericPartialBytes(const AAD::ProfilingArrayStatistics_& arrays, uint64_t fixedBytes = 0) {
            REQUIRE(arrays.valid_ && arrays.liveBytes_ <= std::numeric_limits<uint64_t>::max() - fixedBytes,
                    "Monte Carlo numeric partial payload is out of range");
            return arrays.liveBytes_ + fixedBytes;
        }

        template <class O_> auto MakeDoubleChunkResults(size_t chunks, const O_& objective) {
            auto batches = MakeDoubleBatchResults(std::min(size_t{1}, chunks), objective);
            const size_t capacity = ChunkPartialCapacity(chunks, NumericPartialBytes(objective.DoubleArrays(batches)));
            batches.reserve(capacity);
            for (size_t i = batches.size(); i < capacity; ++i)
                batches.push_back(objective.MakeDoubleBatch());
            return batches;
        }

        template <class B_> class OrderedChunkResults_ {
            Vector_<B_> partials_;
            Vector_<size_t> owners_;
            Vector_<bool> ready_;
            size_t reduced_ = 0;
            std::mutex mutex_;
            std::condition_variable available_;
            std::atomic<bool> cancelled_{false};

        public:
            explicit OrderedChunkResults_(Vector_<B_> partials)
                : partials_(std::move(partials)), owners_(partials_.size()), ready_(partials_.size(), false) {
                for (size_t i = 0; i < owners_.size(); ++i)
                    owners_[i] = i;
            }

            [[nodiscard]] const Vector_<B_>& Partials() const { return partials_; }
            [[nodiscard]] bool Cancelled() const { return cancelled_.load(std::memory_order_acquire); }

            void Cancel() {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    cancelled_.store(true, std::memory_order_release);
                }
                available_.notify_all();
            }

            B_* Acquire(size_t index, bool reusesSlots = true) {
                REQUIRE(!partials_.empty(), "Monte Carlo chunks require numeric partial storage");
                if (!reusesSlots) {
                    REQUIRE(index < partials_.size(), "Monte Carlo initial chunk slot is out of range");
                    return Cancelled() ? nullptr : &partials_[index];
                }
                const size_t slot = index % partials_.size();
                std::unique_lock<std::mutex> lock(mutex_);
                available_.wait(lock, [&] { return Cancelled() || owners_[slot] == index; });
                return Cancelled() ? nullptr : &partials_[slot];
            }

            template <class R_> void Publish(size_t index, const R_& reduce) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (Cancelled())
                        return;
                    const size_t slot = index % partials_.size();
                    REQUIRE(owners_[slot] == index && !ready_[slot], "Monte Carlo chunk is not owned by its publisher");
                    ready_[slot] = true;
                    while (ready_[reduced_ % partials_.size()]) {
                        const size_t next = reduced_ % partials_.size();
                        reduce(partials_[next]);
                        ResetNumericBatch(&partials_[next]);
                        ready_[next] = false;
                        owners_[next] += partials_.size();
                        ++reduced_;
                    }
                }
                available_.notify_all();
            }
        };

        template <class B_, class P_ = ChunkPlan_> class ChunkDispatcher_ {
            const P_& plan_;
            OrderedChunkResults_<B_>* results_;
            std::unique_ptr<Random_> positioner_;
            size_t positionOffset_;
            bool useSkipTo_;
            bool reusesSlots_;
            std::atomic<size_t> next_{0};
            std::mutex positioning_;

            void AdvancePositioner(size_t firstPath) {
                if (useSkipTo_)
                    positioner_->SkipTo(positionOffset_ + firstPath);
                else
                    positioner_->SkipNormalTo(positionOffset_ + firstPath);
            }

        public:
            struct Claim_ {
                size_t index_;
                PathBatch_ batch_;
                B_* partial_;
                std::unique_ptr<Random_> random_;
            };

            ChunkDispatcher_(const P_& plan,
                             OrderedChunkResults_<B_>* results,
                             std::unique_ptr<Random_> positioner,
                             size_t positionOffset = 0,
                             bool useSkipTo = false)
                : plan_(plan), results_(results), positioner_(std::move(positioner)), positionOffset_(positionOffset), useSkipTo_(useSkipTo),
                  reusesSlots_(plan.BatchCount() > results->Partials().size()) {}

            template <class R_> void Publish(size_t index, const R_& reduce) {
                if (reusesSlots_)
                    results_->Publish(index, reduce);
            }

            template <class R_> void Complete(const R_& reduce) {
                if (!reusesSlots_)
                    for (const auto& partial : results_->Partials())
                        reduce(partial);
            }

            std::optional<Claim_> Claim() {
                std::unique_lock<std::mutex> lock(positioning_, std::defer_lock);
                if (positioner_)
                    lock.lock();
                const size_t index = next_.fetch_add(1, std::memory_order_relaxed);
                if (index >= plan_.BatchCount())
                    return std::nullopt;
                B_* partial = results_->Acquire(index, reusesSlots_);
                if (!partial)
                    return std::nullopt;
                Claim_ claim{index, plan_.BatchAt(index), partial, nullptr};
                if (positioner_) {
                    AdvancePositioner(claim.batch_.firstPath_);
                    Dal::Detail::BufferCapacitySuspension_ suspension;
                    claim.random_ = positioner_->Clone();
                }
                return claim;
            }
        };
    } // namespace Detail

    // Owns every accepted task future. Construction reserves all future storage,
    // and destruction drains without replacing an exception already in flight.
    class SimulationTaskGroup_ {
        ThreadPool_* pool_;
        size_t taskCount_;
        Vector_<TaskHandle_> futures_;
        size_t consumed_ = 0;
        bool completed_ = false;
#if defined(DAL_ENABLE_AAD_PROFILING)
        AAD::ProfilingTaskSet_ profiles_;
#endif

        static void CaptureCurrentFailure(std::exception_ptr* firstFailure) noexcept {
            if (!*firstFailure)
                *firstFailure = std::current_exception();
        }

        void WaitUntilReady(TaskHandle_& future, std::exception_ptr* firstFailure) noexcept {
            if (!future.valid())
                return;
            try {
                pool_->ActiveWait(future);
            } catch (...) {
                CaptureCurrentFailure(firstFailure);
                try {
                    future.wait();
                } catch (...) {
                    CaptureCurrentFailure(firstFailure);
                }
            }
        }

        static void ConsumeResult(TaskHandle_& future, std::exception_ptr* firstFailure) noexcept {
            if (!future.valid())
                return;
            try {
                static_cast<void>(future.get());
            } catch (...) {
                CaptureCurrentFailure(firstFailure);
            }
        }

        std::exception_ptr Drain() noexcept {
            AAD::ProfilingSpan_ wait(AAD::AADProfilingPhase_::Value_::WAIT);
            std::exception_ptr firstFailure;
            for (auto& future : futures_)
                WaitUntilReady(future, &firstFailure);
            for (auto& future : futures_)
                ConsumeResult(future, &firstFailure);
            completed_ = true;
            return firstFailure;
        }

    public:
        SimulationTaskGroup_(ThreadPool_* pool, size_t taskCount)
            : pool_(pool), taskCount_(taskCount)
#if defined(DAL_ENABLE_AAD_PROFILING)
              ,
              profiles_(taskCount)
#endif
        {
            static_assert(std::is_nothrow_move_constructible_v<TaskHandle_>, "task futures must move without throwing after submission");
            REQUIRE(pool_ != nullptr, "simulation task group requires a thread pool");
            futures_.reserve(taskCount_);
        }

        ~SimulationTaskGroup_() {
            if (!completed_)
                static_cast<void>(Drain());
        }

        SimulationTaskGroup_(const SimulationTaskGroup_&) = delete;
        SimulationTaskGroup_& operator=(const SimulationTaskGroup_&) = delete;
        SimulationTaskGroup_(SimulationTaskGroup_&&) = delete;
        SimulationTaskGroup_& operator=(SimulationTaskGroup_&&) = delete;

        template <class C_> void Spawn(C_&& task) {
            REQUIRE(!completed_, "cannot submit to a completed simulation task group");
            REQUIRE(futures_.size() < taskCount_, "simulation task group submission count exceeds its reservation");
#if defined(DAL_ENABLE_AAD_PROFILING)
            const size_t index = futures_.size();
            TaskHandle_ future = pool_->SpawnTask([this, index, work = std::forward<C_>(task)]() mutable {
                AAD::ProfilingTaskScope_ profile(profiles_, index);
                return work();
            });
#else
            TaskHandle_ future = pool_->SpawnTask(std::forward<C_>(task));
#endif
            futures_.push_back(std::move(future));
            if (auto* observer = Detail::SimulationObserver())
                observer->AfterSubmission();
        }

        void WaitForCapacity(size_t maxPending) {
            REQUIRE(maxPending > 0, "simulation task capacity must be positive");
            if (futures_.size() - consumed_ < maxPending)
                return;
            std::exception_ptr failure;
            auto& future = futures_[consumed_++];
            WaitUntilReady(future, &failure);
            ConsumeResult(future, &failure);
            if (failure)
                std::rethrow_exception(failure);
        }

        void Complete() {
            if (completed_)
                return;
            const std::exception_ptr firstFailure = Drain();
            if (firstFailure)
                std::rethrow_exception(firstFailure);
        }
    };

    namespace Detail {
        inline bool UseSimulationParallelFor(const ThreadPool_* pool, size_t items) noexcept {
            return items > 1 && pool->NumThreads() > 1 && Detail::SimulationObserver() == nullptr && !AAD::ProfilingActive();
        }

        // External callers can run pool tasks while waiting and share the same thread number.
        // Keep one private state per submitted worker, reused only by its own batches.
        template <class State_, class F_> void RunLsmcBatches(const BatchPlan_& plan, const F_& work) {
            auto* pool = ThreadPool_::GetInstance();
            const size_t workers = std::min(pool->NumThreads(), plan.BatchCount());
            std::atomic<size_t> next{0};
            const auto runWorker = [&]() {
                std::unique_ptr<State_> state;
                for (;;) {
                    const size_t index = next.fetch_add(1, std::memory_order_relaxed);
                    if (index >= plan.BatchCount())
                        return true;
                    work(index, plan.BatchAt(index), state);
                }
            };
            if (UseSimulationParallelFor(pool, workers)) {
                pool->ParallelFor(
                    workers,
                    [&](size_t begin, size_t end) {
                        for (size_t i = begin; i < end; ++i)
                            runWorker();
                    },
                    1U);
                return;
            }
            SimulationTaskGroup_ tasks(pool, workers);
            for (size_t i = 0; i < workers; ++i)
                tasks.Spawn(runWorker);
            tasks.Complete();
        }

        template <class F_> void DispatchSimulationWorkers(ThreadPool_* pool, size_t workers, const F_& execWorker) {
            if (UseSimulationParallelFor(pool, workers)) {
                pool->ParallelFor(
                    workers,
                    [&](size_t begin, size_t end) {
                        for (size_t i = begin; i < end; ++i)
                            execWorker();
                    },
                    1U);
                return;
            }
            // Drain accepted tasks before their captured callback leaves scope.
            SimulationTaskGroup_ tasks(pool, workers);
            for (size_t i = 0; i < workers; ++i)
                tasks.Spawn(execWorker);
            tasks.Complete();
        }

        template <class B_, class F_, class R_, class P_>
        void RunChunkWorkers(ThreadPool_* pool,
                             const P_& plan,
                             OrderedChunkResults_<B_>* results,
                             std::unique_ptr<Random_> positioner,
                             const F_& worker,
                             const R_& reduce,
                             size_t positionOffset = 0,
                             bool useSkipTo = false) {
            ChunkDispatcher_<B_, P_> dispatcher(plan, results, std::move(positioner), positionOffset, useSkipTo);
            const size_t workers = std::min(pool->NumThreads(), plan.BatchCount());
            const auto run = [&](const auto& evaluate) {
                while (!results->Cancelled()) {
                    auto claim = dispatcher.Claim();
                    if (!claim)
                        return;
                    evaluate(claim->batch_, claim->partial_, std::move(claim->random_));
                    dispatcher.Publish(claim->index_, reduce);
                }
            };
            const auto execWorker = [&]() {
                try {
                    if (!results->Cancelled())
                        worker(run);
                } catch (...) {
                    results->Cancel();
                    throw;
                }
                return true;
            };
            try {
                DispatchSimulationWorkers(pool, workers, execWorker);
                dispatcher.Complete(reduce);
            } catch (...) {
                results->Cancel();
                throw;
            }
        }

        template <class F_> void RunSimulationBatchesUnpositioned(ThreadPool_* pool, const BatchPlan_& plan, const F_& work) {
            pool->ParallelFor(
                plan.BatchCount(),
                [&](size_t begin, size_t end) {
                    for (size_t index = begin; index < end; ++index)
                        work(index, plan.BatchAt(index), std::unique_ptr<Random_>());
                },
                1U);
        }

        inline std::unique_ptr<Random_> ClonePositionedBatchRng(Random_* positioner, size_t firstPath) {
            positioner->SkipNormalTo(firstPath);
            // Workers do not inherit the caller's request-buffer accounting.
            Dal::Detail::BufferCapacitySuspension_ suspension;
            return positioner->Clone();
        }

        template <class F_>
        void RunSimulationBatchesTaskGroup(ThreadPool_* pool, const BatchPlan_& plan, std::unique_ptr<Random_> positioner, const F_& work) {
            const bool positioned = static_cast<bool>(positioner);
            const size_t capacity = 2 * pool->NumThreads();
            std::atomic<bool> cancelled{false};
            // Drain before destroying work, the positioner or cancellation state.
            SimulationTaskGroup_ tasks(pool, plan.BatchCount());
            try {
                for (size_t index = 0; index < plan.BatchCount(); ++index) {
                    const auto batch = plan.BatchAt(index);
                    std::unique_ptr<Random_> random;
                    if (positioned) {
                        tasks.WaitForCapacity(capacity);
                        if (cancelled.load(std::memory_order_acquire))
                            break;
                        random = ClonePositionedBatchRng(positioner.get(), batch.firstPath_);
                    }
                    tasks.Spawn([&, index, batch, random = std::move(random)]() mutable {
                        if (positioned && cancelled.load(std::memory_order_acquire)) {
                            // Release owned state before the task future becomes ready.
                            random.reset();
                            return true;
                        }
                        try {
                            work(index, batch, std::move(random));
                        } catch (...) {
                            cancelled.store(true, std::memory_order_release);
                            throw;
                        }
                        return true;
                    });
                }
                tasks.Complete();
            } catch (...) {
                cancelled.store(true, std::memory_order_release);
                throw;
            }
        }

        template <class F_>
        void RunSimulationBatches(ThreadPool_* pool, const BatchPlan_& plan, std::unique_ptr<Random_> positioner, const F_& work) {
            if (!positioner && UseSimulationParallelFor(pool, plan.BatchCount())) {
                RunSimulationBatchesUnpositioned(pool, plan, work);
                return;
            }
            RunSimulationBatchesTaskGroup(pool, plan, std::move(positioner), work);
        }
    } // namespace Detail

    template <class P_, class E_>
    AAD::Checkpoint_ InitModel4ParallelAAD(const P_& prd,
                                           AAD::Model_<AAD::Number_>& model,
                                           Scenario_<AAD::Number_>& path,
                                           E_& evaluator,
                                           AAD::RecordingScope_& recording,
                                           AAD::Number_* payoffZero = nullptr) {
        AAD::Rewind(*AAD::Tape());
        for (AAD::Number_* param : model.Parameters())
            PutOnTape(*param);

        for (AAD::Number_& param : evaluator.ConstVarVals())
            PutOnTape(param);

        if (payoffZero)
            PutOnTape(*payoffZero);

        recording.StartRecording();

        if constexpr (std::is_base_of_v<EvalStateCore_<AAD::Number_>, E_>)
            evaluator.InitRecordingConstants();

        model.Init(prd.TimeLine(), prd.DefLine());
        InitializePath(path);

        if constexpr (std::is_base_of_v<PreparedScript_, P_> ||
                      (std::is_base_of_v<ScriptProduct_, P_> && std::is_base_of_v<EvalStateCore_<AAD::Number_>, E_>))
            prd.InitializeHistoricalState(&evaluator);

        return recording.MakeCheckpoint();
    }

    std::unique_ptr<Random_> CreateRNG(const String_& method,
                                       size_t nDim,
                                       bool useBb,
                                       std::optional<uint64_t> scrambleKey = std::nullopt,
                                       const String_& normalPrecision = "Default");

    template <class T_>
    std::unique_ptr<Random_> CreateRNG(const String_& method,
                                       const AAD::Model_<T_>& model,
                                       bool useBb,
                                       std::optional<uint64_t> scrambleKey = std::nullopt,
                                       const String_& normalPrecision = "Default") {
        REQUIRE2(!useBb || model.SupportsBrownianBridge(), "UnsupportedBrownianBridge: model does not support a factor-aware bridge", ScriptError_);
        if (useBb && model.NumFactors() > 1 && model.SimDim() > 0)
            return std::make_unique<FactorBrownianBridge_>(CreateRNG(method, model.SimDim(), false, scrambleKey, normalPrecision),
                                                           model.NumFactors());
        return CreateRNG(method, model.SimDim(), useBb, scrambleKey, normalPrecision);
    }

    namespace Detail {
        template <class P_> String_ NormalPrecision(const P_& product) {
            if constexpr (std::is_base_of_v<PreparedScript_, P_>)
                return product.Simulation().normalPrecision_;
            return "Default";
        }

        template <class T_> void DiagnoseInvalidSimulationPath(const Scenario_<T_>& path) {
            for (const auto& sample : path) {
                REQUIRE2(std::isfinite(Value(sample.spot_)), "InvalidModelPath: non-finite spot", ScriptError_);
                REQUIRE2(std::isfinite(Value(sample.numeraire_)) && Value(sample.numeraire_) > 0.0,
                         "InvalidModelPath: non-finite or nonpositive numeraire", ScriptError_);
                for (const auto& observation : sample.observations_)
                    REQUIRE2(std::isfinite(Value(observation)), "InvalidModelPath: non-finite observation", ScriptError_);
                for (const auto& discount : sample.discounts_)
                    REQUIRE2(std::isfinite(Value(discount)) && Value(discount) > 0.0, "InvalidModelPath: non-finite or nonpositive discount factor",
                             ScriptError_);
            }
        }

        //  An exact BlackScholes model generates into a reusable checked path --
        //  generation and validation fused, deterministic numeraires pre-filled
        //  once -- instead of a generic GeneratePath plus a separate scan
        struct alignas(64) LocalCheckedPaths_ : AAD::BlackScholes_<double>::CheckedPaths_ {
            using AAD::BlackScholes_<double>::CheckedPaths_::CheckedPaths_;
        };
    } // namespace Detail

    template <class T_> FORCE_INLINE void ValidateSimulationPath(const Scenario_<T_>& path) {
        // Only invalid paths enter the diagnostic function and its exception setup.
        if (!AAD::IsValidModelPath(path))
            Detail::DiagnoseInvalidSimulationPath(path);
    }

    namespace Detail {
        template <class T_, class F_> auto WithPathGenerator(const AAD::Model_<T_>& model, const F_& work) {
            if (typeid(model) == typeid(AAD::BlackScholes_<T_>)) {
                const auto& bs = static_cast<const AAD::BlackScholes_<T_>&>(model);
                return work([&](const Vector_<>& gauss, Scenario_<T_>* path) {
                    if (!bs.GeneratePathAndValidate(gauss, path))
                        DiagnoseInvalidSimulationPath(*path);
                });
            }
            return work([&](const Vector_<>& gauss, Scenario_<T_>* path) {
                model.GeneratePath(gauss, path);
                ValidateSimulationPath(*path);
            });
        }

        template <class R_ = double, class S_, class E_, class F_, class O_ = ScalarPayoffCollector_>
        R_ EvaluateDoubleBatch(const AAD::Model_<double>& model,
                               S_* state,
                               E_* evaluator,
                               const PathBatch_& batch,
                               size_t payoffIndex,
                               const F_& evaluate,
                               O_&& objective = {}) {
            if (state->random_)
                state->random_->SkipNormalTo(batch.firstPath_);
            auto run = [&](const auto& generate) {
                R_ aggregate{};
                for (size_t i = 0; i < batch.pathCount_; ++i) {
#if defined(DAL_ENABLE_AAD_PROFILING)
                    AAD::ProfilingSpan_ forward(AAD::AADProfilingPhase_::Value_::PATH_FORWARD);
#endif
                    if (state->random_)
                        state->random_->FillNormal(&state->gauss_);
#if defined(DAL_ENABLE_AAD_PROFILING)
                    const auto& path = generate(state->gauss_);
                    forward.Finish();
                    AAD::ProfilingSpan_ payoff(AAD::AADProfilingPhase_::Value_::PAYOFF);
                    evaluate(path, *evaluator);
                    AAD::CaptureMemoryForProfiling([&] {
                        return AAD::ProfilingMemoryStatistics_{
                            ProfilePathArrays(path),
                            JoinProfileArrays(JoinProfileArrays(ProfileArrays(state->gauss_), ProfileEvaluatorArrays(*evaluator)),
                                              objective.WorkspaceArrays()),
                            {},
                            {}};
                    });
#else
                    evaluate(generate(state->gauss_), *evaluator);
#endif
                    const double value = objective(evaluator->VarVals(), payoffIndex, 0.0);
                    REQUIRE2(std::isfinite(value), "InvalidPayoff: non-finite path value", ScriptError_);
                    aggregate += value;
                }
                return aggregate;
            };
            if (state->bsPaths_) {
                auto& paths = *state->bsPaths_;
                return run([&](const Vector_<>& gauss) -> const Scenario_<>& {
                    if (!paths.Generate(gauss))
                        DiagnoseInvalidSimulationPath(paths.Path());
                    return paths.Path();
                });
            }
            return run([&](const Vector_<>& gauss) -> const Scenario_<>& {
                model.GeneratePath(gauss, &state->path_);
                ValidateSimulationPath(state->path_);
                return state->path_;
            });
        }

        template <class P_> struct DoubleSimulationState_ {
            std::unique_ptr<Random_> random_;
            Vector_<> gauss_;
            Scenario_<> path_;
            std::unique_ptr<LocalCheckedPaths_> bsPaths_;
            Evaluator_<double> evaluator_;
            EvalState_<double> compiledState_;

            DoubleSimulationState_(
                const P_& product, const AAD::Model_<double>& model, const String_& rsg, bool useBb, const String_& normalPrecision = "Default")
                : random_(CreateRNG(rsg, model, useBb, std::nullopt, normalPrecision)), gauss_(model.SimDim()),
                  evaluator_(product.template BuildEvaluator<double>()), compiledState_(product.template BuildEvalState<double>()) {
                if (typeid(model) == typeid(AAD::BlackScholes_<double>))
                    bsPaths_ = std::make_unique<LocalCheckedPaths_>(static_cast<const AAD::BlackScholes_<double>&>(model));
                else {
                    AllocatePath(product.DefLine(), path_);
                    InitializePath(path_);
                }
            }
        };

        // External waiters all report thread zero. Each task borrows one state for all its chunks.
        template <class P_> class DoubleSimulationStatePool_ {
            using State_ = DoubleSimulationState_<P_>;
            const size_t limit_;
            std::mutex mutex_;
            Vector_<std::unique_ptr<State_>> idle_;

        public:
            DoubleSimulationStatePool_(size_t limit, std::unique_ptr<State_> first) : limit_(limit) {
                idle_.reserve(limit_);
                idle_.push_back(std::move(first));
            }

            template <class F_> [[nodiscard]] std::unique_ptr<State_> Acquire(const F_& makeState) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (!idle_.empty()) {
                        auto state = std::move(idle_.back());
                        idle_.pop_back();
                        return state;
                    }
                }
                return makeState();
            }

            void Release(std::unique_ptr<State_> state) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (idle_.size() < limit_)
                    idle_.push_back(std::move(state));
            }
        };

        template <class P_> bool RequiresLsmc(const P_& product) {
            if constexpr (std::is_base_of_v<PreparedScript_, P_>)
                return product.Product().ContainsExercise();
            else
                return false;
        }

        template <class O_, class P_>
        void ValidateMarketIvSimulation(const P_& product, AAD::Model_<double>* model, size_t paths, const String_& rsg) {
            if (auto* market = dynamic_cast<AAD::MarketIvLocalVolModel_*>(model)) {
                if constexpr (!std::is_same_v<O_, ScalarSimulationObjective_>)
                    throw MarketIvLocalVolError_("DerivativeUnavailable", "Prepare", "/risk/model", "passive Price", "weighted objective");
                bool aad = false;
                if constexpr (std::is_base_of_v<PreparedScript_, P_>)
                    aad = product.Simulation().enableAad_;
                market->ValidateRequest(aad, RequiresLsmc(product), product.EvaluationDate(), rsg, ThreadPool_::GetInstance()->NumThreads());
                market->ValidatePaths(paths, rsg);
            }
        }

        template <class P_> void InitializeDoubleSimulation(const P_& product, AAD::Model_<double>* model, bool compiled, bool initialized) {
            if constexpr (std::is_base_of_v<PreparedScript_, P_>)
                REQUIRE2(!product.Simulation().enableAad_ && compiled == product.Simulation().compiled_.value_or(DEFAULT_COMPILED),
                         "UnsupportedExecutionMode: execution differs from preparation", ScriptError_);
            if (!initialized) {
                model->Allocate(product.TimeLine(), product.DefLine());
                model->Init(product.TimeLine(), product.DefLine());
            }
        }

        template <class P_> void ValidateAADHistory(const P_& product) {
            if constexpr (!std::is_base_of_v<PreparedScript_, P_>)
                REQUIRE2(product.PastEvents().empty() || product.EventDates().empty(),
                         "UnsupportedExecutionMode: historical AAD replay requires preparation", ScriptError_);
        }

        template <class P_> void ValidateAADExecution(const P_& product, bool compiled, double eps) {
            if constexpr (std::is_base_of_v<PreparedScript_, P_>)
                REQUIRE2(product.Simulation().enableAad_ && eps == product.Simulation().smooth_ &&
                             compiled == product.Simulation().compiled_.value_or(DEFAULT_COMPILED),
                         "UnsupportedExecutionMode: AAD mode, smoothing, or compiled/tree mode differs from preparation", ScriptError_);
        }

        template <class P_, class O_>
        typename O_::Result_ RunDoubleLsmc(
            const P_& product, AAD::Model_<double>* model, size_t nPaths, const String_& rsg, bool useBb, const ModelData_* modelData = nullptr) {
            if constexpr (std::is_base_of_v<PreparedScript_, P_> && std::is_same_v<O_, ScalarSimulationObjective_>) {
                ASSERT(rsg == product.Simulation().rsg_ && useBb == product.Simulation().useBb_,
                       "LSMC diversion drops the caller's rsg/useBb; preparation is authoritative");
                return MCLsmcSimulation(product, model, nPaths, nullptr, modelData);
            } else
                THROW2("UnsupportedWeightedRisk: EXERCISE requires a separate weighted estimator", ScriptError_);
        }

        template <class P_, class O_> typename O_::Result_ RunAADLsmc(const P_& product, const Handle_<ModelData_>& modelData, size_t nPaths) {
            if constexpr (std::is_base_of_v<PreparedScript_, P_> && std::is_same_v<O_, ScalarSimulationObjective_>)
                return MCLsmcAadSimulation(product, modelData, nPaths);
            else
                THROW2("UnsupportedWeightedRisk: EXERCISE requires a separate weighted estimator", ScriptError_);
        }

        struct AADBatchSettings_ {
            const String_& rsg_;
            bool useBb_;
            int maxNestedIfs_;
            double eps_;
            size_t nPaths_;
            size_t nParams_;
            size_t nConstVars_;
            size_t payoffIndex_;
            String_ normalPrecision_ = "Default";
            bool passiveConstants_ = false;
        };

        struct JitExercise_ {
            const Vector_<ExerciseRegression_>& fits_;
            const Vector_<size_t>& eventToExercise_;
            Vector_<> widths_;
            size_t offset_;
            size_t replicates_ = 1;
            std::optional<int> pricingSeed_;
        };

        bool TryJit(const ScriptProduct_& product, const PreparedScript_* prepared, const AAD::Model_<double>& model,
                    const ModelData_& data, const ScriptCompiled_* program, const AADBatchSettings_& settings,
                    SimResults_* result, const JitExercise_* exercise = nullptr);

        bool TryJitDouble(const ScriptProduct_& product,
                          const PreparedScript_* prepared,
                          const AAD::Model_<double>& model,
                          const ModelData_* data,
                          const ScriptCompiled_* program,
                          const AADBatchSettings_& settings,
                          double* aggregated,
                          AadExecution_* execution = nullptr);

        bool TryJitSecondOrder(const ScriptProduct_& product, const PreparedScript_* prepared, const AAD::Model_<double>& model,
                               const ModelData_& data, const ScriptCompiled_* program, const AADBatchSettings_& settings,
                               const std::vector<size_t>& secondOrderCols, SimResults_* result,
                               const JitExercise_* exercise = nullptr);

        template <class P_, class O_>
        bool TryDoubleScalarJit(const P_& product,
                                const AAD::Model_<double>& mdl,
                                const ModelData_* modelData,
                                const ScriptCompiled_* compiledProduct,
                                size_t nPaths,
                                const String_& rsg,
                                bool useBb,
                                const O_& objective,
                                typename O_::Result_* resultsOut) {
            if constexpr (!std::is_same_v<O_, ScalarSimulationObjective_>) {
                return false;
            } else {
                if (nPaths == 0)
                    return false;
                const PreparedScript_* preparedPtr = nullptr;
                const ScriptProduct_* rawProductPtr = nullptr;
                if constexpr (std::is_base_of_v<PreparedScript_, P_>) {
                    if (product.Simulation().aadEngine_ == "AADET")
                        return false;
                    preparedPtr = &product;
                    rawProductPtr = &product.Product();
                } else {
                    if (DefaultAadEngine() == "AADET")
                        return false;
                    rawProductPtr = &product;
                }
                if (!compiledProduct) {
                    resultsOut->aad_.fallback_ = "Compiled script disabled";
                    return false;
                }
                const ScriptProduct_& rawProduct = *rawProductPtr;
                const AADBatchSettings_ jitSettings{rsg,
                                                    useBb,
                                                    -1,
                                                    0.0,
                                                    nPaths,
                                                    mdl.Parameters().size(),
                                                    rawProduct.ConstVarNames().size(),
                                                    rawProduct.PayOffIdx(),
                                                    NormalPrecision(product)};
                double jitTotal = 0.0;
                if (!TryJitDouble(rawProduct, preparedPtr, mdl, modelData, compiledProduct, jitSettings, &jitTotal, &resultsOut->aad_))
                    return false;
                if (resultsOut->names_.empty()) {
                    auto initialized = objective.MakeResult(Vector::Join(mdl.ParameterLabels(), product.ConstVarNames()));
                    initialized.aad_ = std::move(resultsOut->aad_);
                    *resultsOut = std::move(initialized);
                }
                resultsOut->aggregated_ = jitTotal;
                return true;
            }
        }
    } // namespace Detail

    template <class T_>
    SimResults_ MCSimulation(const ScriptProduct_& product,
                             const Handle_<ModelData_>& modelData,
                             size_t nPaths,
                             const String_& rsg = "sobol",
                             bool useBb = false,
                             std::optional<bool> compiled = DEFAULT_COMPILED,
                             int maxNestedIfs = -1,
                             double eps = 0.01) {
        THROW("not implemented");
    }

    namespace Detail {
        template <class P_, class O_>
        void ExecuteDoubleSimulationWorkers(const P_& product,
                                            AAD::Model_<double>* mdl,
                                            size_t nPaths,
                                            const String_& rsg,
                                            bool useBb,
                                            bool useCompiled,
                                            const ScriptCompiled_* compiledProduct,
                                            const O_& objective,
                                            AAD::ProfilingSpan_* prepare,
                                            typename O_::Result_* results) {
            ThreadPool_* pool = ThreadPool_::GetInstance();
            const size_t nThreads = pool->NumThreads();
            const auto payoffIndex = product.PayOffIdx();
            const auto makeState = [&] { return std::make_unique<DoubleSimulationState_<P_>>(product, *mdl, rsg, useBb, NormalPrecision(product)); };
            auto first = makeState();
            auto positioner = rsg == "irn" && nThreads > 1 && first->random_ ? first->random_->Clone() : nullptr;
            DoubleSimulationStatePool_<P_> states(nThreads, std::move(first));

            const auto worker = [&](const auto& run) {
                AAD::ProfilingSpan_ initialize(AAD::AADProfilingPhase_::Value_::WORKER_INIT);
                auto state = states.Acquire(makeState);
                initialize.Finish();
                run([&](const PathBatch_& batch, auto* partial, std::unique_ptr<Random_> random) {
                    if (random)
                        state->random_ = std::move(random);
                    auto collector = objective.DoubleCollector(partial);
                    auto runPaths = [&](auto& evaluator, const auto& evaluate) {
                        return Detail::EvaluateDoubleBatch(*mdl, state.get(), &evaluator, batch, payoffIndex, evaluate, collector);
                    };
                    if (useCompiled)
                        objective.SetDoubleValue(partial,
                                                 runPaths(state->compiledState_, [&](const auto& p, auto& e) { compiledProduct->Evaluate(p, e); }));
                    else
                        objective.SetDoubleValue(partial, runPaths(state->evaluator_, [&](const auto& p, auto& e) { product.Evaluate(p, e); }));
                });
                states.Release(std::move(state));
            };
            const auto captureResults = [&](const auto& partials) {
#if defined(DAL_ENABLE_AAD_PROFILING)
                AAD::CaptureMemoryForProfiling([&] {
                    return AAD::ProfilingMemoryStatistics_{
                        {}, {}, Detail::JoinProfileArrays(objective.ResultArrays(*results), objective.DoubleArrays(partials)), {}};
                });
#endif
            };
            if constexpr (Detail::HasNumericDoubleBatch_<O_>::value) {
                const Detail::ChunkPlan_ chunks(nPaths);
                Detail::OrderedChunkResults_<typename O_::DoubleBatch_> partials(Detail::MakeDoubleChunkResults(chunks.BatchCount(), objective));
                prepare->Finish();
                Detail::RunChunkWorkers(pool, chunks, &partials, std::move(positioner), worker, [&](const auto& partial) {
                    AAD::ProfilingSpan_ reduce(AAD::AADProfilingPhase_::Value_::REDUCE);
                    objective.AccumulateDouble(results, partial);
                });
                captureResults(partials.Partials());
            } else {
                const BatchPlan_ batchPlan(nPaths, nThreads);
                auto batches = Detail::MakeDoubleBatchResults(batchPlan.BatchCount(), objective);
                prepare->Finish();
                Detail::RunSimulationBatches(pool, batchPlan, std::move(positioner),
                                             [&](size_t index, const PathBatch_& batch, std::unique_ptr<Random_> random) {
                                                 worker([&](const auto& evaluate) { evaluate(batch, &batches[index], std::move(random)); });
                                             });
                AAD::ProfilingSpan_ reduce(AAD::AADProfilingPhase_::Value_::REDUCE);
                captureResults(batches);
                objective.AggregateDouble(results, batches);
            }
        }
    } // namespace Detail

    template <class P_, class O_ = Detail::ScalarSimulationObjective_>
    typename O_::Result_ MCDoubleSimulationWithObjective(const P_& product,
                                                         AAD::Model_<double>* mdl,
                                                         size_t nPaths,
                                                         const String_& rsg,
                                                         bool useBb,
                                                         std::optional<bool> compiled,
                                                         bool initialized = false,
                                                         const O_& objective = {},
                                                         const ModelData_* modelData = nullptr) {
        AAD::ProfilingSpan_ prepare(AAD::AADProfilingPhase_::Value_::PREPARE);
        product.RequireExecutable();
        ValidateRNG(rsg);
        const bool useCompiled = compiled.value_or(DEFAULT_COMPILED);

        Detail::ValidateMarketIvSimulation<O_>(product, mdl, nPaths, rsg);

        if (product.EventDates().empty())
            return objective.MakeResult(Vector::Join(mdl->ParameterLabels(), product.ConstVarNames()));

        Detail::InitializeDoubleSimulation(product, mdl, useCompiled, initialized);
        if (auto* market = dynamic_cast<AAD::MarketIvLocalVolModel_*>(mdl))
            market->PrepareWorkers(ThreadPool_::GetInstance()->NumThreads());
        if (Detail::RequiresLsmc(product)) {
            prepare.Finish();
            return Detail::RunDoubleLsmc<P_, O_>(product, mdl, nPaths, rsg, useBb, modelData);
        }

        std::optional<ScriptCompiled_> compiledStorage;
        const ScriptCompiled_* compiledProduct = nullptr;
        if (useCompiled) {
            if constexpr (Detail::HasCompiledProgram_<P_>::value)
                compiledProduct = &product.CompiledProgram(false);
            else {
                compiledStorage = product.Compile(false);
                compiledProduct = &*compiledStorage;
            }
        }

        auto results = objective.MakeResult(Vector::Join(mdl->ParameterLabels(), product.ConstVarNames()));
        if constexpr (std::is_same_v<O_, Detail::ScalarSimulationObjective_>) {
            const bool jit = Detail::TryDoubleScalarJit(product, *mdl, modelData, compiledProduct, nPaths, rsg, useBb, objective, &results);
            Detail::ReportJit("ScriptMC.Forward", results.aad_);
            if (jit) {
                prepare.Finish();
                return results;
            }
        }
        Detail::ExecuteDoubleSimulationWorkers(product, mdl, nPaths, rsg, useBb, useCompiled, compiledProduct, objective, &prepare, &results);
        return results;
    }

    template <class P_>
    SimResults_ MCDoubleSimulation(const P_& product,
                                   AAD::Model_<double>* model,
                                   size_t nPaths,
                                   const String_& rsg,
                                   bool useBb,
                                   std::optional<bool> compiled,
                                   bool initialized = false,
                                   const ModelData_* modelData = nullptr) {
        return MCDoubleSimulationWithObjective(product, model, nPaths, rsg, useBb, compiled, initialized, Detail::ScalarSimulationObjective_{},
                                               modelData);
    }

    template <>
    inline SimResults_ MCSimulation<double>(const ScriptProduct_& product,
                                            const Handle_<ModelData_>& modelData,
                                            size_t nPaths,
                                            const String_& rsg,
                                            bool useBb,
                                            std::optional<bool> compiled,
                                            int maxNestedIfs,
                                            double eps) {
        AAD::ProfilingSpan_ prepare(AAD::AADProfilingPhase_::Value_::PREPARE);
        product.RequireExecutable();
        auto model = CreateModel<double>(modelData);
        prepare.Finish();
        return MCDoubleSimulation(product, model.get(), nPaths, rsg, useBb, compiled, false, modelData.get());
    }

    namespace Detail {
        template <class P_> bool RequestedPassiveConstants(const P_& product) {
            if constexpr (std::is_same_v<P_, PreparedScript_>)
                return product.Simulation().usePassiveConstants_;
            return false;
        }

        template <class P_, class O_>
        bool AdmitPassiveConstants(const P_& product, const AAD::Model_<double>* model, const String_& rsg, bool useBb) {
            if (!RequestedPassiveConstants(product))
                return false;
            REQUIRE2((std::is_same_v<O_, ScalarSimulationObjective_>), "UnsupportedPassiveConstants: requires the ordinary scalar objective",
                     ScriptError_);
            REQUIRE2(!AAD::Tape()->multi_ && AAD::Tape()->numAdj_ == 1, "UnsupportedPassiveConstants: requires scalar adjoints", ScriptError_);
            REQUIRE2(rsg == "sobol" && !useBb, "UnsupportedPassiveConstants: requires default Sobol without a Brownian bridge", ScriptError_);
            ValidatePassiveConstantModel(model, RequiresLsmc(product));
            return true;
        }

        template <class P_> void ConfigurePassiveConstants(const P_& product, const AADBatchSettings_& settings, AAD::RecordingScope_* recording) {
            const bool passiveConstants = RequestedPassiveConstants(product);
            REQUIRE2(passiveConstants == settings.passiveConstants_, "UnsupportedPassiveConstants: requires scalar ordinary MC entry point",
                     ScriptError_);
            if (passiveConstants) {
                REQUIRE2(!AAD::Tape()->multi_ && AAD::Tape()->numAdj_ == 1,
                         "UnsupportedPassiveConstants: vector adjoints are not admitted for GSR MC", ScriptError_);
                recording->EnablePassiveConstants();
            }
        }

        template <class E_, class R_, class O_>
        void HarvestAADChunk(AAD::Model_<AAD::Number_>* model, E_* evaluator, const AADBatchSettings_& settings, R_* results, const O_& objective) {
            for (size_t j = 0; j < settings.nConstVars_; ++j) {
                auto& input = evaluator->ConstVarVals()[j];
                objective.AccumulateInput(results, j + settings.nParams_, input, settings.nPaths_);
                Adjoint(input) = 0.0;
            }
            for (size_t j = 0; j < settings.nParams_; ++j) {
                auto& input = *model->Parameters()[j];
                objective.AccumulateInput(results, j, input, settings.nPaths_);
                Adjoint(input) = 0.0;
            }
        }

        template <class F_> void GenerateAADPath(Random_* random, Vector_<>* gauss, Scenario_<AAD::Number_>* path, const F_& generate) {
            if (random)
                random->FillNormal(gauss);
            generate(*gauss, path);
        }

        template <class P_, class F_>
        void WithAADWorker(const P_& product,
                           const Handle_<ModelData_>& modelData,
                           const AADBatchSettings_& settings,
                           const ScriptCompiled_* compiledProduct,
                           const F_& work,
                           std::unique_ptr<Random_> random = nullptr,
                           bool positioned = false) {
            AAD::ProfilingSpan_ initialize(AAD::AADProfilingPhase_::Value_::WORKER_INIT);
            AAD::RecordingScope_ recording;
            ConfigurePassiveConstants(product, settings, &recording);
            std::unique_ptr<AAD::Model_<AAD::Number_>> model = CreateModel<AAD::Number_>(modelData);
            model->Allocate(product.TimeLine(), product.DefLine());

            if (!random && !positioned)
                random = CreateRNG(settings.rsg_, *model, settings.useBb_, std::nullopt, settings.normalPrecision_);
            Vector_<> gVec(model->SimDim());

            Scenario_<AAD::Number_> path;
            AllocatePath(product.DefLine(), path);
            InitializePath(path);
            auto runEvaluator = [&](auto& evaluator, const auto& evaluate) {
                AAD::Number_ payoffZero = 0.0;
                const auto checkpoint = InitModel4ParallelAAD(product, *model, path, evaluator, recording, &payoffZero);
                recording.FinishRecording();
                AAD::CaptureTapeForProfiling();
                initialize.Finish();
                const auto evaluateBatch = [&](const PathBatch_& batch, auto* results, auto objective, std::unique_ptr<Random_> positionedRandom) {
                    if (positionedRandom)
                        random = std::move(positionedRandom);
                    if (random)
                        random->SkipNormalTo(batch.firstPath_);
                    double sumValue = 0.0;
                    WithPathGenerator(*model, [&](const auto& generate) {
                        for (size_t i = 0; i < batch.pathCount_; i++) {
                            AAD::ProfilingSpan_ forward(AAD::AADProfilingPhase_::Value_::PATH_FORWARD);
                            recording.Restore(checkpoint);
                            GenerateAADPath(random.get(), &gVec, &path, generate);
                            forward.Finish();
                            AAD::ProfilingSpan_ payoff(AAD::AADProfilingPhase_::Value_::PAYOFF);
                            evaluate(path, evaluator);
                            AAD::Number_ res = objective(evaluator.VarVals(), settings.payoffIndex_, payoffZero);
                            REQUIRE2(std::isfinite(Value(res)), "InvalidPayoff: non-finite path value", ScriptError_);
                            recording.FinishRecording();
                            payoff.Finish();
                            AAD::CaptureTapeForProfiling();
#if defined(DAL_ENABLE_AAD_PROFILING)
                            AAD::CaptureMemoryForProfiling([&] {
                                return AAD::ProfilingMemoryStatistics_{
                                    ProfilePathArrays(path),
                                    JoinProfileArrays(JoinProfileArrays(ProfileArrays(gVec), ProfileEvaluatorArrays(evaluator)),
                                                      objective.WorkspaceArrays()),
                                    {},
                                    {}};
                            });
#endif
                            AAD::ProfilingSpan_ reverse(AAD::AADProfilingPhase_::Value_::REVERSE_SUFFIX);
                            objective.Seed(&res);
                            recording.ReverseSuffix(checkpoint);
                            sumValue += Value(res);
                        }
                    });
                    {
                        AAD::ProfilingSpan_ reverse(AAD::AADProfilingPhase_::Value_::REVERSE_PREFIX);
                        recording.ReversePrefix(checkpoint);
                    }
                    HarvestAADChunk(model.get(), &evaluator, settings, results, objective);
                    Adjoint(payoffZero) = 0.0;
                    results->aggregated_ += sumValue;
                };
                work(evaluateBatch);
            };

            if (compiledProduct != nullptr) {
                EvalState_<AAD::Number_> evalState =
                    product.template BuildEvalState<AAD::Number_>(static_cast<size_t>(std::max(settings.maxNestedIfs_, 0)), settings.eps_);
                runEvaluator(evalState, [&](Scenario_<AAD::Number_>& p, EvalState_<AAD::Number_>& e) { compiledProduct->Evaluate(p, e); });
            } else {
                FuzzyEvaluator_<AAD::Number_> eval = product.template BuildFuzzyEvaluator<AAD::Number_>(settings.maxNestedIfs_, settings.eps_);
                runEvaluator(eval, [&](Scenario_<AAD::Number_>& p, FuzzyEvaluator_<AAD::Number_>& e) { product.Evaluate(p, e); });
            }
            recording.Close();
        }

        template <class P_, class F_>
        void WithAADWorker(const P_& product,
                           const Handle_<ModelData_>& modelData,
                           const AADBatchSettings_& settings,
                           const std::optional<ScriptCompiled_>& compiledProduct,
                           const F_& work,
                           std::unique_ptr<Random_> random = nullptr,
                           bool positioned = false) {
            WithAADWorker(product, modelData, settings, compiledProduct ? &*compiledProduct : nullptr, work, std::move(random), positioned);
        }

        template <class P_, class O_ = ScalarPayoffCollector_, class R_ = SimResults_>
        void EvaluateAADBatch(const P_& product,
                              const Handle_<ModelData_>& modelData,
                              const AADBatchSettings_& settings,
                              const ScriptCompiled_* compiledProduct,
                              const PathBatch_& batch,
                              R_* results,
                              O_ objective = {},
                              std::unique_ptr<Random_> random = nullptr) {
            WithAADWorker(
                product, modelData, settings, compiledProduct, [&](const auto& evaluate) { evaluate(batch, results, std::move(objective), nullptr); },
                std::move(random));
        }

        template <class P_, class O_ = ScalarPayoffCollector_, class R_ = SimResults_>
        void EvaluateAADBatch(const P_& product,
                              const Handle_<ModelData_>& modelData,
                              const AADBatchSettings_& settings,
                              const std::optional<ScriptCompiled_>& compiledProduct,
                              const PathBatch_& batch,
                              R_* results,
                              O_ objective = {},
                              std::unique_ptr<Random_> random = nullptr) {
            EvaluateAADBatch(product, modelData, settings, compiledProduct ? &*compiledProduct : nullptr, batch, results, std::move(objective),
                             std::move(random));
        }

        template <class R_, class B_, class O_> void AccumulateAADResult(R_* result, const B_& batch, const O_& objective) {
            result->aggregated_ += batch.aggregated_;
            for (size_t j = 0; j < result->risks_.size(); ++j)
                result->risks_[j] += batch.risks_[j];
            objective.AccumulateComponents(result, batch);
        }

        template <class R_, class B_, class O_> void AccumulateAADResults(R_* result, const Vector_<B_>& simResults, const O_& objective) {
            for (const auto& batch : simResults)
                AccumulateAADResult(result, batch, objective);
        }

        template <class O_ = ScalarSimulationObjective_>
        typename O_::Result_
        AggregateAADResults(const Vector_<String_>& names, const Vector_<typename O_::Result_>& simResults, const O_& objective = {}) {
            auto rtn = objective.MakeResult(names);
            AccumulateAADResults(&rtn, simResults, objective);
            return rtn;
        }
    } // namespace Detail

    template <class P_, class O_ = Detail::ScalarSimulationObjective_>
    typename O_::Result_ MCAADSimulationWithObjective(const P_& product,
                                                      const Handle_<ModelData_>& modelData,
                                                      size_t nPaths,
                                                      const String_& rsg,
                                                      bool useBb,
                                                      std::optional<bool> compiled,
                                                      int maxNestedIfs,
                                                      double eps,
                                                      const O_& objective = {},
                                                      const String_& rawEngine = DefaultAadEngine()) {
        const auto& engine = [&]() -> const String_& {
            if constexpr (std::is_same_v<P_, PreparedScript_>)
                return product.Simulation().aadEngine_;
            else
                return rawEngine;
        }();
        ValidateAadEngine(engine);
        const AAD::EngineScope_ selected(engine);
        if (modelData)
            RequireMarketIvLocalVolPassive(*modelData, "/simulation/enable_aad");
        AAD::ProfilingSpan_ prepare(AAD::AADProfilingPhase_::Value_::PREPARE);
        product.RequireExecutable();
        ValidateRNG(rsg);
        Detail::ValidateAADHistory(product);
        const bool useCompiled = compiled.value_or(DEFAULT_COMPILED);

        const std::unique_ptr<AAD::Model_<double>> metadataModel = CreateModel<double>(modelData);
        const bool passiveConstants = Detail::AdmitPassiveConstants<P_, O_>(product, metadataModel.get(), rsg, useBb);
        if (product.EventDates().empty())
            return objective.MakeResult(Vector::Join(metadataModel->ParameterLabels(), product.ConstVarNames()));
        Detail::ValidateAADExecution(product, useCompiled, eps);
        if (Detail::RequiresLsmc(product)) {
            prepare.Finish();
            return Detail::RunAADLsmc<P_, O_>(product, modelData, nPaths);
        }

        std::optional<ScriptCompiled_> compiledStorage;
        const ScriptCompiled_* compiledProduct = nullptr;
        if (useCompiled) {
            if constexpr (Detail::HasCompiledProgram_<P_>::value)
                compiledProduct = &product.CompiledProgram(true);
            else {
                compiledStorage = product.Compile(true);
                compiledProduct = &*compiledStorage;
            }
        }

        metadataModel->Allocate(product.TimeLine(), product.DefLine());
        metadataModel->Init(product.TimeLine(), product.DefLine());
        const auto nParams = metadataModel->Parameters().size();
        const auto nConstVars = product.ConstVarNames().size();

        ThreadPool_* pool = ThreadPool_::GetInstance();
        const size_t nThreads = pool->NumThreads();

        const BatchPlan_ batchPlan(nPaths, nThreads);

        auto payoffIndex = product.PayOffIdx();

        auto values = objective.MakeResult(Vector::Join(metadataModel->ParameterLabels(), product.ConstVarNames()));
        const Detail::AADBatchSettings_ settings{
            rsg, useBb, maxNestedIfs, eps, nPaths, nParams, nConstVars, payoffIndex, Detail::NormalPrecision(product), passiveConstants};
        if constexpr (std::is_same_v<O_, Detail::ScalarSimulationObjective_> &&
                      (std::is_same_v<P_, ScriptProduct_> || std::is_same_v<P_, PreparedScript_>)) {
            const PreparedScript_* prepared = nullptr;
            if constexpr (std::is_same_v<P_, PreparedScript_>)
                prepared = &product;
            values.aad_.engine_ = "AADET";
            bool replayed = false;
            if (engine == "JIT") {
                const auto& raw = [&]() -> const ScriptProduct_& {
                    if constexpr (std::is_same_v<P_, PreparedScript_>)
                        return product.Product();
                    else
                        return product;
                }();
                replayed = Detail::TryJit(raw, prepared, *metadataModel, *modelData, compiledProduct, settings, &values);
            }
            Detail::ReportJit("ScriptMC.AAD", values.aad_);
            if (replayed)
                return values;
        }
        auto positioner = rsg == "irn" ? CreateRNG(rsg, *metadataModel, useBb, std::nullopt, settings.normalPrecision_) : nullptr;
        const auto captureResults = [&](const auto& partials) {
#if defined(DAL_ENABLE_AAD_PROFILING)
            AAD::CaptureMemoryForProfiling([&] {
                auto resultArrays = objective.ResultArrays(values);
                for (const auto& result : partials)
                    resultArrays = Detail::JoinProfileArrays(resultArrays, objective.ResultArrays(result));
                return AAD::ProfilingMemoryStatistics_{{}, {}, resultArrays, {}};
            });
#endif
        };
        if constexpr (Detail::HasOrderedAADBatch_<O_>::value) {
            const Detail::ChunkPlan_ chunks(nPaths);
            const size_t capacity =
                Detail::ChunkPartialCapacity(chunks.BatchCount(), Detail::NumericPartialBytes(objective.ResultArrays(values), sizeof(double)));
            Detail::OrderedChunkResults_<typename O_::AADBatch_> partials(
                Detail::MakeSimulationPartials(capacity, [&] { return objective.MakeAADBatch(values.risks_.size()); }));
            prepare.Finish();
            Detail::RunChunkWorkers(
                pool, chunks, &partials, std::move(positioner),
                [&](const auto& run) {
                    Detail::WithAADWorker(
                        product, modelData, settings, compiledProduct,
                        [&](const auto& evaluate) {
                            run([&](const PathBatch_& batch, auto* partial, std::unique_ptr<Random_> random) {
                                evaluate(batch, partial, objective.AADCollector(partial), std::move(random));
                            });
                        },
                        nullptr, rsg == "irn");
                },
                [&](const auto& partial) {
                    AAD::ProfilingSpan_ reduce(AAD::AADProfilingPhase_::Value_::REDUCE);
                    Detail::AccumulateAADResult(&values, partial, objective);
                });
            captureResults(partials.Partials());
        } else {
            auto simResults = Detail::MakeAADBatchResults(nThreads, values, objective);
            prepare.Finish();
            Detail::RunSimulationBatches(pool, batchPlan, std::move(positioner),
                                         [&](size_t, const PathBatch_& batch, std::unique_ptr<Random_> random) {
                                             const size_t threadNum = ThreadPool_::ThreadNum();
                                             Detail::EvaluateAADBatch(product, modelData, settings, compiledProduct, batch, &simResults(threadNum),
                                                                      objective.AADCollector(&simResults(threadNum)), std::move(random));
                                         });
            AAD::ProfilingSpan_ reduce(AAD::AADProfilingPhase_::Value_::REDUCE);
            captureResults(simResults);
            Detail::AccumulateAADResults(&values, simResults, objective);
        }
        return values;
    }

    template <class P_>
    SimResults_ MCAADSimulation(const P_& product,
                                const Handle_<ModelData_>& modelData,
                                size_t nPaths,
                                const String_& rsg,
                                bool useBb,
                                std::optional<bool> compiled,
                                int maxNestedIfs,
                                double eps) {
        return MCAADSimulationWithObjective(product, modelData, nPaths, rsg, useBb, compiled, maxNestedIfs, eps);
    }

    namespace Detail {
        inline SimResults_ MakeSecondOrderResult(const Vector_<String_>& names, const Vector_<String_>& secondOrderNames, bool full = false) {
            SimResults_ result(names);
            result.secondOrderNames_ = secondOrderNames;
            const auto size = secondOrderNames.size();
            REQUIRE2(!full || size > 0, "InvalidSecondOrderInput: full Hessian requires selected inputs", ScriptError_);
            result.secondOrderRisks_.Resize(full ? size * size : size);
            for (size_t i = 0; i < secondOrderNames.size(); ++i)
                result.secondOrderResults_[secondOrderNames[i]] = i;
            return result;
        }

        inline void FinishHessian(bool full, SimResults_* result) {
            if (!full)
                return;
            const auto size = result->secondOrderNames_.size();
            result->hessian_ = std::move(result->secondOrderRisks_);
            result->secondOrderRisks_.Resize(size);
            for (size_t i = 0; i < size; ++i)
                result->secondOrderRisks_[i] = result->hessian_[i * size + i];
        }

        template <class C_> void CollectCurvatures(const Matrix_<>& products, const C_& axes, Vector_<>* values) {
            const size_t width = values->size() == axes.size() ? 1 : axes.size();
            for (size_t row = 0; row < axes.size(); ++row)
                for (size_t col = 0; col < width; ++col)
                    (*values)[row * width + col] = products(static_cast<int>(row), static_cast<int>(axes[width == 1 ? row : col]));
        }

        inline Matrix_<> SecondOrderDirections(const Vector_<String_>& names, const Vector_<String_>& selected) {
            Matrix_<> directions(static_cast<int>(selected.size()), static_cast<int>(names.size()), 0.0);
            Vector_<bool> used(names.size(), false);
            for (int row = 0; row < directions.Rows(); ++row) {
                const auto& name = selected[row];
                const auto it = std::find(names.begin(), names.end(), name);
                REQUIRE2(it != names.end(), "InvalidSecondOrderInput: unknown parameter '" + name + "'", ScriptError_);
                const size_t column = static_cast<size_t>(it - names.begin());
                REQUIRE2(!used[column], "InvalidSecondOrderInput: duplicate parameter '" + name + "'", ScriptError_);
                used[column] = true;
                directions(row, static_cast<int>(column)) = 1.0;
            }
            return directions;
        }

        template <class P_> size_t SecondOrderNestedIfs(const P_& product) { return product.MaxNestedIfs(); }

        template <class P_>
        AAD::ForwardOverReverseResult_ EvaluateSecondOrderBatch(const P_& product,
                                                                const Handle_<ModelData_>& modelData,
                                                                const MonteCarloSettings_& settings,
                                                                const PathBatch_& batch,
                                                                const Vector_<>& point,
                                                                const Matrix_<>& directions,
                                                                size_t modelParameters) {
            const auto function = [&](AAD::RecordingScope_*, const Vector_<AAD::ForwardOverReverseNumber_>& inputs) {
                using Dual = AAD::ForwardOverReverseNumber_;
                auto model = CreateModel<Dual>(modelData);
                REQUIRE2(model->Parameters().size() == modelParameters, "InvalidSecondOrderInput: model parameter count changed", ScriptError_);
                for (size_t i = 0; i < modelParameters; ++i)
                    *model->Parameters()[i] = inputs[i];
                model->Allocate(product.TimeLine(), product.DefLine());
                model->Init(product.TimeLine(), product.DefLine());
                auto random = CreateRNG(settings.rsg_, *model, settings.useBb_, std::nullopt, Detail::NormalPrecision(product));
                Vector_<> gauss(model->SimDim());
                Scenario_<Dual> path;
                AllocatePath(product.DefLine(), path);
                InitializePath(path);
                auto evaluator = product.template BuildEvalState<Dual>(Detail::SecondOrderNestedIfs(product), settings.smooth_);
                for (size_t i = modelParameters; i < inputs.size(); ++i)
                    evaluator.ConstVarVals()[i - modelParameters] = inputs[i];
                if constexpr (std::is_base_of_v<PreparedScript_, P_>)
                    product.InitializeHistoricalState(&evaluator);
                evaluator.InitRecordingConstants();
                std::optional<ScriptCompiled_> compiledStorage;
                const ScriptCompiled_* program = nullptr;
                if constexpr (Detail::HasCompiledProgram_<P_>::value)
                    program = &product.CompiledProgram(true);
                else {
                    compiledStorage = product.Compile(true);
                    program = &*compiledStorage;
                }
                if (random)
                    random->SkipNormalTo(batch.firstPath_);
                Dual sum(0.0);
                for (size_t i = 0; i < batch.pathCount_; ++i) {
                    if (random)
                        random->FillNormal(&gauss);
                    model->GeneratePath(gauss, &path);
                    ValidateSimulationPath(path);
                    program->Evaluate(path, evaluator);
                    const auto& payoff = evaluator.VarVals()[product.PayOffIdx()];
                    REQUIRE2(std::isfinite(AAD::Value(payoff)), "InvalidPayoff: non-finite path value", ScriptError_);
                    sum += payoff;
                }
                return sum;
            };
            AAD::ForwardOverReverseRequest_ request;
            request.directions_ = directions;
            return AAD::EvaluateForwardOverReverse(function, point, request);
        }

        template <class P_>
        void ValidateSecondOrderSimulation(const P_& product, size_t nPaths, const MonteCarloSettings_& settings) {
            product.RequireExecutable();
            ValidateAADHistory(product);
            REQUIRE2(nPaths > 0, "InvalidPathCount: number of paths must be positive", ScriptError_);
            REQUIRE2(settings.compiled_.value_or(DEFAULT_COMPILED), "UnsupportedSecondOrder: compiled evaluation is required", ScriptError_);
            REQUIRE2(!settings.usePassiveConstants_, "UnsupportedSecondOrder: passive constants are not available", ScriptError_);
        }
        inline std::vector<size_t> SecondOrderColumns(const Matrix_<>& directions) {
            std::vector<size_t> cols(static_cast<size_t>(directions.Rows()), 0);
            for (int row = 0; row < directions.Rows(); ++row)
                for (int col = 0; col < directions.Cols(); ++col)
                    if (directions(row, col) == 1.0)
                        cols[static_cast<size_t>(row)] = static_cast<size_t>(col);
            return cols;
        }

        template <class P_>
        bool TrySecondOrderJitSimulation(const P_& product,
                                         const AAD::Model_<double>& metadata,
                                         const Handle_<ModelData_>& modelData,
                                         size_t nPaths,
                                         const MonteCarloSettings_& settings,
                                         const Matrix_<>& directions,
                                         SimResults_* values) {
            if (settings.aadEngine_ != "JIT" || !modelData)
                return false;
            const PreparedScript_* preparedPtr = nullptr;
            const ScriptProduct_* rawPtr = nullptr;
            std::optional<ScriptCompiled_> compiledStorage;
            const ScriptCompiled_* program = nullptr;
            if constexpr (std::is_base_of_v<PreparedScript_, P_>) {
                preparedPtr = &product;
                rawPtr = &product.Product();
                program = &product.CompiledProgram(true);
            } else {
                rawPtr = &product;
                compiledStorage = product.Compile(true);
                program = &*compiledStorage;
            }
            if (rawPtr->ContainsExercise())
                return false;
            const auto cols = SecondOrderColumns(directions);
            const AADBatchSettings_ jitSettings{settings.rsg_,
                                                settings.useBb_,
                                                static_cast<int>(SecondOrderNestedIfs(product)),
                                                settings.smooth_,
                                                nPaths,
                                                metadata.Parameters().size(),
                                                rawPtr->ConstVarNames().size(),
                                                rawPtr->PayOffIdx(),
                                                NormalPrecision(product)};
            return TryJitSecondOrder(*rawPtr, preparedPtr, metadata, *modelData, program, jitSettings, cols, values);
        }
    } // namespace Detail

    template <class P_>
    SimResults_ MCSecondOrderSimulation(const P_& product,
                                        const Handle_<ModelData_>& modelData,
                                        size_t nPaths,
                                        const MonteCarloSettings_& settings) {
        const AAD::EngineScope_ selected(settings.aadEngine_);
        Detail::ValidateSecondOrderSimulation(product, nPaths, settings);
        const auto metadata = CreateModel<double>(modelData);
        const auto names = Vector::Join(metadata->ParameterLabels(), product.ConstVarNames());
        const auto directions = Detail::SecondOrderDirections(names, settings.secondOrderInputs_);
        auto values = Detail::MakeSecondOrderResult(names, settings.secondOrderInputs_, settings.fullHessian_);
        if (product.EventDates().empty()) {
            Detail::FinishHessian(settings.fullHessian_, &values);
            return values;
        }
        metadata->Allocate(product.TimeLine(), product.DefLine());
        metadata->Init(product.TimeLine(), product.DefLine());
        values.aad_.engine_ = "AADET";
        const bool jit = Detail::TrySecondOrderJitSimulation(product, *metadata, modelData, nPaths, settings, directions, &values);
        Detail::ReportJit("ScriptMC.SecondOrder", values.aad_);
        if (jit) {
            Detail::FinishHessian(settings.fullHessian_, &values);
            return values;
        }
        Vector_<> point;
        point.reserve(names.size());
        for (const auto* parameter : metadata->Parameters())
            point.push_back(*parameter);
        const auto initial = product.template BuildEvalState<double>();
        point.Append(initial.ConstVarVals());
        const size_t modelParameters = metadata->Parameters().size();
        const auto axes = Detail::SecondOrderColumns(directions);
        const BatchPlan_ plan(nPaths, 1);
        using Partial = Detail::WeightedAADBatchValues_;
        const size_t capacity = Detail::ChunkPartialCapacity(
            plan.BatchCount(), Detail::NumericPartialBytes(Detail::ProfileArrays(values.risks_, values.secondOrderRisks_), sizeof(double)));
        Detail::OrderedChunkResults_<Partial> partials(
            Detail::MakeSimulationPartials(capacity, [&] { return Partial(values.risks_.size(), values.secondOrderRisks_.size()); }));
        Detail::RunChunkWorkers(
            ThreadPool_::GetInstance(), plan, &partials, nullptr,
            [&](const auto& run) {
                run([&](const PathBatch_& batch, Partial* partial, std::unique_ptr<Random_>) {
                    const auto evaluated = Detail::EvaluateSecondOrderBatch(product, modelData, settings, batch, point, directions, modelParameters);
                    partial->aggregated_ = evaluated.Value();
                    partial->risks_ = evaluated.Gradient();
                    Detail::CollectCurvatures(evaluated.HessianProducts(), axes, &partial->componentSums_);
                });
            },
            [&](const Partial& partial) {
                values.aggregated_ += partial.aggregated_;
                values.risks_ += partial.risks_;
                values.secondOrderRisks_ += partial.componentSums_;
            });
        const double divisor = static_cast<double>(nPaths);
        const auto normalize = [divisor](double value) { return value / divisor; };
        std::transform(values.risks_.begin(), values.risks_.end(), values.risks_.begin(), normalize);
        std::transform(values.secondOrderRisks_.begin(), values.secondOrderRisks_.end(), values.secondOrderRisks_.begin(), normalize);
        Detail::FinishHessian(settings.fullHessian_, &values);
        return values;
    }

    SimResults_
    MCSecondOrderSimulation(const PreparedScript_& product, const Handle_<ModelData_>& modelData, size_t nPaths, const MonteCarloSettings_& settings);

    struct AmcPvStats_;
    SimResults_ MCCashflowSimulation(const ScriptProductData_& product,
                                     const Handle_<ModelData_>& modelData,
                                     size_t nPaths,
                                     const ScriptValuationSettings_& valuation,
                                     const MonteCarloSettings_& simulation,
                                     const ScriptProductSettings_& contract = {},
                                     LsmcDiagnostics_* diagnostics = nullptr,
                                     Vector_<AmcPvStats_>* pvDiagnostics = nullptr,
                                     const std::function<void(const PreparedScript_&)>& onPrepared = {});

    template <class T_>
    SimResults_ MCSimulation(const ScriptProduct_& product,
                             const Handle_<ModelData_>& modelData,
                             size_t nPaths,
                             const MonteCarloSettings_& settings) {
        ValidateAadEngine(settings.aadEngine_);
        REQUIRE2(!settings.fullHessian_ || !settings.secondOrderInputs_.empty(), "InvalidSecondOrderInput: full Hessian requires selected inputs",
                 ScriptError_);
        if (!settings.secondOrderInputs_.empty()) {
            REQUIRE2((!std::is_same_v<T_, double>), "UnsupportedExecutionMode: second-order risk requires AAD evaluation", ScriptError_);
            return MCSecondOrderSimulation(product, modelData, nPaths, settings);
        }
        if constexpr (std::is_same_v<T_, AAD::Number_>)
            return MCAADSimulationWithObjective(product, modelData, nPaths, settings.rsg_, settings.useBb_, settings.compiled_,
                                                static_cast<int>(product.MaxNestedIfs()), settings.smooth_, Detail::ScalarSimulationObjective_{},
                                                settings.aadEngine_);
        const AAD::EngineScope_ selected(settings.aadEngine_);
        return MCSimulation<T_>(product, modelData, nPaths, settings.rsg_, settings.useBb_, settings.compiled_,
                                static_cast<int>(product.MaxNestedIfs()), settings.smooth_);
    }

    template <>
    inline SimResults_ MCSimulation<AAD::Number_>(const ScriptProduct_& product,
                                                  const Handle_<ModelData_>& modelData,
                                                  size_t nPaths,
                                                  const String_& rsg,
                                                  bool useBb,
                                                  std::optional<bool> compiled,
                                                  int maxNestedIfs,
                                                  double eps) {
        return MCAADSimulation(product, modelData, nPaths, rsg, useBb, compiled, maxNestedIfs, eps);
    }
    template <class T_>
    SimResults_ MCSimulation(const PreparedScript_& prepared,
                             const Handle_<ModelData_>& modelData,
                             size_t nPaths,
                             const String_& rsg = "sobol",
                             bool useBb = false,
                             std::optional<bool> compiled = DEFAULT_COMPILED,
                             int maxNestedIfs = -1,
                             double eps = 0.01) {
        if (modelData && (!std::is_same_v<T_, double> || prepared.Simulation().enableAad_))
            RequireMarketIvLocalVolPassive(*modelData, "/simulation/enable_aad");
        AAD::ProfilingSpan_ prepare(AAD::AADProfilingPhase_::Value_::PREPARE);
        prepared.RequireExecutable();
        REQUIRE2(nPaths > 0, "InvalidPathCount: number of paths must be positive", ScriptError_);
        ValidateRNG(rsg);
        REQUIRE2((prepared.AllExpired() || prepared.Simulation().enableAad_ == !std::is_same_v<T_, double>),
                 "UnsupportedExecutionMode: evaluation mode differs from preparation", ScriptError_);
        if constexpr (!std::is_same_v<T_, double>) {
            prepare.Finish();
            return MCAADSimulation(prepared, modelData, nPaths, rsg, useBb, compiled, maxNestedIfs, eps);
        }
        auto model = CreateModel<double>(modelData);
        Detail::ValidateMarketIvSimulation<Detail::ScalarSimulationObjective_>(prepared, model.get(), nPaths, rsg);
        if (prepared.AllExpired())
            return SimResults_(Vector::Join(model->ParameterLabels(), prepared.Product().ConstVarNames()));
        prepare.Finish();
        return MCDoubleSimulation(prepared, model.get(), nPaths, rsg, useBb, compiled, false, modelData.get());
    }

    template <class T_>
    SimResults_ MCSimulation(const ScriptProductData_& data,
                             const Handle_<ModelData_>& modelData,
                             size_t nPaths,
                             const ScriptValuationSettings_& settings = {},
                             const MonteCarloSettings_& simulation = {},
                             const Handle_<MarketFixingSnapshot_>& snapshot = {},
                             const ScriptProductSettings_& contract = {}) {
        AAD::ProfilingSpan_ prepare(AAD::AADProfilingPhase_::Value_::PREPARE);
        auto execution = simulation;
        const auto valuation = ResolveValuationSettings(settings, snapshot);
        const auto& modelCopy = modelData;
        REQUIRE2(nPaths > 0, "InvalidPathCount: number of paths must be positive", ScriptError_);
        ValidateRNG(execution.rsg_);
        execution.enableAad_ = !std::is_same_v<T_, double> || execution.enableAad_;
        if (execution.enableAad_ && modelCopy)
            RequireMarketIvLocalVolPassive(*modelCopy, "/simulation/enable_aad");
        REQUIRE2((!std::is_same_v<T_, double> || !execution.enableAad_), "UnsupportedExecutionMode: double simulation requested AAD", ScriptError_);
        if (data.HasAmcSource()) {
            prepare.Finish();
            return MCCashflowSimulation(data, modelCopy, nPaths, valuation, execution, contract);
        }
        auto model = CreateModel<double>(modelCopy);
        if (auto* market = dynamic_cast<AAD::MarketIvLocalVolModel_*>(model.get()))
            market->ValidatePaths(nPaths, execution.rsg_);
        const auto prepared = PrepareScript(data, model.get(), valuation, execution, {}, contract);
        prepare.Finish();
        if constexpr (!std::is_same_v<T_, double>) {
            if (!execution.secondOrderInputs_.empty())
                return MCSecondOrderSimulation(prepared, modelCopy, nPaths, execution);
            return MCAADSimulation(prepared, modelCopy, nPaths, execution.rsg_, execution.useBb_, execution.compiled_, -1, execution.smooth_);
        } else {
            REQUIRE2(execution.secondOrderInputs_.empty(), "UnsupportedExecutionMode: second-order risk requires AAD evaluation", ScriptError_);
        }
        return MCDoubleSimulation(prepared, model.get(), nPaths, execution.rsg_, execution.useBb_, execution.compiled_, true, modelCopy.get());
    }
} // namespace Dal::Script
