#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <set>
#include <sstream>

#include <dal/math/matrix/covariance.hpp>
#include <dal/math/matrix/matrixutils.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

        double Dot(const Vector_<>& a, const Vector_<>& b) {
            double s = 0.0;
            for (size_t i = 0; i < a.size(); ++i)
                s += a[i] * b[i];
            return s;
        }

        double Quadratic(const Vector_<>& v, const Matrix_<>& m) {
            double s = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    s += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return s;
        }

        double Bilinear(const Vector_<>& a, const Matrix_<>& m, const Vector_<>& b) {
            double s = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    s += a[static_cast<size_t>(i)] * m(i, j) * b[static_cast<size_t>(j)];
            return s;
        }

        Vector_<> DiffVectors(const Vector_<>& a, const Vector_<>& b) {
            Vector_<> out(a.size(), 0.0);
            for (size_t i = 0; i < a.size(); ++i)
                out[i] = a[i] - b[i];
            return out;
        }

        String_ LowerAscii(const String_& input) {
            std::string out(input.begin(), input.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateMultiCcyGenerator(const XvaSimulationSettings_& settings, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAscii(settings.rsg_);
            if (rsg == "mrg32") {
                auto gen = New(RNGType_("MRG32"), settings.seed_, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "irn") {
                auto gen = New(RNGType_("IRN"), settings.seed_, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(settings.seed_), true, false);
            THROW("InvalidXvaSimulationSettings: unsupported rsg '" + settings.rsg_ + "'");
        }

        AAD::GSR_<double> MakeKernelFromModel(const Handle_<ModelData_>& model, const Vector_<>& basisLogDf) {
            REQUIRE(bool(model), "InvalidMultiCcyModel: null GSR model handle");
            if (const auto* gsr1f = dynamic_cast<const GSRModelData_*>(model.get())) {
                if (basisLogDf.empty())
                    return AAD::GSR_<double>(*gsr1f);
                const auto& c = *gsr1f->curve_;
                REQUIRE(basisLogDf.size() == c.discountLogDF_.size(), "InvalidMultiCcyModel: xccyBasisLogDf size mismatch with foreign curve nodes");
                Vector_<> effLogDf(c.discountLogDF_.size());
                for (size_t i = 0; i < effLogDf.size(); ++i)
                    effLogDf[i] = c.discountLogDF_[i] - basisLogDf[i];
                Handle_<GSRCurveData_> effCurve(
                    new GSRCurveData_(c.name_, c.evaluationDate_, c.currency_, c.nodeDates_, effLogDf, c.projectionTenors_, c.projectionLogDF_));
                const GSRModelData_ effModel(gsr1f->name_, effCurve, gsr1f->vol_);
                return AAD::GSR_<double>(effModel);
            }
            if (const auto* gsrmf = dynamic_cast<const MultiFactorGSRModelData_*>(model.get())) {
                if (basisLogDf.empty())
                    return AAD::GSR_<double>(*gsrmf);
                const auto& c = *gsrmf->curve_;
                REQUIRE(basisLogDf.size() == c.discountLogDF_.size(), "InvalidMultiCcyModel: xccyBasisLogDf size mismatch with foreign curve nodes");
                Vector_<> effLogDf(c.discountLogDF_.size());
                for (size_t i = 0; i < effLogDf.size(); ++i)
                    effLogDf[i] = c.discountLogDF_[i] - basisLogDf[i];
                Handle_<GSRCurveData_> effCurve(
                    new GSRCurveData_(c.name_, c.evaluationDate_, c.currency_, c.nodeDates_, effLogDf, c.projectionTenors_, c.projectionLogDF_));
                const MultiFactorGSRModelData_ effModel(gsrmf->name_, effCurve, gsrmf->vol_);
                return AAD::GSR_<double>(effModel);
            }
            THROW("UnsupportedMultiCcyModel: currency rate model must be GSRModelData_ or MultiFactorGSRModelData_");
        }

        double LookupPiecewiseRight(const Vector_<Date_>& knots, const Vector_<>& values, const Date_& d) {
            REQUIRE(!knots.empty() && knots.size() == values.size(), "InvalidMultiCcyFxVol: empty or mismatched FX vol knots");
            auto it = std::upper_bound(knots.begin(), knots.end(), d);
            if (it == knots.begin())
                return values.front();
            --it;
            return values[static_cast<size_t>(it - knots.begin())];
        }

        double LookupBucketSigma(const Vector_<Date_>& bucketEnds, const Vector_<>& sigmas, const Date_& leftDate) {
            auto it = std::upper_bound(bucketEnds.begin(), bucketEnds.end(), leftDate);
            if (it == bucketEnds.end())
                return sigmas.back();
            return sigmas[static_cast<size_t>(it - bucketEnds.begin())];
        }

        Matrix_<> CholeskyWithZeroRows(const Matrix_<>& cov) {
            const int n = cov.Rows();
            Matrix_<> lower(n, n, 0.0);
            Vector_<int> active;
            for (int i = 0; i < n; ++i)
                if (cov(i, i) > 1e-24)
                    active.push_back(i);
            if (active.empty())
                return lower;
            const int m = static_cast<int>(active.size());
            Matrix_<> sub(m, m, 0.0);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j < m; ++j)
                    sub(i, j) = cov(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]);
            const Matrix_<> subLower = AAD::CovarianceFactor(sub);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j <= i; ++j)
                    lower(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]) = subLower(i, j);
            return lower;
        }

        PreparedBond_ CombineBondRatioAndPayment(const PreparedBond_& startBond,
                                                 const PreparedBond_& endBond,
                                                 const PreparedBond_& payBond,
                                                 double extraIntercept) {
            PreparedBond_ out;
            out.loading_.Resize(payBond.loading_.size());
            for (size_t i = 0; i < payBond.loading_.size(); ++i)
                out.loading_[i] = startBond.loading_[i] - endBond.loading_[i] + payBond.loading_[i];
            out.intercept_ = startBond.intercept_ - endBond.intercept_ + payBond.intercept_ + extraIntercept;
            return out;
        }

        // Single-currency revaluator operating on one currency slice of MultiCcyPathEngine_.
        class CurrencyLegRevaluator_ {
            struct Fixed_ {
                size_t tradeIdx_ = 0;
                double amount_ = 0.0;
                PreparedBond_ payBond_;
            };
            struct FloatFixed_ {
                size_t tradeIdx_ = 0;
                size_t fixSimIdx_ = 0;
                bool hasKnownRate_ = false;
                double knownRate_ = 0.0;
                double notional_ = 0.0;
                double rateAccrual_ = 0.0;
                double payAccrual_ = 0.0;
                double spread_ = 0.0;
                double scale_ = 1.0;
                PreparedBond_ fixStart_;
                PreparedBond_ fixEnd_;
                PreparedBond_ payBond_;
            };
            struct FloatUnfixed_ {
                size_t tradeIdx_ = 0;
                double notional_ = 0.0;
                double rateAccrual_ = 0.0;
                double payAccrual_ = 0.0;
                double spread_ = 0.0;
                double scaledConvexity_ = 1.0;
                PreparedBond_ fwdRatioBond_;
                PreparedBond_ payBond_;
            };
            struct FraFixed_ {
                size_t tradeIdx_ = 0;
                size_t fixSimIdx_ = 0;
                bool hasKnownRate_ = false;
                double knownRate_ = 0.0;
                bool inAdvance_ = true;
                double notional_ = 0.0;
                double fixedRate_ = 0.0;
                double accrual_ = 0.0;
                double scale_ = 1.0;
                PreparedBond_ fixStart_;
                PreparedBond_ fixEnd_;
                PreparedBond_ payBond_;
            };
            struct FraUnfixed_ {
                size_t tradeIdx_ = 0;
                double notional_ = 0.0;
                double fixedRate_ = 0.0;
                double accrual_ = 0.0;
                double scaledConvexity_ = 1.0;
                PreparedBond_ fwdRatioBond_;
                PreparedBond_ payBond_;
            };
            struct ObsPlan_ {
                size_t obsSimIdx_ = 0;
                Vector_<Fixed_> fixed_;
                Vector_<FloatFixed_> floatFixed_;
                Vector_<FloatUnfixed_> floatUnfixed_;
                Vector_<FraFixed_> fraFixed_;
                Vector_<FraUnfixed_> fraUnfixed_;
            };

            size_t ccyIdx_ = 0;
            Vector_<ObsPlan_> plans_;

        public:
            CurrencyLegRevaluator_(const MultiCcyPathEngine_& engine,
                                   size_t ccyIdx,
                                   const Vector_<std::pair<size_t, const XvaTrade_*>>& legs,
                                   const Vector_<Date_>& obsDates,
                                   PaymentBoundary_ boundary)
                : ccyIdx_(ccyIdx), plans_(obsDates.size()) {
                const Date_ valDate = engine.EvaluationDate();
                const auto alive = [&](const Date_& pay, const Date_& obs) {
                    return boundary == PaymentBoundary_::Value_::PrePayment ? (pay >= obs) : (pay > obs);
                };

                for (size_t o = 0; o < obsDates.size(); ++o) {
                    const Date_ obsDate = obsDates[o];
                    const double tObs = engine.Time(obsDate);
                    auto& plan = plans_[o];
                    plan.obsSimIdx_ = engine.DateIndex(obsDate);

                    for (const auto& [tradeIdx, tradePtr] : legs) {
                        const auto& trade = *tradePtr;
                        REQUIRE(trade.oisCoupons_.empty(), "UnsupportedMultiCcyOis: use fixed/float/FRA legs in multi-currency portfolio");
                        for (const auto& fix : trade.fixedCoupons_) {
                            if (!alive(fix.paymentDate_, obsDate))
                                continue;
                            plan.fixed_.push_back({tradeIdx, fix.amount_, engine.PrepareBond(ccyIdx, obsDate, fix.paymentDate_)});
                        }
                        for (const auto& flt : trade.floatCoupons_) {
                            if (!alive(flt.paymentDate_, obsDate))
                                continue;
                            const double scale = engine.ProjectionScale(ccyIdx, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
                            const auto payBond = engine.PrepareBond(ccyIdx, obsDate, flt.paymentDate_);
                            if (flt.fixingDate_ <= obsDate) {
                                FloatFixed_ e;
                                e.tradeIdx_ = tradeIdx;
                                e.notional_ = flt.notional_;
                                e.rateAccrual_ = flt.rateAccrual_;
                                e.payAccrual_ = flt.payAccrual_;
                                e.spread_ = flt.spread_;
                                e.scale_ = scale;
                                e.payBond_ = payBond;
                                if (flt.historicalFixing_.has_value()) {
                                    e.hasKnownRate_ = true;
                                    e.knownRate_ = *flt.historicalFixing_;
                                } else if (flt.fixingDate_ == valDate) {
                                    e.hasKnownRate_ = true;
                                    const double pS = engine.InitialDiscount(ccyIdx, flt.accrualStart_);
                                    const double pE = engine.InitialDiscount(ccyIdx, flt.accrualEnd_);
                                    e.knownRate_ = (scale * pS / pE - 1.0) / flt.rateAccrual_;
                                } else {
                                    e.hasKnownRate_ = false;
                                    e.fixSimIdx_ = engine.DateIndex(flt.fixingDate_);
                                    e.fixStart_ = engine.PrepareBond(ccyIdx, flt.fixingDate_, flt.accrualStart_);
                                    e.fixEnd_ = engine.PrepareBond(ccyIdx, flt.fixingDate_, flt.accrualEnd_);
                                }
                                plan.floatFixed_.push_back(std::move(e));
                            } else {
                                const double tFix = engine.Time(flt.fixingDate_);
                                const double tS = engine.Time(flt.accrualStart_);
                                const double tE = engine.Time(flt.accrualEnd_);
                                const double tP = engine.Time(flt.paymentDate_);
                                const auto bSE = engine.BondLoading(ccyIdx, tS, tE);
                                const auto bFE = engine.BondLoading(ccyIdx, tFix, tE);
                                const auto bFP = engine.BondLoading(ccyIdx, tFix, tP);
                                const auto vOF = engine.StateVariance(ccyIdx, tObs, tFix);
                                const double gamma = Bilinear(bSE, vOF, DiffVectors(bFE, bFP));

                                FloatUnfixed_ e;
                                e.tradeIdx_ = tradeIdx;
                                e.notional_ = flt.notional_;
                                e.rateAccrual_ = flt.rateAccrual_;
                                e.payAccrual_ = flt.payAccrual_;
                                e.spread_ = flt.spread_;
                                e.scaledConvexity_ = scale * std::exp(gamma);
                                e.fwdRatioBond_ = CombineBondRatioAndPayment(engine.PrepareBond(ccyIdx, obsDate, flt.accrualStart_),
                                                                             engine.PrepareBond(ccyIdx, obsDate, flt.accrualEnd_), payBond, 0.0);
                                e.payBond_ = payBond;
                                plan.floatUnfixed_.push_back(std::move(e));
                            }
                        }
                        for (const auto& fra : trade.fras_) {
                            if (!alive(fra.paymentDate_, obsDate))
                                continue;
                            const double scale = engine.ProjectionScale(ccyIdx, fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
                            if (fra.fixingDate_ <= obsDate) {
                                FraFixed_ e;
                                e.tradeIdx_ = tradeIdx;
                                e.inAdvance_ = fra.inAdvanceDiscounted_;
                                e.notional_ = fra.notional_;
                                e.fixedRate_ = fra.fixedRate_;
                                e.accrual_ = fra.accrual_;
                                e.scale_ = scale;
                                e.payBond_ = engine.PrepareBond(ccyIdx, obsDate, fra.paymentDate_);
                                if (fra.historicalFixing_.has_value()) {
                                    e.hasKnownRate_ = true;
                                    e.knownRate_ = *fra.historicalFixing_;
                                } else if (fra.fixingDate_ == valDate) {
                                    e.hasKnownRate_ = true;
                                    const double pS = engine.InitialDiscount(ccyIdx, fra.accrualStart_);
                                    const double pE = engine.InitialDiscount(ccyIdx, fra.accrualEnd_);
                                    e.knownRate_ = (scale * pS / pE - 1.0) / fra.accrual_;
                                } else {
                                    e.hasKnownRate_ = false;
                                    e.fixSimIdx_ = engine.DateIndex(fra.fixingDate_);
                                    e.fixStart_ = engine.PrepareBond(ccyIdx, fra.fixingDate_, fra.accrualStart_);
                                    e.fixEnd_ = engine.PrepareBond(ccyIdx, fra.fixingDate_, fra.accrualEnd_);
                                }
                                plan.fraFixed_.push_back(std::move(e));
                            } else {
                                const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
                                const auto payBond = engine.PrepareBond(ccyIdx, obsDate, effPay);
                                const double tFix = engine.Time(fra.fixingDate_);
                                const double tS = engine.Time(fra.accrualStart_);
                                const double tE = engine.Time(fra.accrualEnd_);
                                const double tP = engine.Time(effPay);
                                const auto bSE = engine.BondLoading(ccyIdx, tS, tE);
                                const auto bFE = engine.BondLoading(ccyIdx, tFix, tE);
                                const auto bFP = engine.BondLoading(ccyIdx, tFix, tP);
                                const auto vOF = engine.StateVariance(ccyIdx, tObs, tFix);
                                const double gamma = Bilinear(bSE, vOF, DiffVectors(bFE, bFP));

                                FraUnfixed_ e;
                                e.tradeIdx_ = tradeIdx;
                                e.notional_ = fra.notional_;
                                e.fixedRate_ = fra.fixedRate_;
                                e.accrual_ = fra.accrual_;
                                e.scaledConvexity_ = scale * std::exp(gamma);
                                e.fwdRatioBond_ = CombineBondRatioAndPayment(engine.PrepareBond(ccyIdx, obsDate, fra.accrualStart_),
                                                                             engine.PrepareBond(ccyIdx, obsDate, fra.accrualEnd_), payBond, 0.0);
                                e.payBond_ = payBond;
                                plan.fraUnfixed_.push_back(std::move(e));
                            }
                        }
                    }
                }
            }

            void AccumulateChunk(const MultiCcyPathChunk_& chunk, size_t numTrades, Vector_<>* mtmDomestic) const {
                const size_t nPaths = chunk.pathCount_;
                const size_t nObs = plans_.size();
                const auto& ccyChunk = chunk.currencyChunks_[ccyIdx_];
                for (size_t p = 0; p < nPaths; ++p) {
                    for (size_t o = 0; o < nObs; ++o) {
                        const auto& plan = plans_[o];
                        const double fx = ccyIdx_ == 0 ? 1.0 : chunk.FxSpot(ccyIdx_ - 1, p, plan.obsSimIdx_);
                        const double* st = ccyChunk.State(p, plan.obsSimIdx_);
                        double* dst = &(*mtmDomestic)[(p * nObs + o) * numTrades];

                        for (const auto& fix : plan.fixed_)
                            dst[fix.tradeIdx_] += fx * fix.amount_ * GsrPathEngine_::EvaluateBond(fix.payBond_, st);

                        for (const auto& flt : plan.floatFixed_) {
                            double rate = flt.knownRate_;
                            if (!flt.hasKnownRate_) {
                                const double* fst = ccyChunk.State(p, flt.fixSimIdx_);
                                const double pS = GsrPathEngine_::EvaluateBond(flt.fixStart_, fst);
                                const double pE = GsrPathEngine_::EvaluateBond(flt.fixEnd_, fst);
                                rate = (flt.scale_ * pS / pE - 1.0) / flt.rateAccrual_;
                            }
                            const double dfP = GsrPathEngine_::EvaluateBond(flt.payBond_, st);
                            dst[flt.tradeIdx_] += fx * flt.notional_ * flt.payAccrual_ * (rate + flt.spread_) * dfP;
                        }

                        for (const auto& flt : plan.floatUnfixed_) {
                            const double rPay = flt.scaledConvexity_ * GsrPathEngine_::EvaluateBond(flt.fwdRatioBond_, st);
                            const double dfP = GsrPathEngine_::EvaluateBond(flt.payBond_, st);
                            dst[flt.tradeIdx_] += fx * flt.notional_ * flt.payAccrual_ * ((rPay - dfP) / flt.rateAccrual_ + flt.spread_ * dfP);
                        }

                        for (const auto& fra : plan.fraFixed_) {
                            double rate = fra.knownRate_;
                            if (!fra.hasKnownRate_) {
                                const double* fst = ccyChunk.State(p, fra.fixSimIdx_);
                                const double pS = GsrPathEngine_::EvaluateBond(fra.fixStart_, fst);
                                const double pE = GsrPathEngine_::EvaluateBond(fra.fixEnd_, fst);
                                rate = (fra.scale_ * pS / pE - 1.0) / fra.accrual_;
                            }
                            const double dfP = GsrPathEngine_::EvaluateBond(fra.payBond_, st);
                            double amt = fra.accrual_ * (rate - fra.fixedRate_);
                            if (fra.inAdvance_)
                                amt /= (1.0 + fra.accrual_ * rate);
                            dst[fra.tradeIdx_] += fx * fra.notional_ * amt * dfP;
                        }

                        for (const auto& fra : plan.fraUnfixed_) {
                            const double rPay = fra.scaledConvexity_ * GsrPathEngine_::EvaluateBond(fra.fwdRatioBond_, st);
                            const double dfP = GsrPathEngine_::EvaluateBond(fra.payBond_, st);
                            dst[fra.tradeIdx_] += fx * fra.notional_ * (rPay - (1.0 + fra.accrual_ * fra.fixedRate_) * dfP);
                        }
                    }
                }
            }
        };

        // Revaluator for FX forwards and MTM-resetting domestic XCCY coupons.
        class CrossCcyRevaluator_ {
            struct FxFwdEntry_ {
                size_t tradeIdx_ = 0;
                size_t foreignIdx_ = 0;
                double forNotional_ = 0.0;
                double domNotional_ = 0.0;
                PreparedBond_ forBond_;
                PreparedBond_ domBond_;
            };

            struct ResetKnown_ {
                size_t tradeIdx_ = 0;
                size_t foreignIdx_ = 0;
                bool hasKnownResetFx_ = false;
                double knownResetFx_ = 1.0;
                size_t resetSimIdx_ = 0;
                double forNotionalScale_ = 0.0;
                bool isPrincipal_ = false;
                bool isFloating_ = false;
                bool rateAlreadyFixed_ = false;
                bool hasKnownRate_ = false;
                double knownRate_ = 0.0;
                size_t fixSimIdx_ = 0;
                double fixedOrSpread_ = 0.0;
                double rateAccrual_ = 1.0;
                double payAccrual_ = 1.0;
                double scale_ = 1.0;
                double scaledConvexity_ = 1.0;
                PreparedBond_ fixStart_;
                PreparedBond_ fixEnd_;
                PreparedBond_ fwdRatioBond_;
                PreparedBond_ payBond_;
            };

            struct ResetFuture_ {
                size_t tradeIdx_ = 0;
                size_t foreignIdx_ = 0;
                double forNotionalScale_ = 0.0;
                bool isPrincipal_ = false;
                bool isFloating_ = false;
                double fixedOrSpread_ = 0.0;
                double rateAccrual_ = 1.0;
                double payAccrual_ = 1.0;
                double growthScale_ = 1.0;
                // Foreign bond P_m^eff(obs, tReset).
                PreparedBond_ forResetBond_;
                // Domestic ratio bond P_0(obs, tPay) / P_0(obs, tReset) * exp(Gamma_reset(obs, tReset, tPay)).
                PreparedBond_ domPayOverResetBond_;
                // For floating: P_0(obs, tPay) * P_0(obs, tStart) / (P_0(obs, tReset) * P_0(obs, tEnd)) * exp(totalGamma).
                PreparedBond_ domFloatGrowthBond_;
            };

            struct ObsPlan_ {
                size_t obsSimIdx_ = 0;
                Vector_<FxFwdEntry_> fxForwards_;
                Vector_<ResetKnown_> resetKnown_;
                Vector_<ResetFuture_> resetFuture_;
            };

            Vector_<ObsPlan_> plans_;

        public:
            CrossCcyRevaluator_(const MultiCcyPathEngine_& engine,
                                const Vector_<MultiCcyXvaTrade_>& trades,
                                const Vector_<Date_>& obsDates,
                                PaymentBoundary_ boundary)
                : plans_(obsDates.size()) {
                const Date_ valDate = engine.EvaluationDate();
                const auto alive = [&](const Date_& pay, const Date_& obs) {
                    return boundary == PaymentBoundary_::Value_::PrePayment ? (pay >= obs) : (pay > obs);
                };

                for (size_t o = 0; o < obsDates.size(); ++o) {
                    const Date_ obsDate = obsDates[o];
                    const double tObs = engine.Time(obsDate);
                    auto& plan = plans_[o];
                    plan.obsSimIdx_ = engine.DateIndex(obsDate);

                    for (size_t t = 0; t < trades.size(); ++t) {
                        const auto& tr = trades[t];
                        for (const auto& fwd : tr.fxForwards_) {
                            if (!alive(fwd.maturityDate_, obsDate))
                                continue;
                            const size_t cIdx = engine.CurrencyIndex(fwd.foreignCurrency_);
                            REQUIRE(cIdx > 0, "InvalidFxForward: foreignCurrency must be a configured foreign currency");
                            plan.fxForwards_.push_back({t, cIdx - 1, fwd.foreignNotional_, fwd.domesticNotional_,
                                                        engine.PrepareBond(cIdx, obsDate, fwd.maturityDate_),
                                                        engine.PrepareBond(0, obsDate, fwd.maturityDate_)});
                        }

                        if (tr.resettingDomesticCoupons_.empty())
                            continue;
                        const size_t cIdx = engine.CurrencyIndex(tr.resettingForeignCurrency_);
                        REQUIRE(cIdx > 0, "InvalidXccyResettingTrade: resettingForeignCurrency must be a configured foreign currency");
                        const size_t forIdx = cIdx - 1;

                        for (const auto& rc : tr.resettingDomesticCoupons_) {
                            if (!alive(rc.paymentDate_, obsDate))
                                continue;
                            if (rc.fxResetDate_ <= obsDate) {
                                ResetKnown_ e;
                                e.tradeIdx_ = t;
                                e.foreignIdx_ = forIdx;
                                e.forNotionalScale_ = rc.foreignNotionalScale_;
                                e.isPrincipal_ = rc.isPrincipalExchange_;
                                e.isFloating_ = rc.isFloating_;
                                e.fixedOrSpread_ = rc.fixedRateOrSpread_;
                                e.rateAccrual_ = rc.rateAccrual_;
                                e.payAccrual_ = rc.payAccrual_;
                                e.payBond_ = engine.PrepareBond(0, obsDate, rc.paymentDate_);

                                if (rc.historicalResetFx_.has_value()) {
                                    e.hasKnownResetFx_ = true;
                                    e.knownResetFx_ = *rc.historicalResetFx_;
                                } else if (rc.fxResetDate_ == valDate) {
                                    e.hasKnownResetFx_ = true;
                                    e.knownResetFx_ = engine.FxSpot(forIdx);
                                } else {
                                    e.hasKnownResetFx_ = false;
                                    e.resetSimIdx_ = engine.DateIndex(rc.fxResetDate_);
                                }

                                if (!rc.isPrincipalExchange_ && rc.isFloating_) {
                                    e.scale_ = engine.ProjectionScale(0, rc.accrualStart_, rc.accrualEnd_, rc.projectionTenor_);
                                    if (rc.fixingDate_ <= obsDate) {
                                        e.rateAlreadyFixed_ = true;
                                        if (rc.historicalRateFixing_.has_value()) {
                                            e.hasKnownRate_ = true;
                                            e.knownRate_ = *rc.historicalRateFixing_;
                                        } else if (rc.fixingDate_ == valDate) {
                                            e.hasKnownRate_ = true;
                                            const double pS = engine.InitialDiscount(0, rc.accrualStart_);
                                            const double pE = engine.InitialDiscount(0, rc.accrualEnd_);
                                            e.knownRate_ = (e.scale_ * pS / pE - 1.0) / rc.rateAccrual_;
                                        } else {
                                            e.hasKnownRate_ = false;
                                            e.fixSimIdx_ = engine.DateIndex(rc.fixingDate_);
                                            e.fixStart_ = engine.PrepareBond(0, rc.fixingDate_, rc.accrualStart_);
                                            e.fixEnd_ = engine.PrepareBond(0, rc.fixingDate_, rc.accrualEnd_);
                                        }
                                    } else {
                                        e.rateAlreadyFixed_ = false;
                                        const double tFix = engine.Time(rc.fixingDate_);
                                        const double tS = engine.Time(rc.accrualStart_);
                                        const double tE = engine.Time(rc.accrualEnd_);
                                        const double tP = engine.Time(rc.paymentDate_);
                                        const auto bSE = engine.BondLoading(0, tS, tE);
                                        const auto bFE = engine.BondLoading(0, tFix, tE);
                                        const auto bFP = engine.BondLoading(0, tFix, tP);
                                        const auto vOF = engine.StateVariance(0, tObs, tFix);
                                        e.scaledConvexity_ = e.scale_ * std::exp(Bilinear(bSE, vOF, DiffVectors(bFE, bFP)));
                                        e.fwdRatioBond_ = CombineBondRatioAndPayment(engine.PrepareBond(0, obsDate, rc.accrualStart_),
                                                                                     engine.PrepareBond(0, obsDate, rc.accrualEnd_), e.payBond_, 0.0);
                                    }
                                }
                                plan.resetKnown_.push_back(std::move(e));
                            } else {
                                // Future FX reset: tObs < tReset.
                                const double tReset = engine.Time(rc.fxResetDate_);
                                const double tPay = engine.Time(rc.paymentDate_);

                                ResetFuture_ e;
                                e.tradeIdx_ = t;
                                e.foreignIdx_ = forIdx;
                                e.forNotionalScale_ = rc.foreignNotionalScale_;
                                e.isPrincipal_ = rc.isPrincipalExchange_;
                                e.isFloating_ = rc.isFloating_;
                                e.fixedOrSpread_ = rc.fixedRateOrSpread_;
                                e.rateAccrual_ = rc.rateAccrual_;
                                e.payAccrual_ = rc.payAccrual_;
                                e.forResetBond_ = engine.PrepareBond(cIdx, obsDate, rc.fxResetDate_);

                                const auto domPay = engine.PrepareBond(0, obsDate, rc.paymentDate_);
                                const auto domReset = engine.PrepareBond(0, obsDate, rc.fxResetDate_);
                                const auto bResetPay = engine.BondLoading(0, tReset, tPay);
                                const double gammaPay = engine.ResetQuantoConvexity(forIdx, tObs, tReset, bResetPay);
                                // P_0(obs, tPay) / P_0(obs, tReset) * exp(gammaPay)
                                e.domPayOverResetBond_ = CombineBondRatioAndPayment(domPay, domReset, {Vector_<>(domPay.loading_.size(), 0.0), 0.0}, gammaPay);

                                if (!rc.isPrincipalExchange_ && rc.isFloating_) {
                                    REQUIRE(rc.fxResetDate_ <= rc.fixingDate_,
                                            "InvalidXccyResettingCoupon: require fxResetDate <= fixingDate for floating resetting coupon");
                                    const double tFix = engine.Time(rc.fixingDate_);
                                    const double tS = engine.Time(rc.accrualStart_);
                                    const double tE = engine.Time(rc.accrualEnd_);
                                    e.growthScale_ = engine.ProjectionScale(0, rc.accrualStart_, rc.accrualEnd_, rc.projectionTenor_);

                                    const auto bSE = engine.BondLoading(0, tS, tE);
                                    const auto bPE = engine.BondLoading(0, tPay, tE);
                                    const auto vOF = engine.StateVariance(0, tObs, tFix);
                                    const double gammaDelay = Bilinear(bSE, vOF, bPE);
                                    const auto qDom = DiffVectors(bResetPay, bSE);
                                    const double gammaQuanto = engine.ResetQuantoConvexity(forIdx, tObs, tReset, qDom);

                                    const auto domStart = engine.PrepareBond(0, obsDate, rc.accrualStart_);
                                    const auto domEnd = engine.PrepareBond(0, obsDate, rc.accrualEnd_);
                                    // P_0(obs, tPay) * P_0(obs, tStart) / (P_0(obs, tReset) * P_0(obs, tEnd)) * exp(gammaQuanto + gammaDelay).
                                    PreparedBond_ gBond = e.domPayOverResetBond_;
                                    gBond.intercept_ = domPay.intercept_ + domStart.intercept_ - domReset.intercept_ - domEnd.intercept_ + gammaQuanto + gammaDelay;
                                    for (size_t f = 0; f < gBond.loading_.size(); ++f)
                                        gBond.loading_[f] = domPay.loading_[f] + domStart.loading_[f] - domReset.loading_[f] - domEnd.loading_[f];
                                    e.domFloatGrowthBond_ = std::move(gBond);
                                }
                                plan.resetFuture_.push_back(std::move(e));
                            }
                        }
                    }
                }
            }

            void AccumulateChunk(const MultiCcyPathChunk_& chunk, size_t numTrades, Vector_<>* mtmDomestic) const {
                const size_t nPaths = chunk.pathCount_;
                const size_t nObs = plans_.size();
                const auto& domChunk = chunk.currencyChunks_[0];

                for (size_t p = 0; p < nPaths; ++p) {
                    for (size_t o = 0; o < nObs; ++o) {
                        const auto& plan = plans_[o];
                        const double* domSt = domChunk.State(p, plan.obsSimIdx_);
                        double* dst = &(*mtmDomestic)[(p * nObs + o) * numTrades];

                        for (const auto& fwd : plan.fxForwards_) {
                            const double fx = chunk.FxSpot(fwd.foreignIdx_, p, plan.obsSimIdx_);
                            const double* forSt = chunk.currencyChunks_[fwd.foreignIdx_ + 1].State(p, plan.obsSimIdx_);
                            const double pFor = GsrPathEngine_::EvaluateBond(fwd.forBond_, forSt);
                            const double pDom = GsrPathEngine_::EvaluateBond(fwd.domBond_, domSt);
                            dst[fwd.tradeIdx_] += fwd.forNotional_ * fx * pFor + fwd.domNotional_ * pDom;
                        }

                        for (const auto& rk : plan.resetKnown_) {
                            const double fxR = rk.hasKnownResetFx_ ? rk.knownResetFx_ : chunk.FxSpot(rk.foreignIdx_, p, rk.resetSimIdx_);
                            const double domNotional = rk.forNotionalScale_ * fxR;
                            if (rk.isPrincipal_) {
                                dst[rk.tradeIdx_] += domNotional * GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                            } else if (!rk.isFloating_) {
                                dst[rk.tradeIdx_] += domNotional * rk.payAccrual_ * rk.fixedOrSpread_ * GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                            } else if (rk.rateAlreadyFixed_) {
                                double rate = rk.knownRate_;
                                if (!rk.hasKnownRate_) {
                                    const double* fst = domChunk.State(p, rk.fixSimIdx_);
                                    const double pS = GsrPathEngine_::EvaluateBond(rk.fixStart_, fst);
                                    const double pE = GsrPathEngine_::EvaluateBond(rk.fixEnd_, fst);
                                    rate = (rk.scale_ * pS / pE - 1.0) / rk.rateAccrual_;
                                }
                                dst[rk.tradeIdx_] += domNotional * rk.payAccrual_ * (rate + rk.fixedOrSpread_) * GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                            } else {
                                const double rPay = rk.scaledConvexity_ * GsrPathEngine_::EvaluateBond(rk.fwdRatioBond_, domSt);
                                const double dfP = GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                                dst[rk.tradeIdx_] += domNotional * rk.payAccrual_ * ((rPay - dfP) / rk.rateAccrual_ + rk.fixedOrSpread_ * dfP);
                            }
                        }

                        for (const auto& rf : plan.resetFuture_) {
                            const double fx = chunk.FxSpot(rf.foreignIdx_, p, plan.obsSimIdx_);
                            const double* forSt = chunk.currencyChunks_[rf.foreignIdx_ + 1].State(p, plan.obsSimIdx_);
                            const double base = rf.forNotionalScale_ * fx * GsrPathEngine_::EvaluateBond(rf.forResetBond_, forSt);
                            const double payOverReset = GsrPathEngine_::EvaluateBond(rf.domPayOverResetBond_, domSt);
                            if (rf.isPrincipal_) {
                                dst[rf.tradeIdx_] += base * payOverReset;
                            } else if (!rf.isFloating_) {
                                dst[rf.tradeIdx_] += base * rf.payAccrual_ * rf.fixedOrSpread_ * payOverReset;
                            } else {
                                const double growthTerm = rf.growthScale_ * GsrPathEngine_::EvaluateBond(rf.domFloatGrowthBond_, domSt);
                                dst[rf.tradeIdx_] += base * rf.payAccrual_ * ((growthTerm - payOverReset) / rf.rateAccrual_ + rf.fixedOrSpread_ * payOverReset);
                            }
                        }
                    }
                }
            }
        };

        std::optional<Date_> InferMultiCcyTradeFinalMaturity(const MultiCcyXvaTrade_& trade) {
            std::optional<Date_> latest;
            const auto update = [&](const Date_& d) {
                if (!latest.has_value() || d > *latest)
                    latest = d;
            };
            for (const auto& [ccy, leg] : trade.currencyLegs_) {
                for (const auto& c : leg.fixedCoupons_)
                    update(c.paymentDate_);
                for (const auto& c : leg.floatCoupons_)
                    update(c.paymentDate_);
                for (const auto& c : leg.fras_)
                    update(c.paymentDate_);
                for (const auto& c : leg.oisCoupons_)
                    update(c.paymentDate_);
            }
            for (const auto& fwd : trade.fxForwards_)
                update(fwd.maturityDate_);
            for (const auto& rc : trade.resettingDomesticCoupons_)
                update(rc.paymentDate_);
            return latest;
        }
    } // namespace

    void MultiCcyGsrFxModel_::Validate() const {
        REQUIRE(bool(domesticModel_), "InvalidMultiCcyModel: null domesticModel");
        const auto domKernel = MakeKernelFromModel(domesticModel_, {});
        const Date_ valDate = *domKernel.EvaluationDate();
        std::set<String_> seenCcy;
        seenCcy.insert(domKernel.Currency());
        size_t totalFactors = domKernel.NumFactors();

        for (const auto& fc : foreignCurrencies_) {
            REQUIRE(!fc.currency_.empty() && bool(fc.ratesModel_), "InvalidMultiCcyModel: empty foreign currency or null ratesModel");
            REQUIRE(seenCcy.insert(fc.currency_).second, "InvalidMultiCcyModel: duplicate currency '" + fc.currency_ + "'");
            REQUIRE(std::isfinite(fc.fxSpot_) && fc.fxSpot_ > 0.0, "InvalidMultiCcyModel: fxSpot must be finite and positive");
            REQUIRE(!fc.fxVolKnotDates_.empty() && fc.fxVolKnotDates_.size() == fc.fxVolValues_.size(),
                    "InvalidMultiCcyModel: fxVolKnotDates and fxVolValues must be non-empty and match in size");
            for (size_t i = 0; i < fc.fxVolKnotDates_.size(); ++i) {
                REQUIRE(fc.fxVolKnotDates_[i].IsValid() && (i == 0 || fc.fxVolKnotDates_[i] > fc.fxVolKnotDates_[i - 1]),
                        "InvalidMultiCcyModel: fxVolKnotDates must be strictly increasing");
                REQUIRE(std::isfinite(fc.fxVolValues_[i]) && fc.fxVolValues_[i] >= 0.0, "InvalidMultiCcyModel: fxVol must be finite and non-negative");
            }
            const auto forKernel = MakeKernelFromModel(fc.ratesModel_, fc.xccyBasisLogDf_);
            REQUIRE(*forKernel.EvaluationDate() == valDate, "InvalidMultiCcyModel: foreign model valuation date differs from domestic");
            REQUIRE(forKernel.Currency() == fc.currency_, "InvalidMultiCcyModel: foreign currency name differs from ratesModel currency");
            totalFactors += forKernel.NumFactors() + 1;
        }

        const int dim = static_cast<int>(totalFactors);
        REQUIRE(jointCorrelation_.Rows() == dim && jointCorrelation_.Cols() == dim,
                "InvalidMultiCcyModel: jointCorrelation dimension mismatch with total factors");
        for (int i = 0; i < dim; ++i) {
            REQUIRE(std::abs(jointCorrelation_(i, i) - 1.0) <= 1e-12, "InvalidMultiCcyModel: correlation diagonal must equal 1");
            for (int j = i + 1; j < dim; ++j)
                REQUIRE(std::abs(jointCorrelation_(i, j) - jointCorrelation_(j, i)) <= 1e-12, "InvalidMultiCcyModel: correlation matrix must be symmetric");
        }
        static_cast<void>(AAD::CovarianceFactor(jointCorrelation_));
    }

    MultiCcyGsrFxModel_ MultiCcyGsrFxModel_::FromXccyGaussianModel(const XccyGaussianModelData_& xccyModel, const Date_& maxDate, int maxStepDays) {
        REQUIRE(bool(xccyModel.market_) && bool(xccyModel.dynamics_), "InvalidXccyGaussianModel: null market or dynamics");
        REQUIRE(maxStepDays >= 1, "InvalidXccyGaussianModel: maxStepDays must be positive");
        const auto& mkt = *xccyModel.market_;
        const auto& dyn = *xccyModel.dynamics_;
        const Date_ valDate = mkt.valuationTime_.Date();
        REQUIRE(maxDate > valDate, "InvalidXccyGaussianModel: maxDate must exceed valuationDate");

        // Build refined piecewise-constant knot grid aligning with every dynamics bucket end and capping step length.
        Vector_<Date_> knotGrid{valDate, maxDate};
        for (const auto& d : dyn.bucketEndDates_)
            if (d > valDate && d < maxDate)
                knotGrid.push_back(d);
        std::sort(knotGrid.begin(), knotGrid.end());
        knotGrid.erase(std::unique(knotGrid.begin(), knotGrid.end()), knotGrid.end());

        Vector_<Date_> refined{valDate};
        for (size_t i = 1; i < knotGrid.size(); ++i) {
            const Date_ a = knotGrid[i - 1];
            const Date_ b = knotGrid[i];
            const int span = b - a;
            const int nSub = std::max(1, (span + maxStepDays - 1) / maxStepDays);
            for (int s = 1; s <= nSub; ++s) {
                const Date_ d = s == nSub ? b : a.AddDays((span * s) / nSub);
                if (d > refined.back())
                    refined.push_back(d);
            }
        }

        const size_t nPieces = refined.size() - 1;
        Vector_<Date_> knotDates(nPieces);
        Vector_<> domG(nPieces), domH(nPieces), forG(nPieces), forH(nPieces), fxVol(nPieces);

        for (size_t k = 0; k < nPieces; ++k) {
            const Date_ a = refined[k];
            const Date_ b = refined[k + 1];
            knotDates[k] = a;
            const double t0 = (a - valDate) / DAYS_PER_YEAR;
            const double dt = (b - a) / DAYS_PER_YEAR;
            const double sigD = LookupBucketSigma(dyn.bucketEndDates_, dyn.domesticSigma_, a);
            const double sigF = LookupBucketSigma(dyn.bucketEndDates_, dyn.foreignSigma_, a);
            const double sigX = LookupBucketSigma(dyn.bucketEndDates_, dyn.fxSigma_, a);

            domH[k] = std::exp(-dyn.domesticA_ * t0) * ExpM1Ratio(-dyn.domesticA_ * dt);
            domG[k] = sigD * std::exp(dyn.domesticA_ * t0) * std::sqrt(ExpM1Ratio(2.0 * dyn.domesticA_ * dt));
            forH[k] = std::exp(-dyn.foreignA_ * t0) * ExpM1Ratio(-dyn.foreignA_ * dt);
            forG[k] = sigF * std::exp(dyn.foreignA_ * t0) * std::sqrt(ExpM1Ratio(2.0 * dyn.foreignA_ * dt));
            fxVol[k] = sigX;
        }

        const auto buildCurve = [&](const String_& name, const String_& ccy, const XccyGaussianCurveData_& disc,
                                    const XccyGaussianCurveData_* basisOpt) {
            Vector_<Date_> nodes = disc.nodeDates_;
            if (basisOpt != nullptr)
                for (const auto& d : basisOpt->nodeDates_)
                    nodes.push_back(d);
            Vector_<String_> projTenors;
            Vector_<const XccyGaussianCurveData_*> projCurves;
            for (const auto& p : mkt.projections_) {
                if (p && p->currency_ == ccy) {
                    projTenors.push_back(p->route_);
                    projCurves.push_back(p.get());
                    for (const auto& d : p->nodeDates_)
                        nodes.push_back(d);
                }
            }
            std::sort(nodes.begin(), nodes.end());
            nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());

            Vector_<> logDf(nodes.size());
            Vector_<> basisDf(basisOpt != nullptr ? nodes.size() : 0);
            Matrix_<> projLogDf(static_cast<int>(projCurves.size()), projCurves.empty() ? 0 : static_cast<int>(nodes.size()));
            for (size_t i = 0; i < nodes.size(); ++i) {
                logDf[i] = disc.LogDF(nodes[i]);
                if (basisOpt != nullptr)
                    basisDf[i] = basisOpt->LogDF(nodes[i]);
                for (size_t r = 0; r < projCurves.size(); ++r)
                    projLogDf(static_cast<int>(r), static_cast<int>(i)) = projCurves[r]->LogDF(nodes[i]);
            }
            Handle_<GSRCurveData_> curve(new GSRCurveData_(name, valDate, ccy, nodes, logDf, projTenors, projLogDf));
            return std::make_pair(curve, basisDf);
        };

        const String_ domCcy = mkt.pair_.domestic_.String();
        const String_ forCcy = mkt.pair_.foreign_.String();
        const auto [domCurve, domBasisUnused] = buildCurve("xccy_dom_curve", domCcy, *mkt.domestic_, nullptr);
        const auto [forCurve, forBasis] = buildCurve("xccy_for_curve", forCcy, *mkt.foreign_, mkt.basis_.get());

        Handle_<GSRVolData_> domVol(new GSRVolData_("xccy_dom_vol", knotDates, domG, knotDates, domH));
        Handle_<GSRVolData_> forVol(new GSRVolData_("xccy_for_vol", knotDates, forG, knotDates, forH));

        MultiCcyGsrFxModel_ out;
        out.name_ = xccyModel.name_;
        out.domesticModel_ = Handle_<ModelData_>(new GSRModelData_("xccy_dom_gsr", domCurve, domVol));

        ForeignCcySpec_ fc;
        fc.currency_ = forCcy;
        fc.ratesModel_ = Handle_<ModelData_>(new GSRModelData_("xccy_for_gsr", forCurve, forVol));
        fc.fxSpot_ = mkt.fxSpot_;
        fc.fxVolKnotDates_ = knotDates;
        fc.fxVolValues_ = fxVol;
        fc.xccyBasisLogDf_ = forBasis;
        out.foreignCurrencies_.push_back(std::move(fc));
        out.jointCorrelation_ = dyn.correlation_;
        out.Validate();
        return out;
    }

    Vector_<> MultiCcyPathEngine_::DiscountedStateMean(size_t ccyIdx, double time) const {
        const auto& kernel = kernels_[ccyIdx];
        const size_t n = kernel.NumFactors();
        Vector_<> result(n, 0.0);
        if (time <= 0.0)
            return result;
        const auto knots = kernel.RateKnots(time);
        const auto& corr = kernel.FactorCorrelations();
        Vector_<> loading(n, 0.0);
        for (size_t piece = knots.size(); piece-- > 1;) {
            const double width = knots[piece] - knots[piece - 1];
            const auto g = kernel.FactorVolatilities(knots[piece - 1]);
            const auto h = kernel.ShortRateLoadings(knots[piece - 1]);
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j < n; ++j)
                    result[i] -= g[i] * g[j] * corr(static_cast<int>(i), static_cast<int>(j)) * (width * loading[j] + 0.5 * width * width * h[j]);
            for (size_t i = 0; i < n; ++i)
                loading[i] += width * h[i];
        }
        return result;
    }

    MultiCcyPathEngine_::MultiCcyPathEngine_(const MultiCcyGsrFxModel_& model,
                                             const Vector_<Date_>& requiredDates,
                                             const XvaSimulationSettings_& settings,
                                             PaymentBoundary_ boundary)
        : jointCorr_(model.jointCorrelation_), settings_(settings) {
        model.Validate();
        REQUIRE(settings_.nPaths_ > 0 && settings_.chunkSize_ > 0, "InvalidXvaSimulationSettings: nPaths and chunkSize must be positive");
        REQUIRE(!requiredDates.empty(), "InvalidMultiCcyPathEngine: requiredDates must be non-empty");

        // Build per-currency kernels and canonical factor index map.
        kernels_.push_back(MakeKernelFromModel(model.domesticModel_, {}));
        evaluationDate_ = *kernels_[0].EvaluationDate();

        CurrencyMeta_ domMeta;
        domMeta.currency_ = kernels_[0].Currency();
        domMeta.numFactors_ = kernels_[0].NumFactors();
        domMeta.globalRateOffset_ = 0;
        currencyIndex_[domMeta.currency_] = 0;
        currencies_.push_back(domMeta);
        size_t offset = domMeta.numFactors_;

        for (size_t m = 0; m < model.foreignCurrencies_.size(); ++m) {
            const auto& fc = model.foreignCurrencies_[m];
            kernels_.push_back(MakeKernelFromModel(fc.ratesModel_, fc.xccyBasisLogDf_));
            CurrencyMeta_ meta;
            meta.currency_ = fc.currency_;
            meta.numFactors_ = kernels_.back().NumFactors();
            meta.globalRateOffset_ = offset;
            meta.globalFxIdx_ = offset + meta.numFactors_;
            meta.fxSpot_ = fc.fxSpot_;
            meta.fxVolKnotDates_ = fc.fxVolKnotDates_;
            meta.fxVolValues_ = fc.fxVolValues_;
            currencyIndex_[meta.currency_] = m + 1;
            currencies_.push_back(std::move(meta));
            offset += kernels_.back().NumFactors() + 1;
        }
        totalEndFactors_ = offset;

        // Verify intra-currency rate correlation blocks match jointCorrelation_.
        for (size_t c = 0; c < currencies_.size(); ++c) {
            const auto& localCorr = kernels_[c].FactorCorrelations();
            const size_t n = currencies_[c].numFactors_;
            const size_t base = currencies_[c].globalRateOffset_;
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j < n; ++j)
                    REQUIRE(std::abs(localCorr(static_cast<int>(i), static_cast<int>(j)) -
                                     jointCorr_(static_cast<int>(base + i), static_cast<int>(base + j))) <= 1e-10,
                            "InvalidMultiCcyModel: intra-currency correlation block in jointCorrelation differs from GSR model");
        }

        endCorrLower_ = AAD::CovarianceFactor(jointCorr_);

        // Merge valuation date, required dates, all currencies' GSR g/H knots, and all FX vol knots.
        Date_ maxDate = evaluationDate_;
        for (const auto& d : requiredDates) {
            REQUIRE(d.IsValid() && d >= evaluationDate_, "InvalidMultiCcyPathEngine: required date precedes evaluation date");
            if (d > maxDate)
                maxDate = d;
        }
        simDates_.push_back(evaluationDate_);
        for (const auto& d : requiredDates)
            simDates_.push_back(d);

        const double maxTime = (maxDate - evaluationDate_) / DAYS_PER_YEAR;
        for (size_t c = 0; c < kernels_.size(); ++c) {
            for (const double knot : kernels_[c].RateKnots(maxTime)) {
                const int days = static_cast<int>(std::llround(knot * DAYS_PER_YEAR));
                const Date_ kd = evaluationDate_.AddDays(days);
                if (kd > evaluationDate_ && kd < maxDate)
                    simDates_.push_back(kd);
            }
            if (c > 0) {
                for (const auto& kd : currencies_[c].fxVolKnotDates_)
                    if (kd > evaluationDate_ && kd < maxDate)
                        simDates_.push_back(kd);
            }
        }
        std::sort(simDates_.begin(), simDates_.end());
        simDates_.erase(std::unique(simDates_.begin(), simDates_.end()), simDates_.end());

        simTimes_.Resize(simDates_.size());
        for (size_t i = 0; i < simDates_.size(); ++i)
            simTimes_[i] = (simDates_[i] - evaluationDate_) / DAYS_PER_YEAR;

        // Precompute exact continuous-time joint Gaussian step transitions.
        const size_t nCcy = currencies_.size();
        steps_.Resize(simDates_.size());
        for (size_t k = 1; k < simDates_.size(); ++k) {
            const double from = simTimes_[k - 1];
            const double to = simTimes_[k];
            const double dt = to - from;
            const double sqrtDt = std::sqrt(dt);

            Step_ step;
            step.dt_ = dt;
            step.sqrtDt_ = sqrtDt;
            step.loadings_.Resize(nCcy);
            step.stateVols_.Resize(nCcy);
            step.halfLoadVols_.Resize(nCcy);
            step.quantoDrifts_.Resize(nCcy);
            step.rateDrifts_.Resize(nCcy);
            step.fxVols_.Resize(nCcy - 1);

            for (size_t m = 0; m + 1 < nCcy; ++m)
                step.fxVols_[m] = LookupPiecewiseRight(currencies_[m + 1].fxVolKnotDates_, currencies_[m + 1].fxVolValues_, simDates_[k - 1]);

            for (size_t c = 0; c < nCcy; ++c) {
                const auto& kernel = kernels_[c];
                const size_t nf = currencies_[c].numFactors_;
                const auto loading = kernel.GaussianBondLoading(from, to);
                const auto g = kernel.FactorVolatilities(from);

                Vector_<> sVol(nf), halfLV(nf), qDrift(nf, 0.0);
                for (size_t i = 0; i < nf; ++i) {
                    sVol[i] = g[i] * sqrtDt;
                    halfLV[i] = 0.5 * loading[i] * sVol[i];
                }
                if (c > 0) {
                    const double fxSig = step.fxVols_[c - 1];
                    const int fxGlobal = static_cast<int>(currencies_[c].globalFxIdx_);
                    for (size_t i = 0; i < nf; ++i) {
                        const int rGlobal = static_cast<int>(currencies_[c].globalRateOffset_ + i);
                        qDrift[i] = -g[i] * jointCorr_(rGlobal, fxGlobal) * fxSig * dt;
                    }
                }

                // Exact own-measure bank-account drift (identical to GsrPathEngine_).
                const auto& localCorr = kernel.FactorCorrelations();
                const double halfVar = Quadratic(halfLV, localCorr);
                const auto meanFrom = DiscountedStateMean(c, from);
                const auto varFrom = kernel.GaussianVariance(from);
                const double drift = kernel.InitialLogDiscount(from) - kernel.InitialLogDiscount(to) - Dot(loading, meanFrom) +
                                     0.5 * Quadratic(loading, varFrom) + (2.0 / 3.0) * halfVar;

                step.loadings_[c] = loading;
                step.stateVols_[c] = std::move(sVol);
                step.halfLoadVols_[c] = std::move(halfLV);
                step.quantoDrifts_[c] = std::move(qDrift);
                step.rateDrifts_[c] = drift;
            }

            // Exact M x M cross-currency bank-account bridge residual covariance:
            //   Cov(b_c, b_{c'}) = (1/3) * (halfLoadVol_c)^T * R_{c, c'} * (halfLoadVol_{c'}).
            Matrix_<> bridgeCov(static_cast<int>(nCcy), static_cast<int>(nCcy), 0.0);
            for (size_t c1 = 0; c1 < nCcy; ++c1) {
                for (size_t c2 = c1; c2 < nCcy; ++c2) {
                    double cov = 0.0;
                    const size_t b1 = currencies_[c1].globalRateOffset_;
                    const size_t b2 = currencies_[c2].globalRateOffset_;
                    for (size_t i = 0; i < currencies_[c1].numFactors_; ++i)
                        for (size_t j = 0; j < currencies_[c2].numFactors_; ++j)
                            cov += step.halfLoadVols_[c1][i] * jointCorr_(static_cast<int>(b1 + i), static_cast<int>(b2 + j)) *
                                   step.halfLoadVols_[c2][j];
                    cov /= 3.0;
                    bridgeCov(static_cast<int>(c1), static_cast<int>(c2)) = cov;
                    bridgeCov(static_cast<int>(c2), static_cast<int>(c1)) = cov;
                }
            }
            step.bridgeLower_ = CholeskyWithZeroRows(bridgeCov);
            steps_[k] = std::move(step);
        }

        // Canonical ScenarioIdentity_.
        std::ostringstream digest;
        digest << "MultiCcyGsrFx:" << model.name_ << ":" << currencies_[0].currency_;
        for (size_t m = 1; m < nCcy; ++m)
            digest << "+" << currencies_[m].currency_ << "@" << currencies_[m].fxSpot_;
        std::ostringstream rsgTag;
        rsgTag << LowerAscii(settings_.rsg_) << ":seed=" << settings_.seed_;
        identity_ = {String_(digest.str()), currencies_[0].currency_, simDates_, String_(rsgTag.str()), settings_.pathOffset_, settings_.nPaths_,
                     boundary};
    }

    size_t MultiCcyPathEngine_::CurrencyIndex(const String_& ccy) const {
        const auto it = currencyIndex_.find(ccy);
        REQUIRE(it != currencyIndex_.end(), "UnknownMultiCcyCurrency: currency '" + ccy + "' is not configured in MultiCcyGsrFxModel_");
        return it->second;
    }

    size_t MultiCcyPathEngine_::SimDim() const {
        return simDates_.size() > 1 ? (simDates_.size() - 1) * (totalEndFactors_ + currencies_.size()) : 0;
    }

    double MultiCcyPathEngine_::Time(const Date_& date) const { return (date - evaluationDate_) / DAYS_PER_YEAR; }

    size_t MultiCcyPathEngine_::DateIndex(const Date_& date) const {
        const auto it = std::lower_bound(simDates_.begin(), simDates_.end(), date);
        REQUIRE(it != simDates_.end() && *it == date, "InvalidMultiCcyDate: date not present on simulation grid");
        return static_cast<size_t>(it - simDates_.begin());
    }

    double MultiCcyPathEngine_::InitialDiscount(size_t ccyIdx, const Date_& date) const {
        return std::exp(kernels_[ccyIdx].InitialLogDiscount(Time(date)));
    }

    double MultiCcyPathEngine_::ProjectionScale(size_t ccyIdx, const Date_& start, const Date_& end, const String_& tenor) const {
        if (tenor.empty() || String::Equivalent(tenor, "OIS"))
            return 1.0;
        const double ts = Time(start);
        const double te = Time(end);
        const double logProj = kernels_[ccyIdx].InitialLogProjection(ts, tenor) - kernels_[ccyIdx].InitialLogProjection(te, tenor);
        const double logDisc = kernels_[ccyIdx].InitialLogDiscount(ts) - kernels_[ccyIdx].InitialLogDiscount(te);
        return std::exp(logProj - logDisc);
    }

    Vector_<> MultiCcyPathEngine_::BondLoading(size_t ccyIdx, double from, double to) const {
        return kernels_[ccyIdx].GaussianBondLoading(from, to);
    }

    Matrix_<> MultiCcyPathEngine_::StateVariance(size_t ccyIdx, double from, double to) const {
        const auto vTo = kernels_[ccyIdx].GaussianVariance(to);
        if (from <= 0.0)
            return vTo;
        const auto vFrom = kernels_[ccyIdx].GaussianVariance(from);
        Matrix_<> diff(vTo.Rows(), vTo.Cols(), 0.0);
        for (int i = 0; i < vTo.Rows(); ++i)
            for (int j = 0; j < vTo.Cols(); ++j)
                diff(i, j) = vTo(i, j) - vFrom(i, j);
        return diff;
    }

    PreparedBond_ MultiCcyPathEngine_::PrepareBond(size_t ccyIdx, const Date_& obsDate, const Date_& maturity) const {
        const double tObs = Time(obsDate);
        const double tMat = Time(maturity);
        if (tMat == tObs)
            return {Vector_<>(currencies_[ccyIdx].numFactors_, 0.0), 0.0};
        auto loading = kernels_[ccyIdx].GaussianBondLoading(tObs, tMat);
        const auto mean = DiscountedStateMean(ccyIdx, tObs);
        const auto var = kernels_[ccyIdx].GaussianVariance(tObs);
        const double intercept = kernels_[ccyIdx].InitialLogDiscount(tMat) - kernels_[ccyIdx].InitialLogDiscount(tObs) + Dot(loading, mean) -
                                 0.5 * Quadratic(loading, var);
        return {std::move(loading), intercept};
    }

    double MultiCcyPathEngine_::ResetQuantoConvexity(size_t foreignIdx, double tObs, double tReset, const Vector_<>& domLoading) const {
        if (tReset <= tObs)
            return 0.0;
        bool allZero = true;
        for (double v : domLoading)
            if (std::abs(v) > 1e-18)
                allZero = false;
        if (allZero)
            return 0.0;

        const size_t fCcy = foreignIdx + 1;
        const size_t dDom = currencies_[0].numFactors_;
        const size_t dFor = currencies_[fCcy].numFactors_;
        const size_t offFor = currencies_[fCcy].globalRateOffset_;
        const int fxIdx = static_cast<int>(currencies_[fCcy].globalFxIdx_);

        // Collect all simulation grid knots inside [tObs, tReset] so g_d, H_d, g_f, H_f, sigma_FX are exact constants per piece.
        Vector_<> knots{tObs, tReset};
        for (double t : simTimes_)
            if (tObs < t && t < tReset)
                knots.push_back(t);
        std::sort(knots.begin(), knots.end());
        knots.erase(std::unique(knots.begin(), knots.end()), knots.end());

        double integral = 0.0;
        for (size_t k = 1; k < knots.size(); ++k) {
            const double a = knots[k - 1];
            const double b = knots[k];
            const double w = b - a;
            const auto gD = kernels_[0].FactorVolatilities(a);
            const auto hD = kernels_[0].ShortRateLoadings(a);
            const auto gF = kernels_[fCcy].FactorVolatilities(a);
            const auto hF = kernels_[fCcy].ShortRateLoadings(a);
            const Date_ aDate = evaluationDate_.AddDays(static_cast<int>(std::llround(a * DAYS_PER_YEAR)));
            const double sigX = LookupPiecewiseRight(currencies_[fCcy].fxVolKnotDates_, currencies_[fCcy].fxVolValues_, aDate);

            // Exact integrals int_a^b B_c(u, tReset) du = w * B_c(b, tReset) + 0.5 * w^2 * H_c.
            const auto bDb = kernels_[0].GaussianBondLoading(b, tReset);
            const auto bFb = kernels_[fCcy].GaussianBondLoading(b, tReset);
            Vector_<> intBD(dDom), intBF(dFor);
            for (size_t i = 0; i < dDom; ++i)
                intBD[i] = w * bDb[i] + 0.5 * w * w * hD[i];
            for (size_t j = 0; j < dFor; ++j)
                intBF[j] = w * bFb[j] + 0.5 * w * w * hF[j];

            for (size_t i = 0; i < dDom; ++i) {
                const double qi = domLoading[i] * gD[i];
                double term = 0.0;
                for (size_t j = 0; j < dDom; ++j)
                    term += jointCorr_(static_cast<int>(i), static_cast<int>(j)) * gD[j] * intBD[j];
                for (size_t j = 0; j < dFor; ++j)
                    term -= jointCorr_(static_cast<int>(i), static_cast<int>(offFor + j)) * gF[j] * intBF[j];
                term += jointCorr_(static_cast<int>(i), fxIdx) * sigX * w;
                integral -= qi * term;
            }
        }
        return integral;
    }

    void MultiCcyPathEngine_::GenerateChunk(size_t localPathOffset, size_t chunkPaths, MultiCcyPathChunk_* chunk) const {
        REQUIRE(chunk != nullptr, "InvalidMultiCcyPathChunk: null chunk output");
        const size_t nCcy = currencies_.size();
        const size_t nDates = simDates_.size();

        chunk->pathOffset_ = settings_.pathOffset_ + localPathOffset;
        chunk->pathCount_ = chunkPaths;
        chunk->numDates_ = nDates;
        chunk->currencyChunks_.Resize(nCcy);
        for (size_t c = 0; c < nCcy; ++c)
            chunk->currencyChunks_[c].Resize(chunk->pathOffset_, chunkPaths, currencies_[c].numFactors_, nDates);
        chunk->fxSpots_.Resize(nCcy - 1);
        for (size_t m = 0; m + 1 < nCcy; ++m)
            chunk->fxSpots_[m].Resize(chunkPaths * nDates);

        const size_t dim = SimDim();
        auto gen = dim > 0 ? CreateMultiCcyGenerator(settings_, dim, chunk->pathOffset_) : nullptr;
        Vector_<> normals(dim);
        Vector_<> endCorrelated(totalEndFactors_);
        Vector_<> bridgeCorrelated(nCcy);
        Vector_<> dLogN(nCcy);

        for (size_t p = 0; p < chunkPaths; ++p) {
            if (gen)
                gen->FillNormal(&normals);

            for (size_t c = 0; c < nCcy; ++c) {
                double* st0 = chunk->currencyChunks_[c].MutableState(p, 0);
                for (size_t f = 0; f < currencies_[c].numFactors_; ++f)
                    st0[f] = 0.0;
                chunk->currencyChunks_[c].logNumeraires_[p * nDates] = 0.0;
            }
            for (size_t m = 0; m + 1 < nCcy; ++m)
                chunk->fxSpots_[m][p * nDates] = currencies_[m + 1].fxSpot_;

            size_t slot = 0;
            for (size_t k = 1; k < nDates; ++k) {
                const auto& step = steps_[k];
                const double* zEnd = &normals[slot];
                const double* zBr = &normals[slot + totalEndFactors_];
                slot += totalEndFactors_ + nCcy;

                for (size_t i = 0; i < totalEndFactors_; ++i) {
                    double s = 0.0;
                    for (size_t j = 0; j <= i; ++j)
                        s += endCorrLower_(static_cast<int>(i), static_cast<int>(j)) * zEnd[j];
                    endCorrelated[i] = s;
                }
                for (size_t c = 0; c < nCcy; ++c) {
                    double s = 0.0;
                    for (size_t j = 0; j <= c; ++j)
                        s += step.bridgeLower_(static_cast<int>(c), static_cast<int>(j)) * zBr[j];
                    bridgeCorrelated[c] = s;
                }

                for (size_t c = 0; c < nCcy; ++c) {
                    const double* prevSt = chunk->currencyChunks_[c].State(p, k - 1);
                    double* nextSt = chunk->currencyChunks_[c].MutableState(p, k);
                    const size_t nf = currencies_[c].numFactors_;
                    const size_t base = currencies_[c].globalRateOffset_;
                    double incLogN = step.rateDrifts_[c] + bridgeCorrelated[c];
                    for (size_t i = 0; i < nf; ++i) {
                        const double dx = step.quantoDrifts_[c][i] + step.stateVols_[c][i] * endCorrelated[base + i];
                        incLogN += step.loadings_[c][i] * (prevSt[i] + 0.5 * dx);
                        nextSt[i] = prevSt[i] + dx;
                    }
                    dLogN[c] = incLogN;
                    chunk->currencyChunks_[c].logNumeraires_[p * nDates + k] = chunk->currencyChunks_[c].logNumeraires_[p * nDates + k - 1] + incLogN;
                }

                for (size_t m = 0; m + 1 < nCcy; ++m) {
                    const double sigX = step.fxVols_[m];
                    const double wFx = endCorrelated[currencies_[m + 1].globalFxIdx_];
                    const double dLogFx = dLogN[0] - dLogN[m + 1] - 0.5 * sigX * sigX * step.dt_ + sigX * step.sqrtDt_ * wFx;
                    chunk->fxSpots_[m][p * nDates + k] = chunk->fxSpots_[m][p * nDates + k - 1] * std::exp(dLogFx);
                }
            }
        }
    }

    Vector_<Date_> CollectRequiredMultiCcyDates(const Vector_<MultiCcyXvaTrade_>& trades,
                                                const Vector_<Date_>& observationDates,
                                                const Date_& valuationDate) {
        Vector_<Date_> dates{valuationDate};
        for (const auto& d : observationDates)
            dates.push_back(d);
        for (const auto& tr : trades) {
            for (const auto& [ccy, leg] : tr.currencyLegs_) {
                for (const auto& flt : leg.floatCoupons_)
                    if (flt.fixingDate_ > valuationDate)
                        dates.push_back(flt.fixingDate_);
                for (const auto& fra : leg.fras_)
                    if (fra.fixingDate_ > valuationDate)
                        dates.push_back(fra.fixingDate_);
            }
            for (const auto& rc : tr.resettingDomesticCoupons_) {
                if (rc.fxResetDate_ > valuationDate)
                    dates.push_back(rc.fxResetDate_);
                if (!rc.isPrincipalExchange_ && rc.isFloating_ && rc.fixingDate_ > valuationDate)
                    dates.push_back(rc.fixingDate_);
            }
        }
        std::sort(dates.begin(), dates.end());
        dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
        return dates;
    }

    PortfolioXvaResult_ EvaluateMultiCcyPortfolioXva(const MultiCcyGsrFxModel_& model,
                                                     const Vector_<MultiCcyXvaTrade_>& trades,
                                                     const XvaEvaluationConfig_& config,
                                                     MultiCcyDiagnostics_* diagnostics) {
        config.Validate();
        REQUIRE(!trades.empty(), "InvalidMultiCcyPortfolio: trades must be non-empty");
        const Date_ valDate = config.clockGrid_.valuationDate_;
        const auto& obsDates = config.clockGrid_.observationDates_;
        const size_t nObs = obsDates.size();
        const size_t nTrades = trades.size();

        Vector_<String_> tradeIds;
        Vector_<String_> nettingSetIds;
        tradeIds.reserve(nTrades);
        nettingSetIds.reserve(nTrades);
        for (const auto& tr : trades) {
            tradeIds.push_back(tr.tradeId_);
            nettingSetIds.push_back(tr.nettingSetId_);
        }
        auto groupings = BuildNettingSetGroupings(tradeIds, nettingSetIds);

        Vector_<std::optional<Date_>> inferredMat(groupings.size(), std::nullopt);
        for (size_t g = 0; g < groupings.size(); ++g) {
            for (const size_t idx : groupings[g].tradeIndices_) {
                const auto d = InferMultiCcyTradeFinalMaturity(trades[idx]);
                if (d.has_value() && (!inferredMat[g].has_value() || *d > *inferredMat[g]))
                    inferredMat[g] = *d;
            }
        }

        const auto reqDates = CollectRequiredMultiCcyDates(trades, obsDates, valDate);
        const MultiCcyPathEngine_ engine(model, reqDates, config.simulation_, config.paymentBoundary_);

        StreamingXvaAggregator_ aggregator(config, std::move(groupings), config.simulation_.nPaths_, nTrades, inferredMat);
        bool needSeparateMarginMtm = false;
        for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
            const auto* csa = aggregator.CsaForNettingSet(g);
            if (csa != nullptr && csa->marginCallBoundary_ != config.paymentBoundary_)
                needSeparateMarginMtm = true;
        }

        // Partition single-currency legs by currency index.
        const size_t nCcy = engine.NumCurrencies();
        Vector_<Vector_<std::pair<size_t, const XvaTrade_*>>> legsByCcy(nCcy);
        for (size_t t = 0; t < nTrades; ++t) {
            for (const auto& [ccy, leg] : trades[t].currencyLegs_)
                legsByCcy[engine.CurrencyIndex(ccy)].push_back({t, &leg});
        }

        Vector_<std::optional<CurrencyLegRevaluator_>> ccyRevals(nCcy);
        Vector_<std::optional<CurrencyLegRevaluator_>> ccyMarginRevals(nCcy);
        for (size_t c = 0; c < nCcy; ++c) {
            if (!legsByCcy[c].empty()) {
                ccyRevals[c].emplace(engine, c, legsByCcy[c], obsDates, config.paymentBoundary_);
                if (needSeparateMarginMtm)
                    ccyMarginRevals[c].emplace(engine, c, legsByCcy[c], obsDates, PaymentBoundary_::Value_::PostPayment);
            }
        }
        const CrossCcyRevaluator_ crossReval(engine, trades, obsDates, config.paymentBoundary_);
        std::optional<CrossCcyRevaluator_> crossMarginReval;
        if (needSeparateMarginMtm)
            crossMarginReval.emplace(engine, trades, obsDates, PaymentBoundary_::Value_::PostPayment);

        // Map any foreign-currency cash CSAs directly to the joint simulated FX spot paths!
        Vector_<std::optional<size_t>> csaForeignIdx(aggregator.NumNettingSets(), std::nullopt);
        for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
            const auto* csa = aggregator.CsaForNettingSet(g);
            if (csa != nullptr && !csa->collateralCcy_.empty() && csa->collateralCcy_ != engine.DomesticCurrency()) {
                const size_t cIdx = engine.CurrencyIndex(csa->collateralCcy_);
                REQUIRE(cIdx > 0, "InvalidMultiCcyCsa: CSA collateralCcy must be domestic or a configured foreign currency");
                csaForeignIdx[g] = cIdx - 1;
            }
        }

        Vector_<size_t> obsSimIdx(nObs);
        for (size_t o = 0; o < nObs; ++o)
            obsSimIdx[o] = engine.DateIndex(obsDates[o]);

        const size_t nFor = nCcy > 0 ? nCcy - 1 : 0;
        Vector_<Vector_<>> sumDiscFx(nFor, Vector_<>(nObs, 0.0));
        Vector_<Vector_<>> sumDiscBank(nFor, Vector_<>(nObs, 0.0));

        MultiCcyPathChunk_ chunk;
        Vector_<> mtmBuf;
        Vector_<> marginMtmBuf;
        Vector_<> discBuf;
        Vector_<Vector_<>> csaFxBufs(aggregator.NumNettingSets());
        Vector_<const Vector_<>*> csaFxPtrs(aggregator.NumNettingSets(), nullptr);

        const size_t nPaths = config.simulation_.nPaths_;
        const size_t chunkSize = config.simulation_.chunkSize_;

        for (size_t offset = 0; offset < nPaths; offset += chunkSize) {
            const size_t batch = std::min(chunkSize, nPaths - offset);
            engine.GenerateChunk(offset, batch, &chunk);

            mtmBuf.Resize(batch * nObs * nTrades);
            std::fill(mtmBuf.begin(), mtmBuf.end(), 0.0);
            for (size_t c = 0; c < nCcy; ++c)
                if (ccyRevals[c].has_value())
                    ccyRevals[c]->AccumulateChunk(chunk, nTrades, &mtmBuf);
            crossReval.AccumulateChunk(chunk, nTrades, &mtmBuf);

            if (needSeparateMarginMtm) {
                marginMtmBuf.Resize(batch * nObs * nTrades);
                std::fill(marginMtmBuf.begin(), marginMtmBuf.end(), 0.0);
                for (size_t c = 0; c < nCcy; ++c)
                    if (ccyMarginRevals[c].has_value())
                        ccyMarginRevals[c]->AccumulateChunk(chunk, nTrades, &marginMtmBuf);
                crossMarginReval->AccumulateChunk(chunk, nTrades, &marginMtmBuf);
            }

            discBuf.Resize(batch * nObs);
            for (size_t p = 0; p < batch; ++p) {
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t sIdx = obsSimIdx[o];
                    const double dfDom = chunk.currencyChunks_[0].DiscountFactor(p, sIdx);
                    discBuf[p * nObs + o] = dfDom;
                    if (diagnostics != nullptr) {
                        for (size_t m = 0; m < nFor; ++m) {
                            const double fx = chunk.FxSpot(m, p, sIdx);
                            const double nForAcc = std::exp(chunk.currencyChunks_[m + 1].LogNumeraire(p, sIdx));
                            sumDiscFx[m][o] += dfDom * fx;
                            sumDiscBank[m][o] += dfDom * fx * nForAcc;
                        }
                    }
                }
            }

            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                if (csaForeignIdx[g].has_value()) {
                    const size_t m = *csaForeignIdx[g];
                    csaFxBufs[g].Resize(batch * nObs);
                    for (size_t p = 0; p < batch; ++p)
                        for (size_t o = 0; o < nObs; ++o)
                            csaFxBufs[g][p * nObs + o] = chunk.FxSpot(m, p, obsSimIdx[o]);
                    csaFxPtrs[g] = &csaFxBufs[g];
                } else {
                    csaFxPtrs[g] = nullptr;
                }
            }

            aggregator.ConsumeChunk(batch, nTrades, mtmBuf, needSeparateMarginMtm ? marginMtmBuf : mtmBuf, discBuf, csaFxPtrs);
        }

        if (diagnostics != nullptr) {
            const double invP = 1.0 / static_cast<double>(nPaths);
            diagnostics->observationDates_ = obsDates;
            diagnostics->foreignCurrencies_.Resize(nFor);
            diagnostics->meanDiscountedFx_.Resize(nFor);
            diagnostics->analyticDiscountedFx_.Resize(nFor);
            diagnostics->meanDiscountedForeignBankAccount_.Resize(nFor);
            diagnostics->fxSpots_.Resize(nFor);
            for (size_t m = 0; m < nFor; ++m) {
                diagnostics->foreignCurrencies_[m] = engine.Currency(m + 1);
                diagnostics->fxSpots_[m] = engine.FxSpot(m);
                diagnostics->meanDiscountedFx_[m].Resize(nObs);
                diagnostics->analyticDiscountedFx_[m].Resize(nObs);
                diagnostics->meanDiscountedForeignBankAccount_[m].Resize(nObs);
                for (size_t o = 0; o < nObs; ++o) {
                    diagnostics->meanDiscountedFx_[m][o] = sumDiscFx[m][o] * invP;
                    diagnostics->analyticDiscountedFx_[m][o] = engine.FxSpot(m) * engine.InitialDiscount(m + 1, obsDates[o]);
                    diagnostics->meanDiscountedForeignBankAccount_[m][o] = sumDiscBank[m][o] * invP;
                }
            }
        }

        return aggregator.Finalize(engine.Identity(), tradeIds);
    }
} // namespace Dal::Xva
