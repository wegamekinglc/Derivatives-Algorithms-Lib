#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include <dal/concurrency/threadpool.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/amcpolicy_internal.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        struct RunningStats_ {
            size_t count_ = 0;
            double mean_ = 0.0;
            double m2_ = 0.0;

            void Add(double x) {
                ++count_;
                const double delta = x - mean_;
                mean_ += delta / static_cast<double>(count_);
                m2_ += delta * (x - mean_);
            }

            void MergeFrom(const RunningStats_& other) {
                if (other.count_ == 0)
                    return;
                if (count_ == 0) {
                    *this = other;
                    return;
                }
                const size_t total = count_ + other.count_;
                const double delta = other.mean_ - mean_;
                const double nA = static_cast<double>(count_);
                const double nB = static_cast<double>(other.count_);
                const double nT = static_cast<double>(total);
                mean_ += delta * (nB / nT);
                m2_ += other.m2_ + delta * delta * (nA * nB / nT);
                count_ = total;
            }

            [[nodiscard]] double StdError() const {
                if (count_ < 2)
                    return 0.0;
                const double var = std::max(0.0, m2_ / static_cast<double>(count_ - 1));
                return std::sqrt(var / static_cast<double>(count_));
            }
        };

        Script::ExerciseRegression_ FitStateRegression(const Vector_<Vector_<>>& statesByFactor,
                                                       const Vector_<>& targets,
                                                       const Vector_<char>& included,
                                                       size_t nFactors,
                                                       int degree) {
            if (nFactors == 1)
                return Script::SolveExerciseRegression(statesByFactor[0], targets, included, degree);
            Script::MultivariateRegressionRows_ rows;
            rows.n_ = targets.size();
            rows.nFeatures_ = nFactors;
            rows.targets_ = targets.empty() ? nullptr : &targets[0];
            rows.included_ = included.empty() ? nullptr : &included[0];
            for (size_t f = 0; f < nFactors; ++f)
                rows.features_[f] = statesByFactor[f].empty() ? nullptr : &statesByFactor[f][0];
            return Script::SolveMultivariateExerciseRegression(rows, degree);
        }

        double PredictStateRegression(const Script::ExerciseRegression_& reg, const double* state, size_t nFactors) {
            if (nFactors == 1)
                return Script::RegressionPredict(reg, state[0]);
            std::array<double, 3> features{0.0, 0.0, 0.0};
            for (size_t f = 0; f < nFactors; ++f)
                features[f] = state[f];
            return Script::RegressionPredict(reg, features);
        }

        using TrainedBermudanPolicy_ = Detail::TrainedBermudanPolicy_;

        Vector_<Date_> CollectBermudanDates(const BermudanSwaptionSpec_& spec, const Vector_<Date_>& obsDates, const Date_& valDate) {
            Vector_<Date_> dates = CollectRequiredSimulationDates(spec.underlyingSwaps_, obsDates, valDate);
            for (const auto& d : spec.exerciseDates_)
                dates.push_back(d);
            std::sort(dates.begin(), dates.end());
            dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
            return dates;
        }

        struct TrainingSamples_ {
            Vector_<Vector_<Vector_<>>> exStates_;
            Vector_<Vector_<>> exLogN_;
            Vector_<Vector_<>> exIntrinsic_;
            Vector_<Vector_<Vector_<>>> obsStates_;
            Vector_<Vector_<>> obsLogN_;
        };

        void AllocateObsSampleStorage(const Vector_<bool>& needObsState, size_t nFactors, size_t nTrain, TrainingSamples_* samples) {
            const size_t nObs = needObsState.size();
            samples->obsStates_.Resize(nObs);
            samples->obsLogN_.Resize(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                if (!needObsState[o])
                    continue;
                samples->obsStates_[o].Resize(nFactors);
                for (size_t f = 0; f < nFactors; ++f)
                    samples->obsStates_[o][f].Resize(nTrain);
                samples->obsLogN_[o].Resize(nTrain);
            }
        }

        void CopyTrainingChunkSamples(const GsrPathChunk_& chunk,
                                      const Vector_<>& exMtmBuf,
                                      const Vector_<size_t>& exSimIdx,
                                      const Vector_<size_t>& obsSimIdx,
                                      const Vector_<bool>& needObsState,
                                      size_t offset,
                                      size_t nFactors,
                                      TrainingSamples_* samples) {
            const size_t nEx = exSimIdx.size();
            const size_t nObs = obsSimIdx.size();
            for (size_t p = 0; p < chunk.pathCount_; ++p) {
                const size_t gp = offset + p;
                for (size_t j = 0; j < nEx; ++j) {
                    const double* st = chunk.State(p, exSimIdx[j]);
                    for (size_t f = 0; f < nFactors; ++f)
                        samples->exStates_[j][f][gp] = st[f];
                    samples->exLogN_[j][gp] = chunk.LogNumeraire(p, exSimIdx[j]);
                    samples->exIntrinsic_[j][gp] = exMtmBuf[(p * nEx + j) * nEx + j];
                }
                for (size_t o = 0; o < nObs; ++o) {
                    if (!needObsState[o])
                        continue;
                    const double* st = chunk.State(p, obsSimIdx[o]);
                    for (size_t f = 0; f < nFactors; ++f)
                        samples->obsStates_[o][f][gp] = st[f];
                    samples->obsLogN_[o][gp] = chunk.LogNumeraire(p, obsSimIdx[o]);
                }
            }
        }

        void UpdateOptDiscForExerciseStep(const TrainingSamples_& samples,
                                          size_t exIdx,
                                          size_t nTrain,
                                          size_t nFactors,
                                          const Script::ExerciseRegression_& reg,
                                          Vector_<>* optDisc) {
            std::array<double, 3> stBuf{0.0, 0.0, 0.0};
            for (size_t p = 0; p < nTrain; ++p) {
                const double u = samples.exIntrinsic_[exIdx][p];
                if (u <= 0.0)
                    continue;
                for (size_t f = 0; f < nFactors; ++f)
                    stBuf[f] = samples.exStates_[exIdx][f][p];
                const double cont = std::max(0.0, PredictStateRegression(reg, stBuf.data(), nFactors));
                if (u > cont)
                    (*optDisc)[p] = u * std::exp(-samples.exLogN_[exIdx][p]);
            }
        }

        void RunBackwardExerciseInduction(const TrainingSamples_& samples,
                                          size_t nEx,
                                          size_t nTrain,
                                          size_t nFactors,
                                          int degree,
                                          TrainedBermudanPolicy_* policy,
                                          Vector_<Vector_<>>* optDiscFrom) {
            *optDiscFrom = Vector_<Vector_<>>(nEx, Vector_<>(nTrain, 0.0));
            Vector_<> optDisc(nTrain, 0.0);
            const size_t last = nEx - 1;
            for (size_t p = 0; p < nTrain; ++p)
                optDisc[p] = std::max(0.0, samples.exIntrinsic_[last][p]) * std::exp(-samples.exLogN_[last][p]);
            (*optDiscFrom)[last] = optDisc;

            Vector_<> targets(nTrain, 0.0);
            Vector_<char> included(nTrain, 0);
            for (size_t j = nEx - 1; j-- > 0;) {
                size_t nItm = 0;
                for (size_t p = 0; p < nTrain; ++p) {
                    targets[p] = std::exp(samples.exLogN_[j][p]) * optDisc[p];
                    const bool itm = samples.exIntrinsic_[j][p] > 0.0;
                    included[p] = itm ? 1 : 0;
                    nItm += itm ? 1 : 0;
                }
                if (nItm < 20)
                    std::fill(included.begin(), included.end(), 1);
                policy->exerciseRegressions_[j] = FitStateRegression(samples.exStates_[j], targets, included, nFactors, degree);
                UpdateOptDiscForExerciseStep(samples, j, nTrain, nFactors, policy->exerciseRegressions_[j], &optDisc);
                (*optDiscFrom)[j] = optDisc;
            }
        }

        size_t FirstExerciseAfter(const Vector_<Date_>& exerciseDates, const Date_& obsDate) {
            size_t jNext = 0;
            while (jNext < exerciseDates.size() && exerciseDates[jNext] <= obsDate)
                ++jNext;
            return jNext;
        }

        void FitObsValueRegressions(const TrainingSamples_& samples,
                                    const Vector_<Vector_<>>& optDiscFrom,
                                    const Vector_<Date_>& exerciseDates,
                                    const Vector_<Date_>& obsDates,
                                    const Date_& valDate,
                                    size_t nTrain,
                                    size_t nFactors,
                                    int degree,
                                    TrainedBermudanPolicy_* policy) {
            Vector_<> targets(nTrain, 0.0);
            Vector_<char> allIncluded(nTrain, 1);
            for (size_t o = 0; o < obsDates.size(); ++o) {
                const size_t jNext = FirstExerciseAfter(exerciseDates, obsDates[o]);
                if (jNext >= exerciseDates.size())
                    continue;
                if (obsDates[o] == valDate) {
                    double sum = 0.0;
                    for (size_t p = 0; p < nTrain; ++p)
                        sum += optDiscFrom[jNext][p];
                    policy->constantObsValues_[o] = sum / static_cast<double>(nTrain);
                    continue;
                }
                for (size_t p = 0; p < nTrain; ++p)
                    targets[p] = std::exp(samples.obsLogN_[o][p]) * optDiscFrom[jNext][p];
                policy->obsRegressions_[o] = FitStateRegression(samples.obsStates_[o], targets, allIncluded, nFactors, degree);
                policy->hasObsRegression_[o] = true;
            }
        }

        void PopulateTrainingSamples(const GsrPathEngine_& trainEngine,
                                     const LinearRevaluator_& exReval,
                                     const Vector_<size_t>& exSimIdx,
                                     const Vector_<size_t>& obsSimIdx,
                                     const Vector_<bool>& needObsState,
                                     size_t nTrain,
                                     size_t chunkSize,
                                     TrainingSamples_* samples) {
            const size_t nFactors = trainEngine.NumFactors();
            const size_t nChunks = (nTrain + chunkSize - 1) / chunkSize;
            const auto runRange = [&](size_t begin, size_t end) {
                GsrPathChunk_ chunk;
                Vector_<> exMtmBuf;
                for (size_t c = begin; c < end; ++c) {
                    const size_t offset = c * chunkSize;
                    const size_t batch = std::min(chunkSize, nTrain - offset);
                    trainEngine.GenerateChunk(offset, batch, &chunk);
                    exReval.EvaluateChunk(chunk, &exMtmBuf);
                    CopyTrainingChunkSamples(chunk, exMtmBuf, exSimIdx, obsSimIdx, needObsState, offset, nFactors, samples);
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
        }

        template <class ModelDataT_>
        TrainedBermudanPolicy_ TrainBermudanPolicy(const ModelDataT_& model,
                                                   const BermudanSwaptionSpec_& spec,
                                                   const XvaEvaluationConfig_& config) {
            const Date_ valDate = config.clockGrid_.valuationDate_;
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nEx = spec.exerciseDates_.size();
            const size_t nObs = obsDates.size();
            const size_t nTrain = spec.trainingPaths_;

            XvaSimulationSettings_ trainSim{nTrain, std::min(nTrain, std::max<size_t>(config.simulation_.chunkSize_, 1024)), 0, spec.trainingRsg_,
                                            config.simulation_.seed_ + spec.trainingSeedOffset_};
            const GsrPathEngine_ trainEngine(model, CollectBermudanDates(spec, obsDates, valDate), trainSim, config.paymentBoundary_);
            const size_t nFactors = trainEngine.NumFactors();
            REQUIRE(nFactors >= 1 && nFactors <= 3, "UnsupportedBermudanFactors: AMC exposure supports 1 to 3 GSR factors");
            const int degree = nFactors == 1 ? spec.basisDegree_ : std::min(spec.basisDegree_, 3);
            const LinearRevaluator_ exReval(trainEngine, spec.underlyingSwaps_, spec.exerciseDates_, config.paymentBoundary_);

            Vector_<size_t> exSimIdx(nEx, 0), obsSimIdx(nObs, 0);
            Vector_<bool> needObsState(nObs, false);
            for (size_t j = 0; j < nEx; ++j)
                exSimIdx[j] = trainEngine.DateIndex(spec.exerciseDates_[j]);
            for (size_t o = 0; o < nObs; ++o) {
                obsSimIdx[o] = trainEngine.DateIndex(obsDates[o]);
                needObsState[o] = obsDates[o] > valDate && obsDates[o] < spec.exerciseDates_.back();
            }

            TrainingSamples_ samples;
            samples.exStates_ = Vector_<Vector_<Vector_<>>>(nEx, Vector_<Vector_<>>(nFactors, Vector_<>(nTrain, 0.0)));
            samples.exLogN_ = Vector_<Vector_<>>(nEx, Vector_<>(nTrain, 0.0));
            samples.exIntrinsic_ = Vector_<Vector_<>>(nEx, Vector_<>(nTrain, 0.0));
            AllocateObsSampleStorage(needObsState, nFactors, nTrain, &samples);
            PopulateTrainingSamples(trainEngine, exReval, exSimIdx, obsSimIdx, needObsState, nTrain, trainSim.chunkSize_, &samples);

            TrainedBermudanPolicy_ policy;
            policy.trainingPaths_ = nTrain;
            policy.exerciseRegressions_.Resize(nEx);
            policy.hasObsRegression_ = Vector_<bool>(nObs, false);
            policy.obsRegressions_.Resize(nObs);
            policy.constantObsValues_.Resize(nObs);

            Vector_<Vector_<>> optDiscFrom;
            RunBackwardExerciseInduction(samples, nEx, nTrain, nFactors, degree, &policy, &optDiscFrom);
            double t0Sum = 0.0;
            for (size_t p = 0; p < nTrain; ++p)
                t0Sum += optDiscFrom[0][p];
            policy.t0HolderOptionValue_ = t0Sum / static_cast<double>(nTrain);
            FitObsValueRegressions(samples, optDiscFrom, spec.exerciseDates_, obsDates, valDate, nTrain, nFactors, degree, &policy);
            return policy;
        }

        struct BermudanChunkStats_ {
            RunningStats_ pvStats_;
            Vector_<size_t> exerciseCounts_;
            size_t totalPricingPaths_ = 0;

            explicit BermudanChunkStats_(size_t nEx = 0) : exerciseCounts_(nEx, 0) {}

            void MergeFrom(const BermudanChunkStats_& other) {
                pvStats_.MergeFrom(other.pvStats_);
                totalPricingPaths_ += other.totalPricingPaths_;
                for (size_t j = 0; j < exerciseCounts_.size(); ++j)
                    exerciseCounts_[j] += other.exerciseCounts_[j];
            }
        };

        struct BermudanPricingHandle_ {
            const BermudanSwaptionSpec_* spec_ = nullptr;
            TrainedBermudanPolicy_ policy_;
            LinearRevaluator_ exReval_;
            LinearRevaluator_ obsReval_;
            std::optional<LinearRevaluator_> obsMarginReval_;
            bool useDualMarginBoundary_ = false;
            Vector_<size_t> exSimIdx_;
            Vector_<size_t> obsSimIdx_;
            BermudanChunkStats_ stats_;

            BermudanPricingHandle_(const BermudanSwaptionSpec_& spec,
                                   TrainedBermudanPolicy_ policy,
                                   const GsrPathEngine_& pricingEngine,
                                   const Vector_<Date_>& obsDates,
                                   PaymentBoundary_ boundary,
                                   bool needSeparateMarginMtm)
                : spec_(&spec),
                  policy_(std::move(policy)),
                  exReval_(pricingEngine, spec.underlyingSwaps_, spec.exerciseDates_, boundary),
                  obsReval_(pricingEngine, spec.underlyingSwaps_, obsDates, boundary),
                  useDualMarginBoundary_(needSeparateMarginMtm && boundary == PaymentBoundary_::Value_::PrePayment),
                  stats_(spec.exerciseDates_.size()) {
                if (needSeparateMarginMtm && !useDualMarginBoundary_)
                    obsMarginReval_.emplace(pricingEngine, spec.underlyingSwaps_, obsDates, PaymentBoundary_::Value_::PostPayment);
                exSimIdx_.Resize(spec.exerciseDates_.size());
                for (size_t j = 0; j < spec.exerciseDates_.size(); ++j)
                    exSimIdx_[j] = pricingEngine.DateIndex(spec.exerciseDates_[j]);
                obsSimIdx_.Resize(obsDates.size());
                for (size_t o = 0; o < obsDates.size(); ++o)
                    obsSimIdx_[o] = pricingEngine.DateIndex(obsDates[o]);
            }

            int DetermineExerciseIndex(const GsrPathChunk_& chunk,
                                       const Vector_<>& exMtmBuf,
                                       size_t p,
                                       size_t nFactors,
                                       BermudanChunkStats_* stats,
                                       double* realizedDiscPayoff) const {
                const size_t nEx = spec_->exerciseDates_.size();
                for (size_t j = 0; j < nEx; ++j) {
                    const double u = exMtmBuf[(p * nEx + j) * nEx + j];
                    const double cont = j + 1 < nEx ? std::max(0.0, PredictStateRegression(policy_.exerciseRegressions_[j], chunk.State(p, exSimIdx_[j]),
                                                                                           nFactors))
                                                    : 0.0;
                    if (u > 0.0 && u > cont) {
                        *realizedDiscPayoff = u * chunk.DiscountFactor(p, exSimIdx_[j]);
                        stats->exerciseCounts_[j] += 1;
                        return static_cast<int>(j);
                    }
                }
                return -1;
            }

            std::pair<double, double> HolderValueAtObs(const GsrPathChunk_& chunk,
                                                       const Vector_<>& obsMtmBuf,
                                                       const Vector_<>& obsMarginBuf,
                                                       const Date_& obsDate,
                                                       size_t p,
                                                       size_t o,
                                                       size_t nObs,
                                                       size_t nFactors,
                                                       int exercisedIdx) const {
                const size_t nEx = spec_->exerciseDates_.size();
                if (exercisedIdx >= 0 && obsDate >= spec_->exerciseDates_[static_cast<size_t>(exercisedIdx)]) {
                    const size_t idx = (p * nObs + o) * nEx + static_cast<size_t>(exercisedIdx);
                    const double mtm = obsMtmBuf[idx];
                    return {mtm, (useDualMarginBoundary_ || obsMarginReval_.has_value()) ? obsMarginBuf[idx] : mtm};
                }
                if (obsDate >= spec_->exerciseDates_.back())
                    return {0.0, 0.0};
                double holder = 0.0;
                if (policy_.constantObsValues_[o].has_value())
                    holder = *policy_.constantObsValues_[o];
                else if (policy_.hasObsRegression_[o])
                    holder = std::max(0.0, PredictStateRegression(policy_.obsRegressions_[o], chunk.State(p, obsSimIdx_[o]), nFactors));
                return {holder, holder};
            }

            void EvaluateIntoChunkStateless(const GsrPathChunk_& chunk,
                                            const Vector_<Date_>& obsDates,
                                            size_t nFactors,
                                            size_t targetTradeIdx,
                                            size_t tradeStride,
                                            Vector_<>* mtmBuffer,
                                            Vector_<>* marginMtmBuffer,
                                            BermudanChunkStats_* stats) const {
                const size_t nObs = obsDates.size();
                const double positionSign = spec_->isLong_ ? 1.0 : -1.0;

                Vector_<> exMtmBuf, obsMtmBuf, obsMarginBuf;
                exReval_.EvaluateChunk(chunk, &exMtmBuf);
                if (useDualMarginBoundary_) {
                    obsReval_.EvaluateChunkDualBoundary(chunk, &obsMtmBuf, &obsMarginBuf);
                } else {
                    obsReval_.EvaluateChunk(chunk, &obsMtmBuf);
                    if (obsMarginReval_.has_value())
                        obsMarginReval_->EvaluateChunk(chunk, &obsMarginBuf);
                }

                for (size_t p = 0; p < chunk.pathCount_; ++p) {
                    double realizedDiscPayoff = 0.0;
                    const int exercisedIdx = DetermineExerciseIndex(chunk, exMtmBuf, p, nFactors, stats, &realizedDiscPayoff);
                    stats->pvStats_.Add(realizedDiscPayoff);
                    ++stats->totalPricingPaths_;
                    for (size_t o = 0; o < nObs; ++o) {
                        const auto [hMtm, hMargin] =
                            HolderValueAtObs(chunk, obsMtmBuf, obsMarginBuf, obsDates[o], p, o, nObs, nFactors, exercisedIdx);
                        const size_t slot = (p * nObs + o) * tradeStride + targetTradeIdx;
                        (*mtmBuffer)[slot] = positionSign * hMtm;
                        if (marginMtmBuffer != nullptr)
                            (*marginMtmBuffer)[slot] = positionSign * hMargin;
                    }
                }
            }

            void MergeStats(const BermudanChunkStats_& other) { stats_.MergeFrom(other); }

            [[nodiscard]] BermudanAmcDiagnostics_ BuildDiagnostics() const {
                BermudanAmcDiagnostics_ d;
                d.tradeId_ = spec_->tradeId_;
                d.pv_ = stats_.pvStats_.mean_;
                d.pvStdError_ = stats_.pvStats_.StdError();
                d.t0HolderOptionValue_ = policy_.t0HolderOptionValue_;
                d.trainingPaths_ = policy_.trainingPaths_;
                d.pricingPaths_ = stats_.totalPricingPaths_;
                d.exerciseRates_.Resize(stats_.exerciseCounts_.size());
                const double inv = stats_.totalPricingPaths_ > 0 ? 1.0 / static_cast<double>(stats_.totalPricingPaths_) : 0.0;
                for (size_t j = 0; j < stats_.exerciseCounts_.size(); ++j)
                    d.exerciseRates_[j] = static_cast<double>(stats_.exerciseCounts_[j]) * inv;
                return d;
            }
        };

        std::optional<Date_> InferTradeFinalMaturity(const XvaTrade_& trade) {
            std::optional<Date_> latest;
            const auto update = [&](const Date_& d) {
                if (!latest.has_value() || d > *latest)
                    latest = d;
            };
            for (const auto& c : trade.fixedCoupons_)
                update(c.paymentDate_);
            for (const auto& c : trade.floatCoupons_)
                update(c.paymentDate_);
            for (const auto& c : trade.fras_)
                update(c.paymentDate_);
            for (const auto& c : trade.oisCoupons_)
                update(c.paymentDate_);
            return latest;
        }

        std::optional<Date_> InferBermudanFinalMaturity(const BermudanSwaptionSpec_& spec) {
            std::optional<Date_> latest;
            for (const auto& swap : spec.underlyingSwaps_) {
                const auto d = InferTradeFinalMaturity(swap);
                if (d.has_value() && (!latest.has_value() || *d > *latest))
                    latest = *d;
            }
            return latest;
        }

        void CopyBermudanChunkToResult(const GsrPathChunk_& chunk,
                                       const Vector_<>& chunkMtm,
                                       const Vector_<>& chunkMargin,
                                       const Vector_<size_t>& obsSimIdx,
                                       size_t offset,
                                       bool needMargin,
                                       TradeExposureChunk_* out) {
            const size_t nObs = obsSimIdx.size();
            for (size_t p = 0; p < chunk.pathCount_; ++p) {
                const size_t gp = offset + p;
                for (size_t o = 0; o < nObs; ++o) {
                    out->mtm_[gp * nObs + o] = chunkMtm[p * nObs + o];
                    if (needMargin)
                        out->marginMtm_[gp * nObs + o] = chunkMargin[p * nObs + o];
                    out->discountFactors_[gp * nObs + o] = chunk.DiscountFactor(p, obsSimIdx[o]);
                }
            }
        }

        void RunBermudanExposureChunks(const GsrPathEngine_& pricingEngine,
                                       const Vector_<Date_>& obsDates,
                                       size_t nPaths,
                                       size_t chunkSize,
                                       bool needMargin,
                                       BermudanPricingHandle_* handle,
                                       TradeExposureChunk_* exposureOut) {
            const size_t nObs = obsDates.size();
            const size_t nChunks = (nPaths + chunkSize - 1) / chunkSize;
            std::vector<BermudanChunkStats_> statParts(nChunks, BermudanChunkStats_(handle->spec_->exerciseDates_.size()));
            const auto runRange = [&](size_t begin, size_t end) {
                GsrPathChunk_ chunk;
                Vector_<> chunkMtm, chunkMargin;
                for (size_t c = begin; c < end; ++c) {
                    const size_t offset = c * chunkSize;
                    const size_t batch = std::min(chunkSize, nPaths - offset);
                    pricingEngine.GenerateChunk(offset, batch, &chunk);
                    chunkMtm.Resize(batch * nObs);
                    if (needMargin)
                        chunkMargin.Resize(batch * nObs);
                    handle->EvaluateIntoChunkStateless(chunk, obsDates, pricingEngine.NumFactors(), 0, 1, &chunkMtm,
                                                       needMargin ? &chunkMargin : nullptr, &statParts[c]);
                    CopyBermudanChunkToResult(chunk, chunkMtm, chunkMargin, handle->obsSimIdx_, offset, needMargin, exposureOut);
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            for (const auto& s : statParts)
                handle->MergeStats(s);
        }

        template <class ModelDataT_>
        BermudanExposureResult_ RunBermudanExposure(const ModelDataT_& model,
                                                    const BermudanSwaptionSpec_& spec,
                                                    const XvaEvaluationConfig_& config,
                                                    const Vector_<Date_>& extraRequiredDates) {
            config.Validate();
            const Date_ valDate = config.clockGrid_.valuationDate_;
            spec.Validate(valDate);

            auto policy = TrainBermudanPolicy(model, spec, config);
            Vector_<Date_> pricingDates = CollectBermudanDates(spec, config.clockGrid_.observationDates_, valDate);
            for (const auto& d : extraRequiredDates)
                pricingDates.push_back(d);
            std::sort(pricingDates.begin(), pricingDates.end());
            pricingDates.erase(std::unique(pricingDates.begin(), pricingDates.end()), pricingDates.end());

            const GsrPathEngine_ pricingEngine(model, pricingDates, config.simulation_, config.paymentBoundary_);
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            const size_t nPaths = config.simulation_.nPaths_;
            const bool needMargin = config.paymentBoundary_ == PaymentBoundary_::Value_::PrePayment;
            BermudanPricingHandle_ handle(spec, std::move(policy), pricingEngine, obsDates, config.paymentBoundary_, needMargin);

            BermudanExposureResult_ out;
            out.exposure_.identity_ = pricingEngine.Identity();
            out.exposure_.tradeIds_ = {spec.tradeId_};
            out.exposure_.nettingSetIds_ = {spec.nettingSetId_};
            out.exposure_.observationDates_ = obsDates;
            out.exposure_.mtm_.Resize(nPaths * nObs);
            if (needMargin)
                out.exposure_.marginMtm_.Resize(nPaths * nObs);
            out.exposure_.discountFactors_.Resize(nPaths * nObs);

            RunBermudanExposureChunks(pricingEngine, obsDates, nPaths, config.simulation_.chunkSize_, needMargin, &handle, &out.exposure_);
            out.diagnostics_ = handle.BuildDiagnostics();
            out.exposure_.Validate();
            return out;
        }

        Vector_<std::optional<Date_>> InferMixedMaturities(const Vector_<NettingSetGrouping_>& groupings,
                                                           const Vector_<XvaTrade_>& linearTrades,
                                                           const Vector_<BermudanSwaptionSpec_>& bermudans) {
            const size_t nLinear = linearTrades.size();
            Vector_<std::optional<Date_>> out(groupings.size(), std::nullopt);
            for (size_t g = 0; g < groupings.size(); ++g) {
                for (const size_t idx : groupings[g].tradeIndices_) {
                    const auto d = idx < nLinear ? InferTradeFinalMaturity(linearTrades[idx]) : InferBermudanFinalMaturity(bermudans[idx - nLinear]);
                    if (d.has_value() && (!out[g].has_value() || *d > *out[g]))
                        out[g] = *d;
                }
            }
            return out;
        }

        bool HasDistinctCsaMarginBoundary(const StreamingXvaAggregator_& aggregator, PaymentBoundary_ boundary) {
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (csa != nullptr && csa->marginCallBoundary_ != boundary)
                    return true;
            }
            return false;
        }

        void ScatterLinearIntoCombined(const Vector_<>& linearBuf,
                                       size_t batch,
                                       size_t nObs,
                                       size_t nLinear,
                                       size_t nTotal,
                                       Vector_<>* combined) {
            for (size_t p = 0; p < batch; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    std::copy_n(&linearBuf[(p * nObs + o) * nLinear], nLinear, &(*combined)[(p * nObs + o) * nTotal]);
        }

        void FillMixedChunkDiscountsAndFx(const GsrPathEngine_& engine,
                                          const GsrPathChunk_& chunk,
                                          const Vector_<Date_>& obsDates,
                                          const Vector_<size_t>& obsSimIdx,
                                          const StreamingXvaAggregator_& aggregator,
                                          Vector_<>* discountFactors,
                                          Vector_<Vector_<>>* fxBuffers,
                                          Vector_<const Vector_<>*>* fxPtrs) {
            const size_t nObs = obsDates.size();
            const size_t total = chunk.pathCount_ * nObs;
            Vector_<> logN(total);
            discountFactors->Resize(total);
            for (size_t p = 0; p < chunk.pathCount_; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    logN[p * nObs + o] = chunk.LogNumeraire(p, obsSimIdx[o]);
            BatchNegExp(logN.data(), discountFactors->data(), total);
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (csa != nullptr && csa->fxSpec_.has_value()) {
                    SimulateCollateralFxChunk(engine, chunk, obsDates, *csa->fxSpec_, &(*fxBuffers)[g]);
                    (*fxPtrs)[g] = &(*fxBuffers)[g];
                } else {
                    (*fxPtrs)[g] = nullptr;
                }
            }
        }

        void CollectMixedTradeMetadata(const Vector_<XvaTrade_>& linearTrades,
                                       const Vector_<BermudanSwaptionSpec_>& bermudans,
                                       const Date_& valDate,
                                       Vector_<String_>* tradeIds,
                                       Vector_<String_>* nettingSetIds) {
            for (const auto& t : linearTrades) {
                tradeIds->push_back(t.tradeId_);
                nettingSetIds->push_back(t.nettingSetId_);
            }
            for (const auto& b : bermudans) {
                b.Validate(valDate);
                tradeIds->push_back(b.tradeId_);
                nettingSetIds->push_back(b.nettingSetId_);
            }
        }

        void EvaluateMixedLinearLeg(const GsrPathChunk_& chunk,
                                    size_t nObs,
                                    size_t nLinear,
                                    size_t nTotal,
                                    bool needMargin,
                                    const LinearRevaluator_& linearReval,
                                    const std::optional<LinearRevaluator_>& linearMarginReval,
                                    Vector_<>* linearMtmBuf,
                                    Vector_<>* linearMarginBuf,
                                    Vector_<>* combinedMtm,
                                    Vector_<>* combinedMargin) {
            if (needMargin && !linearMarginReval.has_value() && linearReval.Boundary() == PaymentBoundary_::Value_::PrePayment) {
                linearReval.EvaluateChunkDualBoundary(chunk, linearMtmBuf, linearMarginBuf);
                ScatterLinearIntoCombined(*linearMtmBuf, chunk.pathCount_, nObs, nLinear, nTotal, combinedMtm);
                ScatterLinearIntoCombined(*linearMarginBuf, chunk.pathCount_, nObs, nLinear, nTotal, combinedMargin);
                return;
            }
            linearReval.EvaluateChunk(chunk, linearMtmBuf);
            ScatterLinearIntoCombined(*linearMtmBuf, chunk.pathCount_, nObs, nLinear, nTotal, combinedMtm);
            if (linearMarginReval.has_value()) {
                linearMarginReval->EvaluateChunk(chunk, linearMarginBuf);
                ScatterLinearIntoCombined(*linearMarginBuf, chunk.pathCount_, nObs, nLinear, nTotal, combinedMargin);
            }
        }

        void EvaluateMixedChunkTrades(const GsrPathChunk_& chunk,
                                      const Vector_<Date_>& obsDates,
                                      size_t nFactors,
                                      size_t nLinear,
                                      size_t nTotal,
                                      bool needMargin,
                                      const std::optional<LinearRevaluator_>& linearReval,
                                      const std::optional<LinearRevaluator_>& linearMarginReval,
                                      const Vector_<BermudanPricingHandle_>& bermHandles,
                                      Vector_<>* linearMtmBuf,
                                      Vector_<>* linearMarginBuf,
                                      Vector_<>* combinedMtm,
                                      Vector_<>* combinedMargin,
                                      Vector_<BermudanChunkStats_>* bermStats) {
            const size_t nObs = obsDates.size();
            combinedMtm->Resize(chunk.pathCount_ * nObs * nTotal);
            combinedMtm->Fill(0.0);
            if (needMargin) {
                combinedMargin->Resize(chunk.pathCount_ * nObs * nTotal);
                combinedMargin->Fill(0.0);
            }
            if (linearReval.has_value())
                EvaluateMixedLinearLeg(chunk, nObs, nLinear, nTotal, needMargin, *linearReval, linearMarginReval, linearMtmBuf, linearMarginBuf,
                                       combinedMtm, combinedMargin);
            for (size_t b = 0; b < bermHandles.size(); ++b)
                bermHandles[b].EvaluateIntoChunkStateless(chunk, obsDates, nFactors, nLinear + b, nTotal, combinedMtm,
                                                          needMargin ? combinedMargin : nullptr, &(*bermStats)[b]);
        }

        template <class ModelDataT_>
        void InitMixedRevaluators(const ModelDataT_& model,
                                  const GsrPathEngine_& engine,
                                  const Vector_<XvaTrade_>& linearTrades,
                                  const Vector_<BermudanSwaptionSpec_>& bermudans,
                                  const XvaEvaluationConfig_& config,
                                  bool needMargin,
                                  std::optional<LinearRevaluator_>* linearReval,
                                  std::optional<LinearRevaluator_>* linearMarginReval,
                                  Vector_<BermudanPricingHandle_>* bermHandles,
                                  Vector_<size_t>* obsSimIdx) {
            const auto& obsDates = config.clockGrid_.observationDates_;
            if (!linearTrades.empty()) {
                linearReval->emplace(engine, linearTrades, obsDates, config.paymentBoundary_);
                if (needMargin && config.paymentBoundary_ != PaymentBoundary_::Value_::PrePayment)
                    linearMarginReval->emplace(engine, linearTrades, obsDates, PaymentBoundary_::Value_::PostPayment);
            }
            bermHandles->reserve(bermudans.size());
            for (const auto& spec : bermudans)
                bermHandles->emplace_back(spec, TrainBermudanPolicy(model, spec, config), engine, obsDates, config.paymentBoundary_, needMargin);
            *obsSimIdx = Vector_<size_t>(obsDates.size(), 0);
            for (size_t o = 0; o < obsDates.size(); ++o)
                (*obsSimIdx)[o] = engine.DateIndex(obsDates[o]);
        }

        struct MixedChunkRunner_ {
            const GsrPathEngine_& engine_;
            const XvaEvaluationConfig_& config_;
            const std::optional<LinearRevaluator_>& linearReval_;
            const std::optional<LinearRevaluator_>& linearMarginReval_;
            const Vector_<BermudanPricingHandle_>& bermHandles_;
            const Vector_<size_t>& obsSimIdx_;
            size_t nLinear_ = 0;
            size_t nTotal_ = 0;
            bool needMargin_ = false;

            void RunOneChunk(size_t offset,
                             size_t batch,
                             StreamingXvaAggregator_* target,
                             Vector_<BermudanChunkStats_>* bermStats) const {
                GsrPathChunk_ chunk;
                Vector_<> linearMtmBuf, linearMarginBuf, combinedMtm, combinedMargin, discountFactors;
                Vector_<Vector_<>> fxBuffers(target->NumNettingSets());
                Vector_<const Vector_<>*> fxPtrs(target->NumNettingSets(), nullptr);
                engine_.GenerateChunk(offset, batch, &chunk);
                EvaluateMixedChunkTrades(chunk, config_.clockGrid_.observationDates_, engine_.NumFactors(), nLinear_, nTotal_, needMargin_,
                                         linearReval_, linearMarginReval_, bermHandles_, &linearMtmBuf, &linearMarginBuf, &combinedMtm,
                                         &combinedMargin, bermStats);
                FillMixedChunkDiscountsAndFx(engine_, chunk, config_.clockGrid_.observationDates_, obsSimIdx_, *target, &discountFactors, &fxBuffers,
                                             &fxPtrs);
                target->ConsumeChunk(batch, nTotal_, combinedMtm, needMargin_ ? combinedMargin : combinedMtm, discountFactors, fxPtrs);
            }
        };

        Vector_<BermudanChunkStats_> MakeZeroBermudanStats(const Vector_<BermudanSwaptionSpec_>& bermudans) {
            Vector_<BermudanChunkStats_> s(bermudans.size());
            for (size_t b = 0; b < bermudans.size(); ++b)
                s[b] = BermudanChunkStats_(bermudans[b].exerciseDates_.size());
            return s;
        }

        void ExecuteMixedPortfolioChunks(const MixedChunkRunner_& runner,
                                         const Vector_<NettingSetGrouping_>& groupings,
                                         const Vector_<std::optional<Date_>>& inferredMat,
                                         const Vector_<BermudanSwaptionSpec_>& bermudans,
                                         StreamingXvaAggregator_* aggregator,
                                         Vector_<BermudanPricingHandle_>* bermHandles) {
            const size_t totalPaths = runner.config_.simulation_.nPaths_;
            const size_t chunkSize = runner.config_.simulation_.chunkSize_;
            const size_t nChunks = (totalPaths + chunkSize - 1) / chunkSize;
            if (!ShouldUseXvaParallel(nChunks)) {
                auto bermStats = MakeZeroBermudanStats(bermudans);
                for (size_t offset = 0; offset < totalPaths; offset += chunkSize)
                    runner.RunOneChunk(offset, std::min(chunkSize, totalPaths - offset), aggregator, &bermStats);
                for (size_t b = 0; b < bermHandles->size(); ++b)
                    (*bermHandles)[b].MergeStats(bermStats[b]);
                return;
            }
            std::vector<std::unique_ptr<StreamingXvaAggregator_>> aggParts(nChunks);
            std::vector<Vector_<BermudanChunkStats_>> bermStatParts(nChunks);
            ThreadPool_::GetInstance()->ParallelFor(
                nChunks,
                [&](size_t begin, size_t end) {
                    for (size_t c = begin; c < end; ++c) {
                        const size_t offset = c * chunkSize;
                        const size_t batch = std::min(chunkSize, totalPaths - offset);
                        aggParts[c] = std::make_unique<StreamingXvaAggregator_>(runner.config_, groupings, batch, runner.nTotal_, inferredMat,
                                                                                totalPaths);
                        bermStatParts[c] = MakeZeroBermudanStats(bermudans);
                        runner.RunOneChunk(offset, batch, aggParts[c].get(), &bermStatParts[c]);
                    }
                },
                1U);
            for (size_t c = 0; c < nChunks; ++c) {
                aggregator->MergeFrom(*aggParts[c], c * chunkSize);
                for (size_t b = 0; b < bermHandles->size(); ++b)
                    (*bermHandles)[b].MergeStats(bermStatParts[c][b]);
            }
        }

        template <class ModelDataT_>
        PortfolioWithBermudansResult_ RunPortfolioWithBermudans(const ModelDataT_& model,
                                                                const Vector_<XvaTrade_>& linearTrades,
                                                                const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                const XvaEvaluationConfig_& config) {
            config.Validate();
            REQUIRE(!linearTrades.empty() || !bermudans.empty(),
                    "InvalidXvaPortfolio: at least one linear trade or Bermudan swaption is required");
            const Date_ valDate = config.clockGrid_.valuationDate_;
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nLinear = linearTrades.size();
            const size_t nTotal = nLinear + bermudans.size();

            Vector_<String_> tradeIds, nettingSetIds;
            CollectMixedTradeMetadata(linearTrades, bermudans, valDate, &tradeIds, &nettingSetIds);
            const auto groupings = BuildNettingSetGroupings(tradeIds, nettingSetIds);
            const auto inferredMat = InferMixedMaturities(groupings, linearTrades, bermudans);
            const GsrPathEngine_ engine(model, CollectRequiredSimulationDates(linearTrades, bermudans, obsDates, valDate), config.simulation_,
                                        config.paymentBoundary_);
            StreamingXvaAggregator_ aggregator(config, groupings, config.simulation_.nPaths_, nTotal, inferredMat);
            const bool needMargin = HasDistinctCsaMarginBoundary(aggregator, config.paymentBoundary_);

            std::optional<LinearRevaluator_> linearReval, linearMarginReval;
            Vector_<BermudanPricingHandle_> bermHandles;
            Vector_<size_t> obsSimIdx;
            InitMixedRevaluators(model, engine, linearTrades, bermudans, config, needMargin, &linearReval, &linearMarginReval, &bermHandles,
                                 &obsSimIdx);

            const MixedChunkRunner_ runner{engine, config, linearReval, linearMarginReval, bermHandles, obsSimIdx, nLinear, nTotal, needMargin};
            ExecuteMixedPortfolioChunks(runner, groupings, inferredMat, bermudans, &aggregator, &bermHandles);
            PortfolioWithBermudansResult_ res;
            res.xva_ = aggregator.Finalize(engine.Identity(), tradeIds);
            for (const auto& h : bermHandles)
                res.bermudanDiagnostics_.push_back(h.BuildDiagnostics());
            return res;
        }
    } // namespace

    void BermudanSwaptionSpec_::Validate(const Date_& valuationDate) const {
        REQUIRE(!tradeId_.empty() && !nettingSetId_.empty(), "InvalidBermudanSwaption: tradeId and nettingSetId must be non-empty");
        REQUIRE(!exerciseDates_.empty() && exerciseDates_.size() == underlyingSwaps_.size(),
                "InvalidBermudanSwaption: exerciseDates and underlyingSwaps must be non-empty and match in size");
        REQUIRE(basisDegree_ >= 1 && basisDegree_ <= 6, "InvalidBermudanSwaption: basisDegree must lie in [1, 6]");
        REQUIRE(trainingPaths_ >= 64, "InvalidBermudanSwaption: trainingPaths must be at least 64");
        for (size_t j = 0; j < exerciseDates_.size(); ++j) {
            REQUIRE(exerciseDates_[j].IsValid() && exerciseDates_[j] >= valuationDate,
                    "InvalidBermudanSwaption: exercise date invalid or precedes valuationDate");
            if (j > 0)
                REQUIRE(exerciseDates_[j] > exerciseDates_[j - 1], "InvalidBermudanSwaption: exerciseDates must be strictly increasing");
        }
    }

    Vector_<Date_> CollectRequiredSimulationDates(const Vector_<XvaTrade_>& linearTrades,
                                                  const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                  const Vector_<Date_>& observationDates,
                                                  const Date_& valuationDate) {
        Vector_<Date_> dates = CollectRequiredSimulationDates(linearTrades, observationDates, valuationDate);
        for (const auto& b : bermudans) {
            for (const auto& d : CollectBermudanDates(b, observationDates, valuationDate))
                dates.push_back(d);
        }
        std::sort(dates.begin(), dates.end());
        dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
        return dates;
    }

    BermudanExposureResult_ EvaluateBermudanSwaptionExposure(const GSRModelData_& model,
                                                             const BermudanSwaptionSpec_& spec,
                                                             const XvaEvaluationConfig_& config,
                                                             const Vector_<Date_>& extraRequiredDates) {
        return RunBermudanExposure(model, spec, config, extraRequiredDates);
    }

    BermudanExposureResult_ EvaluateBermudanSwaptionExposure(const MultiFactorGSRModelData_& model,
                                                             const BermudanSwaptionSpec_& spec,
                                                             const XvaEvaluationConfig_& config,
                                                             const Vector_<Date_>& extraRequiredDates) {
        return RunBermudanExposure(model, spec, config, extraRequiredDates);
    }

    PortfolioWithBermudansResult_ EvaluateGsrPortfolioWithBermudansXva(const GSRModelData_& model,
                                                                       const Vector_<XvaTrade_>& linearTrades,
                                                                       const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                       const XvaEvaluationConfig_& config) {
        return RunPortfolioWithBermudans(model, linearTrades, bermudans, config);
    }

    PortfolioWithBermudansResult_ EvaluateGsrPortfolioWithBermudansXva(const MultiFactorGSRModelData_& model,
                                                                       const Vector_<XvaTrade_>& linearTrades,
                                                                       const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                       const XvaEvaluationConfig_& config) {
        return RunPortfolioWithBermudans(model, linearTrades, bermudans, config);
    }

    namespace Detail {
        TrainedBermudanPolicy_ TrainBermudanPolicy1F(const GSRModelData_& model,
                                                     const BermudanSwaptionSpec_& spec,
                                                     const XvaEvaluationConfig_& config) {
            return TrainBermudanPolicy(model, spec, config);
        }

        TrainedBermudanPolicy_ TrainBermudanPolicyMF(const MultiFactorGSRModelData_& model,
                                                     const BermudanSwaptionSpec_& spec,
                                                     const XvaEvaluationConfig_& config) {
            return TrainBermudanPolicy(model, spec, config);
        }
    } // namespace Detail
} // namespace Dal::Xva
