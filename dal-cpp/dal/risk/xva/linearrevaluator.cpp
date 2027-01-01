#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <numeric>
#include <vector>

#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        enum class CouponFilter_ : std::uint8_t { All, ExcludeOnObs, OnlyOnObs };

        bool MatchesFilter(bool paysOnObs, CouponFilter_ filter) noexcept {
            if (filter == CouponFilter_::All)
                return true;
            return filter == CouponFilter_::OnlyOnObs ? paysOnObs : !paysOnObs;
        }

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

        bool IsUnitBond(const PreparedBond_& bond) {
            if (bond.intercept_ != 0.0)
                return false;
            for (const double v : bond.loading_)
                if (v != 0.0)
                    return false;
            return true;
        }

        std::uint64_t DoubleBits(double v) {
            const double canonical = (v == 0.0) ? 0.0 : v;
            std::uint64_t bits = 0;
            std::memcpy(&bits, &canonical, sizeof(bits));
            return bits;
        }

        std::vector<std::uint64_t> MakeBondKey(size_t simDateIdx, const PreparedBond_& bond) {
            std::vector<std::uint64_t> key;
            key.reserve(bond.loading_.size() + 2);
            key.push_back(static_cast<std::uint64_t>(simDateIdx));
            key.push_back(DoubleBits(bond.intercept_));
            for (const double v : bond.loading_)
                key.push_back(DoubleBits(v));
            return key;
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

        double ComputeContiguousOisDelayConvexity(const GsrPathEngine_& engine, double tObs, double tStart, double tEnd, double tPay) {
            if (std::abs(tPay - tEnd) <= 1e-12 || tEnd <= tStart)
                return 0.0;
            const auto bEndPay = engine.BondLoading(tEnd, tPay);
            double gamma = 0.0;
            if (tStart > tObs)
                gamma -= Bilinear(engine.BondLoading(tStart, tEnd), engine.StateVariance(tObs, tStart), bEndPay);
            Vector_<> subTimes{tStart, tEnd};
            for (const double s : engine.SimTimes())
                if (tStart < s && s < tEnd)
                    subTimes.push_back(s);
            std::sort(subTimes.begin(), subTimes.end());
            subTimes.erase(std::unique(subTimes.begin(), subTimes.end()), subTimes.end());
            for (size_t i = 1; i < subTimes.size(); ++i) {
                const double mid = 0.5 * (subTimes[i - 1] + subTimes[i]);
                gamma -= Bilinear(engine.BondLoading(mid, tEnd), engine.StateVariance(subTimes[i - 1], subTimes[i]), bEndPay);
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
            std::sort(unobserved->begin(), unobserved->end(),
                      [](const auto& a, const auto& b) { return a.tStart_ != b.tStart_ ? a.tStart_ < b.tStart_ : a.tEnd_ < b.tEnd_; });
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

        void ComputeBondExponents(const PreparedBond_& bond,
                                  const GsrPathChunk_& chunk,
                                  size_t simDateIdx,
                                  size_t nPaths,
                                  double* exponents) {
            const size_t nFactors = bond.loading_.size();
            const double intercept = bond.intercept_;
            if (nFactors == 1) {
                const double b0 = bond.loading_[0];
                const size_t stride = chunk.numDates_;
                const double* states = chunk.states_.data() + simDateIdx;
                for (size_t p = 0; p < nPaths; ++p)
                    exponents[p] = intercept - b0 * states[p * stride];
                return;
            }
            for (size_t p = 0; p < nPaths; ++p) {
                const double* st = chunk.State(p, simDateIdx);
                double e = intercept;
                for (size_t f = 0; f < nFactors; ++f)
                    e -= bond.loading_[f] * st[f];
                exponents[p] = e;
            }
        }
    } // namespace

    struct LinearRevaluator_::Detail_ {
        struct BondInterner_ {
            std::map<std::vector<std::uint64_t>, size_t> obsMap_;
            std::map<std::vector<std::uint64_t>, size_t> fixMap_;

            size_t InternObs(const PreparedBond_& bond, ObsPlan_* plan) {
                if (IsUnitBond(bond))
                    return UNIT_BOND_IDX;
                const auto key = MakeBondKey(0, bond);
                const auto it = obsMap_.find(key);
                if (it != obsMap_.end())
                    return it->second;
                const size_t idx = plan->obsUniqueBonds_.size();
                plan->obsUniqueBonds_.push_back(bond);
                obsMap_.emplace(key, idx);
                return idx;
            }

            size_t InternFix(size_t simDateIdx, const PreparedBond_& bond, ObsPlan_* plan) {
                if (IsUnitBond(bond))
                    return UNIT_BOND_IDX;
                const auto key = MakeBondKey(simDateIdx, bond);
                const auto it = fixMap_.find(key);
                if (it != fixMap_.end())
                    return it->second;
                const size_t idx = plan->fixUniqueBonds_.size();
                plan->fixUniqueBonds_.push_back({simDateIdx, bond});
                fixMap_.emplace(key, idx);
                return idx;
            }
        };

        struct EvalScratch_ {
            Vector_<> exponents_;
            Vector_<> obsBonds_;
            Vector_<> fixBonds_;
            Vector_<> oisRealized_;
            Vector_<> obsTradeSoa_;
            Vector_<> obsPostSoa_;
        };

        static const double* BondRow(const Vector_<>& table, size_t idx, size_t nPaths) noexcept {
            return idx == UNIT_BOND_IDX ? nullptr : (table.data() + idx * nPaths);
        }

        static double BondAt(const double* row, size_t p) noexcept { return row == nullptr ? 1.0 : row[p]; }

        static void ClassifyOisObservation(const GsrPathEngine_& engine,
                                           const OisObservationInput_& obs,
                                           const Date_& obsDate,
                                           const Date_& valDate,
                                           BondInterner_* interner,
                                           ObsPlan_* plan,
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
                const size_t sIdx = engine.DateIndex(obs.rateStart_);
                const size_t bIdx = interner->InternFix(sIdx, engine.PrepareBond(obs.rateStart_, obs.rateEnd_), plan);
                entry->realizedSimFixings_.push_back({obs.rateAccrual_, obs.compoundingAccrual_, bIdx});
            }
        }

        static std::pair<size_t, size_t> InternFixingBondPair(const ResolvedFixing_& fix, BondInterner_* interner, ObsPlan_* plan) {
            if (fix.hasKnownRate_)
                return {UNIT_BOND_IDX, UNIT_BOND_IDX};
            return {interner->InternFix(fix.fixingSimDateIdx_, fix.fixStartBond_, plan),
                    interner->InternFix(fix.fixingSimDateIdx_, fix.fixEndBond_, plan)};
        }

        static void PrepareFloatForObs(const GsrPathEngine_& engine,
                                       size_t t,
                                       const FloatCouponSpec_& flt,
                                       const Date_& obsDate,
                                       double tObs,
                                       PaymentBoundary_ boundary,
                                       BondInterner_* interner,
                                       ObsPlan_* plan) {
            ValidateFixingCouponDates(flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_, "InvalidFloatCouponSpec");
            REQUIRE(flt.rateAccrual_ > 0.0 && flt.payAccrual_ > 0.0 && std::isfinite(flt.notional_) && std::isfinite(flt.spread_),
                    "InvalidFloatCouponSpec: invalid accruals, notional, or spread");
            if (!IsLinearCashflowAlive(flt.paymentDate_, obsDate, boundary))
                return;
            const bool onObs = (flt.paymentDate_ == obsDate);
            plan->hasOnObsPayments_ = plan->hasOnObsPayments_ || onObs;
            const double scale = engine.ProjectionScale(flt.accrualStart_, flt.accrualEnd_, flt.projectionTenor_);
            const auto payBond = engine.PrepareBond(obsDate, flt.paymentDate_);
            const size_t payIdx = interner->InternObs(payBond, plan);
            if (flt.fixingDate_ <= obsDate) {
                const auto fix = ResolveFixingSource(engine, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.rateAccrual_, scale,
                                                     flt.historicalFixing_, "float coupon");
                const auto [fsIdx, feIdx] = InternFixingBondPair(fix, interner, plan);
                plan->floatFixed_.push_back({t, fix.hasKnownRate_, fix.knownRate_, flt.notional_, flt.rateAccrual_, flt.payAccrual_, flt.spread_,
                                             scale, fsIdx, feIdx, payIdx, onObs});
                return;
            }
            const double gamma = ForwardDelayConvexity(engine, tObs, flt.fixingDate_, flt.accrualStart_, flt.accrualEnd_, flt.paymentDate_);
            const auto fwdBond = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, flt.accrualStart_),
                                                            engine.PrepareBond(obsDate, flt.accrualEnd_), payBond, 0.0);
            plan->floatUnfixed_.push_back({t, flt.notional_, flt.rateAccrual_, flt.payAccrual_, flt.spread_, scale * std::exp(gamma),
                                           interner->InternObs(fwdBond, plan), payIdx, onObs});
        }

        static void PrepareFraForObs(const GsrPathEngine_& engine,
                                     size_t t,
                                     const FraSpec_& fra,
                                     const Date_& obsDate,
                                     double tObs,
                                     PaymentBoundary_ boundary,
                                     BondInterner_* interner,
                                     ObsPlan_* plan) {
            ValidateFixingCouponDates(fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, fra.paymentDate_, "InvalidFraSpec");
            REQUIRE(fra.accrual_ > 0.0 && std::isfinite(fra.notional_) && std::isfinite(fra.fixedRate_),
                    "InvalidFraSpec: invalid accrual, notional, or fixed rate");
            if (!IsLinearCashflowAlive(fra.paymentDate_, obsDate, boundary))
                return;
            const bool onObs = (fra.paymentDate_ == obsDate);
            plan->hasOnObsPayments_ = plan->hasOnObsPayments_ || onObs;
            const double scale = engine.ProjectionScale(fra.accrualStart_, fra.accrualEnd_, fra.projectionTenor_);
            if (fra.fixingDate_ <= obsDate) {
                const auto fix = ResolveFixingSource(engine, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, fra.accrual_, scale,
                                                     fra.historicalFixing_, "FRA");
                const auto [fsIdx, feIdx] = InternFixingBondPair(fix, interner, plan);
                const size_t payIdx = interner->InternObs(engine.PrepareBond(obsDate, fra.paymentDate_), plan);
                plan->fraFixed_.push_back({t, fix.hasKnownRate_, fix.knownRate_, fra.inAdvanceDiscounted_, fra.notional_, fra.fixedRate_,
                                           fra.accrual_, scale, fsIdx, feIdx, payIdx, onObs});
                return;
            }
            const Date_ effPay = fra.inAdvanceDiscounted_ ? fra.accrualEnd_ : fra.paymentDate_;
            const auto payBond = engine.PrepareBond(obsDate, effPay);
            const double gamma = ForwardDelayConvexity(engine, tObs, fra.fixingDate_, fra.accrualStart_, fra.accrualEnd_, effPay);
            const auto fwdBond = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, fra.accrualStart_),
                                                            engine.PrepareBond(obsDate, fra.accrualEnd_), payBond, 0.0);
            plan->fraUnfixed_.push_back({t, fra.notional_, fra.fixedRate_, fra.accrual_, scale * std::exp(gamma), interner->InternObs(fwdBond, plan),
                                         interner->InternObs(payBond, plan), onObs});
        }

        static void PrepareTelescopedOisEntry(const GsrPathEngine_& engine,
                                              const OisCouponSpec_& ois,
                                              const Date_& obsDate,
                                              double tObs,
                                              const PreparedBond_& payBond,
                                              BondInterner_* interner,
                                              ObsPlan_* plan,
                                              PreparedOisAtObs_* entry) {
            entry->useBankAccount_ = true;
            const Date_ realizedEnd = std::min(obsDate, ois.accrualEnd_);
            entry->bankStartSimIdx_ = realizedEnd > ois.accrualStart_ ? engine.DateIndex(ois.accrualStart_) : 0;
            entry->bankEndSimIdx_ = realizedEnd > ois.accrualStart_ ? engine.DateIndex(realizedEnd) : 0;
            if (obsDate >= ois.accrualEnd_) {
                entry->tailBondIdx_ = entry->payBondIdx_;
                return;
            }
            const Date_ tailStart = std::max(obsDate, ois.accrualStart_);
            const double gamma = ComputeContiguousOisDelayConvexity(engine, tObs, engine.Time(tailStart), engine.Time(ois.accrualEnd_),
                                                                    engine.Time(ois.paymentDate_));
            const auto tailBond = CombineBondRatioAndPayment(engine.PrepareBond(obsDate, tailStart), engine.PrepareBond(obsDate, ois.accrualEnd_),
                                                             payBond, gamma);
            entry->tailBondIdx_ = interner->InternObs(tailBond, plan);
        }

        static void PrepareOisForObs(const GsrPathEngine_& engine,
                                     size_t t,
                                     const OisCouponSpec_& ois,
                                     const Date_& obsDate,
                                     double tObs,
                                     PaymentBoundary_ boundary,
                                     BondInterner_* interner,
                                     ObsPlan_* plan) {
            const double totalAccrual = ValidateAndSumOisAccrual(ois);
            if (!IsLinearCashflowAlive(ois.paymentDate_, obsDate, boundary))
                return;
            const bool onObs = (ois.paymentDate_ == obsDate);
            if (onObs)
                plan->hasOnObsPayments_ = true;
            const auto payBond = engine.PrepareBond(obsDate, ois.paymentDate_);
            PreparedOisAtObs_ entry;
            entry.tradeIndex_ = t;
            entry.notional_ = ois.notional_;
            entry.spreadTerm_ = ois.spread_ * totalAccrual;
            entry.payBondIdx_ = interner->InternObs(payBond, plan);
            entry.paysOnObsDate_ = onObs;
            const Date_ valDate = engine.EvaluationDate();
            if (CanUseBankAccountTelescoping(ois, valDate)) {
                PrepareTelescopedOisEntry(engine, ois, obsDate, tObs, payBond, interner, plan, &entry);
                plan->ois_.push_back(std::move(entry));
                return;
            }
            Vector_<UnobservedOisRow_> unobserved;
            for (const auto& obs : ois.observations_)
                ClassifyOisObservation(engine, obs, obsDate, valDate, interner, plan, &entry, &unobserved);
            entry.tailBondIdx_ = interner->InternObs(BuildDiscreteOisTailBond(engine, obsDate, tObs, ois.paymentDate_, payBond, &unobserved), plan);
            plan->ois_.push_back(std::move(entry));
        }

        static void PrepareTradeForObs(const GsrPathEngine_& engine,
                                       size_t t,
                                       const XvaTrade_& trade,
                                       const Date_& obsDate,
                                       double tObs,
                                       PaymentBoundary_ boundary,
                                       BondInterner_* interner,
                                       ObsPlan_* plan) {
            for (const auto& fix : trade.fixedCoupons_) {
                REQUIRE(fix.paymentDate_.IsValid() && std::isfinite(fix.amount_), "InvalidFixedCouponSpec: invalid payment date or amount");
                if (!IsLinearCashflowAlive(fix.paymentDate_, obsDate, boundary))
                    continue;
                const bool onObs = (fix.paymentDate_ == obsDate);
                if (onObs)
                    plan->hasOnObsPayments_ = true;
                plan->fixed_.push_back({t, fix.amount_, interner->InternObs(engine.PrepareBond(obsDate, fix.paymentDate_), plan), onObs});
            }
            for (const auto& flt : trade.floatCoupons_)
                PrepareFloatForObs(engine, t, flt, obsDate, tObs, boundary, interner, plan);
            for (const auto& fra : trade.fras_)
                PrepareFraForObs(engine, t, fra, obsDate, tObs, boundary, interner, plan);
            for (const auto& ois : trade.oisCoupons_)
                PrepareOisForObs(engine, t, ois, obsDate, tObs, boundary, interner, plan);
        }

        static void EvaluateObsBondTables(const ObsPlan_& plan, const GsrPathChunk_& chunk, size_t nPaths, EvalScratch_* sc) {
            for (size_t b = 0; b < plan.obsUniqueBonds_.size(); ++b) {
                ComputeBondExponents(plan.obsUniqueBonds_[b], chunk, plan.obsSimDateIdx_, nPaths, sc->exponents_.data());
                BatchExp(sc->exponents_.data(), sc->obsBonds_.data() + b * nPaths, nPaths);
            }
            for (size_t b = 0; b < plan.fixUniqueBonds_.size(); ++b) {
                ComputeBondExponents(plan.fixUniqueBonds_[b].bond_, chunk, plan.fixUniqueBonds_[b].simDateIdx_, nPaths, sc->exponents_.data());
                BatchExp(sc->exponents_.data(), sc->fixBonds_.data() + b * nPaths, nPaths);
            }
        }

        static void AccumFixedCoupons(const ObsPlan_& plan,
                                      const EvalScratch_& sc,
                                      size_t nPaths,
                                      CouponFilter_ filter,
                                      double* tradeSoa) {
            for (const auto& fix : plan.fixed_) {
                if (!MatchesFilter(fix.paysOnObsDate_, filter))
                    continue;
                const double* payRow = BondRow(sc.obsBonds_, fix.payBondIdx_, nPaths);
                double* dst = tradeSoa + fix.tradeIndex_ * nPaths;
                if (payRow == nullptr) {
                    for (size_t p = 0; p < nPaths; ++p)
                        dst[p] += fix.amount_;
                } else {
                    for (size_t p = 0; p < nPaths; ++p)
                        dst[p] += fix.amount_ * payRow[p];
                }
            }
        }

        static void AccumFixedFloatItem(const PreparedFloatFixedAtObs_& flt, const EvalScratch_& sc, size_t nPaths, double* tradeSoa) {
            const double* payRow = BondRow(sc.obsBonds_, flt.payBondIdx_, nPaths);
            const double mult = flt.notional_ * flt.payAccrual_;
            double* dst = tradeSoa + flt.tradeIndex_ * nPaths;
            if (flt.hasKnownRate_) {
                const double c = mult * (flt.knownRate_ + flt.spread_);
                for (size_t p = 0; p < nPaths; ++p)
                    dst[p] += c * BondAt(payRow, p);
                return;
            }
            const double* fsRow = BondRow(sc.fixBonds_, flt.fixStartBondIdx_, nPaths);
            const double* feRow = BondRow(sc.fixBonds_, flt.fixEndBondIdx_, nPaths);
            const double invAcc = 1.0 / flt.rateAccrual_;
            for (size_t p = 0; p < nPaths; ++p) {
                const double rate = (flt.scale_ * BondAt(fsRow, p) / BondAt(feRow, p) - 1.0) * invAcc;
                dst[p] += mult * (rate + flt.spread_) * BondAt(payRow, p);
            }
        }

        static void AccumFloatCoupons(const ObsPlan_& plan,
                                      const EvalScratch_& sc,
                                      size_t nPaths,
                                      CouponFilter_ filter,
                                      double* tradeSoa) {
            for (const auto& flt : plan.floatFixed_)
                if (MatchesFilter(flt.paysOnObsDate_, filter))
                    AccumFixedFloatItem(flt, sc, nPaths, tradeSoa);
            for (const auto& flt : plan.floatUnfixed_) {
                if (!MatchesFilter(flt.paysOnObsDate_, filter))
                    continue;
                const double* fwdRow = BondRow(sc.obsBonds_, flt.fwdRatioBondIdx_, nPaths);
                const double* payRow = BondRow(sc.obsBonds_, flt.payBondIdx_, nPaths);
                const double cFwd = (flt.notional_ * flt.payAccrual_ / flt.rateAccrual_) * flt.scaledConvexity_;
                const double cPay = flt.notional_ * flt.payAccrual_ * (flt.spread_ - 1.0 / flt.rateAccrual_);
                double* dst = tradeSoa + flt.tradeIndex_ * nPaths;
                for (size_t p = 0; p < nPaths; ++p)
                    dst[p] += cFwd * BondAt(fwdRow, p) + cPay * BondAt(payRow, p);
            }
        }

        static void AccumFixedFraItem(const PreparedFraFixedAtObs_& fra, const EvalScratch_& sc, size_t nPaths, double* tradeSoa) {
            const double* payRow = BondRow(sc.obsBonds_, fra.payBondIdx_, nPaths);
            const double* fsRow = fra.hasKnownRate_ ? nullptr : BondRow(sc.fixBonds_, fra.fixStartBondIdx_, nPaths);
            const double* feRow = fra.hasKnownRate_ ? nullptr : BondRow(sc.fixBonds_, fra.fixEndBondIdx_, nPaths);
            const double invAcc = 1.0 / fra.accrual_;
            double* dst = tradeSoa + fra.tradeIndex_ * nPaths;
            for (size_t p = 0; p < nPaths; ++p) {
                const double rate = fra.hasKnownRate_ ? fra.knownRate_ : (fra.scale_ * BondAt(fsRow, p) / BondAt(feRow, p) - 1.0) * invAcc;
                double amount = fra.accrual_ * (rate - fra.fixedRate_);
                if (fra.inAdvanceDiscounted_)
                    amount /= (1.0 + fra.accrual_ * rate);
                dst[p] += fra.notional_ * amount * BondAt(payRow, p);
            }
        }

        static void AccumFraCoupons(const ObsPlan_& plan,
                                    const EvalScratch_& sc,
                                    size_t nPaths,
                                    CouponFilter_ filter,
                                    double* tradeSoa) {
            for (const auto& fra : plan.fraFixed_)
                if (MatchesFilter(fra.paysOnObsDate_, filter))
                    AccumFixedFraItem(fra, sc, nPaths, tradeSoa);
            for (const auto& fra : plan.fraUnfixed_) {
                if (!MatchesFilter(fra.paysOnObsDate_, filter))
                    continue;
                const double* fwdRow = BondRow(sc.obsBonds_, fra.fwdRatioBondIdx_, nPaths);
                const double* payRow = BondRow(sc.obsBonds_, fra.payBondIdx_, nPaths);
                const double cFwd = fra.notional_ * fra.scaledConvexity_;
                const double cPay = -fra.notional_ * (1.0 + fra.accrual_ * fra.fixedRate_);
                double* dst = tradeSoa + fra.tradeIndex_ * nPaths;
                for (size_t p = 0; p < nPaths; ++p)
                    dst[p] += cFwd * BondAt(fwdRow, p) + cPay * BondAt(payRow, p);
            }
        }

        static void FillOisRealizedBatch(const PreparedOisAtObs_& ois,
                                         const GsrPathChunk_& chunk,
                                         const Vector_<>& fixBonds,
                                         size_t nPaths,
                                         Vector_<>* expScratch,
                                         Vector_<>* realizedOut) {
            if (ois.useBankAccount_) {
                if (ois.bankEndSimIdx_ > ois.bankStartSimIdx_) {
                    for (size_t p = 0; p < nPaths; ++p)
                        (*expScratch)[p] = chunk.LogNumeraire(p, ois.bankEndSimIdx_) - chunk.LogNumeraire(p, ois.bankStartSimIdx_);
                    BatchExp(expScratch->data(), realizedOut->data(), nPaths);
                    for (size_t p = 0; p < nPaths; ++p)
                        (*realizedOut)[p] *= ois.historicalFactor_;
                } else {
                    std::fill(realizedOut->begin(), realizedOut->end(), ois.historicalFactor_);
                }
                return;
            }
            std::fill(realizedOut->begin(), realizedOut->end(), ois.historicalFactor_);
            for (const auto& fix : ois.realizedSimFixings_) {
                const double* ovRow = BondRow(fixBonds, fix.overnightBondIdx_, nPaths);
                const double scale = fix.compoundingAccrual_ / fix.rateAccrual_;
                for (size_t p = 0; p < nPaths; ++p)
                    (*realizedOut)[p] *= 1.0 + scale * (1.0 / BondAt(ovRow, p) - 1.0);
            }
        }

        static void AccumOisCoupons(const ObsPlan_& plan,
                                    const GsrPathChunk_& chunk,
                                    size_t nPaths,
                                    CouponFilter_ filter,
                                    EvalScratch_* sc,
                                    double* tradeSoa) {
            for (const auto& ois : plan.ois_) {
                if (!MatchesFilter(ois.paysOnObsDate_, filter))
                    continue;
                FillOisRealizedBatch(ois, chunk, sc->fixBonds_, nPaths, &sc->exponents_, &sc->oisRealized_);
                const double* tailRow = BondRow(sc->obsBonds_, ois.tailBondIdx_, nPaths);
                const double* payRow = BondRow(sc->obsBonds_, ois.payBondIdx_, nPaths);
                const double spMinus1 = ois.spreadTerm_ - 1.0;
                double* dst = tradeSoa + ois.tradeIndex_ * nPaths;
                for (size_t p = 0; p < nPaths; ++p)
                    dst[p] += ois.notional_ * (sc->oisRealized_[p] * BondAt(tailRow, p) + spMinus1 * BondAt(payRow, p));
            }
        }

        static void AccumPlanForFilter(const ObsPlan_& plan,
                                       const GsrPathChunk_& chunk,
                                       size_t nPaths,
                                       CouponFilter_ filter,
                                       EvalScratch_* sc,
                                       double* tradeSoa) {
            AccumFixedCoupons(plan, *sc, nPaths, filter, tradeSoa);
            AccumFloatCoupons(plan, *sc, nPaths, filter, tradeSoa);
            AccumFraCoupons(plan, *sc, nPaths, filter, tradeSoa);
            AccumOisCoupons(plan, chunk, nPaths, filter, sc, tradeSoa);
        }

        static void ScatterSoaToObsBuffer(const double* tradeSoa, size_t nPaths, size_t numTrades, size_t pathStride, double* obsBase) {
            constexpr size_t BLK = 16;
            for (size_t p0 = 0; p0 < nPaths; p0 += BLK) {
                const size_t pEnd = std::min(nPaths, p0 + BLK);
                for (size_t t = 0; t < numTrades; ++t) {
                    const double* src = tradeSoa + t * nPaths;
                    for (size_t p = p0; p < pEnd; ++p)
                        obsBase[p * pathStride + t] = src[p];
                }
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
            Detail_::BondInterner_ interner;
            for (size_t t = 0; t < trades.size(); ++t)
                Detail_::PrepareTradeForObs(engine, t, trades[t], obsDate, tObs, boundary_, &interner, &obsPlans_[o]);
            maxObsBonds_ = std::max(maxObsBonds_, obsPlans_[o].obsUniqueBonds_.size());
            maxFixBonds_ = std::max(maxFixBonds_, obsPlans_[o].fixUniqueBonds_.size());
        }
    }

    void LinearRevaluator_::EvaluateChunk(const GsrPathChunk_& chunk, Vector_<>* mtmBuffer) const {
        REQUIRE(mtmBuffer != nullptr, "InvalidLinearRevaluator: null mtm output buffer");
        const size_t nPaths = chunk.pathCount_;
        mtmBuffer->Resize(nPaths * numObsDates_ * numTrades_);
        if (nPaths == 0 || numObsDates_ == 0 || numTrades_ == 0) {
            std::fill(mtmBuffer->begin(), mtmBuffer->end(), 0.0);
            return;
        }

        Detail_::EvalScratch_ sc;
        sc.exponents_.Resize(nPaths);
        sc.obsBonds_.Resize(maxObsBonds_ * nPaths);
        sc.fixBonds_.Resize(maxFixBonds_ * nPaths);
        sc.oisRealized_.Resize(nPaths);
        sc.obsTradeSoa_.Resize(numTrades_ * nPaths);
        const size_t pathStride = numObsDates_ * numTrades_;
        for (size_t o = 0; o < numObsDates_; ++o) {
            Detail_::EvaluateObsBondTables(obsPlans_[o], chunk, nPaths, &sc);
            std::fill(sc.obsTradeSoa_.begin(), sc.obsTradeSoa_.end(), 0.0);
            Detail_::AccumPlanForFilter(obsPlans_[o], chunk, nPaths, CouponFilter_::All, &sc, sc.obsTradeSoa_.data());
            Detail_::ScatterSoaToObsBuffer(sc.obsTradeSoa_.data(), nPaths, numTrades_, pathStride, mtmBuffer->data() + o * numTrades_);
        }
    }

    void LinearRevaluator_::EvaluateChunkDualBoundary(const GsrPathChunk_& chunk, Vector_<>* mtmBuffer, Vector_<>* postPaymentMtmBuffer) const {
        REQUIRE(mtmBuffer != nullptr && postPaymentMtmBuffer != nullptr, "InvalidLinearRevaluator: null dual-boundary output buffer");
        REQUIRE(boundary_ == PaymentBoundary_::Value_::PrePayment, "InvalidLinearRevaluator: dual-boundary requires PrePayment revaluator");
        const size_t nPaths = chunk.pathCount_;
        const size_t total = nPaths * numObsDates_ * numTrades_;
        mtmBuffer->Resize(total);
        postPaymentMtmBuffer->Resize(total);
        if (nPaths == 0 || numObsDates_ == 0 || numTrades_ == 0) {
            std::fill(mtmBuffer->begin(), mtmBuffer->end(), 0.0);
            std::fill(postPaymentMtmBuffer->begin(), postPaymentMtmBuffer->end(), 0.0);
            return;
        }

        Detail_::EvalScratch_ sc;
        sc.exponents_.Resize(nPaths);
        sc.obsBonds_.Resize(maxObsBonds_ * nPaths);
        sc.fixBonds_.Resize(maxFixBonds_ * nPaths);
        sc.oisRealized_.Resize(nPaths);
        sc.obsPostSoa_.Resize(numTrades_ * nPaths);
        const size_t pathStride = numObsDates_ * numTrades_;
        for (size_t o = 0; o < numObsDates_; ++o) {
            Detail_::EvaluateObsBondTables(obsPlans_[o], chunk, nPaths, &sc);
            std::fill(sc.obsPostSoa_.begin(), sc.obsPostSoa_.end(), 0.0);
            Detail_::AccumPlanForFilter(obsPlans_[o], chunk, nPaths, CouponFilter_::ExcludeOnObs, &sc, sc.obsPostSoa_.data());
            Detail_::ScatterSoaToObsBuffer(sc.obsPostSoa_.data(), nPaths, numTrades_, pathStride, postPaymentMtmBuffer->data() + o * numTrades_);
            if (obsPlans_[o].hasOnObsPayments_)
                Detail_::AccumPlanForFilter(obsPlans_[o], chunk, nPaths, CouponFilter_::OnlyOnObs, &sc, sc.obsPostSoa_.data());
            Detail_::ScatterSoaToObsBuffer(sc.obsPostSoa_.data(), nPaths, numTrades_, pathStride, mtmBuffer->data() + o * numTrades_);
        }
    }
} // namespace Dal::Xva
