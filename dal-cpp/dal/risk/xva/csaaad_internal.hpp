#pragma once

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <type_traits>

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva::Detail {
    using JitRec_ = AAD::Jit::RecordNumber_;

    template <class T_> T_ SelectActive(const T_& condLhs, const T_& condRhs, bool greaterOrEqual, const T_& onTrue, const T_& onFalse) {
        if constexpr (std::is_same_v<T_, JitRec_>) {
            return greaterOrEqual ? AAD::Jit::Select(condLhs >= condRhs, onTrue, onFalse) : AAD::Jit::Select(condLhs > condRhs, onTrue, onFalse);
        } else {
            const double lhs = AAD::Value(condLhs);
            const double rhs = AAD::Value(condRhs);
            return (greaterOrEqual ? (lhs >= rhs) : (lhs > rhs)) ? onTrue : onFalse;
        }
    }

    template <class T_> T_ SmoothPosPart(const T_& x, double eps) {
        if constexpr (std::is_same_v<T_, JitRec_>) {
            if (eps <= 0.0)
                return Dal::max(x, JitRec_(0.0));
            const JitRec_ shifted = x + JitRec_(eps);
            const JitRec_ quad = (shifted * shifted) / JitRec_(4.0 * eps);
            return AAD::Jit::Select(x >= JitRec_(eps), x, AAD::Jit::Select(x <= JitRec_(-eps), JitRec_(0.0), quad));
        } else {
            const double v = AAD::Value(x);
            if (eps <= 0.0)
                return v > 0.0 ? x : T_(0.0);
            if (v >= eps)
                return x;
            if (v <= -eps)
                return T_(0.0);
            const T_ shifted = x + T_(eps);
            return (shifted * shifted) / T_(4.0 * eps);
        }
    }

    template <class T_> T_ SmoothNegPart(const T_& x, double eps) {
        const T_ negX = -x;
        return -SmoothPosPart<T_>(negX, eps);
    }

    template <class T_> T_ SmoothStepGate(const T_& val, double threshold, double eps) {
        if (eps <= 0.0)
            return SelectActive(val, T_(threshold), true, T_(1.0), T_(0.0));
        const T_ rawU = (val - T_(threshold - eps)) / T_(2.0 * eps);
        const T_ u = SelectActive(rawU, T_(1.0), true, T_(1.0), SelectActive(rawU, T_(0.0), false, rawU, T_(0.0)));
        return u * u * (T_(3.0) - T_(2.0) * u);
    }

    template <class T_> T_ TargetCollateralActive(const T_& mtmInCsa, const CsaTerms_& terms, double eps) {
        const T_ pos = SmoothPosPart<T_>(mtmInCsa - T_(terms.counterpartyThreshold_), eps);
        const T_ neg = SmoothNegPart<T_>(mtmInCsa + T_(terms.ownThreshold_), eps);
        return pos + neg + T_(terms.independentAmount_);
    }

    template <class T_>
    T_ AdvanceCollateralActive(const T_& mtmInCsa,
                               const T_& prevBal,
                               const CsaTerms_& terms,
                               bool isPostMaturityRelease,
                               double csaSmoothEps) {
        if constexpr (std::is_same_v<T_, JitRec_>) {
            if (terms.roundingIncrement_ > 0.0 && terms.roundingMode_ != CollateralRoundingMode_::Value_::None)
                throw AAD::Jit::Unsupported_{"CSA rounding increment requires tape fallback"};
        }
        const T_ target = TargetCollateralActive(mtmInCsa, terms, csaSmoothEps);
        if (isPostMaturityRelease && terms.waiveMtaOnMaturityRelease_)
            return target;
        const T_ delta = target - prevBal;
        const T_ zero(0.0);
        const T_ mta = SelectActive<T_>(delta, zero, false, T_(terms.counterpartyMta_), T_(terms.ownMta_));
        const T_ absDelta = SelectActive<T_>(delta, zero, true, delta, T_(-delta));
        const T_ w = (csaSmoothEps <= 0.0)
                         ? SelectActive<T_>(absDelta, mta, true, T_(1.0), T_(0.0))
                         : SmoothStepGate<T_>(T_(absDelta - mta), 0.0, csaSmoothEps);
        const T_ settled = prevBal + w * delta;
        if (terms.insideThresholdPolicy_ == InsideThresholdPolicy_::Value_::ZeroInsideThreshold) {
            const T_ belowUpper = SelectActive<T_>(T_(terms.counterpartyThreshold_), mtmInCsa, false, target, settled);
            return SelectActive<T_>(mtmInCsa, T_(-terms.ownThreshold_), false, belowUpper, settled);
        }
        return settled;
    }

    struct CsaFxRateDecomp_ {
        Vector_<> factorWeights_;
        double orthVolScale_ = 1.0;
        bool hasCorr_ = false;
    };

    inline CsaFxRateDecomp_ DecomposeCsaFxCorrelation(const Matrix_<>& rateCorr, const CollateralFxSpec_& fxSpec) {
        const size_t nFactors = static_cast<size_t>(rateCorr.Rows());
        CsaFxRateDecomp_ out{Vector_<>(nFactors, 0.0), 1.0, false};
        if (fxSpec.rateCorrelations_.empty())
            return out;
        REQUIRE(fxSpec.rateCorrelations_.size() == nFactors, "InvalidCollateralFxSpec: rateCorrelations size mismatch");
        const Matrix_<> lower = AAD::CovarianceFactor(rateCorr);
        Vector_<> u(nFactors, 0.0);
        double uSqSum = 0.0;
        for (size_t i = 0; i < nFactors; ++i) {
            double rhs = fxSpec.rateCorrelations_[i];
            for (size_t j = 0; j < i; ++j)
                rhs -= lower(static_cast<int>(i), static_cast<int>(j)) * u[j];
            const double diag = lower(static_cast<int>(i), static_cast<int>(i));
            u[i] = diag > 1e-14 ? (rhs / diag) : 0.0;
            uSqSum += u[i] * u[i];
        }
        REQUIRE(uSqSum <= 1.0 + 1e-12, "InvalidCollateralFxSpec: joint rate-FX correlation matrix is not PSD");
        for (size_t i = nFactors; i-- > 0;) {
            double rhs = u[i];
            for (size_t j = i + 1; j < nFactors; ++j)
                rhs -= lower(static_cast<int>(j), static_cast<int>(i)) * out.factorWeights_[j];
            const double diag = lower(static_cast<int>(i), static_cast<int>(i));
            out.factorWeights_[i] = diag > 1e-14 ? (rhs / diag) : 0.0;
        }
        out.orthVolScale_ = std::sqrt(std::max(0.0, 1.0 - uSqSum));
        out.hasCorr_ = uSqSum > 0.0;
        return out;
    }

    struct NsCsaRiskInfo_ {
        bool hasCsa_ = false;
        bool distinctMarginBoundary_ = false;
        bool hasForeignFx_ = false;
        CsaTerms_ terms_;
        CsaScheduleMap_ schedule_;
        CsaFxRateDecomp_ fxDecomp_;
        size_t fxOrthNormalOffset_ = 0;
        size_t fxOrthNormalCount_ = 0;
    };

    inline void InitNsCsaFxInfo(const Matrix_<>& rateCorr, size_t nSimSteps, NsCsaRiskInfo_* info, size_t* dimCursor) {
        if (!info->terms_.fxSpec_.has_value())
            return;
        info->hasForeignFx_ = true;
        info->fxDecomp_ = DecomposeCsaFxCorrelation(rateCorr, *info->terms_.fxSpec_);
        if (nSimSteps > 0 && info->terms_.fxSpec_->volatility_ > 0.0 && info->fxDecomp_.orthVolScale_ > 0.0) {
            info->fxOrthNormalOffset_ = *dimCursor;
            info->fxOrthNormalCount_ = nSimSteps;
            *dimCursor += nSimSteps;
        }
    }

    inline Vector_<NsCsaRiskInfo_> BuildNsCsaRiskInfos(const XvaEvaluationConfig_& config,
                                                       const Vector_<NettingSetGrouping_>& groupings,
                                                       const Vector_<XvaTrade_>& trades,
                                                       const Matrix_<>& rateCorr,
                                                       size_t nSimSteps,
                                                       size_t baseSimDim,
                                                       size_t* totalDimOut) {
        std::map<String_, const CsaTerms_*> byNs;
        for (const auto& csa : config.csaAgreements_)
            byNs.emplace(csa.nettingSetId_, &csa);
        Vector_<NsCsaRiskInfo_> infos(groupings.size());
        size_t dimCursor = baseSimDim;
        for (size_t g = 0; g < groupings.size(); ++g) {
            const auto it = byNs.find(groupings[g].nettingSetId_);
            if (it == byNs.end())
                continue;
            auto& info = infos[g];
            info.hasCsa_ = true;
            info.terms_ = *it->second;
            info.distinctMarginBoundary_ = (info.terms_.marginCallBoundary_ != config.paymentBoundary_);
            const Date_ mat = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_);
            info.schedule_ = BuildCsaScheduleMap(config.clockGrid_, info.terms_, mat.IsValid() ? std::optional<Date_>(mat) : std::nullopt);
            InitNsCsaFxInfo(rateCorr, nSimSteps, &info, &dimCursor);
        }
        *totalDimOut = dimCursor;
        return infos;
    }

    inline double StoppingRuleSurvival(const XvaEvaluationConfig_& cfg, FundingStoppingRule_ rule, const Date_& d) {
        const auto partyS = [&](const std::optional<CreditPartyInput_>& p) { return p.has_value() ? p->survivalCurve_.Survival(d) : 1.0; };
        if (rule == FundingStoppingRule_::Value_::NoDefault)
            return 1.0;
        if (rule == FundingStoppingRule_::Value_::CounterpartyDefault)
            return partyS(cfg.counterpartyCredit_);
        if (rule == FundingStoppingRule_::Value_::OwnDefault)
            return partyS(cfg.ownCredit_);
        return partyS(cfg.counterpartyCredit_) * partyS(cfg.ownCredit_);
    }

    struct FundingObsWeights_ {
        bool hasFva_ = false;
        bool hasColva_ = false;
        Vector_<> fcaObsWeights_;
        Vector_<> fbaObsWeights_;
        Vector_<Vector_<>> colvaObsWeightsByNs_;
    };

    inline void AccumulateSpreadObsWeights(const XvaEvaluationConfig_& config,
                                           const SpreadCurve_& spread,
                                           FundingStoppingRule_ rule,
                                           double scaleSign,
                                           Vector_<>* weights) {
        const auto& defGrid = config.clockGrid_.defaultGrid_;
        const auto& co = config.clockGrid_.closeoutDateIndex_;
        const double rho = config.integrationRightWeight_;
        for (size_t k = 0; k + 1 < defGrid.size(); ++k) {
            const double dt = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
            const double sAvg = 0.5 * (StoppingRuleSurvival(config, rule, defGrid[k]) + StoppingRuleSurvival(config, rule, defGrid[k + 1]));
            const double w = scaleSign * dt * spread.Rate(defGrid[k + 1]) * sAvg;
            (*weights)[co[k]] += (1.0 - rho) * w;
            (*weights)[co[k + 1]] += rho * w;
        }
    }

    inline const SpreadCurve_* ResolveColvaSpread(const ColvaConfig_& colva, const String_& nsId) {
        const auto it = colva.spreadByNettingSet_.find(nsId);
        if (it != colva.spreadByNettingSet_.end())
            return &it->second;
        return colva.defaultSpread_.rates_.empty() ? nullptr : &colva.defaultSpread_;
    }

    inline void PopulateColvaObsWeights(const XvaEvaluationConfig_& config,
                                        const Vector_<NettingSetGrouping_>& groupings,
                                        const ColvaConfig_& colva,
                                        double costSign,
                                        FundingObsWeights_* out) {
        if (!colva.enabled_)
            return;
        colva.Validate();
        out->hasColva_ = true;
        const size_t nObs = config.clockGrid_.observationDates_.size();
        out->colvaObsWeightsByNs_.Resize(groupings.size());
        for (size_t g = 0; g < groupings.size(); ++g) {
            out->colvaObsWeightsByNs_[g] = Vector_<>(nObs, 0.0);
            const SpreadCurve_* sc = ResolveColvaSpread(colva, groupings[g].nettingSetId_);
            if (sc != nullptr && !sc->IsIdenticallyZero())
                AccumulateSpreadObsWeights(config, *sc, colva.stoppingRule_, costSign, &out->colvaObsWeightsByNs_[g]);
        }
    }

    inline FundingObsWeights_ BuildFundingObsWeights(const XvaEvaluationConfig_& config,
                                                     const Vector_<NettingSetGrouping_>& groupings,
                                                     const std::optional<FundingCapitalConfig_>& fcOpt) {
        FundingObsWeights_ out;
        if (!fcOpt.has_value() || config.clockGrid_.defaultGrid_.size() < 2)
            return out;
        const size_t nObs = config.clockGrid_.observationDates_.size();
        const double costSign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
        if (fcOpt->fva_.enabled_) {
            fcOpt->fva_.Validate();
            out.hasFva_ = true;
            out.fcaObsWeights_ = Vector_<>(nObs, 0.0);
            out.fbaObsWeights_ = Vector_<>(nObs, 0.0);
            AccumulateSpreadObsWeights(config, fcOpt->fva_.borrowingSpread_, fcOpt->fva_.stoppingRule_, costSign, &out.fcaObsWeights_);
            AccumulateSpreadObsWeights(config, fcOpt->fva_.lendingSpread_, fcOpt->fva_.stoppingRule_, -costSign, &out.fbaObsWeights_);
        }
        PopulateColvaObsWeights(config, groupings, fcOpt->colva_, costSign, &out);
        return out;
    }

    struct CalibratedWwrMultipliers_ {
        bool hasCptyWwr_ = false;
        bool hasOwnWwr_ = false;
        Vector_<> cptyBeta_;
        Vector_<> ownBeta_;
        Vector_<> cptyMultipliers_; // length = nIntervals
        Vector_<> ownMultipliers_;  // length = nIntervals
        Vector_<size_t> intervalSimIdx_;
        Vector_<> intervalDt_;
    };

    inline double SolveWwrIntervalMultiplier(const Vector_<>& surv, const Vector_<>& rawScale, double dt, double targetSNext) {
        const size_t nPaths = surv.size();
        auto meanNext = [&](double c) {
            double s = 0.0;
            for (size_t p = 0; p < nPaths; ++p)
                s += surv[p] * std::exp(-c * rawScale[p] * dt);
            return s / static_cast<double>(nPaths);
        };
        const double sCurr = meanNext(0.0);
        if (!(targetSNext < sCurr - 1e-15 && dt > 0.0))
            return 0.0;
        double lo = 0.0;
        double hi = std::max(1e-4, -std::log(std::max(targetSNext / sCurr, 1e-12)) / dt);
        while (meanNext(hi) > targetSNext && hi < 1e6)
            hi *= 2.0;
        for (int it = 0; it < 80; ++it) {
            const double mid = 0.5 * (lo + hi);
            (meanNext(mid) > targetSNext ? lo : hi) = mid;
        }
        return 0.5 * (lo + hi);
    }

    inline Vector_<> CalibrateWwrMultipliersPass(const GsrPathEngine_& refEngine,
                                                 const Vector_<Date_>& defaultGrid,
                                                 const SurvivalCurve_& target,
                                                 const Vector_<>& beta,
                                                 size_t nPaths) {
        const size_t nInt = defaultGrid.size() - 1;
        Vector_<> out(nInt, 0.0);
        if (nInt == 0 || nPaths == 0)
            return out;
        GsrPathChunk_ fullChunk;
        refEngine.GenerateChunk(0, nPaths, &fullChunk);
        const size_t nF = beta.size();
        Vector_<double> surv(nPaths, 1.0), rawScale(nPaths, 1.0);
        for (size_t k = 0; k < nInt; ++k) {
            const double dt = (defaultGrid[k + 1] - defaultGrid[k]) / DAYS_PER_YEAR;
            const size_t sIdx = refEngine.DateIndex(defaultGrid[k + 1]);
            for (size_t p = 0; p < nPaths; ++p) {
                const double* st = fullChunk.State(p, sIdx);
                double dot = 0.0;
                for (size_t f = 0; f < nF; ++f)
                    dot += beta[f] * st[f];
                rawScale[p] = std::exp(std::clamp(dot, -20.0, 20.0));
            }
            const double c = SolveWwrIntervalMultiplier(surv, rawScale, dt, target.Survival(defaultGrid[k + 1]));
            out[k] = c;
            for (size_t p = 0; p < nPaths; ++p)
                surv[p] *= std::exp(-c * rawScale[p] * dt);
        }
        return out;
    }

    inline CalibratedWwrMultipliers_ PrepareCalibratedWwr(const GsrPathEngine_& refEngine,
                                                         const XvaEvaluationConfig_& config,
                                                         const std::optional<FactorWwrSpec_>& specOpt) {
        CalibratedWwrMultipliers_ out;
        if (!specOpt.has_value() || config.clockGrid_.defaultGrid_.size() < 2)
            return out;
        const auto& defGrid = config.clockGrid_.defaultGrid_;
        const size_t nInt = defGrid.size() - 1;
        out.intervalSimIdx_.Resize(nInt);
        out.intervalDt_.Resize(nInt);
        for (size_t k = 0; k < nInt; ++k) {
            out.intervalSimIdx_[k] = refEngine.DateIndex(defGrid[k + 1]);
            out.intervalDt_[k] = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
        }
        if (!specOpt->counterpartyBeta_.empty() && config.counterpartyCredit_.has_value()) {
            REQUIRE(specOpt->counterpartyBeta_.size() == refEngine.NumFactors(), "InvalidWwrSpec: counterpartyBeta size mismatch");
            out.hasCptyWwr_ = true;
            out.cptyBeta_ = specOpt->counterpartyBeta_;
            out.cptyMultipliers_ = CalibrateWwrMultipliersPass(refEngine, defGrid, config.counterpartyCredit_->survivalCurve_, out.cptyBeta_,
                                                               config.simulation_.nPaths_);
        }
        if (!specOpt->ownBeta_.empty() && config.ownCredit_.has_value()) {
            REQUIRE(specOpt->ownBeta_.size() == refEngine.NumFactors(), "InvalidWwrSpec: ownBeta size mismatch");
            out.hasOwnWwr_ = true;
            out.ownBeta_ = specOpt->ownBeta_;
            out.ownMultipliers_ =
                CalibrateWwrMultipliersPass(refEngine, defGrid, config.ownCredit_->survivalCurve_, out.ownBeta_, config.simulation_.nPaths_);
        }
        return out;
    }

    inline std::string LowerAsciiString(const String_& src) {
        std::string out(src.begin(), src.end());
        for (char& ch : out)
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch - 'A' + 'a');
        return out;
    }

    inline std::unique_ptr<Random_> CreateCsaFxGenerator(const XvaSimulationSettings_& settings, int seedOffset, size_t dim, size_t absOffset) {
        const std::string rsg = LowerAsciiString(settings.rsg_);
        const int fxSeed = settings.seed_ + seedOffset;
        if (rsg == "mrg32" || rsg == "irn") {
            auto gen = New(RNGType_(rsg == "mrg32" ? "MRG32" : "IRN"), fxSeed, dim, true);
            if (absOffset > 0)
                gen->SkipNormalTo(absOffset);
            return gen;
        }
        if (rsg == "sobol" || rsg == "rqmc")
            return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(fxSeed), true, false);
        THROW("InvalidCollateralFxSpec: unsupported rsg '" + settings.rsg_ + "'");
    }
} // namespace Dal::Xva::Detail
