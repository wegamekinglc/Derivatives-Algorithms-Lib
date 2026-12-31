#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

#include <dal/math/matrix/covariance.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
#include <dal/auto/MG_CollateralRoundingMode_enum.inc>
#include <dal/auto/MG_InsideThresholdPolicy_enum.inc>

    namespace Xva {
        namespace {
            double ApplyRounding(double transfer, double increment, CollateralRoundingMode_ mode) {
                if (increment <= 0.0 || mode == CollateralRoundingMode_::Value_::None)
                    return transfer;
                const double units = transfer / increment;
                switch (mode.Switch()) {
                case CollateralRoundingMode_::Value_::Nearest:
                    return std::round(units) * increment;
                case CollateralRoundingMode_::Value_::Up:
                    return std::ceil(units) * increment;
                case CollateralRoundingMode_::Value_::Down:
                    return std::floor(units) * increment;
                default:
                    return transfer;
                }
            }

            String_ LowerAscii(const String_& input) {
                std::string out(input.begin(), input.end());
                for (char& ch : out)
                    if (ch >= 'A' && ch <= 'Z')
                        ch = static_cast<char>(ch - 'A' + 'a');
                return String_(out);
            }

            std::unique_ptr<Random_> CreateFxGenerator(const XvaSimulationSettings_& settings, int seedOffset, size_t dim, size_t absOffset) {
                const String_ rsg = LowerAscii(settings.rsg_);
                const int fxSeed = settings.seed_ + seedOffset;
                if (rsg == "mrg32") {
                    auto gen = New(RNGType_("MRG32"), fxSeed, dim, true);
                    if (absOffset > 0)
                        gen->SkipNormalTo(absOffset);
                    return gen;
                }
                if (rsg == "irn") {
                    auto gen = New(RNGType_("IRN"), fxSeed, dim, true);
                    if (absOffset > 0)
                        gen->SkipNormalTo(absOffset);
                    return gen;
                }
                if (rsg == "sobol" || rsg == "rqmc")
                    return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(fxSeed), true, false);
                THROW("InvalidCollateralFxSpec: unsupported rsg '" + settings.rsg_ + "'");
            }
        } // namespace

        void CollateralFxSpec_::Validate() const {
            REQUIRE(std::isfinite(spot_) && spot_ > 0.0, "InvalidCollateralFxSpec: spot must be finite and positive");
            REQUIRE(std::isfinite(foreignFlatRate_), "InvalidCollateralFxSpec: foreignFlatRate must be finite");
            REQUIRE(std::isfinite(volatility_) && volatility_ >= 0.0, "InvalidCollateralFxSpec: volatility must be finite and non-negative");
            for (const double rho : rateCorrelations_)
                REQUIRE(std::isfinite(rho) && rho >= -1.0 && rho <= 1.0, "InvalidCollateralFxSpec: correlation must lie in [-1, 1]");
        }

        void CsaTerms_::Validate() const {
            REQUIRE(!nettingSetId_.empty(), "InvalidCsaTerms: nettingSetId must be non-empty");
            REQUIRE(std::isfinite(counterpartyThreshold_) && counterpartyThreshold_ >= 0.0,
                    "InvalidCsaTerms: counterpartyThreshold must be finite and non-negative");
            REQUIRE(std::isfinite(ownThreshold_) && ownThreshold_ >= 0.0, "InvalidCsaTerms: ownThreshold must be finite and non-negative");
            REQUIRE(std::isfinite(counterpartyMta_) && counterpartyMta_ >= 0.0, "InvalidCsaTerms: counterpartyMta must be finite and non-negative");
            REQUIRE(std::isfinite(ownMta_) && ownMta_ >= 0.0, "InvalidCsaTerms: ownMta must be finite and non-negative");
            REQUIRE(std::isfinite(independentAmount_), "InvalidCsaTerms: independentAmount must be finite");
            REQUIRE(std::isfinite(initialBalance_), "InvalidCsaTerms: initialBalance must be finite");
            REQUIRE(std::isfinite(roundingIncrement_) && roundingIncrement_ >= 0.0,
                    "InvalidCsaTerms: roundingIncrement must be finite and non-negative");
            REQUIRE(roundingMode_ != CollateralRoundingMode_::Value_::_NOT_SET, "InvalidCsaTerms: roundingMode must be set");
            REQUIRE(insideThresholdPolicy_ != InsideThresholdPolicy_::Value_::_NOT_SET, "InvalidCsaTerms: insideThresholdPolicy must be set");
            REQUIRE(marginCallBoundary_ != PaymentBoundary_::Value_::_NOT_SET, "InvalidCsaTerms: marginCallBoundary must be set");
            REQUIRE(mporDays_ >= 0, "InvalidCsaTerms: mporDays must be non-negative");
            if (finalMaturityDate_.has_value())
                REQUIRE(finalMaturityDate_->IsValid(), "InvalidCsaTerms: invalid finalMaturityDate");
            if (fxSpec_.has_value())
                fxSpec_->Validate();
        }

        CsaTerms_ CsaTerms_::Symmetric(const String_& nettingSetId, double threshold, double mta, int mporDays, double independentAmount) {
            CsaTerms_ terms;
            terms.nettingSetId_ = nettingSetId;
            terms.counterpartyThreshold_ = threshold;
            terms.ownThreshold_ = threshold;
            terms.counterpartyMta_ = mta;
            terms.ownMta_ = mta;
            terms.mporDays_ = mporDays;
            terms.independentAmount_ = independentAmount;
            terms.Validate();
            return terms;
        }

        double TargetCollateralBalance(double mtmInCsaCcy, const CsaTerms_& terms) {
            const double posTarget = mtmInCsaCcy > terms.counterpartyThreshold_ ? (mtmInCsaCcy - terms.counterpartyThreshold_) : 0.0;
            const double negTarget = mtmInCsaCcy < -terms.ownThreshold_ ? (mtmInCsaCcy + terms.ownThreshold_) : 0.0;
            return posTarget + negTarget + terms.independentAmount_;
        }

        double AdvanceCollateralBalance(double mtmInCsaCcy, double previousBalanceInCsaCcy, const CsaTerms_& terms, bool isPostMaturityRelease) {
            const double target = TargetCollateralBalance(mtmInCsaCcy, terms);
            const double delta = target - previousBalanceInCsaCcy;
            if (delta == 0.0)
                return previousBalanceInCsaCcy;

            if (isPostMaturityRelease && terms.waiveMtaOnMaturityRelease_)
                return target;

            const bool insideThresholds = mtmInCsaCcy > -terms.ownThreshold_ && mtmInCsaCcy < terms.counterpartyThreshold_;
            const bool waiveInside =
                insideThresholds && terms.insideThresholdPolicy_ == InsideThresholdPolicy_::Value_::ZeroInsideThreshold;

            const double mta = delta > 0.0 ? terms.counterpartyMta_ : terms.ownMta_;
            if (!waiveInside && std::abs(delta) < mta)
                return previousBalanceInCsaCcy;

            const double transfer = waiveInside ? delta : ApplyRounding(delta, terms.roundingIncrement_, terms.roundingMode_);
            return previousBalanceInCsaCcy + transfer;
        }

        Date_ InferNettingSetFinalMaturity(const Vector_<XvaTrade_>& trades, const Vector_<size_t>& tradeIndices) {
            Date_ latest;
            const auto bump = [&](const Date_& d) {
                if (d.IsValid() && (!latest.IsValid() || d > latest))
                    latest = d;
            };
            for (const size_t idx : tradeIndices) {
                const auto& trade = trades[idx];
                for (const auto& c : trade.fixedCoupons_)
                    bump(c.paymentDate_);
                for (const auto& c : trade.floatCoupons_)
                    bump(c.paymentDate_);
                for (const auto& c : trade.fras_)
                    bump(c.paymentDate_);
                for (const auto& c : trade.oisCoupons_)
                    bump(c.paymentDate_);
            }
            return latest;
        }

        CsaScheduleMap_ BuildCsaScheduleMap(const ExposureClockGrid_& clockGrid,
                                            const CsaTerms_& terms,
                                            const std::optional<Date_>& inferredFinalMaturity) {
            clockGrid.Validate();
            terms.Validate();

            const auto& obsDates = clockGrid.observationDates_;
            const size_t nObs = obsDates.size();
            const Vector_<Date_>& callDates = clockGrid.marginCallDates_.empty() ? obsDates : clockGrid.marginCallDates_;

            const std::optional<Date_> finalMat = terms.finalMaturityDate_.has_value() ? terms.finalMaturityDate_ : inferredFinalMaturity;

            CsaScheduleMap_ map;
            map.isMarginCallObs_.Resize(nObs);
            map.isPostMaturityCall_.Resize(nObs);
            map.effectiveCallObsIndex_.Resize(nObs);

            Vector_<size_t> callObsIndices;
            callObsIndices.reserve(callDates.size());
            for (size_t o = 0; o < nObs; ++o) {
                const bool isCall = std::binary_search(callDates.begin(), callDates.end(), obsDates[o]);
                map.isMarginCallObs_[o] = isCall;
                bool postMat = false;
                if (isCall && finalMat.has_value() && finalMat->IsValid()) {
                    if (terms.marginCallBoundary_ == PaymentBoundary_::Value_::PostPayment)
                        postMat = obsDates[o] >= *finalMat;
                    else
                        postMat = obsDates[o] > *finalMat;
                }
                map.isPostMaturityCall_[o] = postMat;
                if (isCall)
                    callObsIndices.push_back(o);
            }

            const Date_ valDate = clockGrid.valuationDate_;
            for (size_t o = 0; o < nObs; ++o) {
                Date_ lookup = obsDates[o].AddDays(-terms.mporDays_);
                if (terms.clampEffectiveDateToValuation_ && lookup < valDate)
                    lookup = valDate;

                // Latest margin call date <= lookup (strictly no interpolation across call dates).
                std::optional<size_t> effective;
                for (size_t cIdx : callObsIndices) {
                    if (obsDates[cIdx] <= lookup)
                        effective = cIdx;
                    else
                        break;
                }
                map.effectiveCallObsIndex_[o] = effective;
            }
            return map;
        }

        void EvaluatePathCollateral(const CsaTerms_& terms,
                                    const CsaScheduleMap_& schedule,
                                    const double* marginMtmAtObs,
                                    const double* fxRatesAtObs,
                                    size_t numObs,
                                    Vector_<>* settledBalanceCsa,
                                    Vector_<>* effectiveCollateralRep) {
            REQUIRE(settledBalanceCsa != nullptr && effectiveCollateralRep != nullptr, "InvalidCsaOutput: null output vector");
            settledBalanceCsa->Resize(numObs);
            effectiveCollateralRep->Resize(numObs);

            double balanceCsa = terms.initialBalance_;
            for (size_t o = 0; o < numObs; ++o) {
                const double fx = fxRatesAtObs != nullptr ? fxRatesAtObs[o] : 1.0;
                if (schedule.isMarginCallObs_[o]) {
                    const double mtmCsa = marginMtmAtObs[o] / fx;
                    balanceCsa = AdvanceCollateralBalance(mtmCsa, balanceCsa, terms, schedule.isPostMaturityCall_[o]);
                }
                (*settledBalanceCsa)[o] = balanceCsa;
            }

            for (size_t o = 0; o < numObs; ++o) {
                const double fxCloseout = fxRatesAtObs != nullptr ? fxRatesAtObs[o] : 1.0;
                const double frozenCsa =
                    schedule.effectiveCallObsIndex_[o].has_value() ? (*settledBalanceCsa)[*schedule.effectiveCallObsIndex_[o]] : terms.initialBalance_;
                (*effectiveCollateralRep)[o] = frozenCsa * fxCloseout;
            }
        }

        void SimulateCollateralFxChunk(const GsrPathEngine_& engine,
                                       const GsrPathChunk_& chunk,
                                       const Vector_<Date_>& observationDates,
                                       const CollateralFxSpec_& fxSpec,
                                       Vector_<>* fxRatesOut) {
            fxSpec.Validate();
            REQUIRE(fxRatesOut != nullptr, "InvalidCollateralFxOutput: null fxRatesOut");
            const size_t nPaths = chunk.pathCount_;
            const size_t nObs = observationDates.size();
            const size_t nFactors = engine.NumFactors();
            fxRatesOut->Resize(nPaths * nObs);
            if (nPaths == 0 || nObs == 0)
                return;

            Vector_<size_t> obsSimIdx(nObs);
            for (size_t o = 0; o < nObs; ++o)
                obsSimIdx[o] = engine.DateIndex(observationDates[o]);

            const auto& simDates = engine.SimDates();
            const auto& simTimes = engine.SimTimes();
            const size_t nSim = simDates.size();

            // Decompose FX Brownian shock into exact component correlated with domestic GSR factors + orthogonal shock:
            // Solve L u = rho and L^T c = u so Cov(c^T w, w) = R c = rho and Var(c^T w) = ||u||^2 = rho^T R^{-1} rho <= 1.
            Vector_<> fxFactorWeights(nFactors, 0.0);
            double orthVolScale = 1.0;
            bool hasCorr = false;
            if (!fxSpec.rateCorrelations_.empty()) {
                REQUIRE(fxSpec.rateCorrelations_.size() == nFactors,
                        "InvalidCollateralFxSpec: rateCorrelations size must match GSR factor count");
                const Matrix_<> lower = AAD::CovarianceFactor(engine.FactorCorrelations());
                Vector_<> u(nFactors, 0.0);
                double uSqSum = 0.0;
                for (size_t i = 0; i < nFactors; ++i) {
                    double rhs = fxSpec.rateCorrelations_[i];
                    for (size_t j = 0; j < i; ++j)
                        rhs -= lower(static_cast<int>(i), static_cast<int>(j)) * u[j];
                    const double diag = lower(static_cast<int>(i), static_cast<int>(i));
                    if (diag > 1e-14)
                        u[i] = rhs / diag;
                    else
                        REQUIRE(std::abs(rhs) <= 1e-12, "InvalidCollateralFxSpec: correlation inconsistent with singular rate correlation matrix");
                    uSqSum += u[i] * u[i];
                }
                REQUIRE(uSqSum <= 1.0 + 1e-12, "InvalidCollateralFxSpec: joint rate-FX correlation matrix is not positive semi-definite");
                for (size_t i = nFactors; i-- > 0;) {
                    double rhs = u[i];
                    for (size_t j = i + 1; j < nFactors; ++j)
                        rhs -= lower(static_cast<int>(j), static_cast<int>(i)) * fxFactorWeights[j];
                    const double diag = lower(static_cast<int>(i), static_cast<int>(i));
                    fxFactorWeights[i] = diag > 1e-14 ? rhs / diag : 0.0;
                }
                orthVolScale = std::sqrt(std::max(0.0, 1.0 - uSqSum));
                hasCorr = uSqSum > 0.0;
            }

            const size_t nSteps = nSim > 1 ? nSim - 1 : 0;
            std::unique_ptr<Random_> gen;
            Vector_<> normals;
            if (nSteps > 0 && fxSpec.volatility_ > 0.0 && orthVolScale > 0.0) {
                gen = CreateFxGenerator(engine.Settings(), fxSpec.seedOffset_, nSteps, chunk.pathOffset_);
                normals.Resize(nSteps);
            }

            // Precompute per-step GSR factor standard deviations for extracting standardized rate increments when correlated.
            Vector_<Vector_<>> stepFactorStd(nSim);
            if (hasCorr) {
                for (size_t k = 1; k < nSim; ++k) {
                    const auto vStep = engine.StateVariance(simTimes[k - 1], simTimes[k]);
                    stepFactorStd[k].Resize(nFactors);
                    for (size_t f = 0; f < nFactors; ++f)
                        stepFactorStd[k][f] = std::sqrt(std::max(0.0, vStep(static_cast<int>(f), static_cast<int>(f))));
                }
            }

            const double logSpot0 = std::log(fxSpec.spot_);
            const double halfVolSq = 0.5 * fxSpec.volatility_ * fxSpec.volatility_;
            Vector_<> pathFxSim(nSim);

            for (size_t p = 0; p < nPaths; ++p) {
                if (gen)
                    gen->FillNormal(&normals);

                double logS = logSpot0;
                pathFxSim[0] = fxSpec.spot_;
                for (size_t k = 1; k < nSim; ++k) {
                    const double dt = simTimes[k] - simTimes[k - 1];
                    const double dLogNd = chunk.LogNumeraire(p, k) - chunk.LogNumeraire(p, k - 1);
                    double zFx = 0.0;
                    if (fxSpec.volatility_ > 0.0) {
                        if (hasCorr) {
                            const double* prevState = chunk.State(p, k - 1);
                            const double* currState = chunk.State(p, k);
                            for (size_t f = 0; f < nFactors; ++f)
                                if (stepFactorStd[k][f] > 0.0)
                                    zFx += fxFactorWeights[f] * ((currState[f] - prevState[f]) / stepFactorStd[k][f]);
                        }
                        if (gen)
                            zFx += orthVolScale * normals[k - 1];
                    }
                    logS += dLogNd - (fxSpec.foreignFlatRate_ + halfVolSq) * dt + fxSpec.volatility_ * std::sqrt(dt) * zFx;
                    pathFxSim[k] = std::exp(logS);
                }

                for (size_t o = 0; o < nObs; ++o)
                    (*fxRatesOut)[p * nObs + o] = pathFxSim[obsSimIdx[o]];
            }
        }
    } // namespace Xva
} // namespace Dal
