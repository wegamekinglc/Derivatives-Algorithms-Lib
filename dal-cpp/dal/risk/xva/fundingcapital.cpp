#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>

#include <dal/platform/consts.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
#include <dal/auto/MG_FundingStoppingRule_enum.inc>
#include <dal/auto/MG_KvaCapitalMode_enum.inc>
#include <dal/auto/MG_MvaModelMode_enum.inc>

    namespace Xva {
        namespace {
            double PartySurvival(const std::optional<CreditPartyInput_>& party, const Date_& d) {
                return party.has_value() ? party->survivalCurve_.Survival(d) : 1.0;
            }

            double StoppingSurvival(const XvaEvaluationConfig_& cfg, FundingStoppingRule_ rule, const Date_& d) {
                if (rule == FundingStoppingRule_::Value_::NoDefault)
                    return 1.0;
                if (rule == FundingStoppingRule_::Value_::CounterpartyDefault)
                    return PartySurvival(cfg.counterpartyCredit_, d);
                if (rule == FundingStoppingRule_::Value_::OwnDefault)
                    return PartySurvival(cfg.ownCredit_, d);
                if (rule == FundingStoppingRule_::Value_::FirstToDefault)
                    return PartySurvival(cfg.counterpartyCredit_, d) * PartySurvival(cfg.ownCredit_, d);
                THROW("InvalidFundingStoppingRule: stopping rule must be set");
            }

            double IntervalAverage(double leftVal, double rightVal, double rightWeight) {
                return (1.0 - rightWeight) * leftVal + rightWeight * rightVal;
            }

            double MeanDfAt(const PortfolioXvaResult_& res, size_t obsIdx) {
                return obsIdx < res.meanDiscountFactors_.size() ? res.meanDiscountFactors_[obsIdx] : 1.0;
            }

            void RequireNonNegativeFinite(double val, const char* msg) { REQUIRE(std::isfinite(val) && val >= 0.0, msg); }

            void AccumulateFva(const PortfolioXvaResult_& creditResult,
                               const XvaEvaluationConfig_& creditConfig,
                               const FvaConfig_& fva,
                               double costSign,
                               FullXvaSummary_* summary) {
                const auto& defGrid = creditConfig.clockGrid_.defaultGrid_;
                const auto& co = creditConfig.clockGrid_.closeoutDateIndex_;
                const size_t nIntervals = defGrid.size() - 1;
                const double rho = creditConfig.integrationRightWeight_;
                summary->fcaPeriodContributions_.Resize(nIntervals);
                summary->fbaPeriodContributions_.Resize(nIntervals);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double dt = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
                    const double sAvg = 0.5 * (StoppingSurvival(creditConfig, fva.stoppingRule_, defGrid[k]) +
                                               StoppingSurvival(creditConfig, fva.stoppingRule_, defGrid[k + 1]));
                    const double discEe =
                        IntervalAverage(creditResult.portfolioDiscountedEe_[co[k]], creditResult.portfolioDiscountedEe_[co[k + 1]], rho);
                    const double discEne =
                        IntervalAverage(creditResult.portfolioDiscountedEne_[co[k]], creditResult.portfolioDiscountedEne_[co[k + 1]], rho);
                    const double fcaTerm = costSign * dt * fva.borrowingSpread_.Rate(defGrid[k + 1]) * sAvg * discEe;
                    const double fbaTerm = (-costSign) * dt * fva.lendingSpread_.Rate(defGrid[k + 1]) * sAvg * (-discEne);
                    summary->fcaPeriodContributions_[k] = fcaTerm;
                    summary->fbaPeriodContributions_[k] = fbaTerm;
                    summary->fca_ += fcaTerm;
                    summary->fba_ += fbaTerm;
                }
                summary->fva_ = summary->fca_ + summary->fba_;
            }

            const SpreadCurve_* ResolveColvaSpreadCurve(const ColvaConfig_& colva, const String_& nsId) {
                const auto it = colva.spreadByNettingSet_.find(nsId);
                if (it != colva.spreadByNettingSet_.end())
                    return &it->second;
                return colva.defaultSpread_.rates_.empty() ? nullptr : &colva.defaultSpread_;
            }

            void AccumulateColva(const PortfolioXvaResult_& creditResult,
                                 const XvaEvaluationConfig_& creditConfig,
                                 const ColvaConfig_& colva,
                                 double costSign,
                                 FullXvaSummary_* summary) {
                const auto& defGrid = creditConfig.clockGrid_.defaultGrid_;
                const auto& co = creditConfig.clockGrid_.closeoutDateIndex_;
                const size_t nObs = creditResult.observationDates_.size();
                const size_t nIntervals = defGrid.size() - 1;
                const double rho = creditConfig.integrationRightWeight_;
                summary->colvaPeriodContributions_.Resize(nIntervals);
                std::fill(summary->colvaPeriodContributions_.begin(), summary->colvaPeriodContributions_.end(), 0.0);
                for (const auto& ns : creditResult.nettingSets_) {
                    const SpreadCurve_* curvePtr =
                        (ns.hasCsa_ && ns.discountedExpectedCollateralBalance_.size() == nObs) ? ResolveColvaSpreadCurve(colva, ns.nettingSetId_)
                                                                                               : nullptr;
                    if (curvePtr == nullptr || curvePtr->IsIdenticallyZero())
                        continue;
                    for (size_t k = 0; k < nIntervals; ++k) {
                        const double dt = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
                        const double sAvg = 0.5 * (StoppingSurvival(creditConfig, colva.stoppingRule_, defGrid[k]) +
                                                   StoppingSurvival(creditConfig, colva.stoppingRule_, defGrid[k + 1]));
                        const double discColl = IntervalAverage(ns.discountedExpectedCollateralBalance_[co[k]],
                                                                ns.discountedExpectedCollateralBalance_[co[k + 1]], rho);
                        const double term = costSign * dt * curvePtr->Rate(defGrid[k + 1]) * sAvg * discColl;
                        summary->colvaPeriodContributions_[k] += term;
                        summary->colva_ += term;
                    }
                }
            }

            double ComputeObservationIm(const PortfolioXvaResult_& creditResult,
                                        const MvaConfig_& mva,
                                        size_t obsIdx,
                                        double horizonDays,
                                        double mporScale) {
                if (mva.mode_ == MvaModelMode_::Value_::StaticScalarScale) {
                    const double ref = mva.usePfeForStaticScale_ ? creditResult.portfolioPfe_[obsIdx] : creditResult.portfolioEe_[obsIdx];
                    return std::max(mva.staticImFloor_, mva.imScaleFactor_ * ref);
                }
                const auto& obsDates = creditResult.observationDates_;
                const double dv01 =
                    !mva.sensitivityDv01Profile_.empty()
                        ? std::abs(mva.sensitivityDv01Profile_[obsIdx])
                        : std::abs(mva.initialDv01_) * std::max(0.0, static_cast<double>(obsDates.back() - obsDates[obsIdx]) / horizonDays);
                return mva.simmRiskWeight_ * dv01 * mporScale;
            }

            void IntegrateProfileCost(const PortfolioXvaResult_& creditResult,
                                      const XvaEvaluationConfig_& creditConfig,
                                      const Vector_<>& profile,
                                      const SpreadCurve_& spread,
                                      FundingStoppingRule_ rule,
                                      double costSign,
                                      Vector_<>* periodContribs,
                                      double* totalOut) {
                const auto& defGrid = creditConfig.clockGrid_.defaultGrid_;
                const auto& co = creditConfig.clockGrid_.closeoutDateIndex_;
                const size_t nIntervals = defGrid.size() - 1;
                const double rho = creditConfig.integrationRightWeight_;
                periodContribs->Resize(nIntervals);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double dt = (defGrid[k + 1] - defGrid[k]) / DAYS_PER_YEAR;
                    const double sAvg =
                        0.5 * (StoppingSurvival(creditConfig, rule, defGrid[k]) + StoppingSurvival(creditConfig, rule, defGrid[k + 1]));
                    const double discVal =
                        IntervalAverage(MeanDfAt(creditResult, co[k]) * profile[co[k]], MeanDfAt(creditResult, co[k + 1]) * profile[co[k + 1]], rho);
                    const double term = costSign * dt * spread.Rate(defGrid[k + 1]) * sAvg * discVal;
                    (*periodContribs)[k] = term;
                    *totalOut += term;
                }
            }

            void AccumulateMva(const PortfolioXvaResult_& creditResult,
                               const XvaEvaluationConfig_& creditConfig,
                               const MvaConfig_& mva,
                               double costSign,
                               FullXvaSummary_* summary) {
                const auto& obsDates = creditResult.observationDates_;
                summary->imProfile_.Resize(obsDates.size());
                const double horizonDays = std::max(1.0, static_cast<double>(obsDates.back() - obsDates.front()));
                const double mporScale = std::sqrt(static_cast<double>(mva.mporDays_) / 10.0);
                for (size_t o = 0; o < obsDates.size(); ++o)
                    summary->imProfile_[o] = ComputeObservationIm(creditResult, mva, o, horizonDays, mporScale);
                IntegrateProfileCost(creditResult, creditConfig, summary->imProfile_, mva.imFundingSpread_, mva.stoppingRule_, costSign,
                                     &summary->mvaPeriodContributions_, &summary->mva_);
            }

            void AccumulateKva(const PortfolioXvaResult_& creditResult,
                               const XvaEvaluationConfig_& creditConfig,
                               const KvaConfig_& kva,
                               double costSign,
                               FullXvaSummary_* summary) {
                const size_t nObs = creditResult.observationDates_.size();
                summary->capitalProfile_.Resize(nObs);
                const double mult = kva.capitalRatio_ * kva.alphaMultiplier_ * kva.rwaWeight_;
                for (size_t o = 0; o < nObs; ++o)
                    summary->capitalProfile_[o] = kva.mode_ == KvaCapitalMode_::Value_::CustomProfile ? std::max(0.0, kva.customCapitalProfile_[o])
                                                                                                      : mult * creditResult.portfolioEe_[o];
                IntegrateProfileCost(creditResult, creditConfig, summary->capitalProfile_, kva.hurdleRate_, kva.stoppingRule_, costSign,
                                     &summary->kvaPeriodContributions_, &summary->kva_);
            }
        } // namespace

        void SpreadCurve_::Validate() const {
            REQUIRE(valuationDate_.IsValid(), "InvalidSpreadCurve: valuationDate must be valid");
            REQUIRE(!rates_.empty(), "InvalidSpreadCurve: rates must be non-empty");
            if (pillarDates_.empty()) {
                REQUIRE(rates_.size() == 1, "InvalidSpreadCurve: flat spread curve requires exactly one rate");
                REQUIRE(std::isfinite(rates_[0]), "InvalidSpreadCurve: rate must be finite");
                return;
            }
            REQUIRE(pillarDates_.size() == rates_.size(), "InvalidSpreadCurve: pillarDates and rates size mismatch");
            for (size_t i = 0; i < pillarDates_.size(); ++i) {
                REQUIRE(pillarDates_[i].IsValid() && pillarDates_[i] > valuationDate_,
                        "InvalidSpreadCurve: pillar dates must strictly follow valuationDate");
                REQUIRE(i == 0 || pillarDates_[i] > pillarDates_[i - 1], "InvalidSpreadCurve: pillar dates must be strictly increasing");
                REQUIRE(std::isfinite(rates_[i]), "InvalidSpreadCurve: rate must be finite");
            }
        }

        double SpreadCurve_::Rate(const Date_& date) const {
            if (pillarDates_.empty())
                return rates_[0];
            const auto it = std::lower_bound(pillarDates_.begin(), pillarDates_.end(), date);
            if (it == pillarDates_.end())
                return rates_.back();
            return rates_[static_cast<size_t>(it - pillarDates_.begin())];
        }

        bool SpreadCurve_::IsIdenticallyZero(double tol) const {
            for (const double r : rates_)
                if (std::abs(r) > tol)
                    return false;
            return true;
        }

        SpreadCurve_ SpreadCurve_::Flat(const Date_& valuationDate, double flatRate) {
            SpreadCurve_ c{valuationDate, {}, {flatRate}};
            c.Validate();
            return c;
        }

        SpreadCurve_ BuildColvaSpreadCurve(const Date_& valuationDate,
                                           const Vector_<Date_>& grid,
                                           const DiscountCurve_& collateralDiscount,
                                           const DiscountCurve_& riskFreeDiscount) {
            REQUIRE(valuationDate.IsValid() && grid.size() >= 2 && grid.front() == valuationDate,
                    "InvalidColvaSpreadGrid: grid must start at valuationDate and contain at least two dates");
            SpreadCurve_ out;
            out.valuationDate_ = valuationDate;
            out.pillarDates_.reserve(grid.size() - 1);
            out.rates_.reserve(grid.size() - 1);
            for (size_t k = 1; k < grid.size(); ++k) {
                REQUIRE(grid[k] > grid[k - 1], "InvalidColvaSpreadGrid: grid dates must be strictly increasing");
                const double dt = (grid[k] - grid[k - 1]) / DAYS_PER_YEAR;
                const double dfColl = collateralDiscount(grid[k - 1], grid[k]);
                const double dfRf = riskFreeDiscount(grid[k - 1], grid[k]);
                REQUIRE(dfColl > 0.0 && dfRf > 0.0 && std::isfinite(dfColl) && std::isfinite(dfRf),
                        "InvalidColvaSpreadGrid: discount factors must be finite and positive");
                // dfColl = exp(-r_coll * dt), dfRf = exp(-r_rf * dt) => r_coll - r_rf = -log(dfColl / dfRf) / dt.
                const double spread = -std::log(dfColl / dfRf) / dt;
                out.pillarDates_.push_back(grid[k]);
                out.rates_.push_back(spread);
            }
            out.Validate();
            return out;
        }

        void FvaConfig_::Validate() const {
            if (!enabled_)
                return;
            borrowingSpread_.Validate();
            lendingSpread_.Validate();
            REQUIRE(stoppingRule_ != FundingStoppingRule_::Value_::_NOT_SET, "InvalidFvaConfig: stoppingRule must be set");
            for (const double r : borrowingSpread_.rates_)
                REQUIRE(r >= 0.0, "InvalidFvaConfig: borrowingSpread must be non-negative");
            for (const double r : lendingSpread_.rates_)
                REQUIRE(r >= 0.0, "InvalidFvaConfig: lendingSpread must be non-negative");
            if (baseDiscountIncludesFunding_ && !allowDoubleCountOverride_) {
                REQUIRE(borrowingSpread_.IsIdenticallyZero() && lendingSpread_.IsIdenticallyZero(),
                        "DoubleCountGuardError: baseDiscountIncludesFunding is true while non-zero FVA spreads were supplied");
            }
        }

        void ColvaConfig_::Validate() const {
            if (!enabled_)
                return;
            REQUIRE(stoppingRule_ != FundingStoppingRule_::Value_::_NOT_SET, "InvalidColvaConfig: stoppingRule must be set");
            bool anyNonZero = false;
            if (!defaultSpread_.rates_.empty()) {
                defaultSpread_.Validate();
                if (!defaultSpread_.IsIdenticallyZero())
                    anyNonZero = true;
            }
            for (const auto& [nsId, curve] : spreadByNettingSet_) {
                REQUIRE(!nsId.empty(), "InvalidColvaConfig: nettingSetId key must be non-empty");
                curve.Validate();
                if (!curve.IsIdenticallyZero())
                    anyNonZero = true;
            }
            if (baseDiscountIsCollateralCurve_ && !allowDoubleCountOverride_) {
                REQUIRE(!anyNonZero,
                        "DoubleCountGuardError: baseDiscountIsCollateralCurve is true while non-zero ColVA collateral spreads were supplied");
            }
        }

        void MvaConfig_::Validate(size_t numObs) const {
            if (!enabled_)
                return;
            imFundingSpread_.Validate();
            REQUIRE(stoppingRule_ != FundingStoppingRule_::Value_::_NOT_SET, "InvalidMvaConfig: stoppingRule must be set");
            REQUIRE(mode_ != MvaModelMode_::Value_::_NOT_SET, "InvalidMvaConfig: mode must be set");
            for (const double r : imFundingSpread_.rates_)
                REQUIRE(r >= 0.0, "InvalidMvaConfig: imFundingSpread must be non-negative");
            REQUIRE(std::isfinite(imScaleFactor_) && imScaleFactor_ >= 0.0, "InvalidMvaConfig: imScaleFactor must be non-negative");
            REQUIRE(std::isfinite(staticImFloor_) && staticImFloor_ >= 0.0, "InvalidMvaConfig: staticImFloor must be non-negative");
            REQUIRE(std::isfinite(initialDv01_) && std::isfinite(simmRiskWeight_) && simmRiskWeight_ >= 0.0,
                    "InvalidMvaConfig: invalid SIMM sensitivity parameters");
            REQUIRE(mporDays_ > 0, "InvalidMvaConfig: mporDays must be positive");
            if (!sensitivityDv01Profile_.empty())
                REQUIRE(sensitivityDv01Profile_.size() == numObs, "InvalidMvaConfig: sensitivityDv01Profile length must match observationDates");
        }

        void KvaConfig_::Validate(size_t numObs) const {
            if (!enabled_)
                return;
            hurdleRate_.Validate();
            REQUIRE(stoppingRule_ != FundingStoppingRule_::Value_::_NOT_SET, "InvalidKvaConfig: stoppingRule must be set");
            REQUIRE(mode_ != KvaCapitalMode_::Value_::_NOT_SET, "InvalidKvaConfig: mode must be set");
            for (const double r : hurdleRate_.rates_)
                REQUIRE(r >= 0.0, "InvalidKvaConfig: hurdleRate must be non-negative");
            RequireNonNegativeFinite(capitalRatio_, "InvalidKvaConfig: capital multipliers must be finite and non-negative");
            RequireNonNegativeFinite(alphaMultiplier_, "InvalidKvaConfig: capital multipliers must be finite and non-negative");
            RequireNonNegativeFinite(rwaWeight_, "InvalidKvaConfig: capital multipliers must be finite and non-negative");
            if (mode_ == KvaCapitalMode_::Value_::CustomProfile)
                REQUIRE(customCapitalProfile_.size() == numObs, "InvalidKvaConfig: customCapitalProfile length must match observationDates");
        }

        FullXvaSummary_ EvaluateFundingAndCapitalXva(const PortfolioXvaResult_& creditResult,
                                                     const XvaEvaluationConfig_& creditConfig,
                                                     const FundingCapitalConfig_& fcConfig,
                                                     double baseRiskFreePv) {
            creditConfig.Validate();
            REQUIRE(creditResult.observationDates_ == creditConfig.clockGrid_.observationDates_,
                    "InvalidFundingCapitalInput: observationDates mismatch between creditResult and creditConfig");
            REQUIRE(std::isfinite(baseRiskFreePv), "InvalidFundingCapitalInput: baseRiskFreePv must be finite");

            const size_t nObs = creditResult.observationDates_.size();
            fcConfig.fva_.Validate();
            fcConfig.colva_.Validate();
            fcConfig.mva_.Validate(nObs);
            fcConfig.kva_.Validate(nObs);

            FullXvaSummary_ summary;
            summary.signConvention_ = creditResult.signConvention_;
            summary.baseRiskFreePv_ = baseRiskFreePv;
            summary.cva_ = creditResult.totalCva_;
            summary.dva_ = creditResult.totalDva_;
            if (creditConfig.clockGrid_.defaultGrid_.size() <= 1)
                return summary;

            const double costSign = creditResult.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            if (fcConfig.fva_.enabled_)
                AccumulateFva(creditResult, creditConfig, fcConfig.fva_, costSign, &summary);
            if (fcConfig.colva_.enabled_)
                AccumulateColva(creditResult, creditConfig, fcConfig.colva_, costSign, &summary);
            if (fcConfig.mva_.enabled_)
                AccumulateMva(creditResult, creditConfig, fcConfig.mva_, costSign, &summary);
            if (fcConfig.kva_.enabled_)
                AccumulateKva(creditResult, creditConfig, fcConfig.kva_, costSign, &summary);
            return summary;
        }
    } // namespace Xva
} // namespace Dal
