#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double Bilinear(const Vector_<>& lhs, const Matrix_<>& m, const Vector_<>& rhs) {
            double result = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    result += lhs[static_cast<size_t>(i)] * m(i, j) * rhs[static_cast<size_t>(j)];
            return result;
        }

        Vector_<> DiffVectors(const Vector_<>& lhs, const Vector_<>& rhs) {
            Vector_<> out(lhs.size(), 0.0);
            for (size_t i = 0; i < lhs.size(); ++i)
                out[i] = lhs[i] - rhs[i];
            return out;
        }

        PreparedBond_ CombineBondRatioAndPayment(const PreparedBond_& startBond,
                                                 const PreparedBond_& endBond,
                                                 const PreparedBond_& payBond,
                                                 double extraLogFactor) {
            const size_t n = payBond.loading_.size();
            PreparedBond_ combined;
            combined.loading_.Resize(n);
            for (size_t i = 0; i < n; ++i)
                combined.loading_[i] = startBond.loading_[i] - endBond.loading_[i] + payBond.loading_[i];
            combined.intercept_ = startBond.intercept_ - endBond.intercept_ + payBond.intercept_ + extraLogFactor;
            return combined;
        }

        bool AreOisObservationsContiguous(const Vector_<OisObservationInput_>& observations) {
            for (size_t k = 0; k < observations.size(); ++k) {
                const auto& obs = observations[k];
                if (obs.historicalFixing_.has_value() || std::abs(obs.compoundingAccrual_ - obs.rateAccrual_) > 1e-12)
                    return false;
                if (k > 0 && obs.rateStart_ != observations[k - 1].rateEnd_)
                    return false;
            }
            return true;
        }

        bool CanUseBankAccountTelescoping(const OisCouponSpec_& coupon, const Date_& valuationDate) {
            if (!coupon.useBankAccountTelescoping_ || coupon.observations_.empty() || coupon.accrualStart_ < valuationDate)
                return false;
            if (coupon.observations_.front().rateStart_ != coupon.accrualStart_ || coupon.observations_.back().rateEnd_ != coupon.accrualEnd_)
                return false;
            return AreOisObservationsContiguous(coupon.observations_);
        }

        double ComputeContiguousOisDelayConvexity(const GsrPathEngine_& engine,
                                                  double tObs,
                                                  double tStart,
                                                  double tEnd,
                                                  double tPay) {
            if (std::abs(tPay - tEnd) <= 1e-12 || tEnd <= tStart)
                return 0.0;
            // Exact continuous-time single-curve convexity for E_t^{T_p}[N(E)/N(u)] when T_p != E:
            //   -B(u, E)^T V(t, u) B(E, T_p) - int_u^E B(v, E)^T C(v) B(E, T_p) dv
            // Approximated to sub-1e-12 via Gauss-Legendre / midpoint over the piecewise knots inside [u, E].
            const auto bEndPay = engine.BondLoading(tEnd, tPay);
            double gamma = 0.0;
            if (tStart > tObs) {
                const auto bStartEnd = engine.BondLoading(tStart, tEnd);
                const auto vObsStart = engine.StateVariance(tObs, tStart);
                gamma -= Bilinear(bStartEnd, vObsStart, bEndPay);
            }
            // Integrate over sub-intervals inside [tStart, tEnd] splitting at all simulation grid dates.
            Vector_<> subTimes{tStart, tEnd};
            for (const double s : engine.SimTimes())
                if (tStart < s && s < tEnd)
                    subTimes.push_back(s);
            std::sort(subTimes.begin(), subTimes.end());
            subTimes.erase(std::unique(subTimes.begin(), subTimes.end()), subTimes.end());
            for (size_t i = 1; i < subTimes.size(); ++i) {
                const double a = subTimes[i - 1];
                const double b = subTimes[i];
                const double mid = 0.5 * (a + b);
                const auto bMidEnd = engine.BondLoading(mid, tEnd);
                const auto vSub = engine.StateVariance(a, b);
                gamma -= Bilinear(bMidEnd, vSub, bEndPay);
            }
            return gamma;
        }
        void CollectOisSimulationDates(const OisCouponSpec_& ois, const Date_& valuationDate, Vector_<Date_>* dates) {
            if (CanUseBankAccountTelescoping(ois, valuationDate)) {
                if (ois.accrualStart_ > valuationDate)
                    dates->push_back(ois.accrualStart_);
                if (ois.accrualEnd_ > valuationDate)
                    dates->push_back(ois.accrualEnd_);
                return;
            }
            for (const auto& obs : ois.observations_)
                if (obs.rateStart_ > valuationDate && !obs.historicalFixing_.has_value())
                    dates->push_back(obs.rateStart_);
        }

        double ForwardDelayConvexity(const GsrPathEngine_& engine,
                                     double tObs,
                                     const Date_& fixingDate,
                                     const Date_& start,
                                     const Date_& end,
                                     const Date_& pay) {
            const double tFix = engine.Time(fixingDate);
            const auto bStartEnd = engine.BondLoading(engine.Time(start), engine.Time(end));
            const auto bFixEnd = engine.BondLoading(tFix, engine.Time(end));
            const auto bFixPay = engine.BondLoading(tFix, engine.Time(pay));
            return Bilinear(bStartEnd, engine.StateVariance(tObs, tFix), DiffVectors(bFixEnd, bFixPay));
        }

        struct ResolvedFixing_ {
            bool hasKnownRate_ = false;
            double knownRate_ = 0.0;
            size_t fixingSimDateIdx_ = 0;
            PreparedBond_ fixStartBond_;
            PreparedBond_ fixEndBond_;
        };

        ResolvedFixing_ ResolveFixingSource(const GsrPathEngine_& engine,
                                            const Date_& fixingDate,
                                            const Date_& accrualStart,
                                            const Date_& accrualEnd,
                                            double accrual,
                                            double scale,
                                            const std::optional<double>& historicalFixing,
                                            const char* label) {
            ResolvedFixing_ out;
            const Date_ valDate = engine.EvaluationDate();
            if (historicalFixing.has_value()) {
                out.hasKnownRate_ = true;
                out.knownRate_ = *historicalFixing;
            } else if (fixingDate < valDate) {
                THROW(String_("MissingHistoricalFixing: ") + label + " fixing date precedes valuation date without historical fixing");
            } else if (fixingDate == valDate) {
                out.hasKnownRate_ = true;
                out.knownRate_ = (scale * engine.InitialDiscount(accrualStart) / engine.InitialDiscount(accrualEnd) - 1.0) / accrual;
            } else {
                out.fixingSimDateIdx_ = engine.DateIndex(fixingDate);
                out.fixStartBond_ = engine.PrepareBond(fixingDate, accrualStart);
                out.fixEndBond_ = engine.PrepareBond(fixingDate, accrualEnd);
            }
            return out;
        }

        struct UnobservedOisRow_ {
            Date_ rateStart_, rateEnd_;
            double tStart_, tEnd_, weight_;
        };

        double ComputeDiscreteOisGamma(const GsrPathEngine_& engine, double tObs, double tPay, const Vector_<UnobservedOisRow_>& unobserved) {
            const size_t nFactors = engine.NumFactors();
            const size_t m = unobserved.size();
            Vector_<Vector_<>> weightedLoadings(m);
            for (size_t k = 0; k < m; ++k) {
                weightedLoadings[k] = engine.BondLoading(unobserved[k].tStart_, unobserved[k].tEnd_);
                for (double& x : weightedLoadings[k])
                    x *= unobserved[k].weight_;
            }
            Vector_<> suffix(nFactors, 0.0);
            double gamma = 0.0;
            for (size_t k = m; k-- > 0;) {
                const auto vObsSk = engine.StateVariance(tObs, unobserved[k].tStart_);
                const auto bRow = engine.BondLoading(unobserved[k].tStart_, unobserved[k].tEnd_);
                const double w = unobserved[k].weight_;
                gamma += 0.5 * (w + w * w) * Bilinear(bRow, vObsSk, bRow);
                gamma -= w * Bilinear(bRow, vObsSk, engine.BondLoading(unobserved[k].tStart_, tPay));
                if (k + 1 < m)
                    gamma += Bilinear(weightedLoadings[k], vObsSk, suffix);
                for (size_t f = 0; f < nFactors; ++f)
                    suffix[f] += weightedLoadings[k][f];
            }
            return gamma;
        }

        PreparedBond_ BuildDiscreteOisTailBond(const GsrPathEngine_& engine,
                                               const Date_& obsDate,
                                               double tObs,
                                               const Date_& paymentDate,
                                               const PreparedBond_& payBond,
                                               Vector_<UnobservedOisRow_>* unobserved) {
            if (unobserved->empty())
                return payBond;
            std::sort(unobserved->begin(), unobserved->end(), [](const auto& a, const auto& b) {
                return a.tStart_ != b.tStart_ ? a.tStart_ < b.tStart_ : a.tEnd_ < b.tEnd_;
            });
            PreparedBond_ tail = payBond;
            tail.intercept_ += ComputeDiscreteOisGamma(engine, tObs, engine.Time(paymentDate), *unobserved);
            for (const auto& row : *unobserved) {
                const auto bStart = engine.PrepareBond(obsDate, row.rateStart_);
                const auto bEnd = engine.PrepareBond(obsDate, row.rateEnd_);
                tail.intercept_ += row.weight_ * (bStart.intercept_ - bEnd.intercept_);
                for (size_t f = 0; f < engine.NumFactors(); ++f)
                    tail.loading_[f] += row.weight_ * (bStart.loading_[f] - bEnd.loading_[f]);
            }
            return tail;
        }

        bool IsLinearCashflowAlive(const Date_& paymentDate, const Date_& obsDate, PaymentBoundary_ boundary) {
            return boundary == PaymentBoundary_::Value_::PrePayment ? paymentDate >= obsDate : paymentDate > obsDate;
        }

        double EvalLinearFixedRate(const GsrPathChunk_& chunk,
                                   size_t p,
                                   bool hasKnown,
                                   double known,
                                   size_t fixIdx,
                                   const PreparedBond_& bStart,
                                   const PreparedBond_& bEnd,
                                   double scale,
                                   double accrual) {
            if (hasKnown)
                return known;
            const double* fixState = chunk.State(p, fixIdx);
            return (scale * GsrPathEngine_::EvaluateBond(bStart, fixState) / GsrPathEngine_::EvaluateBond(bEnd, fixState) - 1.0) / accrual;
        }
        void ValidateFixingCouponDates(const Date_& fix, const Date_& start, const Date_& end, const Date_& pay, const char* errPrefix) {
            REQUIRE(fix.IsValid() && start.IsValid() && end.IsValid() && pay.IsValid(), String_(errPrefix) + ": invalid dates");
            REQUIRE(fix <= start && start < end, String_(errPrefix) + ": require fixingDate <= accrualStart < accrualEnd");
        }

        double ValidateAndSumOisAccrual(const OisCouponSpec_& ois) {
            REQUIRE(ois.accrualStart_.IsValid() && ois.accrualEnd_.IsValid() && ois.paymentDate_.IsValid(), "InvalidOisCouponSpec: invalid dates");
            REQUIRE(ois.accrualStart_ < ois.accrualEnd_ && !ois.observations_.empty(),
                    "InvalidOisCouponSpec: require accrualStart < accrualEnd and non-empty observations");
            double totalAccrual = 0.0;
            for (const auto& obs : ois.observations_) {
                REQUIRE(obs.rateStart_.IsValid() && obs.rateEnd_.IsValid() && obs.rateStart_ < obs.rateEnd_,
                        "InvalidOisObservation: invalid rate dates");
                REQUIRE(obs.rateAccrual_ > 0.0 && obs.compoundingAccrual_ > 0.0, "InvalidOisObservation: accruals must be positive");
                totalAccrual += obs.compoundingAccrual_;
            }
            return totalAccrual;
        }
    } // namespace

    struct LinearRevaluator_::Detail_ {
        static void ClassifyOisObservation(const GsrPathEngine_& engine,
                                           const OisObservationInput_& obs,
                                           const Date_& obsDate,
                                           const Date_& valDate,
                                           PreparedOisAtObs_* entry,
                                           Vector_<UnobservedOisRow_>* unobserved) {
            if (obs.rateStart_ > obsDate) {
                unobserved->push_back({obs.rateStart_, obs.rateEnd_, engine.Time(obs.rateStart_), engine.Time(obs.rateEnd_),
                                       obs.compoundingAccrual_ / obs.rateAccrual_});
            } else if (obs.historicalFixing_.has_value()) {
                entry->historicalFactor_ *= 1.0 + obs.compoundingAccrual_ * (*obs.historicalFixing_);
            } else if (obs.rateStart_ < valDate) {
                THROW("MissingHistoricalFixing: OIS observation precedes valuation date without historical fixing");
            } else if (obs.rateStart_ == valDate) {
                const double rate = (engine.InitialDiscount(obs.rateStart_) / engine.InitialDiscount(obs.rateEnd_) - 1.0) / obs.rateAccrual_;
                entry->historicalFactor_ *= 1.0 + obs.compoundingAccrual_ * rate;
            } else {
                entry->realizedSimFixings_.push_back(
                    {engine.DateIndex(obs.rateStart_), obs.rateAccrual_, obs.compoundingAccrual_, engine.PrepareBond(obs.rateStart_, obs.rateEnd_)});
            }
        }

        static void PrepareFloatForObs(const GsrPathEngine_& engine,
                                       size_t t,
                                       const FloatCouponSpec_& flt,
                                       const Date_& obsDate,
                                       double tObs,
                                       PaymentBoundary_ boundary,
                                       ObsPlan_* plan) {
            ValidateFixingCouponDates(flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_, "InvalidFloatCouponSpec");
            REQUIRE(flt.rateAccrual_ > 0.0 && flt.payAccrual_ > 0.0 && std::isfinite(flt.notional_) && std::isfinite(flt.spread_),
                    "InvalidFloatCouponSpec: invalid accruals, notional, or spread");
            if (!IsLinearCashflowAlive(flt.paymentDate_, obsDate, boundary))
                return;
            const double scale = engine.ProjectionScale(flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
            const auto payBond = engine.PrepareBond(obsDate, flt.paymentDate_);
            if (flt.fixingDate_ <= obsDate) {
                const auto fix = ResolveFixingSource(engine, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.rateAccrual_, scale,
                                                     flt.historicalFixing_, "float coupon");
                plan->floatFixed_.push_back({t, fix.fixingSimDateIdx_, fix.hasKnownRate_, fix.knownRate_, flt.notional_, flt.rateAccrual_,
                                             flt.payAccrual_, flt.spread_, scale, fix.fixStartBond_, fix.fixEndBond_, payBond});
                return;
            }
            const double gamma = ForwardDelayConvexity(engine, tObs, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_);
            auto fwdBond = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, flt.accrualStart_), engine.PrepareBond(obsDate, flt.accrualEnd_),
                                                      payBond, 0.0);
            plan->floatUnfixed_.push_back(
                {t, flt.notional_, flt.rateAccrual_, flt.payAccrual_, flt.spread_, scale * std::exp(gamma), std::move(fwdBond), payBond});
        }

        static void PrepareFraForObs(const GsrPathEngine_& engine,
                                     size_t t,
                                     const FraSpec_& fra,
                                     const Date_& obsDate,
                                     double tObs,
                                     PaymentBoundary_ boundary,
                                     ObsPlan_* plan) {
            ValidateFixingCouponDates(fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, fra.paymentDate_, "InvalidFraSpec");
            REQUIRE(fra.accrual_ > 0.0 && std::isfinite(fra.notional_) && std::isfinite(fra.fixedRate_),
                    "InvalidFraSpec: invalid accrual, notional, or fixed rate");
            if (!IsLinearCashflowAlive(fra.paymentDate_, obsDate, boundary))
                return;
            const double scale = engine.ProjectionScale(fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
            if (fra.fixingDate_ <= obsDate) {
                const auto fix = ResolveFixingSource(engine, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, fra.accrual_, scale,
                                                     fra.historicalFixing_, "FRA");
                plan->fraFixed_.push_back({t, fix.fixingSimDateIdx_, fix.hasKnownRate_, fix.knownRate_, fra.inAdvanceDiscounted_, fra.notional_,
                                           fra.fixedRate_, fra.accrual_, scale, fix.fixStartBond_, fix.fixEndBond_,
                                           engine.PrepareBond(obsDate, fra.paymentDate_)});
                return;
            }
            const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
            const auto payBond = engine.PrepareBond(obsDate, effPay);
            const double gamma = ForwardDelayConvexity(engine, tObs, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, effPay);
            auto fwdBond = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, fra.accrualStart_), engine.PrepareBond(obsDate, fra.accrualEnd_),
                                                      payBond, 0.0);
            plan->fraUnfixed_.push_back({t, fra.notional_, fra.fixedRate_, fra.accrual_, scale * std::exp(gamma), std::move(fwdBond), payBond});
        }

        static void PrepareTelescopedOisEntry(const GsrPathEngine_& engine,
                                              const OisCouponSpec_& ois,
                                              const Date_& obsDate,
                                              double tObs,
                                              PreparedOisAtObs_* entry) {
            entry->useBankAccount_ = true;
            const Date_ realizedEnd = std::min(obsDate, ois.accrualEnd_);
            entry->bankStartSimIdx_ = realizedEnd > ois.accrualStart_ ? engine.DateIndex(ois.accrualStart_) : 0;
            entry->bankEndSimIdx_ = realizedEnd > ois.accrualStart_ ? engine.DateIndex(realizedEnd) : 0;
            if (obsDate >= ois.accrualEnd_) {
                entry->tailExpectedBond_ = entry->payBond_;
                return;
            }
            const Date_ tailStart = std::max(obsDate, ois.accrualStart_);
            const double gamma = ComputeContiguousOisDelayConvexity(engine, tObs, engine.Time(tailStart), engine.Time(ois.accrualEnd_),
                                                                    engine.Time(ois.paymentDate_));
            entry->tailExpectedBond_ = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, tailStart),
                                                                  engine.PrepareBond(obsDate, ois.accrualEnd_), entry->payBond_, gamma);
        }

        static void PrepareOisForObs(const GsrPathEngine_& engine,
                                     size_t t,
                                     const OisCouponSpec_& ois,
                                     const Date_& obsDate,
                                     double tObs,
                                     PaymentBoundary_ boundary,
                                     ObsPlan_* plan) {
            const double totalAccrual = ValidateAndSumOisAccrual(ois);
            if (!IsLinearCashflowAlive(ois.paymentDate_, obsDate, boundary))
                return;
            PreparedOisAtObs_ entry;
            entry.tradeIndex_ = t;
            entry.notional_ = ois.notional_;
            entry.spreadTerm_ = ois.spread_ * totalAccrual;
            entry.payBond_ = engine.PrepareBond(obsDate, ois.paymentDate_);
            const Date_ valDate = engine.EvaluationDate();
            if (CanUseBankAccountTelescoping(ois, valDate)) {
                PrepareTelescopedOisEntry(engine, ois, obsDate, tObs, &entry);
                plan->ois_.push_back(std::move(entry));
                return;
            }
            Vector_<UnobservedOisRow_> unobserved;
            for (const auto& obs : ois.observations_)
                ClassifyOisObservation(engine, obs, obsDate, valDate, &entry, &unobserved);
            entry.tailExpectedBond_ = BuildDiscreteOisTailBond(engine, obsDate, tObs, ois.paymentDate_, entry.payBond_, &unobserved);
            plan->ois_.push_back(std::move(entry));
        }

        static void PrepareTradeForObs(const GsrPathEngine_& engine,
                                       size_t t,
                                       const XvaTrade_& trade,
                                       const Date_& obsDate,
                                       double tObs,
                                       PaymentBoundary_ boundary,
                                       ObsPlan_* plan) {
            for (const auto& fix : trade.fixedCoupons_) {
                REQUIRE(fix.paymentDate_.IsValid() && std::isfinite(fix.amount_), "InvalidFixedCouponSpec: invalid payment date or amount");
                if (IsLinearCashflowAlive(fix.paymentDate_, obsDate, boundary))
                    plan->fixed_.push_back({t, fix.amount_, engine.PrepareBond(obsDate, fix.paymentDate_)});
            }
            for (const auto& flt : trade.floatCoupons_)
                PrepareFloatForObs(engine, t, flt, obsDate, tObs, boundary, plan);
            for (const auto& fra : trade.fras_)
                PrepareFraForObs(engine, t, fra, obsDate, tObs, boundary, plan);
            for (const auto& ois : trade.oisCoupons_)
                PrepareOisForObs(engine, t, ois, obsDate, tObs, boundary, plan);
        }

        static double EvalLinearOisRealized(const GsrPathChunk_& chunk, size_t p, const PreparedOisAtObs_& ois) {
            double realized = ois.historicalFactor_;
            if (ois.useBankAccount_) {
                if (ois.bankEndSimIdx_ > ois.bankStartSimIdx_)
                    realized *= std::exp(chunk.LogNumeraire(p, ois.bankEndSimIdx_) - chunk.LogNumeraire(p, ois.bankStartSimIdx_));
                return realized;
            }
            for (const auto& fix : ois.realizedSimFixings_) {
                const double pOvernight = GsrPathEngine_::EvaluateBond(fix.overnightBond_, chunk.State(p, fix.simDateIdx_));
                realized *= 1.0 + fix.compoundingAccrual_ * ((1.0 / pOvernight - 1.0) / fix.rateAccrual_);
            }
            return realized;
        }

        static void EvaluateLinearPlanPathObs(const ObsPlan_& plan, const GsrPathChunk_& chunk, size_t p, double* tradeMtm) {
            const double* obsState = chunk.State(p, plan.obsSimDateIdx_);
            for (const auto& fix : plan.fixed_)
                tradeMtm[fix.tradeIndex_] += fix.amount_ * GsrPathEngine_::EvaluateBond(fix.payBond_, obsState);
            for (const auto& flt : plan.floatFixed_) {
                const double rate = EvalLinearFixedRate(chunk, p, flt.hasKnownRate_, flt.knownRate_, flt.fixingSimDateIdx_, flt.fixStartBond_,
                                                        flt.fixEndBond_, flt.scale_, flt.rateAccrual_);
                tradeMtm[flt.tradeIndex_] += flt.notional_ * flt.payAccrual_ * (rate + flt.spread_) * GsrPathEngine_::EvaluateBond(flt.payBond_, obsState);
            }
            for (const auto& flt : plan.floatUnfixed_) {
                const double expRatio = flt.scaledConvexity_ * GsrPathEngine_::EvaluateBond(flt.forwardRatioBond_, obsState);
                const double dfPay = GsrPathEngine_::EvaluateBond(flt.payBond_, obsState);
                tradeMtm[flt.tradeIndex_] += flt.notional_ * flt.payAccrual_ * ((expRatio - dfPay) / flt.rateAccrual_ + flt.spread_ * dfPay);
            }
            for (const auto& fra : plan.fraFixed_) {
                const double rate = EvalLinearFixedRate(chunk, p, fra.hasKnownRate_, fra.knownRate_, fra.fixingSimDateIdx_, fra.fixStartBond_,
                                                        fra.fixEndBond_, fra.scale_, fra.accrual_);
                double amount = fra.accrual_ * (rate - fra.fixedRate_);
                if (fra.inAdvanceDiscounted_)
                    amount /= (1.0 + fra.accrual_ * rate);
                tradeMtm[fra.tradeIndex_] += fra.notional_ * amount * GsrPathEngine_::EvaluateBond(fra.payBond_, obsState);
            }
            for (const auto& fra : plan.fraUnfixed_) {
                const double expRatio = fra.scaledConvexity_ * GsrPathEngine_::EvaluateBond(fra.forwardRatioBond_, obsState);
                const double dfPay = GsrPathEngine_::EvaluateBond(fra.payBond_, obsState);
                tradeMtm[fra.tradeIndex_] += fra.notional_ * (expRatio - (1.0 + fra.accrual_ * fra.fixedRate_) * dfPay);
            }
            for (const auto& ois : plan.ois_) {
                const double tailTimesPay = GsrPathEngine_::EvaluateBond(ois.tailExpectedBond_, obsState);
                const double dfPay = GsrPathEngine_::EvaluateBond(ois.payBond_, obsState);
                tradeMtm[ois.tradeIndex_] += ois.notional_ * (EvalLinearOisRealized(chunk, p, ois) * tailTimesPay + (ois.spreadTerm_ - 1.0) * dfPay);
            }
        }
    };

    XvaTrade_ MakeCompoundedOisTrade(const String_& tradeId,
                                     const String_& nettingSetId,
                                     const Handle_<PreparedCompoundedOis_>& prepared,
                                     const std::map<Date_, double>& historicalFixings,
                                     bool useBankAccountTelescoping) {
        REQUIRE(bool(prepared), "InvalidCompoundedOisTrade: null PreparedCompoundedOis handle");
        const auto& spec = prepared->Spec();
        const double fixedSign = spec.direction_ == "PayFixed" ? -1.0 : 1.0;
        const double floatSign = -fixedSign;

        XvaTrade_ trade;
        trade.tradeId_ = tradeId;
        trade.nettingSetId_ = nettingSetId;

        for (const auto& row : spec.fixedLeg_)
            trade.fixedCoupons_.push_back({row.payment_, fixedSign * spec.notional_ * row.accrual_ * spec.coupon_});

        const auto& schedule = prepared->ObservationSchedule();
        size_t first = 0;
        for (size_t c = 0; c < spec.coupons_.size(); ++c) {
            size_t last = first;
            while (last < schedule.size() && schedule[last].couponRow_ == c)
                ++last;
            REQUIRE(last > first, "InvalidCompoundedOisTrade: coupon has no resolved overnight observations");
            OisCouponSpec_ coupon;
            coupon.accrualStart_ = spec.coupons_[c].start_;
            coupon.accrualEnd_ = spec.coupons_[c].end_;
            coupon.paymentDate_ = spec.coupons_[c].payment_;
            coupon.notional_ = floatSign * spec.notional_;
            coupon.spread_ = 0.0;
            coupon.useBankAccountTelescoping_ = useBankAccountTelescoping;
            coupon.observations_.reserve(last - first);
            for (size_t k = first; k < last; ++k) {
                const auto& obs = schedule[k];
                OisObservationInput_ input;
                input.rateStart_ = obs.rateStart_;
                input.rateEnd_ = obs.rateEnd_;
                input.rateAccrual_ = obs.rateAccrual_;
                input.compoundingAccrual_ = obs.compoundingAccrual_;
                const auto it = historicalFixings.find(obs.rateStart_);
                if (it != historicalFixings.end())
                    input.historicalFixing_ = it->second;
                coupon.observations_.push_back(input);
            }
            trade.oisCoupons_.push_back(std::move(coupon));
            first = last;
        }
        return trade;
    }

    Vector_<Date_> CollectRequiredSimulationDates(const Vector_<XvaTrade_>& trades,
                                                  const Vector_<Date_>& observationDates,
                                                  const Date_& valuationDate) {
        REQUIRE(valuationDate.IsValid(), "InvalidXvaDates: invalid valuation date");
        Vector_<Date_> dates;
        dates.push_back(valuationDate);
        for (const auto& d : observationDates)
            dates.push_back(d);
        for (const auto& trade : trades) {
            for (const auto& flt : trade.floatCoupons_)
                if (flt.fixingDate_ > valuationDate)
                    dates.push_back(flt.fixingDate_);
            for (const auto& fra : trade.fras_)
                if (fra.fixingDate_ > valuationDate)
                    dates.push_back(fra.fixingDate_);
            for (const auto& ois : trade.oisCoupons_)
                CollectOisSimulationDates(ois, valuationDate, &dates);
        }
        std::sort(dates.begin(), dates.end());
        dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
        return dates;
    }

    bool LinearRevaluator_::IsCashflowAlive(const Date_& paymentDate, const Date_& obsDate) const noexcept {
        if (boundary_ == PaymentBoundary_::Value_::PrePayment)
            return paymentDate >= obsDate;
        return paymentDate > obsDate;
    }

    LinearRevaluator_::LinearRevaluator_(const GsrPathEngine_& engine,
                                         const Vector_<XvaTrade_>& trades,
                                         const Vector_<Date_>& observationDates,
                                         PaymentBoundary_ boundary)
        : numTrades_(trades.size()), numObsDates_(observationDates.size()), boundary_(boundary) {
        REQUIRE(boundary_ != PaymentBoundary_::Value_::_NOT_SET, "InvalidLinearRevaluator: payment boundary must be set");
        REQUIRE(!observationDates.empty(), "InvalidLinearRevaluator: observation dates must be non-empty");
        obsPlans_.Resize(numObsDates_);
        for (size_t o = 0; o < numObsDates_; ++o) {
            const Date_ obsDate = observationDates[o];
            const double tObs = engine.Time(obsDate);
            obsPlans_[o].obsSimDateIdx_ = engine.DateIndex(obsDate);
            for (size_t t = 0; t < trades.size(); ++t)
                Detail_::PrepareTradeForObs(engine, t, trades[t], obsDate, tObs, boundary_, &obsPlans_[o]);
        }
    }

    void LinearRevaluator_::EvaluateChunk(const GsrPathChunk_& chunk, Vector_<>* mtmBuffer) const {
        REQUIRE(mtmBuffer != nullptr, "InvalidLinearRevaluator: null mtm output buffer");
        const size_t nPaths = chunk.pathCount_;
        mtmBuffer->Resize(nPaths * numObsDates_ * numTrades_);
        std::fill(mtmBuffer->begin(), mtmBuffer->end(), 0.0);
        if (nPaths == 0 || numObsDates_ == 0 || numTrades_ == 0)
            return;
        for (size_t p = 0; p < nPaths; ++p)
            for (size_t o = 0; o < numObsDates_; ++o)
                Detail_::EvaluateLinearPlanPathObs(obsPlans_[o], chunk, p, &(*mtmBuffer)[(p * numObsDates_ + o) * numTrades_]);
    }
} // namespace Dal::Xva
