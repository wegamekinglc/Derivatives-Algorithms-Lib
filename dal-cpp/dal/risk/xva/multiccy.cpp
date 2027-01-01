#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <set>
#include <sstream>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/math/matrix/matrixutils.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/simdaccel.hpp>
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

            static bool IsPaymentAliveMc(const Date_& pay, const Date_& obs, PaymentBoundary_ boundary) {
                return boundary == PaymentBoundary_::Value_::PrePayment ? (pay >= obs) : (pay > obs);
            }

            static double ForwardDelayGammaMc(const MultiCcyPathEngine_& engine,
                                              size_t ccyIdx,
                                              double tObs,
                                              const Date_& fixDate,
                                              const Date_& start,
                                              const Date_& end,
                                              const Date_& pay) {
                const double tFix = engine.Time(fixDate);
                const auto bSE = engine.BondLoading(ccyIdx, engine.Time(start), engine.Time(end));
                const auto bFE = engine.BondLoading(ccyIdx, tFix, engine.Time(end));
                const auto bFP = engine.BondLoading(ccyIdx, tFix, engine.Time(pay));
                return Bilinear(bSE, engine.StateVariance(ccyIdx, tObs, tFix), DiffVectors(bFE, bFP));
            }

            static void PopulateKnownOrSimRate(const MultiCcyPathEngine_& engine,
                                               size_t ccyIdx,
                                               const Date_& valDate,
                                               const Date_& fixDate,
                                               const Date_& start,
                                               const Date_& end,
                                               double accrual,
                                               double scale,
                                               const std::optional<double>& hist,
                                               bool* hasKnown,
                                               double* known,
                                               size_t* fixSimIdx,
                                               PreparedBond_* fixStart,
                                               PreparedBond_* fixEnd) {
                if (hist.has_value()) {
                    *hasKnown = true;
                    *known = *hist;
                } else if (fixDate == valDate) {
                    *hasKnown = true;
                    *known = (scale * engine.InitialDiscount(ccyIdx, start) / engine.InitialDiscount(ccyIdx, end) - 1.0) / accrual;
                } else {
                    *hasKnown = false;
                    *fixSimIdx = engine.DateIndex(fixDate);
                    *fixStart = engine.PrepareBond(ccyIdx, fixDate, start);
                    *fixEnd = engine.PrepareBond(ccyIdx, fixDate, end);
                }
            }

            static void AddFloatToPlan(const MultiCcyPathEngine_& engine,
                                       size_t ccyIdx,
                                       const Date_& valDate,
                                       const Date_& obsDate,
                                       double tObs,
                                       size_t tradeIdx,
                                       const FloatCouponSpec_& flt,
                                       ObsPlan_* plan) {
                const double scale = engine.ProjectionScale(ccyIdx, flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
                const auto payBond = engine.PrepareBond(ccyIdx, obsDate, flt.paymentDate_);
                if (flt.fixingDate_ <= obsDate) {
                    FloatFixed_ e{tradeIdx, 0, false, 0.0, flt.notional_, flt.rateAccrual_, flt.payAccrual_, flt.spread_, scale, {}, {}, payBond};
                    PopulateKnownOrSimRate(engine, ccyIdx, valDate, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.rateAccrual_, scale,
                                           flt.historicalFixing_, &e.hasKnownRate_, &e.knownRate_, &e.fixSimIdx_, &e.fixStart_, &e.fixEnd_);
                    plan->floatFixed_.push_back(std::move(e));
                    return;
                }
                const double gamma = ForwardDelayGammaMc(engine, ccyIdx, tObs, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_);
                auto fwd = CombineBondRatioAndPayment(engine.PrepareBond(ccyIdx, obsDate, flt.accrualStart_),
                                                      engine.PrepareBond(ccyIdx, obsDate, flt.accrualEnd_), payBond, 0.0);
                plan->floatUnfixed_.push_back(
                    {tradeIdx, flt.notional_, flt.rateAccrual_, flt.payAccrual_, flt.spread_, scale * std::exp(gamma), std::move(fwd), payBond});
            }

            static void AddFraToPlan(const MultiCcyPathEngine_& engine,
                                     size_t ccyIdx,
                                     const Date_& valDate,
                                     const Date_& obsDate,
                                     double tObs,
                                     size_t tradeIdx,
                                     const FraSpec_& fra,
                                     ObsPlan_* plan) {
                const double scale = engine.ProjectionScale(ccyIdx, fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
                if (fra.fixingDate_ <= obsDate) {
                    FraFixed_ e{tradeIdx, 0, false, 0.0, fra.inAdvanceDiscounted_, fra.notional_, fra.fixedRate_, fra.accrual_, scale, {}, {},
                                engine.PrepareBond(ccyIdx, obsDate, fra.paymentDate_)};
                    PopulateKnownOrSimRate(engine, ccyIdx, valDate, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, fra.accrual_, scale,
                                           fra.historicalFixing_, &e.hasKnownRate_, &e.knownRate_, &e.fixSimIdx_, &e.fixStart_, &e.fixEnd_);
                    plan->fraFixed_.push_back(std::move(e));
                    return;
                }
                const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
                const auto payBond = engine.PrepareBond(ccyIdx, obsDate, effPay);
                const double gamma = ForwardDelayGammaMc(engine, ccyIdx, tObs, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, effPay);
                auto fwd = CombineBondRatioAndPayment(engine.PrepareBond(ccyIdx, obsDate, fra.accrualStart_),
                                                      engine.PrepareBond(ccyIdx, obsDate, fra.accrualEnd_), payBond, 0.0);
                plan->fraUnfixed_.push_back({tradeIdx, fra.notional_, fra.fixedRate_, fra.accrual_, scale * std::exp(gamma), std::move(fwd), payBond});
            }

            static double EvalFixedOrSimRate(const GsrPathChunk_& ccyChunk,
                                             size_t p,
                                             bool hasKnown,
                                             double known,
                                             size_t fixIdx,
                                             const PreparedBond_& bS,
                                             const PreparedBond_& bE,
                                             double scale,
                                             double accrual) {
                if (hasKnown)
                    return known;
                const double* fst = ccyChunk.State(p, fixIdx);
                return (scale * GsrPathEngine_::EvaluateBond(bS, fst) / GsrPathEngine_::EvaluateBond(bE, fst) - 1.0) / accrual;
            }

            static void AccumulateObsPlan(const ObsPlan_& plan,
                                          const GsrPathChunk_& ccyChunk,
                                          size_t p,
                                          double fx,
                                          double* dst) {
                const double* st = ccyChunk.State(p, plan.obsSimIdx_);
                for (const auto& fix : plan.fixed_)
                    dst[fix.tradeIdx_] += fx * fix.amount_ * GsrPathEngine_::EvaluateBond(fix.payBond_, st);
                for (const auto& flt : plan.floatFixed_) {
                    const double rate = EvalFixedOrSimRate(ccyChunk, p, flt.hasKnownRate_, flt.knownRate_, flt.fixSimIdx_, flt.fixStart_, flt.fixEnd_,
                                                           flt.scale_, flt.rateAccrual_);
                    dst[flt.tradeIdx_] += fx * flt.notional_ * flt.payAccrual_ * (rate + flt.spread_) * GsrPathEngine_::EvaluateBond(flt.payBond_, st);
                }
                for (const auto& flt : plan.floatUnfixed_) {
                    const double rPay = flt.scaledConvexity_ * GsrPathEngine_::EvaluateBond(flt.fwdRatioBond_, st);
                    const double dfP = GsrPathEngine_::EvaluateBond(flt.payBond_, st);
                    dst[flt.tradeIdx_] += fx * flt.notional_ * flt.payAccrual_ * ((rPay - dfP) / flt.rateAccrual_ + flt.spread_ * dfP);
                }
                for (const auto& fra : plan.fraFixed_) {
                    const double rate = EvalFixedOrSimRate(ccyChunk, p, fra.hasKnownRate_, fra.knownRate_, fra.fixSimIdx_, fra.fixStart_, fra.fixEnd_,
                                                           fra.scale_, fra.accrual_);
                    double amt = fra.accrual_ * (rate - fra.fixedRate_);
                    if (fra.inAdvance_)
                        amt /= (1.0 + fra.accrual_ * rate);
                    dst[fra.tradeIdx_] += fx * fra.notional_ * amt * GsrPathEngine_::EvaluateBond(fra.payBond_, st);
                }
                for (const auto& fra : plan.fraUnfixed_) {
                    const double rPay = fra.scaledConvexity_ * GsrPathEngine_::EvaluateBond(fra.fwdRatioBond_, st);
                    const double dfP = GsrPathEngine_::EvaluateBond(fra.payBond_, st);
                    dst[fra.tradeIdx_] += fx * fra.notional_ * (rPay - (1.0 + fra.accrual_ * fra.fixedRate_) * dfP);
                }
            }

            static void AddTradeLegForObs(const MultiCcyPathEngine_& engine,
                                          size_t ccyIdx,
                                          const Date_& valDate,
                                          const Date_& obsDate,
                                          double tObs,
                                          PaymentBoundary_ boundary,
                                          size_t tradeIdx,
                                          const XvaTrade_& trade,
                                          ObsPlan_* plan) {
                REQUIRE(trade.oisCoupons_.empty(), "UnsupportedMultiCcyOis: use fixed/float/FRA legs in multi-currency portfolio");
                for (const auto& fix : trade.fixedCoupons_)
                    if (IsPaymentAliveMc(fix.paymentDate_, obsDate, boundary))
                        plan->fixed_.push_back({tradeIdx, fix.amount_, engine.PrepareBond(ccyIdx, obsDate, fix.paymentDate_)});
                for (const auto& flt : trade.floatCoupons_)
                    if (IsPaymentAliveMc(flt.paymentDate_, obsDate, boundary))
                        AddFloatToPlan(engine, ccyIdx, valDate, obsDate, tObs, tradeIdx, flt, plan);
                for (const auto& fra : trade.fras_)
                    if (IsPaymentAliveMc(fra.paymentDate_, obsDate, boundary))
                        AddFraToPlan(engine, ccyIdx, valDate, obsDate, tObs, tradeIdx, fra, plan);
            }

        public:
            CurrencyLegRevaluator_(const MultiCcyPathEngine_& engine,
                                   size_t ccyIdx,
                                   const Vector_<std::pair<size_t, const XvaTrade_*>>& legs,
                                   const Vector_<Date_>& obsDates,
                                   PaymentBoundary_ boundary)
                : ccyIdx_(ccyIdx), plans_(obsDates.size()) {
                const Date_ valDate = engine.EvaluationDate();
                for (size_t o = 0; o < obsDates.size(); ++o) {
                    const Date_ obsDate = obsDates[o];
                    const double tObs = engine.Time(obsDate);
                    plans_[o].obsSimIdx_ = engine.DateIndex(obsDate);
                    for (const auto& [tradeIdx, tradePtr] : legs)
                        AddTradeLegForObs(engine, ccyIdx, valDate, obsDate, tObs, boundary, tradeIdx, *tradePtr, &plans_[o]);
                }
            }

            void AccumulateChunk(const MultiCcyPathChunk_& chunk, size_t numTrades, Vector_<>* mtmDomestic) const {
                const size_t nObs = plans_.size();
                const auto& ccyChunk = chunk.currencyChunks_[ccyIdx_];
                for (size_t p = 0; p < chunk.pathCount_; ++p) {
                    for (size_t o = 0; o < nObs; ++o) {
                        const double fx = ccyIdx_ == 0 ? 1.0 : chunk.FxSpot(ccyIdx_ - 1, p, plans_[o].obsSimIdx_);
                        AccumulateObsPlan(plans_[o], ccyChunk, p, fx, &(*mtmDomestic)[(p * nObs + o) * numTrades]);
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

            static void PopulateKnownResetFloat(const MultiCcyPathEngine_& engine,
                                                const Date_& valDate,
                                                const Date_& obsDate,
                                                double tObs,
                                                const XccyResettingCouponSpec_& rc,
                                                ResetKnown_* e) {
                e->scale_ = engine.ProjectionScale(0, rc.accrualStart_, rc.accrualEnd_, rc.projectionTenor_);
                if (rc.fixingDate_ <= obsDate) {
                    e->rateAlreadyFixed_ = true;
                    if (rc.historicalRateFixing_.has_value()) {
                        e->hasKnownRate_ = true;
                        e->knownRate_ = *rc.historicalRateFixing_;
                    } else if (rc.fixingDate_ == valDate) {
                        e->hasKnownRate_ = true;
                        e->knownRate_ =
                            (e->scale_ * engine.InitialDiscount(0, rc.accrualStart_) / engine.InitialDiscount(0, rc.accrualEnd_) - 1.0) /
                            rc.rateAccrual_;
                    } else {
                        e->fixSimIdx_ = engine.DateIndex(rc.fixingDate_);
                        e->fixStart_ = engine.PrepareBond(0, rc.fixingDate_, rc.accrualStart_);
                        e->fixEnd_ = engine.PrepareBond(0, rc.fixingDate_, rc.accrualEnd_);
                    }
                    return;
                }
                const double tFix = engine.Time(rc.fixingDate_);
                const auto bSE = engine.BondLoading(0, engine.Time(rc.accrualStart_), engine.Time(rc.accrualEnd_));
                const auto bFE = engine.BondLoading(0, tFix, engine.Time(rc.accrualEnd_));
                const auto bFP = engine.BondLoading(0, tFix, engine.Time(rc.paymentDate_));
                e->scaledConvexity_ = e->scale_ * std::exp(Bilinear(bSE, engine.StateVariance(0, tObs, tFix), DiffVectors(bFE, bFP)));
                e->fwdRatioBond_ = CombineBondRatioAndPayment(engine.PrepareBond(0, obsDate, rc.accrualStart_),
                                                              engine.PrepareBond(0, obsDate, rc.accrualEnd_), e->payBond_, 0.0);
            }

            static ResetKnown_ BuildKnownReset(const MultiCcyPathEngine_& engine,
                                               const Date_& valDate,
                                               const Date_& obsDate,
                                               double tObs,
                                               size_t tradeIdx,
                                               size_t forIdx,
                                               const XccyResettingCouponSpec_& rc) {
                ResetKnown_ e;
                e.tradeIdx_ = tradeIdx;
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
                    e.resetSimIdx_ = engine.DateIndex(rc.fxResetDate_);
                }
                if (!rc.isPrincipalExchange_ && rc.isFloating_)
                    PopulateKnownResetFloat(engine, valDate, obsDate, tObs, rc, &e);
                return e;
            }

            static ResetFuture_ BuildFutureReset(const MultiCcyPathEngine_& engine,
                                                 const Date_& obsDate,
                                                 double tObs,
                                                 size_t tradeIdx,
                                                 size_t cIdx,
                                                 size_t forIdx,
                                                 const XccyResettingCouponSpec_& rc) {
                const double tReset = engine.Time(rc.fxResetDate_);
                const double tPay = engine.Time(rc.paymentDate_);
                ResetFuture_ e;
                e.tradeIdx_ = tradeIdx;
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
                e.domPayOverResetBond_ = CombineBondRatioAndPayment(domPay, domReset, {Vector_<>(domPay.loading_.size(), 0.0), 0.0}, gammaPay);
                if (rc.isPrincipalExchange_ || !rc.isFloating_)
                    return e;
                REQUIRE(rc.fxResetDate_ <= rc.fixingDate_,
                        "InvalidXccyResettingCoupon: require fxResetDate <= fixingDate for floating resetting coupon");
                const double tFix = engine.Time(rc.fixingDate_);
                e.growthScale_ = engine.ProjectionScale(0, rc.accrualStart_, rc.accrualEnd_, rc.projectionTenor_);
                const auto bSE = engine.BondLoading(0, engine.Time(rc.accrualStart_), engine.Time(rc.accrualEnd_));
                const double gammaDelay = Bilinear(bSE, engine.StateVariance(0, tObs, tFix), engine.BondLoading(0, tPay, engine.Time(rc.accrualEnd_)));
                const double gammaQuanto = engine.ResetQuantoConvexity(forIdx, tObs, tReset, DiffVectors(bResetPay, bSE));
                const auto domStart = engine.PrepareBond(0, obsDate, rc.accrualStart_);
                const auto domEnd = engine.PrepareBond(0, obsDate, rc.accrualEnd_);
                PreparedBond_ gBond = e.domPayOverResetBond_;
                gBond.intercept_ = domPay.intercept_ + domStart.intercept_ - domReset.intercept_ - domEnd.intercept_ + gammaQuanto + gammaDelay;
                for (size_t f = 0; f < gBond.loading_.size(); ++f)
                    gBond.loading_[f] = domPay.loading_[f] + domStart.loading_[f] - domReset.loading_[f] - domEnd.loading_[f];
                e.domFloatGrowthBond_ = std::move(gBond);
                return e;
            }

            static double EvalResetKnownValue(const ResetKnown_& rk, const MultiCcyPathChunk_& chunk, size_t p, const double* domSt) {
                const auto& domChunk = chunk.currencyChunks_[0];
                const double fxR = rk.hasKnownResetFx_ ? rk.knownResetFx_ : chunk.FxSpot(rk.foreignIdx_, p, rk.resetSimIdx_);
                const double domNotional = rk.forNotionalScale_ * fxR;
                if (rk.isPrincipal_)
                    return domNotional * GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                if (!rk.isFloating_)
                    return domNotional * rk.payAccrual_ * rk.fixedOrSpread_ * GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                if (rk.rateAlreadyFixed_) {
                    double rate = rk.knownRate_;
                    if (!rk.hasKnownRate_) {
                        const double* fst = domChunk.State(p, rk.fixSimIdx_);
                        rate = (rk.scale_ * GsrPathEngine_::EvaluateBond(rk.fixStart_, fst) / GsrPathEngine_::EvaluateBond(rk.fixEnd_, fst) - 1.0) /
                               rk.rateAccrual_;
                    }
                    return domNotional * rk.payAccrual_ * (rate + rk.fixedOrSpread_) * GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                }
                const double rPay = rk.scaledConvexity_ * GsrPathEngine_::EvaluateBond(rk.fwdRatioBond_, domSt);
                const double dfP = GsrPathEngine_::EvaluateBond(rk.payBond_, domSt);
                return domNotional * rk.payAccrual_ * ((rPay - dfP) / rk.rateAccrual_ + rk.fixedOrSpread_ * dfP);
            }

            static double EvalResetFutureValue(const ResetFuture_& rf, const MultiCcyPathChunk_& chunk, size_t p, size_t obsSimIdx, const double* domSt) {
                const double fx = chunk.FxSpot(rf.foreignIdx_, p, obsSimIdx);
                const double* forSt = chunk.currencyChunks_[rf.foreignIdx_ + 1].State(p, obsSimIdx);
                const double base = rf.forNotionalScale_ * fx * GsrPathEngine_::EvaluateBond(rf.forResetBond_, forSt);
                const double payOverReset = GsrPathEngine_::EvaluateBond(rf.domPayOverResetBond_, domSt);
                if (rf.isPrincipal_)
                    return base * payOverReset;
                if (!rf.isFloating_)
                    return base * rf.payAccrual_ * rf.fixedOrSpread_ * payOverReset;
                const double growthTerm = rf.growthScale_ * GsrPathEngine_::EvaluateBond(rf.domFloatGrowthBond_, domSt);
                return base * rf.payAccrual_ * ((growthTerm - payOverReset) / rf.rateAccrual_ + rf.fixedOrSpread_ * payOverReset);
            }

            static void AddTradeCrossCcyObs(const MultiCcyPathEngine_& engine,
                                            const Date_& valDate,
                                            const Date_& obsDate,
                                            double tObs,
                                            PaymentBoundary_ boundary,
                                            size_t tradeIdx,
                                            const MultiCcyXvaTrade_& tr,
                                            ObsPlan_* plan) {
                const auto isAlive = [&](const Date_& pay) {
                    return boundary == PaymentBoundary_::Value_::PrePayment ? (pay >= obsDate) : (pay > obsDate);
                };
                for (const auto& fwd : tr.fxForwards_) {
                    if (!isAlive(fwd.maturityDate_))
                        continue;
                    const size_t cIdx = engine.CurrencyIndex(fwd.foreignCurrency_);
                    REQUIRE(cIdx > 0, "InvalidFxForward: foreignCurrency must be a configured foreign currency");
                    plan->fxForwards_.push_back({tradeIdx, cIdx - 1, fwd.foreignNotional_, fwd.domesticNotional_,
                                                 engine.PrepareBond(cIdx, obsDate, fwd.maturityDate_),
                                                 engine.PrepareBond(0, obsDate, fwd.maturityDate_)});
                }
                if (tr.resettingDomesticCoupons_.empty())
                    return;
                const size_t cIdx = engine.CurrencyIndex(tr.resettingForeignCurrency_);
                REQUIRE(cIdx > 0, "InvalidXccyResettingTrade: resettingForeignCurrency must be a configured foreign currency");
                for (const auto& rc : tr.resettingDomesticCoupons_) {
                    if (!isAlive(rc.paymentDate_))
                        continue;
                    if (rc.fxResetDate_ <= obsDate)
                        plan->resetKnown_.push_back(BuildKnownReset(engine, valDate, obsDate, tObs, tradeIdx, cIdx - 1, rc));
                    else
                        plan->resetFuture_.push_back(BuildFutureReset(engine, obsDate, tObs, tradeIdx, cIdx, cIdx - 1, rc));
                }
            }

        public:
            CrossCcyRevaluator_(const MultiCcyPathEngine_& engine,
                                const Vector_<MultiCcyXvaTrade_>& trades,
                                const Vector_<Date_>& obsDates,
                                PaymentBoundary_ boundary)
                : plans_(obsDates.size()) {
                const Date_ valDate = engine.EvaluationDate();
                for (size_t o = 0; o < obsDates.size(); ++o) {
                    plans_[o].obsSimIdx_ = engine.DateIndex(obsDates[o]);
                    const double tObs = engine.Time(obsDates[o]);
                    for (size_t t = 0; t < trades.size(); ++t)
                        AddTradeCrossCcyObs(engine, valDate, obsDates[o], tObs, boundary, t, trades[t], &plans_[o]);
                }
            }

            void AccumulateChunk(const MultiCcyPathChunk_& chunk, size_t numTrades, Vector_<>* mtmDomestic) const {
                const size_t nObs = plans_.size();
                const auto& domChunk = chunk.currencyChunks_[0];
                for (size_t p = 0; p < chunk.pathCount_; ++p) {
                    for (size_t o = 0; o < nObs; ++o) {
                        const auto& plan = plans_[o];
                        const double* domSt = domChunk.State(p, plan.obsSimIdx_);
                        double* dst = &(*mtmDomestic)[(p * nObs + o) * numTrades];
                        for (const auto& fwd : plan.fxForwards_) {
                            const double fx = chunk.FxSpot(fwd.foreignIdx_, p, plan.obsSimIdx_);
                            const double pFor = GsrPathEngine_::EvaluateBond(fwd.forBond_, chunk.currencyChunks_[fwd.foreignIdx_ + 1].State(p, plan.obsSimIdx_));
                            dst[fwd.tradeIdx_] += fwd.forNotional_ * fx * pFor + fwd.domNotional_ * GsrPathEngine_::EvaluateBond(fwd.domBond_, domSt);
                        }
                        for (const auto& rk : plan.resetKnown_)
                            dst[rk.tradeIdx_] += EvalResetKnownValue(rk, chunk, p, domSt);
                        for (const auto& rf : plan.resetFuture_)
                            dst[rf.tradeIdx_] += EvalResetFutureValue(rf, chunk, p, plan.obsSimIdx_, domSt);
                    }
                }
            }
        };

        void UpdateLatestDate(const Date_& d, std::optional<Date_>* latest) {
            if (!latest->has_value() || d > **latest)
                *latest = d;
        }

        void UpdateSingleCcyLegMaturity(const XvaTrade_& leg, std::optional<Date_>* latest) {
            for (const auto& c : leg.fixedCoupons_)
                UpdateLatestDate(c.paymentDate_, latest);
            for (const auto& c : leg.floatCoupons_)
                UpdateLatestDate(c.paymentDate_, latest);
            for (const auto& c : leg.fras_)
                UpdateLatestDate(c.paymentDate_, latest);
            for (const auto& c : leg.oisCoupons_)
                UpdateLatestDate(c.paymentDate_, latest);
        }

        std::optional<Date_> InferMultiCcyTradeFinalMaturity(const MultiCcyXvaTrade_& trade) {
            std::optional<Date_> latest;
            for (const auto& [ccy, leg] : trade.currencyLegs_)
                UpdateSingleCcyLegMaturity(leg, &latest);
            for (const auto& fwd : trade.fxForwards_)
                UpdateLatestDate(fwd.maturityDate_, &latest);
            for (const auto& rc : trade.resettingDomesticCoupons_)
                UpdateLatestDate(rc.paymentDate_, &latest);
            return latest;
        }

        void ValidateForeignCcySpec(const ForeignCcySpec_& fc, const Date_& valDate, std::set<String_>* seenCcy, size_t* totalFactors) {
            REQUIRE(!fc.currency_.empty() && bool(fc.ratesModel_), "InvalidMultiCcyModel: empty foreign currency or null ratesModel");
            REQUIRE(seenCcy->insert(fc.currency_).second, "InvalidMultiCcyModel: duplicate currency '" + fc.currency_ + "'");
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
            *totalFactors += forKernel.NumFactors() + 1;
        }

        Vector_<Date_> BuildRefinedXccyKnotGrid(const Date_& valDate, const Date_& maxDate, const Vector_<Date_>& bucketEnds, int maxStepDays) {
            Vector_<Date_> knotGrid{valDate, maxDate};
            for (const auto& d : bucketEnds)
                if (d > valDate && d < maxDate)
                    knotGrid.push_back(d);
            std::sort(knotGrid.begin(), knotGrid.end());
            knotGrid.erase(std::unique(knotGrid.begin(), knotGrid.end()), knotGrid.end());
            Vector_<Date_> refined{valDate};
            for (size_t i = 1; i < knotGrid.size(); ++i) {
                const int span = knotGrid[i] - knotGrid[i - 1];
                const int nSub = std::max(1, (span + maxStepDays - 1) / maxStepDays);
                for (int s = 1; s <= nSub; ++s) {
                    const Date_ d = s == nSub ? knotGrid[i] : knotGrid[i - 1].AddDays((span * s) / nSub);
                    if (d > refined.back())
                        refined.push_back(d);
                }
            }
            return refined;
        }

        void CollectProjectionCurvesForCcy(const XccyGaussianMarket_& mkt,
                                           const String_& ccy,
                                           Vector_<String_>* projTenors,
                                           Vector_<const XccyGaussianCurveData_*>* projCurves,
                                           Vector_<Date_>* nodes) {
            for (const auto& p : mkt.projections_) {
                if (!p || p->currency_ != ccy)
                    continue;
                projTenors->push_back(p->route_);
                projCurves->push_back(p.get());
                for (const auto& d : p->nodeDates_)
                    nodes->push_back(d);
            }
        }

        std::pair<Handle_<GSRCurveData_>, Vector_<>> BuildXccyGsrCurve(const String_& name,
                                                                       const Date_& valDate,
                                                                       const String_& ccy,
                                                                       const XccyGaussianMarket_& mkt,
                                                                       const XccyGaussianCurveData_& disc,
                                                                       const XccyGaussianCurveData_* basisOpt) {
            Vector_<Date_> nodes = disc.nodeDates_;
            if (basisOpt != nullptr)
                nodes.Append(basisOpt->nodeDates_);
            Vector_<String_> projTenors;
            Vector_<const XccyGaussianCurveData_*> projCurves;
            CollectProjectionCurvesForCcy(mkt, ccy, &projTenors, &projCurves, &nodes);
            std::sort(nodes.begin(), nodes.end());
            nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
            Vector_<> logDf(nodes.size()), basisDf(basisOpt != nullptr ? nodes.size() : 0);
            Matrix_<> projLogDf(static_cast<int>(projCurves.size()), projCurves.empty() ? 0 : static_cast<int>(nodes.size()));
            for (size_t i = 0; i < nodes.size(); ++i) {
                logDf[i] = disc.LogDF(nodes[i]);
                if (basisOpt != nullptr)
                    basisDf[i] = basisOpt->LogDF(nodes[i]);
                for (size_t r = 0; r < projCurves.size(); ++r)
                    projLogDf(static_cast<int>(r), static_cast<int>(i)) = projCurves[r]->LogDF(nodes[i]);
            }
            return {Handle_<GSRCurveData_>(new GSRCurveData_(name, valDate, ccy, nodes, logDf, projTenors, projLogDf)), basisDf};
        }

        void CollectSingleCcyFixingDates(const XvaTrade_& leg, const Date_& valDate, Vector_<Date_>* dates) {
            for (const auto& flt : leg.floatCoupons_)
                if (flt.fixingDate_ > valDate)
                    dates->push_back(flt.fixingDate_);
            for (const auto& fra : leg.fras_)
                if (fra.fixingDate_ > valDate)
                    dates->push_back(fra.fixingDate_);
        }

        void MultiplyLowerTriangular(const Matrix_<>& lower, const double* z, Vector_<>* out) {
            for (size_t i = 0; i < out->size(); ++i) {
                double s = 0.0;
                for (size_t j = 0; j <= i; ++j)
                    s += lower(static_cast<int>(i), static_cast<int>(j)) * z[j];
                (*out)[i] = s;
            }
        }
    } // namespace

    void MultiCcyGsrFxModel_::Validate() const {
        REQUIRE(bool(domesticModel_), "InvalidMultiCcyModel: null domesticModel");
        const auto domKernel = MakeKernelFromModel(domesticModel_, {});
        const Date_ valDate = *domKernel.EvaluationDate();
        std::set<String_> seenCcy{domKernel.Currency()};
        size_t totalFactors = domKernel.NumFactors();
        for (const auto& fc : foreignCurrencies_)
            ValidateForeignCcySpec(fc, valDate, &seenCcy, &totalFactors);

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

        const auto refined = BuildRefinedXccyKnotGrid(valDate, maxDate, dyn.bucketEndDates_, maxStepDays);
        const size_t nPieces = refined.size() - 1;
        Vector_<Date_> knotDates(nPieces);
        Vector_<> domG(nPieces), domH(nPieces), forG(nPieces), forH(nPieces), fxVol(nPieces);
        for (size_t k = 0; k < nPieces; ++k) {
            knotDates[k] = refined[k];
            const double t0 = (refined[k] - valDate) / DAYS_PER_YEAR;
            const double dt = (refined[k + 1] - refined[k]) / DAYS_PER_YEAR;
            domH[k] = std::exp(-dyn.domesticA_ * t0) * ExpM1Ratio(-dyn.domesticA_ * dt);
            domG[k] = LookupBucketSigma(dyn.bucketEndDates_, dyn.domesticSigma_, refined[k]) * std::exp(dyn.domesticA_ * t0) *
                      std::sqrt(ExpM1Ratio(2.0 * dyn.domesticA_ * dt));
            forH[k] = std::exp(-dyn.foreignA_ * t0) * ExpM1Ratio(-dyn.foreignA_ * dt);
            forG[k] = LookupBucketSigma(dyn.bucketEndDates_, dyn.foreignSigma_, refined[k]) * std::exp(dyn.foreignA_ * t0) *
                      std::sqrt(ExpM1Ratio(2.0 * dyn.foreignA_ * dt));
            fxVol[k] = LookupBucketSigma(dyn.bucketEndDates_, dyn.fxSigma_, refined[k]);
        }

        const String_ domCcy = mkt.pair_.domestic_.String();
        const String_ forCcy = mkt.pair_.foreign_.String();
        const auto [domCurve, domBasisUnused] = BuildXccyGsrCurve("xccy_dom_curve", valDate, domCcy, mkt, *mkt.domestic_, nullptr);
        const auto [forCurve, forBasis] = BuildXccyGsrCurve("xccy_for_curve", valDate, forCcy, mkt, *mkt.foreign_, mkt.basis_.get());
        static_cast<void>(domBasisUnused);

        MultiCcyGsrFxModel_ out;
        out.name_ = xccyModel.name_;
        out.domesticModel_ = Handle_<ModelData_>(
            new GSRModelData_("xccy_dom_gsr", domCurve, Handle_<GSRVolData_>(new GSRVolData_("xccy_dom_vol", knotDates, domG, knotDates, domH))));
        ForeignCcySpec_ fc{forCcy, Handle_<ModelData_>(new GSRModelData_("xccy_for_gsr", forCurve,
                                                                          Handle_<GSRVolData_>(new GSRVolData_("xccy_for_vol", knotDates, forG, knotDates, forH)))),
                           mkt.fxSpot_, knotDates, fxVol, forBasis};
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

    namespace {
        void VerifyIntraCcyCorrelations(const Vector_<AAD::GSR_<double>>& kernels,
                                        const Vector_<size_t>& numFactors,
                                        const Vector_<size_t>& globalOffsets,
                                        const Matrix_<>& jointCorr) {
            for (size_t c = 0; c < kernels.size(); ++c) {
                const auto& localCorr = kernels[c].FactorCorrelations();
                for (size_t i = 0; i < numFactors[c]; ++i)
                    for (size_t j = 0; j < numFactors[c]; ++j)
                        REQUIRE(std::abs(localCorr(static_cast<int>(i), static_cast<int>(j)) -
                                         jointCorr(static_cast<int>(globalOffsets[c] + i), static_cast<int>(globalOffsets[c] + j))) <= 1e-10,
                                "InvalidMultiCcyModel: intra-currency correlation block in jointCorrelation differs from GSR model");
            }
        }

        void AppendInternalKnots(const Date_& evalDate,
                                 const Date_& maxDate,
                                 const AAD::GSR_<double>& kernel,
                                 const Vector_<Date_>& fxVolDates,
                                 Vector_<Date_>* simDates) {
            const double maxTime = (maxDate - evalDate) / DAYS_PER_YEAR;
            for (const double knot : kernel.RateKnots(maxTime)) {
                const Date_ kd = evalDate.AddDays(static_cast<int>(std::llround(knot * DAYS_PER_YEAR)));
                if (kd > evalDate && kd < maxDate)
                    simDates->push_back(kd);
            }
            for (const auto& kd : fxVolDates)
                if (kd > evalDate && kd < maxDate)
                    simDates->push_back(kd);
        }

        Vector_<Date_> BuildMultiCcySimDates(const Date_& evalDate,
                                             const Vector_<Date_>& requiredDates,
                                             const Vector_<AAD::GSR_<double>>& kernels,
                                             const Vector_<Vector_<Date_>>& fxVolDatesByCcy) {
            Date_ maxDate = evalDate;
            for (const auto& d : requiredDates) {
                REQUIRE(d.IsValid() && d >= evalDate, "InvalidMultiCcyPathEngine: required date precedes evaluation date");
                maxDate = std::max(maxDate, d);
            }
            Vector_<Date_> simDates{evalDate};
            simDates.Append(requiredDates);
            for (size_t c = 0; c < kernels.size(); ++c)
                AppendInternalKnots(evalDate, maxDate, kernels[c], fxVolDatesByCcy[c], &simDates);
            std::sort(simDates.begin(), simDates.end());
            simDates.erase(std::unique(simDates.begin(), simDates.end()), simDates.end());
            return simDates;
        }

        Matrix_<> BuildBridgeLowerCholesky(const Vector_<Vector_<>>& halfLoadVols,
                                           const Vector_<size_t>& globalRateOffsets,
                                           const Matrix_<>& jointCorr) {
            const size_t nCcy = halfLoadVols.size();
            Matrix_<> bridgeCov(static_cast<int>(nCcy), static_cast<int>(nCcy), 0.0);
            for (size_t c1 = 0; c1 < nCcy; ++c1) {
                for (size_t c2 = c1; c2 < nCcy; ++c2) {
                    double cov = 0.0;
                    for (size_t i = 0; i < halfLoadVols[c1].size(); ++i)
                        for (size_t j = 0; j < halfLoadVols[c2].size(); ++j)
                            cov += halfLoadVols[c1][i] *
                                   jointCorr(static_cast<int>(globalRateOffsets[c1] + i), static_cast<int>(globalRateOffsets[c2] + j)) *
                                   halfLoadVols[c2][j];
                    bridgeCov(static_cast<int>(c1), static_cast<int>(c2)) = cov / 3.0;
                    bridgeCov(static_cast<int>(c2), static_cast<int>(c1)) = cov / 3.0;
                }
            }
            return CholeskyWithZeroRows(bridgeCov);
        }

        double ComputeResetQuantoPiece(const AAD::GSR_<double>& domK,
                                       const AAD::GSR_<double>& forK,
                                       const Matrix_<>& jointCorr,
                                       size_t offFor,
                                       int fxIdx,
                                       double a,
                                       double b,
                                       double tReset,
                                       double sigX,
                                       const Vector_<>& domLoading) {
            const double w = b - a;
            const auto gD = domK.FactorVolatilities(a), hD = domK.ShortRateLoadings(a);
            const auto gF = forK.FactorVolatilities(a), hF = forK.ShortRateLoadings(a);
            const auto bDb = domK.GaussianBondLoading(b, tReset), bFb = forK.GaussianBondLoading(b, tReset);
            double piece = 0.0;
            for (size_t i = 0; i < domLoading.size(); ++i) {
                double term = jointCorr(static_cast<int>(i), fxIdx) * sigX * w;
                for (size_t j = 0; j < gD.size(); ++j)
                    term += jointCorr(static_cast<int>(i), static_cast<int>(j)) * gD[j] * (w * bDb[j] + 0.5 * w * w * hD[j]);
                for (size_t j = 0; j < gF.size(); ++j)
                    term -= jointCorr(static_cast<int>(i), static_cast<int>(offFor + j)) * gF[j] * (w * bFb[j] + 0.5 * w * w * hF[j]);
                piece -= domLoading[i] * gD[i] * term;
            }
            return piece;
        }

        void PopulateMultiCcyDiagnostics(const MultiCcyPathEngine_& engine,
                                         const Vector_<Date_>& obsDates,
                                         size_t nPaths,
                                         const Vector_<Vector_<>>& sumDiscFx,
                                         const Vector_<Vector_<>>& sumDiscBank,
                                         MultiCcyDiagnostics_* diagnostics) {
            if (diagnostics == nullptr)
                return;
            const size_t nFor = sumDiscFx.size();
            const size_t nObs = obsDates.size();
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

        void AccumulateMultiCcyChunkMtm(const Vector_<std::optional<CurrencyLegRevaluator_>>& ccyRevals,
                                        const CrossCcyRevaluator_& crossReval,
                                        const MultiCcyPathChunk_& chunk,
                                        size_t nObs,
                                        size_t nTrades,
                                        Vector_<>* mtmBuf) {
            mtmBuf->Resize(chunk.pathCount_ * nObs * nTrades);
            std::fill(mtmBuf->begin(), mtmBuf->end(), 0.0);
            for (const auto& rev : ccyRevals)
                if (rev.has_value())
                    rev->AccumulateChunk(chunk, nTrades, mtmBuf);
            crossReval.AccumulateChunk(chunk, nTrades, mtmBuf);
        }

        void AccumulateMultiCcyForeignDiag(const MultiCcyPathChunk_& chunk,
                                           const Vector_<size_t>& obsSimIdx,
                                           const Vector_<>& discBuf,
                                           size_t m,
                                           Vector_<>* forLogN,
                                           Vector_<>* forBank,
                                           Vector_<>* sumFx,
                                           Vector_<>* sumBank) {
            const size_t nObs = obsSimIdx.size();
            const size_t total = chunk.pathCount_ * nObs;
            for (size_t p = 0; p < chunk.pathCount_; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*forLogN)[p * nObs + o] = chunk.currencyChunks_[m + 1].LogNumeraire(p, obsSimIdx[o]);
            BatchExp(forLogN->data(), forBank->data(), total);
            for (size_t p = 0; p < chunk.pathCount_; ++p) {
                for (size_t o = 0; o < nObs; ++o) {
                    const double dfDom = discBuf[p * nObs + o];
                    const double fx = chunk.FxSpot(m, p, obsSimIdx[o]);
                    (*sumFx)[o] += dfDom * fx;
                    (*sumBank)[o] += dfDom * fx * (*forBank)[p * nObs + o];
                }
            }
        }

        void ExtractMultiCcyChunkDiscountsAndDiag(const MultiCcyPathChunk_& chunk,
                                                  const Vector_<size_t>& obsSimIdx,
                                                  bool trackDiag,
                                                  Vector_<>* discBuf,
                                                  Vector_<Vector_<>>* sumDiscFx,
                                                  Vector_<Vector_<>>* sumDiscBank) {
            const size_t nObs = obsSimIdx.size();
            const size_t total = chunk.pathCount_ * nObs;
            Vector_<> domLogN(total);
            discBuf->Resize(total);
            for (size_t p = 0; p < chunk.pathCount_; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    domLogN[p * nObs + o] = chunk.currencyChunks_[0].LogNumeraire(p, obsSimIdx[o]);
            BatchNegExp(domLogN.data(), discBuf->data(), total);
            if (!trackDiag)
                return;
            Vector_<> forLogN(total), forBank(total);
            for (size_t m = 0; m < sumDiscFx->size(); ++m)
                AccumulateMultiCcyForeignDiag(chunk, obsSimIdx, *discBuf, m, &forLogN, &forBank, &(*sumDiscFx)[m], &(*sumDiscBank)[m]);
        }

        void ExtractMultiCcyChunkCsaFx(const MultiCcyPathChunk_& chunk,
                                       const Vector_<size_t>& obsSimIdx,
                                       const Vector_<std::optional<size_t>>& csaForeignIdx,
                                       Vector_<Vector_<>>* csaFxBufs,
                                       Vector_<const Vector_<>*>* csaFxPtrs) {
            const size_t nObs = obsSimIdx.size();
            for (size_t g = 0; g < csaForeignIdx.size(); ++g) {
                if (!csaForeignIdx[g].has_value()) {
                    (*csaFxPtrs)[g] = nullptr;
                    continue;
                }
                const size_t m = *csaForeignIdx[g];
                (*csaFxBufs)[g].Resize(chunk.pathCount_ * nObs);
                for (size_t p = 0; p < chunk.pathCount_; ++p)
                    for (size_t o = 0; o < nObs; ++o)
                        (*csaFxBufs)[g][p * nObs + o] = chunk.FxSpot(m, p, obsSimIdx[o]);
                (*csaFxPtrs)[g] = &(*csaFxBufs)[g];
            }
        }

        Vector_<std::optional<Date_>> InferMultiCcyGroupMaturities(const Vector_<NettingSetGrouping_>& groupings,
                                                                   const Vector_<MultiCcyXvaTrade_>& trades) {
            Vector_<std::optional<Date_>> out(groupings.size(), std::nullopt);
            for (size_t g = 0; g < groupings.size(); ++g) {
                for (const size_t idx : groupings[g].tradeIndices_) {
                    const auto d = InferMultiCcyTradeFinalMaturity(trades[idx]);
                    if (d.has_value() && (!out[g].has_value() || *d > *out[g]))
                        out[g] = *d;
                }
            }
            return out;
        }

        bool HasDistinctMultiCcyMarginBoundary(const StreamingXvaAggregator_& aggregator, PaymentBoundary_ boundary) {
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (csa != nullptr && csa->marginCallBoundary_ != boundary)
                    return true;
            }
            return false;
        }

        Vector_<std::optional<size_t>> MapMultiCcyCsaForeignIndices(const MultiCcyPathEngine_& engine, const StreamingXvaAggregator_& aggregator) {
            Vector_<std::optional<size_t>> out(aggregator.NumNettingSets(), std::nullopt);
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (csa != nullptr && !csa->collateralCcy_.empty() && csa->collateralCcy_ != engine.DomesticCurrency()) {
                    const size_t cIdx = engine.CurrencyIndex(csa->collateralCcy_);
                    REQUIRE(cIdx > 0, "InvalidMultiCcyCsa: CSA collateralCcy must be domestic or a configured foreign currency");
                    out[g] = cIdx - 1;
                }
            }
            return out;
        }
        void CollectResettingDates(const Vector_<XccyResettingCouponSpec_>& coupons, const Date_& valDate, Vector_<Date_>* dates) {
            for (const auto& rc : coupons) {
                if (rc.fxResetDate_ > valDate)
                    dates->push_back(rc.fxResetDate_);
                if (!rc.isPrincipalExchange_ && rc.isFloating_ && rc.fixingDate_ > valDate)
                    dates->push_back(rc.fixingDate_);
            }
        }

        void BuildCurrencyLegRevaluators(const MultiCcyPathEngine_& engine,
                                         const Vector_<MultiCcyXvaTrade_>& trades,
                                         const Vector_<Date_>& obsDates,
                                         PaymentBoundary_ boundary,
                                         bool needMargin,
                                         Vector_<std::optional<CurrencyLegRevaluator_>>* ccyRevals,
                                         Vector_<std::optional<CurrencyLegRevaluator_>>* ccyMarginRevals) {
            const size_t nCcy = engine.NumCurrencies();
            Vector_<Vector_<std::pair<size_t, const XvaTrade_*>>> legsByCcy(nCcy);
            for (size_t t = 0; t < trades.size(); ++t)
                for (const auto& [ccy, leg] : trades[t].currencyLegs_)
                    legsByCcy[engine.CurrencyIndex(ccy)].push_back({t, &leg});
            ccyRevals->Resize(nCcy);
            ccyMarginRevals->Resize(nCcy);
            for (size_t c = 0; c < nCcy; ++c) {
                if (legsByCcy[c].empty())
                    continue;
                (*ccyRevals)[c].emplace(engine, c, legsByCcy[c], obsDates, boundary);
                if (needMargin)
                    (*ccyMarginRevals)[c].emplace(engine, c, legsByCcy[c], obsDates, PaymentBoundary_::Value_::PostPayment);
            }
        }
    } // namespace

    struct MultiCcyPathEngine_::Detail_ {
        static void FillCurrencyStep(const MultiCcyPathEngine_& self, size_t c, double from, double to, double fxVol, Step_* step) {
            const auto& kernel = self.kernels_[c];
            const auto& meta = self.currencies_[c];
            const auto meanFrom = self.DiscountedStateMean(c, from);
            const size_t nf = meta.numFactors_;
            step->loadings_[c] = kernel.GaussianBondLoading(from, to);
            const auto g = kernel.FactorVolatilities(from);
            step->stateVols_[c].Resize(nf);
            step->halfLoadVols_[c].Resize(nf);
            step->quantoDrifts_[c] = Vector_<>(nf, 0.0);
            for (size_t i = 0; i < nf; ++i) {
                step->stateVols_[c][i] = g[i] * step->sqrtDt_;
                step->halfLoadVols_[c][i] = 0.5 * step->loadings_[c][i] * step->stateVols_[c][i];
                if (c > 0) {
                    const double corr = self.jointCorr_(static_cast<int>(meta.globalRateOffset_ + i), static_cast<int>(meta.globalFxIdx_));
                    step->quantoDrifts_[c][i] = -g[i] * corr * fxVol * step->dt_;
                }
            }
            const double halfVar = Quadratic(step->halfLoadVols_[c], kernel.FactorCorrelations());
            step->rateDrifts_[c] = kernel.InitialLogDiscount(from) - kernel.InitialLogDiscount(to) - Dot(step->loadings_[c], meanFrom) +
                                   0.5 * Quadratic(step->loadings_[c], kernel.GaussianVariance(from)) + (2.0 / 3.0) * halfVar;
        }

        static Step_ BuildStep(const MultiCcyPathEngine_& self,
                               size_t k,
                               const Vector_<size_t>& offVec) {
            const size_t nCcy = self.currencies_.size();
            const double from = self.simTimes_[k - 1], to = self.simTimes_[k], dt = to - from, sqrtDt = std::sqrt(dt);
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
                step.fxVols_[m] =
                    LookupPiecewiseRight(self.currencies_[m + 1].fxVolKnotDates_, self.currencies_[m + 1].fxVolValues_, self.simDates_[k - 1]);
            for (size_t c = 0; c < nCcy; ++c)
                FillCurrencyStep(self, c, from, to, c > 0 ? step.fxVols_[c - 1] : 0.0, &step);
            step.bridgeLower_ = BuildBridgeLowerCholesky(step.halfLoadVols_, offVec, self.jointCorr_);
            return step;
        }

        static ScenarioIdentity_ BuildIdentity(const MultiCcyGsrFxModel_& model,
                                               const Vector_<CurrencyMeta_>& currencies,
                                               const Vector_<Date_>& simDates,
                                               const XvaSimulationSettings_& settings,
                                               PaymentBoundary_ boundary) {
            std::ostringstream digest, rsgTag;
            digest << "MultiCcyGsrFx:" << model.name_ << ":" << currencies[0].currency_;
            for (size_t m = 1; m < currencies.size(); ++m)
                digest << "+" << currencies[m].currency_ << "@" << currencies[m].fxSpot_;
            rsgTag << LowerAscii(settings.rsg_) << ":seed=" << settings.seed_;
            return {String_(digest.str()), currencies[0].currency_, simDates, String_(rsgTag.str()), settings.pathOffset_, settings.nPaths_,
                    boundary};
        }

        static void InitPathOrigin(const Vector_<CurrencyMeta_>& currencies, size_t p, size_t nDates, MultiCcyPathChunk_* chunk) {
            for (size_t c = 0; c < currencies.size(); ++c) {
                std::fill_n(chunk->currencyChunks_[c].MutableState(p, 0), currencies[c].numFactors_, 0.0);
                chunk->currencyChunks_[c].logNumeraires_[p * nDates] = 0.0;
                if (c > 0)
                    chunk->fxSpots_[c - 1][p * nDates] = std::log(currencies[c].fxSpot_);
            }
        }

        static void AdvanceStepCurrencies(const Vector_<CurrencyMeta_>& currencies,
                                          const Step_& step,
                                          size_t p,
                                          size_t k,
                                          size_t nDates,
                                          const Vector_<>& endCorrelated,
                                          const Vector_<>& bridgeCorrelated,
                                          Vector_<>* dLogN,
                                          MultiCcyPathChunk_* chunk) {
            for (size_t c = 0; c < currencies.size(); ++c) {
                const double* prevSt = chunk->currencyChunks_[c].State(p, k - 1);
                double* nextSt = chunk->currencyChunks_[c].MutableState(p, k);
                double incLogN = step.rateDrifts_[c] + bridgeCorrelated[c];
                for (size_t i = 0; i < currencies[c].numFactors_; ++i) {
                    const double dx = step.quantoDrifts_[c][i] + step.stateVols_[c][i] * endCorrelated[currencies[c].globalRateOffset_ + i];
                    incLogN += step.loadings_[c][i] * (prevSt[i] + 0.5 * dx);
                    nextSt[i] = prevSt[i] + dx;
                }
                (*dLogN)[c] = incLogN;
                chunk->currencyChunks_[c].logNumeraires_[p * nDates + k] = chunk->currencyChunks_[c].logNumeraires_[p * nDates + k - 1] + incLogN;
                if (c > 0) {
                    const double sigX = step.fxVols_[c - 1];
                    const double dLogFx =
                        (*dLogN)[0] - incLogN - 0.5 * sigX * sigX * step.dt_ + sigX * step.sqrtDt_ * endCorrelated[currencies[c].globalFxIdx_];
                    chunk->fxSpots_[c - 1][p * nDates + k] = chunk->fxSpots_[c - 1][p * nDates + k - 1] + dLogFx;
                }
            }
        }

        static void ResizeChunkStorage(const Vector_<CurrencyMeta_>& currencies,
                                       size_t pathOffset,
                                       size_t chunkPaths,
                                       size_t nDates,
                                       MultiCcyPathChunk_* chunk) {
            const size_t nCcy = currencies.size();
            chunk->pathOffset_ = pathOffset;
            chunk->pathCount_ = chunkPaths;
            chunk->numDates_ = nDates;
            chunk->currencyChunks_.Resize(nCcy);
            for (size_t c = 0; c < nCcy; ++c)
                chunk->currencyChunks_[c].Resize(pathOffset, chunkPaths, currencies[c].numFactors_, nDates);
            chunk->fxSpots_.Resize(nCcy - 1);
            for (size_t m = 0; m + 1 < nCcy; ++m)
                chunk->fxSpots_[m].Resize(chunkPaths * nDates);
        }

        static void AdvanceOneMultiCcyPath(const MultiCcyPathEngine_& self,
                                           size_t p,
                                           const double* normPtr,
                                           Vector_<>* endCorrelated,
                                           Vector_<>* bridgeCorrelated,
                                           Vector_<>* dLogN,
                                           MultiCcyPathChunk_* chunk) {
            const size_t nCcy = self.currencies_.size();
            const size_t nDates = self.simDates_.size();
            InitPathOrigin(self.currencies_, p, nDates, chunk);
            size_t slot = 0;
            for (size_t k = 1; k < nDates; ++k) {
                const auto& step = self.steps_[k];
                MultiplyLowerTriangular(self.endCorrLower_, normPtr + slot, endCorrelated);
                MultiplyLowerTriangular(step.bridgeLower_, normPtr + slot + self.totalEndFactors_, bridgeCorrelated);
                slot += self.totalEndFactors_ + nCcy;
                AdvanceStepCurrencies(self.currencies_, step, p, k, nDates, *endCorrelated, *bridgeCorrelated, dLogN, chunk);
            }
        }

        static void FillMultiCcyPackedPaths(const MultiCcyPathEngine_& self,
                                            Random_* gen,
                                            size_t dim,
                                            size_t fullPacks,
                                            Vector_<>* normals,
                                            Vector_<>* endCorrelated,
                                            Vector_<>* bridgeCorrelated,
                                            Vector_<>* dLogN,
                                            MultiCcyPathChunk_* chunk) {
            constexpr size_t LANES = 4;
            constexpr size_t TILE_PACKS = 16;
            std::vector<AAD::Jit::Pack_> tile(std::min(TILE_PACKS, fullPacks) * dim);
            for (size_t done = 0; done < fullPacks; done += TILE_PACKS) {
                const size_t packs = std::min(TILE_PACKS, fullPacks - done);
                FillSimdNormalsTile(gen, dim, packs, normals, &tile);
                for (size_t pk = 0; pk < packs; ++pk) {
                    for (size_t l = 0; l < LANES; ++l) {
                        for (size_t d = 0; d < dim; ++d)
                            (*normals)[d] = tile[pk * dim + d][l];
                        AdvanceOneMultiCcyPath(self, (done + pk) * LANES + l, normals->data(), endCorrelated, bridgeCorrelated, dLogN, chunk);
                    }
                }
            }
        }
    };

    MultiCcyPathEngine_::MultiCcyPathEngine_(const MultiCcyGsrFxModel_& model,
                                             const Vector_<Date_>& requiredDates,
                                             const XvaSimulationSettings_& settings,
                                             PaymentBoundary_ boundary)
        : jointCorr_(model.jointCorrelation_), settings_(settings) {
        model.Validate();
        REQUIRE(settings_.nPaths_ > 0 && settings_.chunkSize_ > 0, "InvalidXvaSimulationSettings: nPaths and chunkSize must be positive");
        REQUIRE(!requiredDates.empty(), "InvalidMultiCcyPathEngine: requiredDates must be non-empty");

        kernels_.push_back(MakeKernelFromModel(model.domesticModel_, {}));
        evaluationDate_ = *kernels_[0].EvaluationDate();
        currencies_.push_back({kernels_[0].Currency(), kernels_[0].NumFactors(), 0, 0, 1.0, {}, {}});
        currencyIndex_[currencies_[0].currency_] = 0;
        size_t offset = currencies_[0].numFactors_;
        Vector_<size_t> nfVec{currencies_[0].numFactors_}, offVec{0};
        Vector_<Vector_<Date_>> fxVolDatesByCcy{{}};

        for (size_t m = 0; m < model.foreignCurrencies_.size(); ++m) {
            const auto& fc = model.foreignCurrencies_[m];
            kernels_.push_back(MakeKernelFromModel(fc.ratesModel_, fc.xccyBasisLogDf_));
            const size_t nf = kernels_.back().NumFactors();
            currencies_.push_back({fc.currency_, nf, offset, offset + nf, fc.fxSpot_, fc.fxVolKnotDates_, fc.fxVolValues_});
            currencyIndex_[fc.currency_] = m + 1;
            nfVec.push_back(nf);
            offVec.push_back(offset);
            fxVolDatesByCcy.push_back(fc.fxVolKnotDates_);
            offset += nf + 1;
        }
        totalEndFactors_ = offset;
        VerifyIntraCcyCorrelations(kernels_, nfVec, offVec, jointCorr_);
        endCorrLower_ = AAD::CovarianceFactor(jointCorr_);

        simDates_ = BuildMultiCcySimDates(evaluationDate_, requiredDates, kernels_, fxVolDatesByCcy);
        simTimes_.Resize(simDates_.size());
        for (size_t i = 0; i < simDates_.size(); ++i)
            simTimes_[i] = (simDates_[i] - evaluationDate_) / DAYS_PER_YEAR;

        steps_.Resize(simDates_.size());
        for (size_t k = 1; k < simDates_.size(); ++k)
            steps_[k] = Detail_::BuildStep(*this, k, offVec);
        identity_ = Detail_::BuildIdentity(model, currencies_, simDates_, settings_, boundary);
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
        if (tReset <= tObs || std::all_of(domLoading.begin(), domLoading.end(), [](double v) { return std::abs(v) <= 1e-18; }))
            return 0.0;
        const size_t fCcy = foreignIdx + 1;
        Vector_<> knots{tObs, tReset};
        for (double t : simTimes_)
            if (tObs < t && t < tReset)
                knots.push_back(t);
        std::sort(knots.begin(), knots.end());
        knots.erase(std::unique(knots.begin(), knots.end()), knots.end());

        double integral = 0.0;
        for (size_t k = 1; k < knots.size(); ++k) {
            const Date_ aDate = evaluationDate_.AddDays(static_cast<int>(std::llround(knots[k - 1] * DAYS_PER_YEAR)));
            const double sigX = LookupPiecewiseRight(currencies_[fCcy].fxVolKnotDates_, currencies_[fCcy].fxVolValues_, aDate);
            integral += ComputeResetQuantoPiece(kernels_[0], kernels_[fCcy], jointCorr_, currencies_[fCcy].globalRateOffset_,
                                                static_cast<int>(currencies_[fCcy].globalFxIdx_), knots[k - 1], knots[k], tReset, sigX, domLoading);
        }
        return integral;
    }

    void MultiCcyPathEngine_::GenerateChunk(size_t localPathOffset, size_t chunkPaths, MultiCcyPathChunk_* chunk) const {
        REQUIRE(chunk != nullptr, "InvalidMultiCcyPathChunk: null chunk output");
        const size_t nCcy = currencies_.size();
        const size_t nDates = simDates_.size();
        Detail_::ResizeChunkStorage(currencies_, settings_.pathOffset_ + localPathOffset, chunkPaths, nDates, chunk);

        const size_t dim = SimDim();
        auto gen = dim > 0 ? CreateMultiCcyGenerator(settings_, dim, chunk->pathOffset_) : nullptr;
        Vector_<> normals(dim), endCorrelated(totalEndFactors_), bridgeCorrelated(nCcy), dLogN(nCcy);
        const size_t fullPacks = (gen != nullptr) ? (chunkPaths / 4) : 0;
        if (fullPacks > 0)
            Detail_::FillMultiCcyPackedPaths(*this, gen.get(), dim, fullPacks, &normals, &endCorrelated, &bridgeCorrelated, &dLogN, chunk);
        for (size_t p = fullPacks * 4; p < chunkPaths; ++p) {
            if (gen)
                gen->FillNormal(&normals);
            Detail_::AdvanceOneMultiCcyPath(*this, p, normals.data(), &endCorrelated, &bridgeCorrelated, &dLogN, chunk);
        }
        for (size_t m = 0; m + 1 < nCcy; ++m)
            BatchExp(chunk->fxSpots_[m].data(), chunk->fxSpots_[m].data(), chunkPaths * nDates);
    }

    Vector_<Date_> CollectRequiredMultiCcyDates(const Vector_<MultiCcyXvaTrade_>& trades,
                                                const Vector_<Date_>& observationDates,
                                                const Date_& valuationDate) {
        Vector_<Date_> dates{valuationDate};
        dates.Append(observationDates);
        for (const auto& tr : trades) {
            for (const auto& [ccy, leg] : tr.currencyLegs_)
                CollectSingleCcyFixingDates(leg, valuationDate, &dates);
            CollectResettingDates(tr.resettingDomesticCoupons_, valuationDate, &dates);
        }
        std::sort(dates.begin(), dates.end());
        dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
        return dates;
    }

    namespace {
        struct MultiCcyRunContext_ {
            const MultiCcyPathEngine_& engine_;
            const Vector_<std::optional<CurrencyLegRevaluator_>>& ccyRevals_;
            const Vector_<std::optional<CurrencyLegRevaluator_>>& ccyMarginRevals_;
            const CrossCcyRevaluator_& crossReval_;
            const std::optional<CrossCcyRevaluator_>& crossMarginReval_;
            const Vector_<size_t>& obsSimIdx_;
            const Vector_<std::optional<size_t>>& csaForeignIdx_;
            size_t nObs_ = 0;
            size_t nTrades_ = 0;
            bool needMargin_ = false;
            bool trackDiag_ = false;

            void RunChunk(size_t offset,
                          size_t batch,
                          StreamingXvaAggregator_* target,
                          Vector_<Vector_<>>* fxSum,
                          Vector_<Vector_<>>* bankSum) const {
                MultiCcyPathChunk_ chunk;
                Vector_<> mtmBuf, marginMtmBuf, discBuf;
                Vector_<Vector_<>> csaFxBufs(target->NumNettingSets());
                Vector_<const Vector_<>*> csaFxPtrs(target->NumNettingSets(), nullptr);
                engine_.GenerateChunk(offset, batch, &chunk);
                AccumulateMultiCcyChunkMtm(ccyRevals_, crossReval_, chunk, nObs_, nTrades_, &mtmBuf);
                if (needMargin_)
                    AccumulateMultiCcyChunkMtm(ccyMarginRevals_, *crossMarginReval_, chunk, nObs_, nTrades_, &marginMtmBuf);
                ExtractMultiCcyChunkDiscountsAndDiag(chunk, obsSimIdx_, trackDiag_, &discBuf, fxSum, bankSum);
                ExtractMultiCcyChunkCsaFx(chunk, obsSimIdx_, csaForeignIdx_, &csaFxBufs, &csaFxPtrs);
                target->ConsumeChunk(batch, nTrades_, mtmBuf, needMargin_ ? marginMtmBuf : mtmBuf, discBuf, csaFxPtrs);
            }
        };

        void MergeMultiCcyDiagVectors(const Vector_<Vector_<>>& srcFx,
                                      const Vector_<Vector_<>>& srcBank,
                                      Vector_<Vector_<>>* dstFx,
                                      Vector_<Vector_<>>* dstBank) {
            for (size_t m = 0; m < dstFx->size(); ++m)
                for (size_t o = 0; o < (*dstFx)[m].size(); ++o) {
                    (*dstFx)[m][o] += srcFx[m][o];
                    (*dstBank)[m][o] += srcBank[m][o];
                }
        }

        void ExecuteMultiCcyChunks(const MultiCcyRunContext_& ctx,
                                   const XvaEvaluationConfig_& config,
                                   const Vector_<NettingSetGrouping_>& groupings,
                                   const Vector_<std::optional<Date_>>& inferredMat,
                                   size_t nFor,
                                   StreamingXvaAggregator_* aggregator,
                                   Vector_<Vector_<>>* sumDiscFx,
                                   Vector_<Vector_<>>* sumDiscBank) {
            const size_t totalPaths = config.simulation_.nPaths_;
            const size_t targetChunks = std::max<size_t>(1, 4 * ThreadPool_::GetInstance()->NumThreads());
            const size_t workChunk = ShouldUseXvaParallel(totalPaths / 256)
                                         ? std::min(config.simulation_.chunkSize_,
                                                    std::max<size_t>(256, ((totalPaths + targetChunks - 1) / targetChunks + 63) & ~size_t(63)))
                                         : config.simulation_.chunkSize_;
            const size_t nChunks = (totalPaths + workChunk - 1) / workChunk;
            if (!ShouldUseXvaParallel(nChunks)) {
                for (size_t offset = 0; offset < totalPaths; offset += workChunk)
                    ctx.RunChunk(offset, std::min(workChunk, totalPaths - offset), aggregator, sumDiscFx, sumDiscBank);
                return;
            }
            std::vector<std::unique_ptr<StreamingXvaAggregator_>> parts(nChunks);
            std::vector<Vector_<Vector_<>>> partFx(nChunks, Vector_<Vector_<>>(nFor, Vector_<>(ctx.nObs_, 0.0)));
            std::vector<Vector_<Vector_<>>> partBank(nChunks, Vector_<Vector_<>>(nFor, Vector_<>(ctx.nObs_, 0.0)));
            ThreadPool_::GetInstance()->ParallelFor(
                nChunks,
                [&](size_t begin, size_t end) {
                    for (size_t c = begin; c < end; ++c) {
                        const size_t offset = c * workChunk;
                        const size_t batch = std::min(workChunk, totalPaths - offset);
                        parts[c] = std::make_unique<StreamingXvaAggregator_>(config, groupings, batch, ctx.nTrades_, inferredMat, totalPaths);
                        ctx.RunChunk(offset, batch, parts[c].get(), &partFx[c], &partBank[c]);
                    }
                },
                1U);
            for (size_t c = 0; c < nChunks; ++c) {
                aggregator->MergeFrom(*parts[c], c * workChunk);
                if (ctx.trackDiag_)
                    MergeMultiCcyDiagVectors(partFx[c], partBank[c], sumDiscFx, sumDiscBank);
            }
        }
    } // namespace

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

        Vector_<String_> tradeIds, nettingSetIds;
        for (const auto& tr : trades) {
            tradeIds.push_back(tr.tradeId_);
            nettingSetIds.push_back(tr.nettingSetId_);
        }
        const auto groupings = BuildNettingSetGroupings(tradeIds, nettingSetIds);
        const auto inferredMat = InferMultiCcyGroupMaturities(groupings, trades);
        const MultiCcyPathEngine_ engine(model, CollectRequiredMultiCcyDates(trades, obsDates, valDate), config.simulation_, config.paymentBoundary_);
        StreamingXvaAggregator_ aggregator(config, groupings, config.simulation_.nPaths_, nTrades, inferredMat);
        const bool needMargin = HasDistinctMultiCcyMarginBoundary(aggregator, config.paymentBoundary_);

        Vector_<std::optional<CurrencyLegRevaluator_>> ccyRevals, ccyMarginRevals;
        BuildCurrencyLegRevaluators(engine, trades, obsDates, config.paymentBoundary_, needMargin, &ccyRevals, &ccyMarginRevals);
        const CrossCcyRevaluator_ crossReval(engine, trades, obsDates, config.paymentBoundary_);
        std::optional<CrossCcyRevaluator_> crossMarginReval;
        if (needMargin)
            crossMarginReval.emplace(engine, trades, obsDates, PaymentBoundary_::Value_::PostPayment);

        const auto csaForeignIdx = MapMultiCcyCsaForeignIndices(engine, aggregator);
        Vector_<size_t> obsSimIdx(nObs);
        for (size_t o = 0; o < nObs; ++o)
            obsSimIdx[o] = engine.DateIndex(obsDates[o]);

        const size_t nFor = engine.NumCurrencies() > 0 ? engine.NumCurrencies() - 1 : 0;
        Vector_<Vector_<>> sumDiscFx(nFor, Vector_<>(nObs, 0.0)), sumDiscBank(nFor, Vector_<>(nObs, 0.0));
        const MultiCcyRunContext_ ctx{engine, ccyRevals, ccyMarginRevals, crossReval, crossMarginReval, obsSimIdx, csaForeignIdx, nObs, nTrades,
                                      needMargin, diagnostics != nullptr};
        ExecuteMultiCcyChunks(ctx, config, groupings, inferredMat, nFor, &aggregator, &sumDiscFx, &sumDiscBank);
        PopulateMultiCcyDiagnostics(engine, obsDates, config.simulation_.nPaths_, sumDiscFx, sumDiscBank, diagnostics);
        return aggregator.Finalize(engine.Identity(), tradeIds);
    }
} // namespace Dal::Xva
