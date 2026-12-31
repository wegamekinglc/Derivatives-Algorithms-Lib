#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/csa.hpp>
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

        struct TrainedBermudanPolicy_ {
            Vector_<Script::ExerciseRegression_> exerciseRegressions_;
            Vector_<bool> hasObsRegression_;
            Vector_<Script::ExerciseRegression_> obsRegressions_;
            // For obsDate == valuationDate with jNext < K, constant conditional value at t = 0.
            Vector_<std::optional<double>> constantObsValues_;
            double t0HolderOptionValue_ = 0.0;
            size_t trainingPaths_ = 0;
        };

        Vector_<Date_> CollectBermudanDates(const BermudanSwaptionSpec_& spec, const Vector_<Date_>& obsDates, const Date_& valDate) {
            Vector_<Date_> dates = CollectRequiredSimulationDates(spec.underlyingSwaps_, obsDates, valDate);
            for (const auto& d : spec.exerciseDates_)
                dates.push_back(d);
            std::sort(dates.begin(), dates.end());
            dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
            return dates;
        }

        template <class ModelDataT_>
        TrainedBermudanPolicy_ TrainBermudanPolicy(const ModelDataT_& model,
                                                   const BermudanSwaptionSpec_& spec,
                                                   const XvaEvaluationConfig_& config) {
            const Date_ valDate = config.clockGrid_.valuationDate_;
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nEx = spec.exerciseDates_.size();
            const size_t nObs = obsDates.size();

            XvaSimulationSettings_ trainSim;
            trainSim.nPaths_ = spec.trainingPaths_;
            trainSim.chunkSize_ = std::min(spec.trainingPaths_, std::max<size_t>(config.simulation_.chunkSize_, 1024));
            trainSim.pathOffset_ = 0;
            trainSim.rsg_ = spec.trainingRsg_;
            trainSim.seed_ = config.simulation_.seed_ + spec.trainingSeedOffset_;

            const auto trainDates = CollectBermudanDates(spec, obsDates, valDate);
            const GsrPathEngine_ trainEngine(model, trainDates, trainSim, config.paymentBoundary_);
            const size_t nFactors = trainEngine.NumFactors();
            REQUIRE(nFactors >= 1 && nFactors <= 3, "UnsupportedBermudanFactors: AMC exposure supports 1 to 3 GSR factors");
            const int degree = nFactors == 1 ? spec.basisDegree_ : std::min(spec.basisDegree_, 3);

            const LinearRevaluator_ exReval(trainEngine, spec.underlyingSwaps_, spec.exerciseDates_, config.paymentBoundary_);

            Vector_<size_t> exSimIdx(nEx, 0);
            for (size_t j = 0; j < nEx; ++j)
                exSimIdx[j] = trainEngine.DateIndex(spec.exerciseDates_[j]);

            // Identify observation dates that need option-value regression (valDate < obsDate < last exercise).
            Vector_<size_t> obsSimIdx(nObs, 0);
            Vector_<bool> needObsState(nObs, false);
            for (size_t o = 0; o < nObs; ++o) {
                obsSimIdx[o] = trainEngine.DateIndex(obsDates[o]);
                if (obsDates[o] > valDate && obsDates[o] < spec.exerciseDates_.back())
                    needObsState[o] = true;
            }

            const size_t nTrain = spec.trainingPaths_;
            Vector_<Vector_<Vector_<>>> exStates(nEx, Vector_<Vector_<>>(nFactors, Vector_<>(nTrain, 0.0)));
            Vector_<Vector_<>> exLogN(nEx, Vector_<>(nTrain, 0.0));
            Vector_<Vector_<>> exIntrinsic(nEx, Vector_<>(nTrain, 0.0));

            Vector_<Vector_<Vector_<>>> obsStates(nObs);
            Vector_<Vector_<>> obsLogN(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                if (needObsState[o]) {
                    obsStates[o].Resize(nFactors);
                    for (size_t f = 0; f < nFactors; ++f)
                        obsStates[o][f].Resize(nTrain);
                    obsLogN[o].Resize(nTrain);
                }
            }

            GsrPathChunk_ chunk;
            Vector_<> exMtmBuf;
            for (size_t offset = 0; offset < nTrain; offset += trainSim.chunkSize_) {
                const size_t batch = std::min(trainSim.chunkSize_, nTrain - offset);
                trainEngine.GenerateChunk(offset, batch, &chunk);
                exReval.EvaluateChunk(chunk, &exMtmBuf);

                for (size_t p = 0; p < batch; ++p) {
                    const size_t gp = offset + p;
                    for (size_t j = 0; j < nEx; ++j) {
                        const double* st = chunk.State(p, exSimIdx[j]);
                        for (size_t f = 0; f < nFactors; ++f)
                            exStates[j][f][gp] = st[f];
                        exLogN[j][gp] = chunk.LogNumeraire(p, exSimIdx[j]);
                        exIntrinsic[j][gp] = exMtmBuf[(p * nEx + j) * nEx + j];
                    }
                    for (size_t o = 0; o < nObs; ++o) {
                        if (!needObsState[o])
                            continue;
                        const double* st = chunk.State(p, obsSimIdx[o]);
                        for (size_t f = 0; f < nFactors; ++f)
                            obsStates[o][f][gp] = st[f];
                        obsLogN[o][gp] = chunk.LogNumeraire(p, obsSimIdx[o]);
                    }
                }
            }

            // Backward induction across exercise dates using Longstaff-Schwartz realized continuation payoffs.
            TrainedBermudanPolicy_ policy;
            policy.trainingPaths_ = nTrain;
            policy.exerciseRegressions_.Resize(nEx);
            policy.hasObsRegression_.Resize(nObs);
            std::fill(policy.hasObsRegression_.begin(), policy.hasObsRegression_.end(), false);
            policy.obsRegressions_.Resize(nObs);
            policy.constantObsValues_.Resize(nObs);

            Vector_<Vector_<>> optDiscFrom(nEx, Vector_<>(nTrain, 0.0));
            Vector_<> optDisc(nTrain, 0.0);

            // Last exercise date: continuation value is identically zero.
            {
                const size_t last = nEx - 1;
                for (size_t p = 0; p < nTrain; ++p) {
                    const double u = exIntrinsic[last][p];
                    optDisc[p] = u > 0.0 ? u * std::exp(-exLogN[last][p]) : 0.0;
                }
                optDiscFrom[last] = optDisc;
            }

            Vector_<> targets(nTrain, 0.0);
            Vector_<char> included(nTrain, 0);
            std::array<double, 3> stBuf{0.0, 0.0, 0.0};

            for (size_t j = nEx - 1; j-- > 0;) {
                size_t nItm = 0;
                for (size_t p = 0; p < nTrain; ++p) {
                    targets[p] = std::exp(exLogN[j][p]) * optDisc[p];
                    const bool itm = exIntrinsic[j][p] > 0.0;
                    included[p] = itm ? 1 : 0;
                    if (itm)
                        ++nItm;
                }
                if (nItm < 20)
                    std::fill(included.begin(), included.end(), 1);

                policy.exerciseRegressions_[j] = FitStateRegression(exStates[j], targets, included, nFactors, degree);

                for (size_t p = 0; p < nTrain; ++p) {
                    const double u = exIntrinsic[j][p];
                    if (u > 0.0) {
                        for (size_t f = 0; f < nFactors; ++f)
                            stBuf[f] = exStates[j][f][p];
                        const double cont = std::max(0.0, PredictStateRegression(policy.exerciseRegressions_[j], stBuf.data(), nFactors));
                        if (u > cont)
                            optDisc[p] = u * std::exp(-exLogN[j][p]);
                    }
                }
                optDiscFrom[j] = optDisc;
            }

            // Compute t = 0 holder option value as mean discounted payoff from exercise 0 onward.
            double t0Sum = 0.0;
            for (size_t p = 0; p < nTrain; ++p)
                t0Sum += optDiscFrom[0][p];
            policy.t0HolderOptionValue_ = t0Sum / static_cast<double>(nTrain);

            // Fit observation-date conditional option value regressions across all training paths.
            Vector_<char> allIncluded(nTrain, 1);
            for (size_t o = 0; o < nObs; ++o) {
                const Date_ obsDate = obsDates[o];
                if (obsDate >= spec.exerciseDates_.back())
                    continue;
                size_t jNext = 0;
                while (jNext < nEx && spec.exerciseDates_[jNext] <= obsDate)
                    ++jNext;
                if (jNext >= nEx)
                    continue;

                if (obsDate == valDate) {
                    double sum = 0.0;
                    for (size_t p = 0; p < nTrain; ++p)
                        sum += optDiscFrom[jNext][p];
                    policy.constantObsValues_[o] = sum / static_cast<double>(nTrain);
                    continue;
                }

                for (size_t p = 0; p < nTrain; ++p)
                    targets[p] = std::exp(obsLogN[o][p]) * optDiscFrom[jNext][p];
                policy.obsRegressions_[o] = FitStateRegression(obsStates[o], targets, allIncluded, nFactors, degree);
                policy.hasObsRegression_[o] = true;
            }
            return policy;
        }

        struct BermudanPricingHandle_ {
            const BermudanSwaptionSpec_* spec_ = nullptr;
            TrainedBermudanPolicy_ policy_;
            LinearRevaluator_ exReval_;
            LinearRevaluator_ obsReval_;
            std::optional<LinearRevaluator_> obsMarginReval_;
            Vector_<size_t> exSimIdx_;
            Vector_<size_t> obsSimIdx_;
            RunningStats_ pvStats_;
            Vector_<size_t> exerciseCounts_;
            size_t totalPricingPaths_ = 0;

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
                  exerciseCounts_(spec.exerciseDates_.size(), 0) {
                if (needSeparateMarginMtm)
                    obsMarginReval_.emplace(pricingEngine, spec.underlyingSwaps_, obsDates, PaymentBoundary_::Value_::PostPayment);
                exSimIdx_.Resize(spec.exerciseDates_.size());
                for (size_t j = 0; j < spec.exerciseDates_.size(); ++j)
                    exSimIdx_[j] = pricingEngine.DateIndex(spec.exerciseDates_[j]);
                obsSimIdx_.Resize(obsDates.size());
                for (size_t o = 0; o < obsDates.size(); ++o)
                    obsSimIdx_[o] = pricingEngine.DateIndex(obsDates[o]);
            }

            void EvaluateIntoChunk(const GsrPathChunk_& chunk,
                                   const Vector_<Date_>& obsDates,
                                   size_t nFactors,
                                   size_t targetTradeIdx,
                                   size_t tradeStride,
                                   Vector_<>* mtmBuffer,
                                   Vector_<>* marginMtmBuffer) {
                const size_t nPaths = chunk.pathCount_;
                const size_t nObs = obsDates.size();
                const size_t nEx = spec_->exerciseDates_.size();
                const double positionSign = spec_->isLong_ ? 1.0 : -1.0;

                Vector_<> exMtmBuf;
                Vector_<> obsMtmBuf;
                Vector_<> obsMarginBuf;
                exReval_.EvaluateChunk(chunk, &exMtmBuf);
                obsReval_.EvaluateChunk(chunk, &obsMtmBuf);
                if (obsMarginReval_.has_value())
                    obsMarginReval_->EvaluateChunk(chunk, &obsMarginBuf);

                for (size_t p = 0; p < nPaths; ++p) {
                    int exercisedIdx = -1;
                    double realizedDiscPayoff = 0.0;
                    for (size_t j = 0; j < nEx; ++j) {
                        const double u = exMtmBuf[(p * nEx + j) * nEx + j];
                        double cont = 0.0;
                        if (j + 1 < nEx)
                            cont = std::max(0.0, PredictStateRegression(policy_.exerciseRegressions_[j], chunk.State(p, exSimIdx_[j]), nFactors));
                        if (u > 0.0 && u > cont) {
                            exercisedIdx = static_cast<int>(j);
                            realizedDiscPayoff = u * chunk.DiscountFactor(p, exSimIdx_[j]);
                            exerciseCounts_[j] += 1;
                            break;
                        }
                    }
                    pvStats_.Add(realizedDiscPayoff);
                    ++totalPricingPaths_;

                    for (size_t o = 0; o < nObs; ++o) {
                        const Date_ obsDate = obsDates[o];
                        double holderMtm = 0.0;
                        double holderMarginMtm = 0.0;
                        if (exercisedIdx >= 0 && obsDate >= spec_->exerciseDates_[static_cast<size_t>(exercisedIdx)]) {
                            const size_t exIdx = static_cast<size_t>(exercisedIdx);
                            holderMtm = obsMtmBuf[(p * nObs + o) * nEx + exIdx];
                            holderMarginMtm = obsMarginReval_.has_value() ? obsMarginBuf[(p * nObs + o) * nEx + exIdx] : holderMtm;
                        } else if (obsDate < spec_->exerciseDates_.back()) {
                            if (policy_.constantObsValues_[o].has_value()) {
                                holderMtm = *policy_.constantObsValues_[o];
                            } else if (policy_.hasObsRegression_[o]) {
                                holderMtm = std::max(0.0, PredictStateRegression(policy_.obsRegressions_[o], chunk.State(p, obsSimIdx_[o]), nFactors));
                            }
                            holderMarginMtm = holderMtm;
                        }
                        const size_t slot = (p * nObs + o) * tradeStride + targetTradeIdx;
                        (*mtmBuffer)[slot] = positionSign * holderMtm;
                        if (marginMtmBuffer != nullptr)
                            (*marginMtmBuffer)[slot] = positionSign * holderMarginMtm;
                    }
                }
            }

            [[nodiscard]] BermudanAmcDiagnostics_ BuildDiagnostics() const {
                BermudanAmcDiagnostics_ d;
                d.tradeId_ = spec_->tradeId_;
                d.pv_ = pvStats_.mean_;
                d.pvStdError_ = pvStats_.StdError();
                d.t0HolderOptionValue_ = policy_.t0HolderOptionValue_;
                d.trainingPaths_ = policy_.trainingPaths_;
                d.pricingPaths_ = totalPricingPaths_;
                d.exerciseRates_.Resize(exerciseCounts_.size());
                const double inv = totalPricingPaths_ > 0 ? 1.0 / static_cast<double>(totalPricingPaths_) : 0.0;
                for (size_t j = 0; j < exerciseCounts_.size(); ++j)
                    d.exerciseRates_[j] = static_cast<double>(exerciseCounts_[j]) * inv;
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
            const size_t chunkSize = config.simulation_.chunkSize_;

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

            GsrPathChunk_ chunk;
            Vector_<> chunkMtm;
            Vector_<> chunkMargin;
            for (size_t offset = 0; offset < nPaths; offset += chunkSize) {
                const size_t batch = std::min(chunkSize, nPaths - offset);
                pricingEngine.GenerateChunk(offset, batch, &chunk);
                chunkMtm.Resize(batch * nObs);
                if (needMargin)
                    chunkMargin.Resize(batch * nObs);
                handle.EvaluateIntoChunk(chunk, obsDates, pricingEngine.NumFactors(), 0, 1, &chunkMtm, needMargin ? &chunkMargin : nullptr);

                for (size_t p = 0; p < batch; ++p) {
                    const size_t gp = offset + p;
                    for (size_t o = 0; o < nObs; ++o) {
                        out.exposure_.mtm_[gp * nObs + o] = chunkMtm[p * nObs + o];
                        if (needMargin)
                            out.exposure_.marginMtm_[gp * nObs + o] = chunkMargin[p * nObs + o];
                        out.exposure_.discountFactors_[gp * nObs + o] = chunk.DiscountFactor(p, handle.obsSimIdx_[o]);
                    }
                }
            }

            out.diagnostics_ = handle.BuildDiagnostics();
            out.exposure_.Validate();
            return out;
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
            for (const auto& b : bermudans)
                b.Validate(valDate);

            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            const size_t nLinear = linearTrades.size();
            const size_t nBerm = bermudans.size();
            const size_t nTotal = nLinear + nBerm;

            Vector_<String_> tradeIds;
            Vector_<String_> nettingSetIds;
            tradeIds.reserve(nTotal);
            nettingSetIds.reserve(nTotal);
            for (const auto& t : linearTrades) {
                tradeIds.push_back(t.tradeId_);
                nettingSetIds.push_back(t.nettingSetId_);
            }
            for (const auto& b : bermudans) {
                tradeIds.push_back(b.tradeId_);
                nettingSetIds.push_back(b.nettingSetId_);
            }

            auto groupings = BuildNettingSetGroupings(tradeIds, nettingSetIds);
            Vector_<std::optional<Date_>> inferredMat(groupings.size(), std::nullopt);
            for (size_t g = 0; g < groupings.size(); ++g) {
                for (const size_t idx : groupings[g].tradeIndices_) {
                    const auto d = idx < nLinear ? InferTradeFinalMaturity(linearTrades[idx]) : InferBermudanFinalMaturity(bermudans[idx - nLinear]);
                    if (d.has_value() && (!inferredMat[g].has_value() || *d > *inferredMat[g]))
                        inferredMat[g] = *d;
                }
            }

            const auto requiredDates = CollectRequiredSimulationDates(linearTrades, bermudans, obsDates, valDate);
            const GsrPathEngine_ engine(model, requiredDates, config.simulation_, config.paymentBoundary_);

            StreamingXvaAggregator_ aggregator(config, std::move(groupings), config.simulation_.nPaths_, nTotal, inferredMat);

            bool needSeparateMarginMtm = false;
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (csa != nullptr && csa->marginCallBoundary_ != config.paymentBoundary_)
                    needSeparateMarginMtm = true;
            }

            std::optional<LinearRevaluator_> linearReval;
            std::optional<LinearRevaluator_> linearMarginReval;
            if (nLinear > 0) {
                linearReval.emplace(engine, linearTrades, obsDates, config.paymentBoundary_);
                if (needSeparateMarginMtm)
                    linearMarginReval.emplace(engine, linearTrades, obsDates, PaymentBoundary_::Value_::PostPayment);
            }

            Vector_<BermudanPricingHandle_> bermHandles;
            bermHandles.reserve(nBerm);
            for (const auto& spec : bermudans) {
                auto policy = TrainBermudanPolicy(model, spec, config);
                bermHandles.emplace_back(spec, std::move(policy), engine, obsDates, config.paymentBoundary_, needSeparateMarginMtm);
            }

            Vector_<size_t> obsSimIdx(nObs, 0);
            for (size_t o = 0; o < nObs; ++o)
                obsSimIdx[o] = engine.DateIndex(obsDates[o]);

            GsrPathChunk_ chunk;
            Vector_<> linearMtmBuf;
            Vector_<> linearMarginBuf;
            Vector_<> combinedMtm;
            Vector_<> combinedMargin;
            Vector_<> discountFactors;
            Vector_<Vector_<>> fxBuffers(aggregator.NumNettingSets());
            Vector_<const Vector_<>*> fxPtrs(aggregator.NumNettingSets(), nullptr);

            const size_t nPaths = config.simulation_.nPaths_;
            const size_t chunkSize = config.simulation_.chunkSize_;

            for (size_t offset = 0; offset < nPaths; offset += chunkSize) {
                const size_t batch = std::min(chunkSize, nPaths - offset);
                engine.GenerateChunk(offset, batch, &chunk);

                combinedMtm.Resize(batch * nObs * nTotal);
                std::fill(combinedMtm.begin(), combinedMtm.end(), 0.0);
                if (needSeparateMarginMtm) {
                    combinedMargin.Resize(batch * nObs * nTotal);
                    std::fill(combinedMargin.begin(), combinedMargin.end(), 0.0);
                }

                if (linearReval.has_value()) {
                    linearReval->EvaluateChunk(chunk, &linearMtmBuf);
                    if (linearMarginReval.has_value())
                        linearMarginReval->EvaluateChunk(chunk, &linearMarginBuf);
                    for (size_t p = 0; p < batch; ++p) {
                        for (size_t o = 0; o < nObs; ++o) {
                            const double* src = &linearMtmBuf[(p * nObs + o) * nLinear];
                            double* dst = &combinedMtm[(p * nObs + o) * nTotal];
                            for (size_t t = 0; t < nLinear; ++t)
                                dst[t] = src[t];
                            if (needSeparateMarginMtm) {
                                const double* mSrc = &linearMarginBuf[(p * nObs + o) * nLinear];
                                double* mDst = &combinedMargin[(p * nObs + o) * nTotal];
                                for (size_t t = 0; t < nLinear; ++t)
                                    mDst[t] = mSrc[t];
                            }
                        }
                    }
                }

                for (size_t b = 0; b < nBerm; ++b) {
                    bermHandles[b].EvaluateIntoChunk(chunk, obsDates, engine.NumFactors(), nLinear + b, nTotal, &combinedMtm,
                                                     needSeparateMarginMtm ? &combinedMargin : nullptr);
                }

                discountFactors.Resize(batch * nObs);
                for (size_t p = 0; p < batch; ++p)
                    for (size_t o = 0; o < nObs; ++o)
                        discountFactors[p * nObs + o] = chunk.DiscountFactor(p, obsSimIdx[o]);

                for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                    const auto* csa = aggregator.CsaForNettingSet(g);
                    if (csa != nullptr && csa->fxSpec_.has_value()) {
                        SimulateCollateralFxChunk(engine, chunk, obsDates, *csa->fxSpec_, &fxBuffers[g]);
                        fxPtrs[g] = &fxBuffers[g];
                    } else {
                        fxPtrs[g] = nullptr;
                    }
                }

                aggregator.ConsumeChunk(batch, nTotal, combinedMtm, needSeparateMarginMtm ? combinedMargin : combinedMtm, discountFactors, fxPtrs);
            }

            PortfolioWithBermudansResult_ res;
            res.xva_ = aggregator.Finalize(engine.Identity(), tradeIds);
            res.bermudanDiagnostics_.reserve(nBerm);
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
} // namespace Dal::Xva
