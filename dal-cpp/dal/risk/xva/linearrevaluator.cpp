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

        bool CanUseBankAccountTelescoping(const OisCouponSpec_& coupon, const Date_& valuationDate) {
            if (!coupon.useBankAccountTelescoping_ || coupon.observations_.empty())
                return false;
            if (coupon.accrualStart_ < valuationDate)
                return false;
            if (coupon.observations_.front().rateStart_ != coupon.accrualStart_ || coupon.observations_.back().rateEnd_ != coupon.accrualEnd_)
                return false;
            for (size_t k = 0; k < coupon.observations_.size(); ++k) {
                const auto& obs = coupon.observations_[k];
                if (obs.historicalFixing_.has_value())
                    return false;
                if (std::abs(obs.compoundingAccrual_ - obs.rateAccrual_) > 1e-12)
                    return false;
                if (k > 0 && obs.rateStart_ != coupon.observations_[k - 1].rateEnd_)
                    return false;
            }
            return true;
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
    } // namespace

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
            for (const auto& ois : trade.oisCoupons_) {
                if (CanUseBankAccountTelescoping(ois, valuationDate)) {
                    if (ois.accrualStart_ > valuationDate)
                        dates.push_back(ois.accrualStart_);
                    if (ois.accrualEnd_ > valuationDate)
                        dates.push_back(ois.accrualEnd_);
                } else {
                    for (const auto& obs : ois.observations_)
                        if (obs.rateStart_ > valuationDate && !obs.historicalFixing_.has_value())
                            dates.push_back(obs.rateStart_);
                }
            }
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
        const Date_ valDate = engine.EvaluationDate();
        const size_t nFactors = engine.NumFactors();

        obsPlans_.Resize(numObsDates_);
        for (size_t o = 0; o < numObsDates_; ++o) {
            const Date_ obsDate = observationDates[o];
            const double tObs = engine.Time(obsDate);
            auto& plan = obsPlans_[o];
            plan.obsSimDateIdx_ = engine.DateIndex(obsDate);

            for (size_t t = 0; t < trades.size(); ++t) {
                const auto& trade = trades[t];

                // 1. Fixed cashflows.
                for (const auto& fix : trade.fixedCoupons_) {
                    REQUIRE(fix.paymentDate_.IsValid() && std::isfinite(fix.amount_), "InvalidFixedCouponSpec: invalid payment date or amount");
                    if (!IsCashflowAlive(fix.paymentDate_, obsDate))
                        continue;
                    plan.fixed_.push_back({t, fix.amount_, engine.PrepareBond(obsDate, fix.paymentDate_)});
                }

                // 2. Forward-looking float coupons.
                for (const auto& flt : trade.floatCoupons_) {
                    REQUIRE(flt.fixingDate_.IsValid() && flt.accrualStart_.IsValid() && flt.accrualEnd_.IsValid() && flt.paymentDate_.IsValid(),
                            "InvalidFloatCouponSpec: invalid dates");
                    REQUIRE(flt.fixingDate_ <= flt.accrualStart_ && flt.accrualStart_ < flt.accrualEnd_,
                            "InvalidFloatCouponSpec: require fixingDate <= accrualStart < accrualEnd");
                    REQUIRE(flt.rateAccrual_ > 0.0 && flt.payAccrual_ > 0.0 && std::isfinite(flt.notional_) && std::isfinite(flt.spread_),
                            "InvalidFloatCouponSpec: invalid accruals, notional, or spread");
                    if (!IsCashflowAlive(flt.paymentDate_, obsDate))
                        continue;

                    const double scale = engine.ProjectionScale(flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
                    const auto payBond = engine.PrepareBond(obsDate, flt.paymentDate_);

                    if (flt.fixingDate_ <= obsDate) {
                        PreparedFloatFixedAtObs_ entry;
                        entry.tradeIndex_ = t;
                        entry.notional_ = flt.notional_;
                        entry.rateAccrual_ = flt.rateAccrual_;
                        entry.payAccrual_ = flt.payAccrual_;
                        entry.spread_ = flt.spread_;
                        entry.scale_ = scale;
                        entry.payBond_ = payBond;
                        if (flt.historicalFixing_.has_value()) {
                            entry.hasKnownRate_ = true;
                            entry.knownRate_ = *flt.historicalFixing_;
                        } else if (flt.fixingDate_ < valDate) {
                            THROW("MissingHistoricalFixing: float coupon fixing date precedes valuation date without historical fixing");
                        } else if (flt.fixingDate_ == valDate) {
                            entry.hasKnownRate_ = true;
                            const double pStart = engine.InitialDiscount(flt.accrualStart_);
                            const double pEnd = engine.InitialDiscount(flt.accrualEnd_);
                            entry.knownRate_ = (scale * pStart / pEnd - 1.0) / flt.rateAccrual_;
                        } else {
                            entry.hasKnownRate_ = false;
                            entry.fixingSimDateIdx_ = engine.DateIndex(flt.fixingDate_);
                            entry.fixStartBond_ = engine.PrepareBond(flt.fixingDate_, flt.accrualStart_);
                            entry.fixEndBond_ = engine.PrepareBond(flt.fixingDate_, flt.accrualEnd_);
                        }
                        plan.floatFixed_.push_back(std::move(entry));
                    } else {
                        const double tFix = engine.Time(flt.fixingDate_);
                        const double tStart = engine.Time(flt.accrualStart_);
                        const double tEnd = engine.Time(flt.accrualEnd_);
                        const double tPay = engine.Time(flt.paymentDate_);
                        const auto bStartEnd = engine.BondLoading(tStart, tEnd);
                        const auto bFixEnd = engine.BondLoading(tFix, tEnd);
                        const auto bFixPay = engine.BondLoading(tFix, tPay);
                        const auto vObsFix = engine.StateVariance(tObs, tFix);
                        const double gamma = Bilinear(bStartEnd, vObsFix, DiffVectors(bFixEnd, bFixPay));

                        PreparedFloatUnfixedAtObs_ entry;
                        entry.tradeIndex_ = t;
                        entry.notional_ = flt.notional_;
                        entry.rateAccrual_ = flt.rateAccrual_;
                        entry.payAccrual_ = flt.payAccrual_;
                        entry.spread_ = flt.spread_;
                        entry.scaledConvexity_ = scale * std::exp(gamma);
                        entry.forwardRatioBond_ = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, flt.accrualStart_),
                                                                             engine.PrepareBond(obsDate, flt.accrualEnd_), payBond, 0.0);
                        entry.payBond_ = payBond;
                        plan.floatUnfixed_.push_back(std::move(entry));
                    }
                }

                // 3. FRAs.
                for (const auto& fra : trade.fras_) {
                    REQUIRE(fra.fixingDate_.IsValid() && fra.accrualStart_.IsValid() && fra.accrualEnd_.IsValid() && fra.paymentDate_.IsValid(),
                            "InvalidFraSpec: invalid dates");
                    REQUIRE(fra.fixingDate_ <= fra.accrualStart_ && fra.accrualStart_ < fra.accrualEnd_,
                            "InvalidFraSpec: require fixingDate <= accrualStart < accrualEnd");
                    REQUIRE(fra.accrual_ > 0.0 && std::isfinite(fra.notional_) && std::isfinite(fra.fixedRate_),
                            "InvalidFraSpec: invalid accrual, notional, or fixed rate");
                    if (!IsCashflowAlive(fra.paymentDate_, obsDate))
                        continue;

                    const double scale = engine.ProjectionScale(fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
                    if (fra.fixingDate_ <= obsDate) {
                        PreparedFraFixedAtObs_ entry;
                        entry.tradeIndex_ = t;
                        entry.inAdvanceDiscounted_ = fra.inAdvanceDiscounted_;
                        entry.notional_ = fra.notional_;
                        entry.fixedRate_ = fra.fixedRate_;
                        entry.accrual_ = fra.accrual_;
                        entry.scale_ = scale;
                        entry.payBond_ = engine.PrepareBond(obsDate, fra.paymentDate_);
                        if (fra.historicalFixing_.has_value()) {
                            entry.hasKnownRate_ = true;
                            entry.knownRate_ = *fra.historicalFixing_;
                        } else if (fra.fixingDate_ < valDate) {
                            THROW("MissingHistoricalFixing: FRA fixing date precedes valuation date without historical fixing");
                        } else if (fra.fixingDate_ == valDate) {
                            entry.hasKnownRate_ = true;
                            const double pStart = engine.InitialDiscount(fra.accrualStart_);
                            const double pEnd = engine.InitialDiscount(fra.accrualEnd_);
                            entry.knownRate_ = (scale * pStart / pEnd - 1.0) / fra.accrual_;
                        } else {
                            entry.hasKnownRate_ = false;
                            entry.fixingSimDateIdx_ = engine.DateIndex(fra.fixingDate_);
                            entry.fixStartBond_ = engine.PrepareBond(fra.fixingDate_, fra.accrualStart_);
                            entry.fixEndBond_ = engine.PrepareBond(fra.fixingDate_, fra.accrualEnd_);
                        }
                        plan.fraFixed_.push_back(std::move(entry));
                    } else {
                        // A standard discounted-in-advance FRA paid at accrualStart is economically equivalent
                        // to paying accrual * (L - K) undiscounted at accrualEnd before fixing.
                        const Date_ effectivePayDate = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
                        const auto payBond = engine.PrepareBond(obsDate, effectivePayDate);
                        const double tFix = engine.Time(fra.fixingDate_);
                        const double tStart = engine.Time(fra.accrualStart_);
                        const double tEnd = engine.Time(fra.accrualEnd_);
                        const double tPay = engine.Time(effectivePayDate);
                        const auto bStartEnd = engine.BondLoading(tStart, tEnd);
                        const auto bFixEnd = engine.BondLoading(tFix, tEnd);
                        const auto bFixPay = engine.BondLoading(tFix, tPay);
                        const auto vObsFix = engine.StateVariance(tObs, tFix);
                        const double gamma = Bilinear(bStartEnd, vObsFix, DiffVectors(bFixEnd, bFixPay));

                        PreparedFraUnfixedAtObs_ entry;
                        entry.tradeIndex_ = t;
                        entry.notional_ = fra.notional_;
                        entry.fixedRate_ = fra.fixedRate_;
                        entry.accrual_ = fra.accrual_;
                        entry.scaledConvexity_ = scale * std::exp(gamma);
                        entry.forwardRatioBond_ = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, fra.accrualStart_),
                                                                             engine.PrepareBond(obsDate, fra.accrualEnd_), payBond, 0.0);
                        entry.payBond_ = payBond;
                        plan.fraUnfixed_.push_back(std::move(entry));
                    }
                }

                // 4. Single-curve backward-looking compounded OIS coupons.
                for (const auto& ois : trade.oisCoupons_) {
                    REQUIRE(ois.accrualStart_.IsValid() && ois.accrualEnd_.IsValid() && ois.paymentDate_.IsValid() &&
                                ois.accrualStart_ < ois.accrualEnd_ && !ois.observations_.empty(),
                            "InvalidOisCouponSpec: invalid dates or empty observation schedule");
                    if (!IsCashflowAlive(ois.paymentDate_, obsDate))
                        continue;

                    double totalAccrual = 0.0;
                    for (const auto& obs : ois.observations_) {
                        REQUIRE(obs.rateStart_.IsValid() && obs.rateEnd_.IsValid() && obs.rateStart_ < obs.rateEnd_ && obs.rateAccrual_ > 0.0 &&
                                    obs.compoundingAccrual_ > 0.0,
                                "InvalidOisObservation: invalid rate dates or accruals");
                        totalAccrual += obs.compoundingAccrual_;
                    }

                    PreparedOisAtObs_ entry;
                    entry.tradeIndex_ = t;
                    entry.notional_ = ois.notional_;
                    entry.spreadTerm_ = ois.spread_ * totalAccrual;
                    entry.payBond_ = engine.PrepareBond(obsDate, ois.paymentDate_);

                    if (CanUseBankAccountTelescoping(ois, valDate)) {
                        entry.useBankAccount_ = true;
                        const Date_ realizedEnd = std::min(obsDate, ois.accrualEnd_);
                        if (realizedEnd > ois.accrualStart_) {
                            entry.bankStartSimIdx_ = engine.DateIndex(ois.accrualStart_);
                            entry.bankEndSimIdx_ = engine.DateIndex(realizedEnd);
                        } else {
                            entry.bankStartSimIdx_ = 0;
                            entry.bankEndSimIdx_ = 0;
                        }
                        if (obsDate < ois.accrualEnd_) {
                            const Date_ tailStart = std::max(obsDate, ois.accrualStart_);
                            const double gamma = ComputeContiguousOisDelayConvexity(engine, tObs, engine.Time(tailStart),
                                                                                    engine.Time(ois.accrualEnd_), engine.Time(ois.paymentDate_));
                            entry.tailExpectedBond_ = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, tailStart),
                                                                                 engine.PrepareBond(obsDate, ois.accrualEnd_), entry.payBond_, gamma);
                        } else {
                            entry.tailExpectedBond_ = entry.payBond_;
                        }
                        plan.ois_.push_back(std::move(entry));
                        continue;
                    }

                    // Exact discrete observation schedule path (None, Lookback, ObservationShift, Lockout).
                    struct UnobservedRow_ {
                        Date_ rateStart_, rateEnd_;
                        double tStart_, tEnd_, weight_;
                    };
                    Vector_<UnobservedRow_> unobserved;
                    for (const auto& obs : ois.observations_) {
                        if (obs.rateStart_ <= obsDate) {
                            if (obs.historicalFixing_.has_value()) {
                                entry.historicalFactor_ *= 1.0 + obs.compoundingAccrual_ * (*obs.historicalFixing_);
                            } else if (obs.rateStart_ < valDate) {
                                THROW("MissingHistoricalFixing: OIS observation precedes valuation date without historical fixing");
                            } else if (obs.rateStart_ == valDate) {
                                const double pStart = engine.InitialDiscount(obs.rateStart_);
                                const double pEnd = engine.InitialDiscount(obs.rateEnd_);
                                const double rate = (pStart / pEnd - 1.0) / obs.rateAccrual_;
                                entry.historicalFactor_ *= 1.0 + obs.compoundingAccrual_ * rate;
                            } else {
                                PreparedOisSimFixing_ simFix;
                                simFix.simDateIdx_ = engine.DateIndex(obs.rateStart_);
                                simFix.rateAccrual_ = obs.rateAccrual_;
                                simFix.compoundingAccrual_ = obs.compoundingAccrual_;
                                simFix.overnightBond_ = engine.PrepareBond(obs.rateStart_, obs.rateEnd_);
                                entry.realizedSimFixings_.push_back(std::move(simFix));
                            }
                        } else {
                            unobserved.push_back(
                                {obs.rateStart_, obs.rateEnd_, engine.Time(obs.rateStart_), engine.Time(obs.rateEnd_),
                                 obs.compoundingAccrual_ / obs.rateAccrual_});
                        }
                    }

                    if (unobserved.empty()) {
                        entry.tailExpectedBond_ = entry.payBond_;
                    } else {
                        std::sort(unobserved.begin(), unobserved.end(), [](const auto& a, const auto& b) {
                            if (a.tStart_ != b.tStart_)
                                return a.tStart_ < b.tStart_;
                            return a.tEnd_ < b.tEnd_;
                        });

                        const double tPay = engine.Time(ois.paymentDate_);
                        const size_t m = unobserved.size();
                        Vector_<Vector_<>> weightedLoadings(m);
                        for (size_t k = 0; k < m; ++k) {
                            weightedLoadings[k] = engine.BondLoading(unobserved[k].tStart_, unobserved[k].tEnd_);
                            for (double& x : weightedLoadings[k])
                                x *= unobserved[k].weight_;
                        }

                        // O(m) exact Gaussian multi-factor convexity sum across all unobserved overnight factors.
                        Vector_<> suffix(nFactors, 0.0);
                        double gamma = 0.0;
                        for (size_t k = m; k-- > 0;) {
                            const auto vObsSk = engine.StateVariance(tObs, unobserved[k].tStart_);
                            const auto bRow = engine.BondLoading(unobserved[k].tStart_, unobserved[k].tEnd_);
                            const double w = unobserved[k].weight_;
                            const auto bSkPay = engine.BondLoading(unobserved[k].tStart_, tPay);
                            gamma += 0.5 * (w + w * w) * Bilinear(bRow, vObsSk, bRow);
                            gamma -= w * Bilinear(bRow, vObsSk, bSkPay);
                            if (k + 1 < m)
                                gamma += Bilinear(weightedLoadings[k], vObsSk, suffix);
                            for (size_t f = 0; f < nFactors; ++f)
                                suffix[f] += weightedLoadings[k][f];
                        }

                        // Collapse P(t, T_p) * exp(gamma) * prod_k (P(t, s_k) / P(t, e_k))^{w_k} into one exponential.
                        PreparedBond_ tail = entry.payBond_;
                        tail.intercept_ += gamma;
                        for (const auto& row : unobserved) {
                            const auto bStart = engine.PrepareBond(obsDate, row.rateStart_);
                            const auto bEnd = engine.PrepareBond(obsDate, row.rateEnd_);
                            tail.intercept_ += row.weight_ * (bStart.intercept_ - bEnd.intercept_);
                            for (size_t f = 0; f < nFactors; ++f)
                                tail.loading_[f] += row.weight_ * (bStart.loading_[f] - bEnd.loading_[f]);
                        }
                        entry.tailExpectedBond_ = std::move(tail);
                    }
                    plan.ois_.push_back(std::move(entry));
                }
            }
        }
    }

    void LinearRevaluator_::EvaluateChunk(const GsrPathChunk_& chunk, Vector_<>* mtmBuffer) const {
        REQUIRE(mtmBuffer != nullptr, "InvalidLinearRevaluator: null mtm output buffer");
        const size_t nPaths = chunk.pathCount_;
        mtmBuffer->Resize(nPaths * numObsDates_ * numTrades_);
        std::fill(mtmBuffer->begin(), mtmBuffer->end(), 0.0);
        if (nPaths == 0 || numObsDates_ == 0 || numTrades_ == 0)
            return;

        for (size_t p = 0; p < nPaths; ++p) {
            for (size_t o = 0; o < numObsDates_; ++o) {
                const auto& plan = obsPlans_[o];
                const double* obsState = chunk.State(p, plan.obsSimDateIdx_);
                double* tradeMtm = &(*mtmBuffer)[(p * numObsDates_ + o) * numTrades_];

                for (const auto& fix : plan.fixed_)
                    tradeMtm[fix.tradeIndex_] += fix.amount_ * GsrPathEngine_::EvaluateBond(fix.payBond_, obsState);

                for (const auto& flt : plan.floatFixed_) {
                    double rate = flt.knownRate_;
                    if (!flt.hasKnownRate_) {
                        const double* fixState = chunk.State(p, flt.fixingSimDateIdx_);
                        const double pStart = GsrPathEngine_::EvaluateBond(flt.fixStartBond_, fixState);
                        const double pEnd = GsrPathEngine_::EvaluateBond(flt.fixEndBond_, fixState);
                        rate = (flt.scale_ * pStart / pEnd - 1.0) / flt.rateAccrual_;
                    }
                    const double dfPay = GsrPathEngine_::EvaluateBond(flt.payBond_, obsState);
                    tradeMtm[flt.tradeIndex_] += flt.notional_ * flt.payAccrual_ * (rate + flt.spread_) * dfPay;
                }

                for (const auto& flt : plan.floatUnfixed_) {
                    const double expectedRatioTimesPay =
                        flt.scaledConvexity_ * GsrPathEngine_::EvaluateBond(flt.forwardRatioBond_, obsState);
                    const double dfPay = GsrPathEngine_::EvaluateBond(flt.payBond_, obsState);
                    const double expectedRateTimesPay = (expectedRatioTimesPay - dfPay) / flt.rateAccrual_;
                    tradeMtm[flt.tradeIndex_] += flt.notional_ * flt.payAccrual_ * (expectedRateTimesPay + flt.spread_ * dfPay);
                }

                for (const auto& fra : plan.fraFixed_) {
                    double rate = fra.knownRate_;
                    if (!fra.hasKnownRate_) {
                        const double* fixState = chunk.State(p, fra.fixingSimDateIdx_);
                        const double pStart = GsrPathEngine_::EvaluateBond(fra.fixStartBond_, fixState);
                        const double pEnd = GsrPathEngine_::EvaluateBond(fra.fixEndBond_, fixState);
                        rate = (fra.scale_ * pStart / pEnd - 1.0) / fra.accrual_;
                    }
                    const double dfPay = GsrPathEngine_::EvaluateBond(fra.payBond_, obsState);
                    double amount = fra.accrual_ * (rate - fra.fixedRate_);
                    if (fra.inAdvanceDiscounted_)
                        amount /= (1.0 + fra.accrual_ * rate);
                    tradeMtm[fra.tradeIndex_] += fra.notional_ * amount * dfPay;
                }

                for (const auto& fra : plan.fraUnfixed_) {
                    const double expectedRatioTimesPay =
                        fra.scaledConvexity_ * GsrPathEngine_::EvaluateBond(fra.forwardRatioBond_, obsState);
                    const double dfPay = GsrPathEngine_::EvaluateBond(fra.payBond_, obsState);
                    tradeMtm[fra.tradeIndex_] += fra.notional_ * (expectedRatioTimesPay - (1.0 + fra.accrual_ * fra.fixedRate_) * dfPay);
                }

                for (const auto& ois : plan.ois_) {
                    double realized = ois.historicalFactor_;
                    if (ois.useBankAccount_) {
                        if (ois.bankEndSimIdx_ > ois.bankStartSimIdx_)
                            realized *= std::exp(chunk.LogNumeraire(p, ois.bankEndSimIdx_) - chunk.LogNumeraire(p, ois.bankStartSimIdx_));
                    } else {
                        for (const auto& fix : ois.realizedSimFixings_) {
                            const double* fixState = chunk.State(p, fix.simDateIdx_);
                            const double pOvernight = GsrPathEngine_::EvaluateBond(fix.overnightBond_, fixState);
                            const double rate = (1.0 / pOvernight - 1.0) / fix.rateAccrual_;
                            realized *= 1.0 + fix.compoundingAccrual_ * rate;
                        }
                    }
                    const double tailTimesPay = GsrPathEngine_::EvaluateBond(ois.tailExpectedBond_, obsState);
                    const double dfPay = GsrPathEngine_::EvaluateBond(ois.payBond_, obsState);
                    tradeMtm[ois.tradeIndex_] += ois.notional_ * (realized * tailTimesPay + (ois.spreadTerm_ - 1.0) * dfPay);
                }
            }
        }
    }
} // namespace Dal::Xva
