#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

#include <dal/math/specialfunctions.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/regulatorycapital.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double DefaultSaCcrSf(SaCcrAssetClass_ ac) {
            if (ac == SaCcrAssetClass_::InterestRate)
                return 0.005;
            if (ac == SaCcrAssetClass_::Fx)
                return 0.04;
            if (ac == SaCcrAssetClass_::Credit)
                return 0.0054;
            if (ac == SaCcrAssetClass_::Equity)
                return 0.32;
            return 0.18;
        }

        double SupervisoryDuration(double startYears, double endYears) {
            if (endYears <= 0.0)
                return 0.0;
            const double s = std::max(0.0, startYears);
            const double e = std::max(s, endYears);
            if (e - s <= 1e-8)
                return std::max(e - s, 10.0 / 250.0);
            return (std::exp(-0.05 * s) - std::exp(-0.05 * e)) / 0.05;
        }

        double TradeMaturityFactor(const SaCcrTradeInput_& tr, const SaCcrMarginTerms_& margin) {
            if (tr.maturityFactor_ > 0.0)
                return tr.maturityFactor_;
            if (margin.isMargined_) {
                const double mpor = static_cast<double>(std::max(margin.mporBusinessDays_, 1));
                return 1.5 * std::sqrt(mpor / 250.0);
            }
            const double m = std::max(tr.endYears_, 10.0 / 250.0);
            return std::sqrt(std::min(m, 1.0));
        }

        double TradeEffectiveNotional(const SaCcrTradeInput_& tr, const SaCcrMarginTerms_& margin) {
            const bool hasDuration =
                tr.assetClass_ == SaCcrAssetClass_::InterestRate || tr.assetClass_ == SaCcrAssetClass_::Credit;
            const double d = hasDuration ? tr.adjustedNotional_ * SupervisoryDuration(tr.startYears_, tr.endYears_)
                                         : tr.adjustedNotional_;
            return tr.supervisoryDelta_ * d * TradeMaturityFactor(tr, margin);
        }

        size_t IrMaturityBucket(double endYears) {
            if (endYears <= 1.0)
                return 0;
            if (endYears <= 5.0)
                return 1;
            return 2;
        }

        double ComputeIrAddOn(const Vector_<SaCcrTradeInput_>& trades, const SaCcrMarginTerms_& margin) {
            std::map<String_, std::array<double, 3>> bucketsByCcy;
            constexpr double stdSf = 0.005;
            for (const auto& tr : trades) {
                if (tr.assetClass_ != SaCcrAssetClass_::InterestRate || tr.endYears_ <= 0.0)
                    continue;
                const double sf = tr.supervisoryFactorOverride_ > 0.0 ? tr.supervisoryFactorOverride_ : stdSf;
                const double eff = TradeEffectiveNotional(tr, margin) * (sf / stdSf);
                bucketsByCcy[tr.hedgingSet_][IrMaturityBucket(tr.endYears_)] += eff;
            }
            double total = 0.0;
            for (const auto& [ccy, d] : bucketsByCcy) {
                const double quad = d[0] * d[0] + d[1] * d[1] + d[2] * d[2] + 1.4 * d[0] * d[1] + 1.4 * d[1] * d[2] +
                                    0.6 * d[0] * d[2];
                total += stdSf * std::sqrt(std::max(0.0, quad));
            }
            return total;
        }

        double ComputeFxAddOn(const Vector_<SaCcrTradeInput_>& trades, const SaCcrMarginTerms_& margin) {
            std::map<String_, double> netByPair;
            for (const auto& tr : trades) {
                if (tr.assetClass_ != SaCcrAssetClass_::Fx || tr.endYears_ <= 0.0)
                    continue;
                const double sf = tr.supervisoryFactorOverride_ > 0.0 ? tr.supervisoryFactorOverride_ : DefaultSaCcrSf(tr.assetClass_);
                netByPair[tr.hedgingSet_] += sf * TradeEffectiveNotional(tr, margin);
            }
            double total = 0.0;
            for (const auto& [pair, val] : netByPair)
                total += std::abs(val);
            return total;
        }

        double ComputeSingleFactorClassAddOn(const Vector_<SaCcrTradeInput_>& trades,
                                             const SaCcrMarginTerms_& margin,
                                             SaCcrAssetClass_ targetClass,
                                             double rho) {
            std::map<String_, double> byEntity;
            for (const auto& tr : trades) {
                if (tr.assetClass_ != targetClass || tr.endYears_ <= 0.0)
                    continue;
                const double sf = tr.supervisoryFactorOverride_ > 0.0 ? tr.supervisoryFactorOverride_ : DefaultSaCcrSf(targetClass);
                byEntity[tr.hedgingSet_] += sf * TradeEffectiveNotional(tr, margin);
            }
            double sysSum = 0.0;
            double idioSum = 0.0;
            const double idioWeight = 1.0 - rho * rho;
            for (const auto& [ent, a] : byEntity) {
                sysSum += rho * a;
                idioSum += idioWeight * a * a;
            }
            return std::sqrt(std::max(0.0, sysSum * sysSum + idioSum));
        }

        double ComputeSaCcrMultiplier(double netMtmMinusColl, double addOnAgg) {
            if (addOnAgg <= 0.0 || netMtmMinusColl >= 0.0)
                return 1.0;
            constexpr double floorVal = 0.05;
            const double exponent = netMtmMinusColl / (2.0 * (1.0 - floorVal) * addOnAgg);
            return std::min(1.0, floorVal + (1.0 - floorVal) * std::exp(exponent));
        }

        void UpdateTradeSpan(const Date_& valDate, const Date_& d, double* minY, double* maxY) {
            const double y = std::max(0.0, (d - valDate) / DAYS_PER_YEAR);
            *minY = std::min(*minY, y);
            *maxY = std::max(*maxY, y);
        }

        SaCcrTradeInput_ BuildOneSaCcrTrade(const XvaTrade_& tr,
                                            const Date_& valDate,
                                            const String_& currency,
                                            double mtm) {
            SaCcrTradeInput_ out;
            out.tradeId_ = tr.tradeId_;
            out.nettingSetId_ = tr.nettingSetId_;
            out.assetClass_ = SaCcrAssetClass_::InterestRate;
            out.hedgingSet_ = currency;
            out.currentMtm_ = mtm;
            double minY = 1e9;
            double maxY = 0.0;
            double signedNotional = 0.0;
            double absNotional = 0.0;
            for (const auto& fl : tr.floatCoupons_) {
                UpdateTradeSpan(valDate, fl.accrualStart_, &minY, &maxY);
                UpdateTradeSpan(valDate, fl.paymentDate_, &minY, &maxY);
                signedNotional += fl.notional_;
                absNotional = std::max(absNotional, std::abs(fl.notional_));
            }
            for (const auto& fr : tr.fras_) {
                UpdateTradeSpan(valDate, fr.accrualStart_, &minY, &maxY);
                UpdateTradeSpan(valDate, fr.paymentDate_, &minY, &maxY);
                signedNotional += fr.notional_;
                absNotional = std::max(absNotional, std::abs(fr.notional_));
            }
            for (const auto& ois : tr.oisCoupons_) {
                UpdateTradeSpan(valDate, ois.accrualStart_, &minY, &maxY);
                UpdateTradeSpan(valDate, ois.paymentDate_, &minY, &maxY);
                signedNotional += ois.notional_;
                absNotional = std::max(absNotional, std::abs(ois.notional_));
            }
            if (absNotional <= 0.0) {
                for (const auto& fx : tr.fixedCoupons_) {
                    UpdateTradeSpan(valDate, fx.paymentDate_, &minY, &maxY);
                    signedNotional -= fx.amount_;
                    absNotional += std::abs(fx.amount_);
                }
            }
            out.startYears_ = minY < 1e8 ? minY : 0.0;
            out.endYears_ = maxY;
            out.adjustedNotional_ = absNotional;
            out.supervisoryDelta_ = signedNotional >= 0.0 ? 1.0 : -1.0;
            out.maturityFactor_ = 0.0;
            return out;
        }

        double SupervisoryDiscountFactor(double maturityYears) {
            if (maturityYears <= 1e-8)
                return 1.0;
            return (1.0 - std::exp(-0.05 * maturityYears)) / (0.05 * maturityYears);
        }

        double DefaultSaCvaRiskWeight(const String_& rc) {
            if (rc == "IR")
                return 0.011;
            if (rc == "FX")
                return 0.11;
            if (rc == "CounterpartyCredit" || rc == "ReferenceCredit")
                return 0.03;
            if (rc == "Equity")
                return 0.40;
            return 0.30;
        }

        double SaCvaIntraBucketCorr(const String_& rc) { return rc == "FX" ? 0.60 : 0.50; }

        double SaCvaCrossBucketCorr(const String_& rc) {
            if (rc == "FX")
                return 0.60;
            if (rc == "IR")
                return 0.50;
            if (rc == "CounterpartyCredit" || rc == "ReferenceCredit")
                return 0.25;
            return 0.15;
        }

        double AggregateSaCvaBuckets(const std::map<String_, Vector_<>>& wsByBucket, double rho, double gamma) {
            Vector_<> kB;
            Vector_<> sB;
            constexpr double hedgingDisallow = 0.01;
            for (const auto& [bkt, ws] : wsByBucket) {
                double sumSq = 0.0;
                double sumAbs = 0.0;
                double sumSigned = 0.0;
                for (size_t i = 0; i < ws.size(); ++i) {
                    sumSq += ws[i] * ws[i];
                    sumAbs += std::abs(ws[i]);
                    sumSigned += ws[i];
                    for (size_t j = i + 1; j < ws.size(); ++j)
                        sumSq += 2.0 * rho * ws[i] * ws[j];
                }
                const double kb = std::sqrt(std::max(0.0, sumSq + hedgingDisallow * sumAbs * sumAbs));
                kB.push_back(kb);
                sB.push_back(std::clamp(sumSigned, -kb, kb));
            }
            double total = 0.0;
            for (size_t i = 0; i < kB.size(); ++i) {
                total += kB[i] * kB[i];
                for (size_t j = i + 1; j < kB.size(); ++j)
                    total += 2.0 * gamma * sB[i] * sB[j];
            }
            return std::sqrt(std::max(0.0, total));
        }

        double ComputeSaCvaClassCharge(const Vector_<SaCvaSensitivity_>& sens,
                                       const String_& rc,
                                       bool isVega,
                                       double mCva) {
            std::map<String_, Vector_<>> byBucket;
            const double defRw = isVega ? 1.0 : DefaultSaCvaRiskWeight(rc);
            for (const auto& s : sens) {
                if (s.riskClass_ != rc)
                    continue;
                const double raw = isVega ? s.vegaSensitivity_ : s.deltaSensitivity_;
                if (raw == 0.0)
                    continue;
                const double rw = s.riskWeightOverride_ > 0.0 ? s.riskWeightOverride_ : defRw;
                byBucket[s.bucket_].push_back(rw * raw);
            }
            if (byBucket.empty())
                return 0.0;
            return mCva * AggregateSaCvaBuckets(byBucket, SaCvaIntraBucketCorr(rc), SaCvaCrossBucketCorr(rc));
        }

        double ComputeBaselIrbCapitalFactor(double pdIn, double lgd, double maturityYears, bool isLargeFi) {
            const double pd = std::clamp(pdIn, 0.0005, 0.9999);
            const double w = (1.0 - std::exp(-50.0 * pd)) / (1.0 - std::exp(-50.0));
            double r = 0.12 * w + 0.24 * (1.0 - w);
            if (isLargeFi)
                r = std::min(0.99, 1.25 * r);
            const double b = std::pow(0.11852 - 0.05478 * std::log(pd), 2.0);
            const double z = (InverseNCDF(pd, true, true) + std::sqrt(r) * InverseNCDF(0.999, true, true)) /
                             std::sqrt(1.0 - r);
            const double base = lgd * NCDF(z, true) - pd * lgd;
            const double m = std::clamp(maturityYears, 1.0, 5.0);
            const double matAdj = (1.0 + (m - 2.5) * b) / (1.0 - 1.5 * b);
            return std::max(0.0, base * matAdj);
        }

        double TrapezoidIntegralOnRange(const Vector_<double>& times,
                                        const Vector_<>& vals,
                                        double tStart,
                                        double tEnd) {
            if (tEnd <= tStart || times.size() < 2)
                return 0.0;
            double area = 0.0;
            for (size_t k = 1; k < times.size(); ++k) {
                const double a = std::max(times[k - 1], tStart);
                const double b = std::min(times[k], tEnd);
                if (b <= a)
                    continue;
                const double span = times[k] - times[k - 1];
                const double va = vals[k - 1] + (vals[k] - vals[k - 1]) * ((a - times[k - 1]) / span);
                const double vb = vals[k - 1] + (vals[k] - vals[k - 1]) * ((b - times[k - 1]) / span);
                area += 0.5 * (va + vb) * (b - a);
            }
            return area;
        }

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

        double MeanDfAtObs(const PortfolioXvaResult_& res, size_t idx) {
            return idx < res.meanDiscountFactors_.size() ? res.meanDiscountFactors_[idx] : 1.0;
        }

        Vector_<> BuildImmForwardCapitalProfile(const Vector_<Date_>& dates,
                                                const Vector_<>& ee,
                                                const ImmCapitalConfig_& cfg) {
            const size_t n = dates.size();
            Vector_<> cap(n, 0.0);
            for (size_t k = 0; k < n; ++k) {
                Vector_<Date_> subD(dates.begin() + static_cast<std::ptrdiff_t>(k), dates.end());
                Vector_<> subE(ee.begin() + static_cast<std::ptrdiff_t>(k), ee.end());
                cap[k] = ComputeImmCcrCapital(subD, subE, cfg).ccrCapital_;
            }
            return cap;
        }

        Vector_<> BuildBaCvaForwardCapitalProfile(const Vector_<Date_>& dates,
                                                  const Vector_<>& ee,
                                                  const ImmCapitalConfig_& immCfg,
                                                  double rw) {
            const size_t n = dates.size();
            Vector_<> cap(n, 0.0);
            for (size_t k = 0; k < n; ++k) {
                Vector_<Date_> subD(dates.begin() + static_cast<std::ptrdiff_t>(k), dates.end());
                Vector_<> subE(ee.begin() + static_cast<std::ptrdiff_t>(k), ee.end());
                const auto imm = ComputeImmCcrCapital(subD, subE, immCfg);
                BaCvaCounterpartyInput_ cp;
                cp.counterpartyId_ = "CP";
                cp.riskWeight_ = rw;
                cp.ead_ = imm.ead_;
                cp.effectiveMaturityYears_ = imm.effectiveMaturity_;
                cap[k] = ComputeBaCvaCapital({cp}).kReduced_;
            }
            return cap;
        }

        Vector_<> BuildSaCcrForwardCapitalProfile(const Vector_<Date_>& dates,
                                                  const Vector_<>& ee,
                                                  const RecursiveXvaConfig_& recCfg,
                                                  const Vector_<SaCcrTradeInput_>& saTrades,
                                                  const SaCcrMarginTerms_& margin) {
            const auto eadProf = ComputeForwardSaCcrEadProfile(saTrades, dates, ee, margin, recCfg.immConfig_.alpha_);
            const size_t n = dates.size();
            Vector_<> cap(n, 0.0);
            for (size_t k = 0; k < n; ++k) {
                const double remM = std::max(1.0, (dates.back() - dates[k]) / DAYS_PER_YEAR);
                const double kIrb = ComputeBaselIrbCapitalFactor(
                    recCfg.immConfig_.pd_, recCfg.immConfig_.lgd_, remM, recCfg.immConfig_.isLargeFinancialInstitution_);
                cap[k] = kIrb * eadProf[k];
            }
            return cap;
        }

        Vector_<> BuildSaCvaForwardCapitalProfile(const PortfolioXvaResult_& res, double initSaCva) {
            const size_t n = res.observationDates_.size();
            Vector_<> cap(n, 0.0);
            if (initSaCva <= 0.0 || n < 2)
                return cap;
            Vector_<> remArea(n, 0.0);
            for (size_t k = n - 1; k > 0; --k) {
                const double dt = (res.observationDates_[k] - res.observationDates_[k - 1]) / DAYS_PER_YEAR;
                remArea[k - 1] =
                    remArea[k] + 0.5 * (res.portfolioDiscountedEe_[k - 1] + res.portfolioDiscountedEe_[k]) * dt;
            }
            if (remArea[0] <= 1e-16)
                return cap;
            for (size_t k = 0; k < n; ++k)
                cap[k] = initSaCva * (remArea[k] / remArea[0]);
            return cap;
        }

        Vector_<> BuildForwardCapitalProfile(const PortfolioXvaResult_& res,
                                             const RecursiveXvaConfig_& recCfg,
                                             const Vector_<SaCcrTradeInput_>& saTrades,
                                             const SaCcrMarginTerms_& margin) {
            const auto& dates = res.observationDates_;
            const auto& ee = res.portfolioEe_;
            if (recCfg.capitalMode_ == RegulatoryCapitalMode_::SaCcrIrb)
                return BuildSaCcrForwardCapitalProfile(dates, ee, recCfg, saTrades, margin);
            if (recCfg.capitalMode_ == RegulatoryCapitalMode_::ImmIrb)
                return BuildImmForwardCapitalProfile(dates, ee, recCfg.immConfig_);
            if (recCfg.capitalMode_ == RegulatoryCapitalMode_::BaCva)
                return BuildBaCvaForwardCapitalProfile(dates, ee, recCfg.immConfig_, recCfg.baCvaRiskWeight_);
            if (recCfg.capitalMode_ == RegulatoryCapitalMode_::SaCva)
                return BuildSaCvaForwardCapitalProfile(res, recCfg.initialSaCvaCapital_);
            const auto imm = BuildImmForwardCapitalProfile(dates, ee, recCfg.immConfig_);
            const auto ba = BuildBaCvaForwardCapitalProfile(dates, ee, recCfg.immConfig_, recCfg.baCvaRiskWeight_);
            Vector_<> combined(imm.size(), 0.0);
            for (size_t k = 0; k < imm.size(); ++k)
                combined[k] = imm[k] + ba[k];
            return combined;
        }

        // Backward suffix integral of a discounted flow profile in ValueImpact sign (negative = cost).
        Vector_<> BackwardCostIntegral(const Vector_<Date_>& defGrid,
                                       const Vector_<size_t>& co,
                                       const Vector_<>& discAmountAtObs,
                                       const Vector_<>& rateAtInterval,
                                       const Vector_<>& survivalAtInterval,
                                       double rho) {
            const size_t nObs = discAmountAtObs.size();
            const size_t nInt = defGrid.size() - 1;
            Vector_<> remAtDef(defGrid.size(), 0.0);
            for (size_t k = nInt; k > 0; --k) {
                const size_t idx = k - 1;
                const double dt = (defGrid[idx + 1] - defGrid[idx]) / DAYS_PER_YEAR;
                const double avgAmt = (1.0 - rho) * discAmountAtObs[co[idx]] + rho * discAmountAtObs[co[idx + 1]];
                remAtDef[idx] = remAtDef[idx + 1] - dt * rateAtInterval[idx] * survivalAtInterval[idx] * avgAmt;
            }
            Vector_<> remAtObs(nObs, 0.0);
            for (size_t k = 0; k < defGrid.size(); ++k)
                remAtObs[co[k]] = remAtDef[k];
            return remAtObs;
        }

        struct PicardContext_ {
            const PortfolioXvaResult_& res_;
            const XvaEvaluationConfig_& cfg_;
            const RecursiveXvaConfig_& rec_;
            const Vector_<>& capProfile_;
            const Vector_<>& remKvaPlusMva_;
            Vector_<> survInterval_;
            Vector_<> borrowRates_;
            Vector_<> lendRates_;
        };

        void BuildPicardRates(PicardContext_* ctx) {
            const auto& defGrid = ctx->cfg_.clockGrid_.defaultGrid_;
            const size_t nInt = defGrid.size() - 1;
            ctx->survInterval_.Resize(nInt);
            ctx->borrowRates_.Resize(nInt);
            ctx->lendRates_.Resize(nInt);
            for (size_t k = 0; k < nInt; ++k) {
                ctx->survInterval_[k] = 0.5 * (StoppingSurvivalAt(ctx->cfg_, ctx->rec_.stoppingRule_, defGrid[k]) +
                                               StoppingSurvivalAt(ctx->cfg_, ctx->rec_.stoppingRule_, defGrid[k + 1]));
                ctx->borrowRates_[k] = ctx->rec_.borrowingSpread_.Rate(defGrid[k + 1]);
                ctx->lendRates_[k] = ctx->rec_.lendingSpread_.Rate(defGrid[k + 1]);
            }
        }

        Vector_<> EvaluateCoupledFvaStep(const PicardContext_& ctx,
                                         const Vector_<>& curFvaRem,
                                         Vector_<>* coupledFundingOut) {
            const size_t nObs = ctx.res_.observationDates_.size();
            Vector_<> discBorrow(nObs, 0.0);
            Vector_<> discLend(nObs, 0.0);
            *coupledFundingOut = Vector_<>(nObs, 0.0);
            for (size_t o = 0; o < nObs; ++o) {
                const double df = MeanDfAtObs(ctx.res_, o);
                const double capOffset = ctx.rec_.capitalFundingOffsetFraction_ * ctx.capProfile_[o];
                const double recursiveShift = curFvaRem[o] + ctx.remKvaPlusMva_[o];
                const double effBorrowUndisc = std::max(0.0, ctx.res_.portfolioEe_[o] - capOffset + recursiveShift);
                (*coupledFundingOut)[o] = effBorrowUndisc;
                const double discCapOffset = df * capOffset;
                const double discShift = df * recursiveShift;
                discBorrow[o] = std::max(0.0, ctx.res_.portfolioDiscountedEe_[o] - discCapOffset + discShift);
                discLend[o] = std::max(0.0, -ctx.res_.portfolioDiscountedEne_[o]);
            }
            const auto& defGrid = ctx.cfg_.clockGrid_.defaultGrid_;
            const auto& co = ctx.cfg_.clockGrid_.closeoutDateIndex_;
            const double rho = ctx.cfg_.integrationRightWeight_;
            const auto fcaRem = BackwardCostIntegral(defGrid, co, discBorrow, ctx.borrowRates_, ctx.survInterval_, rho);
            const auto fbaCostRem = BackwardCostIntegral(defGrid, co, discLend, ctx.lendRates_, ctx.survInterval_, rho);
            Vector_<> nextFva(nObs, 0.0);
            for (size_t o = 0; o < nObs; ++o)
                nextFva[o] = fcaRem[o] - fbaCostRem[o];
            return nextFva;
        }
        double ResolveImmEffectiveMaturity(const Vector_<double>& times,
                                           const Vector_<>& eeProfile,
                                           double area1Y,
                                           double overrideYears) {
            if (overrideYears > 0.0)
                return std::clamp(overrideYears, 1.0, 5.0);
            if (times.back() > 1.0 && area1Y > 1e-12) {
                const double areaAfter1Y = TrapezoidIntegralOnRange(times, eeProfile, 1.0, times.back());
                return std::clamp(1.0 + areaAfter1Y / area1Y, 1.0, 5.0);
            }
            return 1.0;
        }

        struct PicardSolveOutput_ {
            Vector_<> curFva_;
            Vector_<> coupledFunding_;
            double uncoupledFva_ = 0.0;
            size_t iterations_ = 0;
            bool converged_ = false;
            double finalResidual_ = 0.0;
        };

        PicardSolveOutput_ SolveCoupledFvaPicard(const PicardContext_& ctx) {
            const auto& defGrid = ctx.cfg_.clockGrid_.defaultGrid_;
            const auto& co = ctx.cfg_.clockGrid_.closeoutDateIndex_;
            const double rho = ctx.cfg_.integrationRightWeight_;
            const size_t nObs = ctx.res_.observationDates_.size();
            Vector_<> discLendUnc(nObs, 0.0);
            for (size_t o = 0; o < nObs; ++o)
                discLendUnc[o] = std::max(0.0, -ctx.res_.portfolioDiscountedEne_[o]);
            const auto uncFca =
                BackwardCostIntegral(defGrid, co, ctx.res_.portfolioDiscountedEe_, ctx.borrowRates_, ctx.survInterval_, rho);
            const auto uncFbaCost = BackwardCostIntegral(defGrid, co, discLendUnc, ctx.lendRates_, ctx.survInterval_, rho);

            PicardSolveOutput_ out;
            out.uncoupledFva_ = uncFca[0] - uncFbaCost[0];
            out.curFva_ = Vector_<>(nObs, 0.0);
            for (size_t o = 0; o < nObs; ++o)
                out.curFva_[o] = uncFca[o] - uncFbaCost[o];
            const double omega = ctx.rec_.dampingFactor_;
            for (; out.iterations_ < ctx.rec_.maxIterations_; ++out.iterations_) {
                const auto nextFva = EvaluateCoupledFvaStep(ctx, out.curFva_, &out.coupledFunding_);
                out.finalResidual_ = 0.0;
                for (size_t o = 0; o < nObs; ++o) {
                    out.finalResidual_ = std::max(out.finalResidual_, std::abs(nextFva[o] - out.curFva_[o]));
                    out.curFva_[o] = (1.0 - omega) * out.curFva_[o] + omega * nextFva[o];
                }
                if (out.finalResidual_ <= ctx.rec_.convergenceTolerance_) {
                    out.converged_ = true;
                    ++out.iterations_;
                    break;
                }
            }
            return out;
        }
    } // namespace

    SaCcrResult_ ComputeSaCcrEad(const Vector_<SaCcrTradeInput_>& trades, const SaCcrMarginTerms_& margin, double alpha) {
        REQUIRE(std::isfinite(alpha) && alpha > 0.0, "InvalidSaCcrConfig: alpha must be positive");
        SaCcrResult_ res;
        double sumMtm = 0.0;
        for (const auto& tr : trades) {
            REQUIRE(std::isfinite(tr.adjustedNotional_) && tr.adjustedNotional_ >= 0.0,
                    "InvalidSaCcrTrade: adjustedNotional must be finite and non-negative");
            sumMtm += tr.currentMtm_;
        }
        const double netV = sumMtm - margin.currentCollateral_;
        res.replacementCost_ = margin.isMargined_
                                   ? std::max({netV, margin.threshold_ + margin.mta_ - margin.nica_, 0.0})
                                   : std::max(netV, 0.0);
        res.irAddOn_ = ComputeIrAddOn(trades, margin);
        res.fxAddOn_ = ComputeFxAddOn(trades, margin);
        res.creditAddOn_ = ComputeSingleFactorClassAddOn(trades, margin, SaCcrAssetClass_::Credit, 0.50);
        res.equityAddOn_ = ComputeSingleFactorClassAddOn(trades, margin, SaCcrAssetClass_::Equity, 0.50);
        res.commodityAddOn_ = ComputeSingleFactorClassAddOn(trades, margin, SaCcrAssetClass_::Commodity, 0.40);
        res.addOnAggregate_ =
            res.irAddOn_ + res.fxAddOn_ + res.creditAddOn_ + res.equityAddOn_ + res.commodityAddOn_;
        res.multiplier_ = ComputeSaCcrMultiplier(netV, res.addOnAggregate_);
        res.pfe_ = res.multiplier_ * res.addOnAggregate_;
        res.ead_ = alpha * (res.replacementCost_ + res.pfe_);
        return res;
    }

    Vector_<SaCcrTradeInput_> BuildSaCcrInputsFromXvaTrades(const Vector_<XvaTrade_>& trades,
                                                            const Date_& valuationDate,
                                                            const String_& currency,
                                                            const Vector_<>* tradeMtms) {
        REQUIRE(tradeMtms == nullptr || tradeMtms->size() == trades.size(),
                "InvalidSaCcrInputs: tradeMtms size mismatch");
        Vector_<SaCcrTradeInput_> out;
        out.reserve(trades.size());
        for (size_t i = 0; i < trades.size(); ++i) {
            const double mtm = tradeMtms != nullptr ? (*tradeMtms)[i] : 0.0;
            out.push_back(BuildOneSaCcrTrade(trades[i], valuationDate, currency, mtm));
        }
        return out;
    }

    Vector_<> ComputeForwardSaCcrEadProfile(const Vector_<SaCcrTradeInput_>& t0Trades,
                                            const Vector_<Date_>& observationDates,
                                            const Vector_<>& expectedMtmOrEeProfile,
                                            const SaCcrMarginTerms_& margin,
                                            double alpha) {
        REQUIRE(!observationDates.empty(), "InvalidSaCcrForward: observationDates cannot be empty");
        REQUIRE(expectedMtmOrEeProfile.size() == observationDates.size(),
                "InvalidSaCcrForward: profile length must match observationDates");
        const size_t nObs = observationDates.size();
        Vector_<> eadProfile(nObs, 0.0);
        for (size_t o = 0; o < nObs; ++o) {
            const double dt = (observationDates[o] - observationDates[0]) / DAYS_PER_YEAR;
            Vector_<SaCcrTradeInput_> active;
            for (const auto& tr : t0Trades) {
                if (tr.endYears_ - dt <= 1e-9)
                    continue;
                SaCcrTradeInput_ shifted = tr;
                shifted.startYears_ = std::max(0.0, tr.startYears_ - dt);
                shifted.endYears_ = std::max(0.0, tr.endYears_ - dt);
                shifted.currentMtm_ = 0.0;
                active.push_back(shifted);
            }
            if (active.empty())
                continue;
            active[0].currentMtm_ = expectedMtmOrEeProfile[o];
            eadProfile[o] = ComputeSaCcrEad(active, margin, alpha).ead_;
        }
        return eadProfile;
    }

    BaCvaResult_ ComputeBaCvaCapital(const Vector_<BaCvaCounterpartyInput_>& counterparties,
                                     const Vector_<BaCvaIndexHedgeInput_>& indexHedges,
                                     double beta) {
        REQUIRE(std::isfinite(beta) && beta >= 0.0 && beta <= 1.0, "InvalidBaCvaConfig: beta must lie in [0, 1]");
        constexpr double rho = 0.50;
        constexpr double alpha = 1.4;
        double sumScva = 0.0, sumScvaSq = 0.0;
        double sumNet = 0.0, sumNetSq = 0.0, sumIhm = 0.0;
        for (const auto& cp : counterparties) {
            const double m = std::max(cp.effectiveMaturityYears_, 1.0);
            const double scva = (1.0 / alpha) * cp.riskWeight_ * m * cp.ead_ * SupervisoryDiscountFactor(m);
            const double mH = std::max(cp.singleNameHedgeMaturity_, 1.0);
            const double rawH = cp.riskWeight_ * mH * cp.singleNameHedgeNotional_ * SupervisoryDiscountFactor(mH);
            const double snh = cp.singleNameHedgeCorr_ * rawH;
            const double ihm = (1.0 - cp.singleNameHedgeCorr_ * cp.singleNameHedgeCorr_) * rawH * rawH;
            sumScva += scva;
            sumScvaSq += scva * scva;
            sumNet += (scva - snh);
            sumNetSq += (scva - snh) * (scva - snh);
            sumIhm += ihm;
        }
        double indexHedgeSum = 0.0;
        for (const auto& ih : indexHedges) {
            const double mI = std::max(ih.maturityYears_, 1.0);
            indexHedgeSum += ih.riskWeight_ * mI * ih.notional_ * SupervisoryDiscountFactor(mI);
        }
        BaCvaResult_ out;
        out.kReduced_ = std::sqrt(std::max(0.0, rho * rho * sumScva * sumScva + (1.0 - rho * rho) * sumScvaSq));
        const double sysHedged = rho * sumNet - indexHedgeSum;
        out.kHedged_ =
            std::sqrt(std::max(0.0, sysHedged * sysHedged + (1.0 - rho * rho) * sumNetSq + sumIhm));
        out.kFull_ = beta * out.kReduced_ + (1.0 - beta) * out.kHedged_;
        return out;
    }

    SaCvaResult_ ComputeSaCvaCapital(const Vector_<SaCvaSensitivity_>& sensitivities, double mCva) {
        REQUIRE(std::isfinite(mCva) && mCva > 0.0, "InvalidSaCvaConfig: mCva must be positive");
        static const std::array<const char*, 6> classes = {
            "IR", "FX", "CounterpartyCredit", "ReferenceCredit", "Equity", "Commodity"};
        SaCvaResult_ out;
        for (const char* rc : classes) {
            const String_ rcStr(rc);
            const double kd = ComputeSaCvaClassCharge(sensitivities, rcStr, false, mCva);
            const double kv = ComputeSaCvaClassCharge(sensitivities, rcStr, true, mCva);
            out.deltaCapital_ += kd;
            out.vegaCapital_ += kv;
            if (rcStr == "IR")
                out.irCapital_ += kd + kv;
            else if (rcStr == "FX")
                out.fxCapital_ += kd + kv;
            else if (rcStr == "Equity")
                out.equityCapital_ += kd + kv;
            else if (rcStr == "CounterpartyCredit" || rcStr == "ReferenceCredit")
                out.creditCapital_ += kd + kv;
        }
        out.totalCapital_ = out.deltaCapital_ + out.vegaCapital_;
        return out;
    }

    ImmCapitalResult_ ComputeImmCcrCapital(const Vector_<Date_>& observationDates,
                                           const Vector_<>& eeProfile,
                                           const ImmCapitalConfig_& config) {
        REQUIRE(!observationDates.empty(), "InvalidImmCapital: observationDates cannot be empty");
        REQUIRE(eeProfile.size() == observationDates.size(), "InvalidImmCapital: eeProfile length mismatch");
        REQUIRE(config.alpha_ > 0.0 && config.lgd_ >= 0.0 && config.lgd_ <= 1.0,
                "InvalidImmCapital: invalid alpha or lgd");
        const size_t n = observationDates.size();
        Vector_<double> times(n, 0.0);
        ImmCapitalResult_ res;
        res.effectiveEeProfile_ = Vector_<>(n, 0.0);
        double runningMax = 0.0;
        for (size_t k = 0; k < n; ++k) {
            times[k] = (observationDates[k] - observationDates[0]) / DAYS_PER_YEAR;
            const double e = std::max(0.0, eeProfile[k]);
            runningMax = times[k] <= 1.0 + 1e-9 ? std::max(runningMax, e) : runningMax;
            res.effectiveEeProfile_[k] = times[k] <= 1.0 + 1e-9 ? runningMax : e;
        }
        const double tHorizon = std::min(1.0, times.back());
        const double area1Y = TrapezoidIntegralOnRange(times, res.effectiveEeProfile_, 0.0, tHorizon);
        res.effectiveEpe_ = tHorizon > 1e-9 ? (area1Y / tHorizon) : res.effectiveEeProfile_[0];
        res.ead_ = config.alpha_ * res.effectiveEpe_;
        res.effectiveMaturity_ = ResolveImmEffectiveMaturity(times, eeProfile, area1Y, config.effectiveMaturityYears_);
        res.irbRiskWeight_ = ComputeBaselIrbCapitalFactor(
            config.pd_, config.lgd_, res.effectiveMaturity_, config.isLargeFinancialInstitution_);
        res.ccrCapital_ = res.irbRiskWeight_ * res.ead_;
        return res;
    }

    void RecursiveXvaConfig_::Validate() const {
        REQUIRE(std::isfinite(capitalHurdleRate_) && capitalHurdleRate_ >= 0.0,
                "InvalidRecursiveXvaConfig: capitalHurdleRate must be non-negative");
        REQUIRE(std::isfinite(capitalFundingOffsetFraction_) && capitalFundingOffsetFraction_ >= 0.0 &&
                    capitalFundingOffsetFraction_ <= 1.0,
                "InvalidRecursiveXvaConfig: capitalFundingOffsetFraction must lie in [0, 1]");
        REQUIRE(maxIterations_ > 0 && convergenceTolerance_ > 0.0,
                "InvalidRecursiveXvaConfig: invalid Picard iteration controls");
        REQUIRE(dampingFactor_ > 0.0 && dampingFactor_ <= 1.0,
                "InvalidRecursiveXvaConfig: dampingFactor must lie in (0, 1]");
        borrowingSpread_.Validate();
        lendingSpread_.Validate();
        imFundingSpread_.Validate();
    }

    RecursiveXvaResult_ EvaluateRegulatoryKvaAndRecursiveXva(const PortfolioXvaResult_& baseResult,
                                                             const XvaEvaluationConfig_& config,
                                                             const RecursiveXvaConfig_& recConfig,
                                                             const Vector_<SaCcrTradeInput_>& saCcrTrades,
                                                             const SaCcrMarginTerms_& saCcrMargin) {
        config.Validate();
        recConfig.Validate();
        const size_t nObs = baseResult.observationDates_.size();
        REQUIRE(nObs == config.clockGrid_.observationDates_.size(), "InvalidRecursiveXva: observationDates mismatch");
        REQUIRE(recConfig.postedImProfile_.empty() || recConfig.postedImProfile_.size() == nObs,
                "InvalidRecursiveXva: postedImProfile size mismatch");

        const auto capProfile = BuildForwardCapitalProfile(baseResult, recConfig, saCcrTrades, saCcrMargin);
        const auto& defGrid = config.clockGrid_.defaultGrid_;
        const auto& co = config.clockGrid_.closeoutDateIndex_;
        const size_t nInt = defGrid.size() - 1;
        const double rho = config.integrationRightWeight_;
        Vector_<> discCap(nObs, 0.0), discIm(nObs, 0.0);
        for (size_t o = 0; o < nObs; ++o) {
            const double df = MeanDfAtObs(baseResult, o);
            discCap[o] = df * capProfile[o];
            discIm[o] = recConfig.postedImProfile_.empty() ? 0.0 : (df * recConfig.postedImProfile_[o]);
        }
        Vector_<> hurdleRates(nInt, recConfig.capitalHurdleRate_), imRates(nInt, 0.0), surv(nInt, 0.0);
        for (size_t k = 0; k < nInt; ++k) {
            imRates[k] = recConfig.imFundingSpread_.Rate(defGrid[k + 1]);
            surv[k] = 0.5 * (StoppingSurvivalAt(config, recConfig.stoppingRule_, defGrid[k]) +
                             StoppingSurvivalAt(config, recConfig.stoppingRule_, defGrid[k + 1]));
        }
        const auto remKva = BackwardCostIntegral(defGrid, co, discCap, hurdleRates, surv, rho);
        const auto remMva = BackwardCostIntegral(defGrid, co, discIm, imRates, surv, rho);
        Vector_<> remKvaPlusMva(nObs, 0.0);
        for (size_t o = 0; o < nObs; ++o)
            remKvaPlusMva[o] = remKva[o] + remMva[o];

        PicardContext_ ctx{baseResult, config, recConfig, capProfile, remKvaPlusMva, {}, {}, {}};
        BuildPicardRates(&ctx);
        auto solved = SolveCoupledFvaPicard(ctx);

        const double signMult = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? 1.0 : -1.0;
        RecursiveXvaResult_ out;
        out.cva_ = baseResult.totalCva_;
        out.dva_ = baseResult.totalDva_;
        out.uncoupledFva_ = signMult * solved.uncoupledFva_;
        out.coupledFva_ = signMult * solved.curFva_[0];
        out.mva_ = signMult * remMva[0];
        out.kva_ = signMult * remKva[0];
        out.fundingCapitalRelief_ = out.coupledFva_ - out.uncoupledFva_;
        out.t0RegulatoryCapital_ = capProfile.empty() ? 0.0 : capProfile[0];
        out.iterations_ = solved.iterations_;
        out.converged_ = solved.converged_;
        out.finalResidual_ = solved.finalResidual_;
        out.observationDates_ = baseResult.observationDates_;
        out.regulatoryCapitalProfile_ = capProfile;
        out.coupledFundingProfile_ = std::move(solved.coupledFunding_);
        out.totalXvaValueImpact_ = signMult * (out.cva_ + out.dva_) + solved.curFva_[0] + remMva[0] + remKva[0];
        return out;
    }
} // namespace Dal::Xva
