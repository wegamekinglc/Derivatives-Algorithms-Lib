#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

#include <dal/platform/consts.hpp>
#include <dal/risk/xva/collateraladvanced.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double PartySurvivalAt(const std::optional<CreditPartyInput_>& party, const Date_& d) {
            return party.has_value() ? party->survivalCurve_.Survival(d) : 1.0;
        }

        double StoppingSurvivalAt(const XvaEvaluationConfig_& cfg, FundingStoppingRule_ rule, const Date_& d) {
            if (rule == FundingStoppingRule_::Value_::NoDefault)
                return 1.0;
            if (rule == FundingStoppingRule_::Value_::CounterpartyDefault)
                return PartySurvivalAt(cfg.counterpartyCredit_, d);
            if (rule == FundingStoppingRule_::Value_::OwnDefault)
                return PartySurvivalAt(cfg.ownCredit_, d);
            return PartySurvivalAt(cfg.counterpartyCredit_, d) * PartySurvivalAt(cfg.ownCredit_, d);
        }

        double ResolveImAt(const Vector_<>& imArr, size_t pathIdx, size_t obsIdx, size_t nObs) {
            if (imArr.empty())
                return 0.0;
            if (imArr.size() == nObs)
                return imArr[obsIdx];
            return imArr[pathIdx * nObs + obsIdx];
        }

        const NettingSetResult_& FindTargetNettingSet(const PortfolioXvaResult_& res, const String_& nsId) {
            for (const auto& ns : res.nettingSets_) {
                if (ns.nettingSetId_ == nsId)
                    return ns;
            }
            if (!res.nettingSets_.empty() && nsId.empty())
                return res.nettingSets_.front();
            THROW("InvalidAdvancedCollateral: nettingSetId not found in baseResult");
        }

        struct CreditObsWeights_ {
            Vector_<> cvaW_;
            Vector_<> dvaW_;
        };

        CreditObsWeights_ BuildObsCreditWeights(const XvaEvaluationConfig_& cfg, size_t nObs) {
            CreditObsWeights_ out;
            out.cvaW_ = Vector_<>(nObs, 0.0);
            out.dvaW_ = Vector_<>(nObs, 0.0);
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            const double rho = cfg.integrationRightWeight_;
            const SurvivalCurve_* cpCurve = cfg.counterpartyCredit_ ? &cfg.counterpartyCredit_->survivalCurve_ : nullptr;
            const SurvivalCurve_* ownCurve = cfg.ownCredit_ ? &cfg.ownCredit_->survivalCurve_ : nullptr;
            if (cpCurve != nullptr) {
                const double lgd = 1.0 - cfg.counterpartyCredit_->recoveryRate_;
                const auto probs =
                    ComputeIntervalDefaultProbabilities(*cpCurve, ownCurve, cfg.clockGrid_.defaultGrid_, cfg.defaultWeightMode_);
                for (size_t k = 0; k < probs.size(); ++k) {
                    out.cvaW_[co[k]] += lgd * (1.0 - rho) * probs[k];
                    out.cvaW_[co[k + 1]] += lgd * rho * probs[k];
                }
            }
            if (ownCurve != nullptr) {
                const double lgd = 1.0 - cfg.ownCredit_->recoveryRate_;
                const auto probs =
                    ComputeIntervalDefaultProbabilities(*ownCurve, cpCurve, cfg.clockGrid_.defaultGrid_, cfg.defaultWeightMode_);
                for (size_t k = 0; k < probs.size(); ++k) {
                    out.dvaW_[co[k]] += lgd * (1.0 - rho) * probs[k];
                    out.dvaW_[co[k + 1]] += lgd * rho * probs[k];
                }
            }
            return out;
        }

        Vector_<std::optional<size_t>> BuildDisputeEffectiveMap(const Vector_<Date_>& obsDates,
                                                                const CsaScheduleMap_& sched,
                                                                int totalLagDays) {
            const size_t nObs = obsDates.size();
            Vector_<std::optional<size_t>> eff(nObs, std::nullopt);
            for (size_t o = 0; o < nObs; ++o) {
                const Date_ cutoff = obsDates[o].AddDays(-totalLagDays);
                std::optional<size_t> found;
                for (size_t c = 0; c <= o; ++c) {
                    if (sched.isMarginCallObs_[c] && obsDates[c] <= cutoff)
                        found = c;
                }
                eff[o] = found;
            }
            return eff;
        }

        struct HaircutSchedule_ {
            Vector_<> postedFactor_;
            Vector_<> receivedFactor_;
            Vector_<CtdSelection_> ctd_;
            Vector_<> baselineSpread_;
        };

        HaircutSchedule_ BuildHaircutAndCtdSchedule(const Vector_<Date_>& obsDates, const AdvancedCsaSpec_& adv) {
            const size_t nObs = obsDates.size();
            HaircutSchedule_ out;
            out.postedFactor_ = Vector_<>(nObs, 1.0);
            out.receivedFactor_ = Vector_<>(nObs, 1.0);
            out.baselineSpread_ = Vector_<>(nObs, 0.0);
            out.ctd_.reserve(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                if (adv.eligibleAssets_.empty()) {
                    out.ctd_.push_back(CtdSelection_{});
                    continue;
                }
                const auto sel = adv.enableCheapestToDeliver_
                                     ? SelectCheapestToDeliverCollateral(adv.eligibleAssets_, obsDates[o])
                                     : CtdSelection_{0,
                                                     0,
                                                     adv.eligibleAssets_[0].assetId_,
                                                     adv.eligibleAssets_[0].assetId_,
                                                     adv.eligibleAssets_[0].carrySpread_.Rate(obsDates[o]),
                                                     adv.eligibleAssets_[0].carrySpread_.Rate(obsDates[o]),
                                                     0.0};
                out.ctd_.push_back(sel);
                out.postedFactor_[o] = adv.eligibleAssets_[sel.postedAssetIndex_].EffectiveHaircutFactor();
                out.receivedFactor_[o] = adv.eligibleAssets_[sel.receivedAssetIndex_].EffectiveHaircutFactor();
                out.baselineSpread_[o] = adv.eligibleAssets_[0].carrySpread_.Rate(obsDates[o]);
            }
            return out;
        }

        double ApplyHaircutToVm(double vm, double receivedFactor, double postedFactor) {
            // Received collateral (vm > 0) liquidates at receivedFactor <= 1; posted collateral (vm < 0)
            // requires over-posting 1 / postedFactor so counterparty haircut increases own exposure on posted balance.
            if (vm >= 0.0)
                return vm * receivedFactor;
            return vm / std::max(postedFactor, 1e-6);
        }

        struct PathAccumulators_ {
            Vector_<> sumEe_, sumEne_, sumDiscEe_, sumDiscEne_;
            Vector_<> sumVm_, sumPostedIm_, sumReceivedIm_;
            Vector_<> sumDiscFundPos_, sumDiscFundNeg_, sumDiscPostedIm_;
            Vector_<> sumDiscColvaFlow_, sumDiscBaseColvaFlow_;
            double sumCva_ = 0.0, sumDva_ = 0.0;
            double sumCvaBase_ = 0.0, sumCvaWithImOnly_ = 0.0, sumCvaWithImHaircut_ = 0.0;
            size_t disputeCount_ = 0;

            explicit PathAccumulators_(size_t nObs)
                : sumEe_(nObs, 0.0), sumEne_(nObs, 0.0), sumDiscEe_(nObs, 0.0), sumDiscEne_(nObs, 0.0),
                  sumVm_(nObs, 0.0), sumPostedIm_(nObs, 0.0), sumReceivedIm_(nObs, 0.0), sumDiscFundPos_(nObs, 0.0),
                  sumDiscFundNeg_(nObs, 0.0), sumDiscPostedIm_(nObs, 0.0), sumDiscColvaFlow_(nObs, 0.0),
                  sumDiscBaseColvaFlow_(nObs, 0.0) {}
        };

        void ComputePathVmWithDisputes(const AdvancedCsaSpec_& adv,
                                       const CsaScheduleMap_& sched,
                                       const Vector_<std::optional<size_t>>& dispMap,
                                       const double* mtm,
                                       size_t nObs,
                                       Vector_<>* baseEffVm,
                                       Vector_<>* dispEffVm,
                                       size_t* disputeCount) {
            Vector_<> settled(nObs, 0.0);
            EvaluatePathCollateral(adv.baseVmCsa_, sched, mtm, nullptr, nObs, &settled, baseEffVm);
            *dispEffVm = *baseEffVm;
            if (!adv.disputePolicy_.enabled_)
                return;
            for (size_t o = 0; o < nObs; ++o) {
                const auto effIdx = sched.effectiveCallObsIndex_[o];
                if (!effIdx.has_value() || *effIdx == 0)
                    continue;
                const double callDelta = std::abs(settled[*effIdx] - settled[*effIdx - 1]);
                if (callDelta <= adv.disputePolicy_.disputeThresholdAmount_)
                    continue;
                ++(*disputeCount);
                const double delayedVal = dispMap[o].has_value() ? settled[*dispMap[o]] : adv.baseVmCsa_.initialBalance_;
                const double f = adv.disputePolicy_.undisputedDeliveryFraction_;
                (*dispEffVm)[o] = f * (*baseEffVm)[o] + (1.0 - f) * delayedVal;
            }
        }

        void AccumulateSinglePath(size_t p,
                                  size_t nObs,
                                  const double* mtm,
                                  const double* df,
                                  const AdvancedCsaSpec_& adv,
                                  const CsaScheduleMap_& sched,
                                  const Vector_<std::optional<size_t>>& dispMap,
                                  const HaircutSchedule_& hSched,
                                  const CreditObsWeights_& cw,
                                  PathAccumulators_* acc) {
            Vector_<> baseVm, dispVm;
            ComputePathVmWithDisputes(adv, sched, dispMap, mtm, nObs, &baseVm, &dispVm, &acc->disputeCount_);
            for (size_t o = 0; o < nObs; ++o) {
                const double v = mtm[o];
                const double d = df[o];
                const double pIm = std::max(0.0, ResolveImAt(adv.postedImProfileOrCube_, p, o, nObs));
                const double rIm = std::max(0.0, ResolveImAt(adv.receivedImProfileOrCube_, p, o, nObs));
                const double vmBase = baseVm[o];
                const double vmDisp = dispVm[o];
                const double vmHcNoDisp = ApplyHaircutToVm(vmBase, hSched.receivedFactor_[o], hSched.postedFactor_[o]);
                const double vmHcDisp = ApplyHaircutToVm(vmDisp, hSched.receivedFactor_[o], hSched.postedFactor_[o]);
                const double rImHc = rIm * hSched.receivedFactor_[o];
                const double pImHc = pIm / std::max(hSched.postedFactor_[o], 1e-6);

                const double posBase = std::max(0.0, v - vmBase);
                const double posImOnly = std::max(0.0, v - vmBase - rIm);
                const double posImHc = std::max(0.0, v - vmHcNoDisp - rImHc);
                const double posFinal = std::max(0.0, v - vmHcDisp - rImHc);
                const double negFinal = std::min(0.0, v - vmHcDisp + pImHc);

                acc->sumEe_[o] += posFinal;
                acc->sumEne_[o] += negFinal;
                acc->sumDiscEe_[o] += d * posFinal;
                acc->sumDiscEne_[o] += d * negFinal;
                acc->sumVm_[o] += vmDisp;
                acc->sumPostedIm_[o] += pIm;
                acc->sumReceivedIm_[o] += rIm;
                acc->sumDiscPostedIm_[o] += d * pIm;

                // Rehypothecable VM reduces unsecured funding requirement; segregated IM does NOT reduce FVA.
                const double unsecFund = adv.vmRehypothecable_ ? (v - vmDisp) : v;
                const double adjFund = adv.imSegregated_ ? unsecFund : (unsecFund - rIm + pIm);
                acc->sumDiscFundPos_[o] += d * std::max(0.0, adjFund);
                acc->sumDiscFundNeg_[o] += d * std::max(0.0, -adjFund);

                const double ctdSpread =
                    vmDisp >= 0.0 ? hSched.ctd_[o].receivedEffectiveCarry_ : hSched.ctd_[o].postedEffectiveCarry_;
                acc->sumDiscColvaFlow_[o] += d * vmDisp * ctdSpread;
                acc->sumDiscBaseColvaFlow_[o] += d * vmDisp * hSched.baselineSpread_[o];

                acc->sumCvaBase_ += cw.cvaW_[o] * d * posBase;
                acc->sumCvaWithImOnly_ += cw.cvaW_[o] * d * posImOnly;
                acc->sumCvaWithImHaircut_ += cw.cvaW_[o] * d * posImHc;
                acc->sumCva_ += cw.cvaW_[o] * d * posFinal;
                acc->sumDva_ += cw.dvaW_[o] * d * (-negFinal);
            }
        }

        void IntegrateAdvancedFundingFlows(const XvaEvaluationConfig_& cfg,
                                           const AdvancedCsaSpec_& adv,
                                           const PathAccumulators_& acc,
                                           double invP,
                                           double costSign,
                                           AdvancedCollateralXvaResult_* out) {
            const auto& defGrid = cfg.clockGrid_.defaultGrid_;
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            const double rho = cfg.integrationRightWeight_;
            double baseColva = 0.0;
            for (size_t k = 1; k < defGrid.size(); ++k) {
                const double dt = (defGrid[k] - defGrid[k - 1]) / DAYS_PER_YEAR;
                const double sAvg = 0.5 * (StoppingSurvivalAt(cfg, adv.stoppingRule_, defGrid[k - 1]) +
                                           StoppingSurvivalAt(cfg, adv.stoppingRule_, defGrid[k]));
                const size_t i0 = co[k - 1], i1 = co[k];
                const double fPos = ((1.0 - rho) * acc.sumDiscFundPos_[i0] + rho * acc.sumDiscFundPos_[i1]) * invP;
                const double fNeg = ((1.0 - rho) * acc.sumDiscFundNeg_[i0] + rho * acc.sumDiscFundNeg_[i1]) * invP;
                const double pIm = ((1.0 - rho) * acc.sumDiscPostedIm_[i0] + rho * acc.sumDiscPostedIm_[i1]) * invP;
                const double ctdFlow =
                    ((1.0 - rho) * acc.sumDiscColvaFlow_[i0] + rho * acc.sumDiscColvaFlow_[i1]) * invP;
                const double baseFlow =
                    ((1.0 - rho) * acc.sumDiscBaseColvaFlow_[i0] + rho * acc.sumDiscBaseColvaFlow_[i1]) * invP;

                out->fva_ += costSign * dt * sAvg *
                             (adv.borrowingSpread_.Rate(defGrid[k]) * fPos - adv.lendingSpread_.Rate(defGrid[k]) * fNeg);
                out->mva_ += costSign * dt * sAvg * adv.imFundingSpread_.Rate(defGrid[k]) * pIm;
                out->colva_ += costSign * dt * sAvg * ctdFlow;
                baseColva += costSign * dt * sAvg * baseFlow;
            }
            out->ctdColvaOptionality_ = out->colva_ - baseColva;
        }
        void ValidateAdvancedCollateralInputs(const PortfolioXvaResult_& baseRes,
                                              const NettingSetResult_& ns,
                                              const AdvancedCsaSpec_& advCsa,
                                              size_t* nObsOut,
                                              size_t* nPathsOut) {
            const size_t nObs = baseRes.observationDates_.size();
            REQUIRE(nObs > 0 && !ns.retainedNettingSetMtm_.empty(),
                    "InvalidAdvancedCollateral: baseResult must retain netting-set MTM cube");
            REQUIRE(ns.retainedNettingSetMtm_.size() % nObs == 0,
                    "InvalidAdvancedCollateral: retainedNettingSetMtm size mismatch");
            const size_t nPaths = ns.retainedNettingSetMtm_.size() / nObs;
            REQUIRE(baseRes.retainedDiscountFactors_.size() == nPaths * nObs,
                    "InvalidAdvancedCollateral: retainedDiscountFactors size mismatch");
            REQUIRE(advCsa.postedImProfileOrCube_.empty() || advCsa.postedImProfileOrCube_.size() == nObs ||
                        advCsa.postedImProfileOrCube_.size() == nPaths * nObs,
                    "InvalidAdvancedCollateral: postedImProfileOrCube length mismatch");
            REQUIRE(advCsa.receivedImProfileOrCube_.empty() || advCsa.receivedImProfileOrCube_.size() == nObs ||
                        advCsa.receivedImProfileOrCube_.size() == nPaths * nObs,
                    "InvalidAdvancedCollateral: receivedImProfileOrCube length mismatch");
            *nObsOut = nObs;
            *nPathsOut = nPaths;
        }

        AdvancedCollateralXvaResult_ FinalizeAdvancedCollateralResult(const NettingSetResult_& ns,
                                                                      const Vector_<Date_>& obsDates,
                                                                      const XvaEvaluationConfig_& config,
                                                                      const AdvancedCsaSpec_& advCsa,
                                                                      const HaircutSchedule_& hSched,
                                                                      const PathAccumulators_& acc,
                                                                      size_t nPaths) {
            const size_t nObs = obsDates.size();
            const double invP = 1.0 / static_cast<double>(nPaths);
            const double costSign = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            AdvancedCollateralXvaResult_ out;
            out.nettingSetId_ = ns.nettingSetId_;
            out.observationDates_ = obsDates;
            out.ctdSchedule_ = hSched.ctd_;
            out.disputeEventCount_ = acc.disputeCount_;
            out.cva_ = costSign * (acc.sumCva_ * invP);
            out.dva_ = (-costSign) * (acc.sumDva_ * invP);
            out.cvaWithoutImOrHaircut_ = costSign * (acc.sumCvaBase_ * invP);
            out.cvaImBenefit_ = (acc.sumCvaBase_ - acc.sumCvaWithImOnly_) * invP;
            out.cvaHaircutCost_ = (acc.sumCvaWithImHaircut_ - acc.sumCvaWithImOnly_) * invP;
            out.cvaDisputeCost_ = (acc.sumCva_ - acc.sumCvaWithImHaircut_) * invP;
            out.eeProfile_.Resize(nObs);
            out.eneProfile_.Resize(nObs);
            out.expectedVmProfile_.Resize(nObs);
            out.expectedPostedImProfile_.Resize(nObs);
            out.expectedReceivedImProfile_.Resize(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                out.eeProfile_[o] = acc.sumEe_[o] * invP;
                out.eneProfile_[o] = acc.sumEne_[o] * invP;
                out.expectedVmProfile_[o] = acc.sumVm_[o] * invP;
                out.expectedPostedImProfile_[o] = acc.sumPostedIm_[o] * invP;
                out.expectedReceivedImProfile_[o] = acc.sumReceivedIm_[o] * invP;
            }
            IntegrateAdvancedFundingFlows(config, advCsa, acc, invP, costSign, &out);
            const double viScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? 1.0 : -1.0;
            out.totalXvaValueImpact_ = viScale * (out.cva_ + out.dva_ + out.fva_ + out.colva_ + out.mva_);
            return out;
        }
    } // namespace

    void CollateralAssetSpec_::Validate() const {
        REQUIRE(std::isfinite(assetHaircut_) && assetHaircut_ >= 0.0 && assetHaircut_ < 1.0,
                "InvalidCollateralAsset: assetHaircut must lie in [0, 1)");
        REQUIRE(std::isfinite(fxMismatchHaircut_) && fxMismatchHaircut_ >= 0.0 && fxMismatchHaircut_ < 1.0,
                "InvalidCollateralAsset: fxMismatchHaircut must lie in [0, 1)");
        REQUIRE(std::isfinite(collateralVol_) && collateralVol_ >= 0.0,
                "InvalidCollateralAsset: collateralVol must be non-negative");
        carrySpread_.Validate();
    }

    void DisputePolicySpec_::Validate() const {
        REQUIRE(std::isfinite(disputeThresholdAmount_) && disputeThresholdAmount_ >= 0.0,
                "InvalidDisputePolicy: disputeThresholdAmount must be non-negative");
        REQUIRE(disputeLagDays_ >= 0, "InvalidDisputePolicy: disputeLagDays must be non-negative");
        REQUIRE(std::isfinite(undisputedDeliveryFraction_) && undisputedDeliveryFraction_ >= 0.0 &&
                    undisputedDeliveryFraction_ <= 1.0,
                "InvalidDisputePolicy: undisputedDeliveryFraction must lie in [0, 1]");
    }

    void AdvancedCsaSpec_::Validate() const {
        baseVmCsa_.Validate();
        for (const auto& a : eligibleAssets_)
            a.Validate();
        borrowingSpread_.Validate();
        lendingSpread_.Validate();
        imFundingSpread_.Validate();
        disputePolicy_.Validate();
    }

    CtdSelection_ SelectCheapestToDeliverCollateral(const Vector_<CollateralAssetSpec_>& assets, const Date_& date) {
        REQUIRE(!assets.empty(), "InvalidCollateralBasket: eligibleAssets cannot be empty");
        CtdSelection_ out;
        double minPostedCarry = std::numeric_limits<double>::infinity();
        double maxReceivedCarry = -std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < assets.size(); ++i) {
            assets[i].Validate();
            const double h = std::max(assets[i].EffectiveHaircutFactor(), 1e-6);
            const double rawCarry = assets[i].carrySpread_.Rate(date);
            // Posting requires 1/h units of asset per unit of credit; receiving grants carry on effective collateral value.
            const double postedEff = rawCarry / h;
            const double receivedEff = rawCarry * h;
            if (postedEff < minPostedCarry) {
                minPostedCarry = postedEff;
                out.postedAssetIndex_ = i;
                out.postedAssetId_ = assets[i].assetId_;
                out.postedEffectiveCarry_ = postedEff;
            }
            if (receivedEff > maxReceivedCarry) {
                maxReceivedCarry = receivedEff;
                out.receivedAssetIndex_ = i;
                out.receivedAssetId_ = assets[i].assetId_;
                out.receivedEffectiveCarry_ = receivedEff;
            }
        }
        out.ctdOptionalitySpread_ = out.receivedEffectiveCarry_ - out.postedEffectiveCarry_;
        return out;
    }

    AdvancedCollateralXvaResult_ EvaluateAdvancedCollateralXva(const PortfolioXvaResult_& baseResultWithCube,
                                                               const XvaEvaluationConfig_& config,
                                                               const AdvancedCsaSpec_& advCsa) {
        config.Validate();
        advCsa.Validate();
        const auto& ns = FindTargetNettingSet(baseResultWithCube, advCsa.baseVmCsa_.nettingSetId_);
        size_t nObs = 0, nPaths = 0;
        ValidateAdvancedCollateralInputs(baseResultWithCube, ns, advCsa, &nObs, &nPaths);
        const auto sched = BuildCsaScheduleMap(config.clockGrid_, advCsa.baseVmCsa_);
        const auto dispMap = BuildDisputeEffectiveMap(
            baseResultWithCube.observationDates_, sched, advCsa.baseVmCsa_.mporDays_ + advCsa.disputePolicy_.disputeLagDays_);
        const auto hSched = BuildHaircutAndCtdSchedule(baseResultWithCube.observationDates_, advCsa);
        const auto cw = BuildObsCreditWeights(config, nObs);

        PathAccumulators_ acc(nObs);
        for (size_t p = 0; p < nPaths; ++p) {
            AccumulateSinglePath(p,
                                 nObs,
                                 &ns.retainedNettingSetMtm_[p * nObs],
                                 &baseResultWithCube.retainedDiscountFactors_[p * nObs],
                                 advCsa,
                                 sched,
                                 dispMap,
                                 hSched,
                                 cw,
                                 &acc);
        }
        return FinalizeAdvancedCollateralResult(ns, baseResultWithCube.observationDates_, config, advCsa, hSched, acc, nPaths);
    }
} // namespace Dal::Xva
