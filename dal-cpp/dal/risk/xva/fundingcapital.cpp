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
            double StoppingSurvival(const XvaEvaluationConfig_& cfg, FundingStoppingRule_ rule, const Date_& d) {
                switch (rule.Switch()) {
                case FundingStoppingRule_::Value_::NoDefault:
                    return 1.0;
                case FundingStoppingRule_::Value_::CounterpartyDefault:
                    return cfg.counterpartyCredit_.has_value() ? cfg.counterpartyCredit_->survivalCurve_.Survival(d) : 1.0;
                case FundingStoppingRule_::Value_::OwnDefault:
                    return cfg.ownCredit_.has_value() ? cfg.ownCredit_->survivalCurve_.Survival(d) : 1.0;
                case FundingStoppingRule_::Value_::FirstToDefault: {
                    const double sc = cfg.counterpartyCredit_.has_value() ? cfg.counterpartyCredit_->survivalCurve_.Survival(d) : 1.0;
                    const double sb = cfg.ownCredit_.has_value() ? cfg.ownCredit_->survivalCurve_.Survival(d) : 1.0;
                    return sc * sb;
                }
                case FundingStoppingRule_::Value_::_NOT_SET:
                case FundingStoppingRule_::Value_::_N_VALUES:
                    break;
                }
                THROW("InvalidFundingStoppingRule: stopping rule must be set");
            }

            double IntervalAverage(double leftVal, double rightVal, double rightWeight) {
                return (1.0 - rightWeight) * leftVal + rightWeight * rightVal;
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
            REQUIRE(std::isfinite(capitalRatio_) && capitalRatio_ >= 0.0 && std::isfinite(alphaMultiplier_) && alphaMultiplier_ >= 0.0 &&
                        std::isfinite(rwaWeight_) && rwaWeight_ >= 0.0,
                    "InvalidKvaConfig: capital multipliers must be finite and non-negative");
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

            const auto& obsDates = creditResult.observationDates_;
            const size_t nObs = obsDates.size();
            const auto& defGrid = creditConfig.clockGrid_.defaultGrid_;
            const auto& co = creditConfig.clockGrid_.closeoutDateIndex_;
            const size_t nIntervals = defGrid.size() > 1 ? defGrid.size() - 1 : 0;
            const double rho = creditConfig.integrationRightWeight_;

            fcConfig.fva_.Validate();
            fcConfig.colva_.Validate();
            fcConfig.mva_.Validate(nObs);
            fcConfig.kva_.Validate(nObs);

            const double costSign = creditResult.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;

            FullXvaSummary_ summary;
            summary.signConvention_ = creditResult.signConvention_;
            summary.baseRiskFreePv_ = baseRiskFreePv;
            summary.cva_ = creditResult.totalCva_;
            summary.dva_ = creditResult.totalDva_;

            if (nIntervals == 0)
                return summary;

            // Mean discount factors fallback to 1.0 if creditResult came from an older synthetic struct without them.
            const auto dfAt = [&](size_t obsIdx) {
                return obsIdx < creditResult.meanDiscountFactors_.size() ? creditResult.meanDiscountFactors_[obsIdx] : 1.0;
            };

            // 1. FVA (FCA + FBA) over uncollateralized discounted exposure.
            if (fcConfig.fva_.enabled_) {
                summary.fcaPeriodContributions_.Resize(nIntervals);
                summary.fbaPeriodContributions_.Resize(nIntervals);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const Date_ t0 = defGrid[k];
                    const Date_ t1 = defGrid[k + 1];
                    const double dt = (t1 - t0) / DAYS_PER_YEAR;
                    const double sAvg = 0.5 * (StoppingSurvival(creditConfig, fcConfig.fva_.stoppingRule_, t0) +
                                               StoppingSurvival(creditConfig, fcConfig.fva_.stoppingRule_, t1));
                    const double discEe = IntervalAverage(creditResult.portfolioDiscountedEe_[co[k]],
                                                          creditResult.portfolioDiscountedEe_[co[k + 1]], rho);
                    const double discEne = IntervalAverage(creditResult.portfolioDiscountedEne_[co[k]],
                                                           creditResult.portfolioDiscountedEne_[co[k + 1]], rho);
                    const double fcaTerm = costSign * dt * fcConfig.fva_.borrowingSpread_.Rate(t1) * sAvg * discEe;
                    // discEne <= 0, so (-discEne) >= 0 is funding benefit; benefit sign is (-costSign).
                    const double fbaTerm = (-costSign) * dt * fcConfig.fva_.lendingSpread_.Rate(t1) * sAvg * (-discEne);
                    summary.fcaPeriodContributions_[k] = fcaTerm;
                    summary.fbaPeriodContributions_[k] = fbaTerm;
                    summary.fca_ += fcaTerm;
                    summary.fba_ += fbaTerm;
                }
                summary.fva_ = summary.fca_ + summary.fba_;
            }

            // 2. ColVA over CSA netting sets' discounted collateral balances.
            if (fcConfig.colva_.enabled_) {
                summary.colvaPeriodContributions_.Resize(nIntervals);
                std::fill(summary.colvaPeriodContributions_.begin(), summary.colvaPeriodContributions_.end(), 0.0);
                for (const auto& ns : creditResult.nettingSets_) {
                    if (!ns.hasCsa_ || ns.discountedExpectedCollateralBalance_.size() != nObs)
                        continue;
                    const SpreadCurve_* curvePtr = nullptr;
                    const auto it = fcConfig.colva_.spreadByNettingSet_.find(ns.nettingSetId_);
                    if (it != fcConfig.colva_.spreadByNettingSet_.end())
                        curvePtr = &it->second;
                    else if (!fcConfig.colva_.defaultSpread_.rates_.empty())
                        curvePtr = &fcConfig.colva_.defaultSpread_;
                    if (curvePtr == nullptr || curvePtr->IsIdenticallyZero())
                        continue;

                    for (size_t k = 0; k < nIntervals; ++k) {
                        const Date_ t0 = defGrid[k];
                        const Date_ t1 = defGrid[k + 1];
                        const double dt = (t1 - t0) / DAYS_PER_YEAR;
                        const double sAvg = 0.5 * (StoppingSurvival(creditConfig, fcConfig.colva_.stoppingRule_, t0) +
                                                   StoppingSurvival(creditConfig, fcConfig.colva_.stoppingRule_, t1));
                        const double discColl = IntervalAverage(ns.discountedExpectedCollateralBalance_[co[k]],
                                                                ns.discountedExpectedCollateralBalance_[co[k + 1]], rho);
                        const double term = costSign * dt * curvePtr->Rate(t1) * sAvg * discColl;
                        summary.colvaPeriodContributions_[k] += term;
                        summary.colva_ += term;
                    }
                }
            }

            // 3. MVA over segregated Initial Margin profile.
            if (fcConfig.mva_.enabled_) {
                summary.imProfile_.Resize(nObs);
                const double horizonDays = std::max(1.0, static_cast<double>(obsDates.back() - obsDates.front()));
                const double mporScale = std::sqrt(static_cast<double>(fcConfig.mva_.mporDays_) / 10.0);
                for (size_t o = 0; o < nObs; ++o) {
                    if (fcConfig.mva_.mode_ == MvaModelMode_::Value_::StaticScalarScale) {
                        const double ref = fcConfig.mva_.usePfeForStaticScale_ ? creditResult.portfolioPfe_[o] : creditResult.portfolioEe_[o];
                        summary.imProfile_[o] = std::max(fcConfig.mva_.staticImFloor_, fcConfig.mva_.imScaleFactor_ * ref);
                    } else {
                        double dv01 = 0.0;
                        if (!fcConfig.mva_.sensitivityDv01Profile_.empty()) {
                            dv01 = std::abs(fcConfig.mva_.sensitivityDv01Profile_[o]);
                        } else {
                            const double remFrac = std::max(0.0, static_cast<double>(obsDates.back() - obsDates[o]) / horizonDays);
                            dv01 = std::abs(fcConfig.mva_.initialDv01_) * remFrac;
                        }
                        summary.imProfile_[o] = fcConfig.mva_.simmRiskWeight_ * dv01 * mporScale;
                    }
                }
                summary.mvaPeriodContributions_.Resize(nIntervals);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const Date_ t0 = defGrid[k];
                    const Date_ t1 = defGrid[k + 1];
                    const double dt = (t1 - t0) / DAYS_PER_YEAR;
                    const double sAvg = 0.5 * (StoppingSurvival(creditConfig, fcConfig.mva_.stoppingRule_, t0) +
                                               StoppingSurvival(creditConfig, fcConfig.mva_.stoppingRule_, t1));
                    const double discIm = IntervalAverage(dfAt(co[k]) * summary.imProfile_[co[k]],
                                                          dfAt(co[k + 1]) * summary.imProfile_[co[k + 1]], rho);
                    const double term = costSign * dt * fcConfig.mva_.imFundingSpread_.Rate(t1) * sAvg * discIm;
                    summary.mvaPeriodContributions_[k] = term;
                    summary.mva_ += term;
                }
            }

            // 4. KVA over regulatory / economic capital trajectory.
            if (fcConfig.kva_.enabled_) {
                summary.capitalProfile_.Resize(nObs);
                for (size_t o = 0; o < nObs; ++o) {
                    if (fcConfig.kva_.mode_ == KvaCapitalMode_::Value_::CustomProfile) {
                        summary.capitalProfile_[o] = std::max(0.0, fcConfig.kva_.customCapitalProfile_[o]);
                    } else {
                        summary.capitalProfile_[o] =
                            fcConfig.kva_.capitalRatio_ * fcConfig.kva_.alphaMultiplier_ * fcConfig.kva_.rwaWeight_ * creditResult.portfolioEe_[o];
                    }
                }
                summary.kvaPeriodContributions_.Resize(nIntervals);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const Date_ t0 = defGrid[k];
                    const Date_ t1 = defGrid[k + 1];
                    const double dt = (t1 - t0) / DAYS_PER_YEAR;
                    const double sAvg = 0.5 * (StoppingSurvival(creditConfig, fcConfig.kva_.stoppingRule_, t0) +
                                               StoppingSurvival(creditConfig, fcConfig.kva_.stoppingRule_, t1));
                    const double discK = IntervalAverage(dfAt(co[k]) * summary.capitalProfile_[co[k]],
                                                         dfAt(co[k + 1]) * summary.capitalProfile_[co[k + 1]], rho);
                    const double term = costSign * dt * fcConfig.kva_.hurdleRate_.Rate(t1) * sAvg * discK;
                    summary.kvaPeriodContributions_[k] = term;
                    summary.kva_ += term;
                }
            }

            return summary;
        }
    } // namespace Xva
} // namespace Dal
