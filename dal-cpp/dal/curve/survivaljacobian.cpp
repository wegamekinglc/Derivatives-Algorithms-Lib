#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>
#include <vector>

#include <dal/curve/survivaljacobian.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/operators.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        double SafeDiscount(const DiscountCurve_& curve, const Date_& from, const Date_& to) {
            const double df = curve(from, to);
            REQUIRE(std::isfinite(df) && df > 0.0, "Expected a finite positive discount factor");
            return df;
        }

        void ValidateCreditInputs(const CdsSchedule_& schedule, const Vector_<HazardPillar_>& hazards, double notional, double spread) {
            REQUIRE(std::isfinite(notional) && notional > 0. && std::isfinite(spread) && spread >= 0., "Invalid CDS notional or spread");
            ValidateHazardPillars(schedule.valuationDate_, hazards);
            REQUIRE(!schedule.premiumDates_.empty() && hazards.back().through_ >= schedule.premiumDates_.back(), "Missing hazard coverage");
        }

        struct Day_ {
            double defaultDf_;
            double accrual_;
            double scheduled_;
        };

        Vector_<Day_> Days(const CdsSchedule_& schedule, const DiscountCurve_& curve) {
            const auto today = schedule.valuationDate_;
            REQUIRE(today.IsValid() && !schedule.premiumDates_.empty(), "Expected valuation and premium dates");
            REQUIRE(schedule.recovery_ >= 0. && schedule.recovery_ < 1., "Recovery must be in [0, 1)");
            REQUIRE(schedule.settlementDays_ >= 0, "Negative settlement delay");
            Vector_<Day_> days;
            if (schedule.premiumDates_.back() > today)
                days.reserve(schedule.premiumDates_.back() - today);
            auto start = today;
            for (const auto& end : schedule.premiumDates_) {
                REQUIRE(end > start, "Premium dates must increase from valuation");
                const double couponDf = SafeDiscount(curve, today, end);
                for (int day = 1; day <= end - start; ++day) {
                    const auto settlement = start.AddDays(day).AddDays(schedule.settlementDays_);
                    const double df = SafeDiscount(curve, today, settlement);
                    const double fraction = day / 360.;
                    days.push_back({df, schedule.accrueOnDefault_ ? fraction : 0., day == end - start ? fraction * couponDf : 0.});
                }
                start = end;
            }
            return days;
        }

        template <class T_> struct Legs_ {
            T_ survival_ = T_(1.);
            T_ defaults_ = T_(0.);
            T_ scheduled_ = T_(0.);
            T_ accrued_ = T_(0.);
            T_ protection_ = T_(0.);

            [[nodiscard]] T_ Annuity() const { return scheduled_ + accrued_; }
        };

        template <class T_> T_ OneMinusExpNeg(const T_& x) {
            if constexpr (std::is_same_v<T_, double>)
                return -std::expm1(-x);
            else
                return T_(1.0) - Dal::exp(-x);
        }

        template <class T_> T_ ExpNeg(const T_& x) {
            if constexpr (std::is_same_v<T_, double>)
                return std::exp(-x);
            else
                return Dal::exp(-x);
        }

        template <class T_> Legs_<T_> Advance(Legs_<T_> legs, const Vector_<Day_>& days, int first, int last, const T_& hazard, double loss) {
            const T_ prob = OneMinusExpNeg(T_(hazard / 365.));
            const T_ survival = legs.survival_;
            for (int i = first; i < last; ++i) {
                const auto& day = days[i];
                const T_ mass = legs.survival_ * prob;
                const T_ discounted = mass * day.defaultDf_;
                legs.defaults_ += mass;
                legs.protection_ += discounted * loss;
                legs.accrued_ += discounted * day.accrual_;
                legs.survival_ -= mass;
                legs.scheduled_ += legs.survival_ * day.scheduled_;
            }
            legs.survival_ = survival * ExpNeg(T_(hazard * ((last - first) / 365.)));
            return legs;
        }

        template <class F_> double FitHazard(const F_& price, double spread) {
            const auto residual = [&](double hazard) {
                const auto legs = price(hazard);
                const double value = legs.protection_ - spread * legs.Annuity();
                REQUIRE(std::isfinite(value), "Non-finite CDS calibration residual");
                return value;
            };
            const auto floor = price(0.);
            const double scale = std::max(floor.protection_, spread * floor.Annuity());
            const double tolerance = 64. * std::numeric_limits<double>::epsilon() * scale;
            const double minimum = floor.protection_ - spread * floor.Annuity();
            REQUIRE(std::isfinite(minimum), "Non-finite CDS calibration residual");
            REQUIRE(minimum <= tolerance, "CDS quote requires negative hazard");
            if (minimum >= -tolerance)
                return 0.;

            double low = 0., high = 1.;
            // Stop when even the first day's conditional default probability rounds to one.
            while (residual(high) < 0.) {
                REQUIRE(-std::expm1(-high / 365.) < 1., "CDS quote exceeds attainable protection");
                high *= 2.;
            }
            for (int i = 0; i < 64; ++i) {
                const double mid = (low + high) * 0.5;
                if (mid == low || mid == high)
                    break;
                if (residual(mid) < 0.)
                    low = mid;
                else
                    high = mid;
            }
            return (low + high) * 0.5;
        }

        AAD::Jit::LoopBody_ BuildDailyCdsLoopBody(double loss) {
            // Invariants: [prob]; Carries: [survival, protection, accrued, scheduled]; StepParams: [defaultDf, accrual, scheduled].
            AAD::Jit::Graph_ bg{5, 3};
            const auto prob = bg.Input(0);
            const auto surv = bg.Input(1);
            const auto prot = bg.Input(2);
            const auto accr = bg.Input(3);
            const auto sched = bg.Input(4);
            const auto defDf = bg.Input(5);
            const auto dayAccr = bg.Input(6);
            const auto daySched = bg.Input(7);

            const auto mass = surv * prob;
            const auto disc = mass * defDf;
            const auto newSurv = surv - mass;
            bg.AddOutput(newSurv.slot_);
            bg.AddOutput((prot + disc * loss).slot_);
            bg.AddOutput((accr + disc * dayAccr).slot_);
            bg.AddOutput((sched + newSurv * daySched).slot_);

            AAD::Jit::LoopBody_ lb;
            lb.invariants_ = 1;
            lb.carries_ = 4;
            lb.stepParams_ = 3;
            lb.stepNormals_ = 0;
            lb.body_ = std::move(bg);
            return lb;
        }

        std::vector<double> PackSegmentDayParams(const Vector_<Day_>& days, int first, int last) {
            std::vector<double> params;
            params.reserve(static_cast<size_t>(last - first) * 3U);
            for (int d = first; d < last; ++d) {
                params.push_back(days[d].defaultDf_);
                params.push_back(days[d].accrual_);
                params.push_back(days[d].scheduled_);
            }
            return params;
        }

        template <class PackT_>
        bool ExtractCdsJacobianBatch(const AAD::Jit::Kernel_& kernel,
                                     const std::vector<PackT_>& space,
                                     size_t baseRow,
                                     size_t count,
                                     size_t m,
                                     Matrix_<>* jLambda) {
            for (size_t l = 0; l < count; ++l) {
                const size_t row = baseRow + l;
                for (size_t col = 0; col <= row && col < m; ++col) {
                    const double d = space[kernel.primalPacks_ + col][l];
                    if (!std::isfinite(d))
                        return false;
                    (*jLambda)(static_cast<int>(row), static_cast<int>(col)) = d;
                }
            }
            return true;
        }

        template <class PackT_>
        bool EvalCompiledCdsJacobianTyped(const AAD::Jit::Kernel_& kernel,
                                          const Vector_<HazardPillar_>& hazards,
                                          Matrix_<>* jLambda,
                                          Vector_<>* annuities) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t m = hazards.size();
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < m; ++i)
                space[i].fill(hazards[i].hazard_);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            for (size_t i = 0; i < m; ++i) {
                const double ann = space[kernel.outputs_[m + i]][0];
                if (!std::isfinite(ann))
                    return false;
                (*annuities)[i] = ann;
            }
            kernel.ClearSeeds(space.data());
            for (size_t baseRow = 0; baseRow < m; baseRow += LANES) {
                const size_t count = std::min(LANES, m - baseRow);
                for (size_t l = 0; l < count; ++l)
                    space[kernel.outputSeeds_[baseRow + l]][l] = 1.0;
                kernel.ClearAdjoints(space.data());
                kernel.Reverse(space.data());
                for (size_t l = 0; l < count; ++l)
                    space[kernel.outputSeeds_[baseRow + l]].fill(0.0);
                if (!ExtractCdsJacobianBatch(kernel, space, baseRow, count, m, jLambda))
                    return false;
            }
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        void RecordCdsSegmentsJit(const CdsSchedule_& schedule,
                                  const Vector_<CdsQuote_>& quotes,
                                  const Vector_<HazardPillar_>& hazards,
                                  const Vector_<Day_>& days,
                                  size_t loopBodyId,
                                  const Vector_<AAD::Jit::RecordNumber_>& activeHazards,
                                  AAD::Jit::RecordScope_* scope) {
            using Rec_ = AAD::Jit::RecordNumber_;
            const size_t m = quotes.size();
            const double loss = 1.0 - schedule.recovery_;
            std::vector<Rec_> carry{Rec_(1.0), Rec_(0.0), Rec_(0.0), Rec_(0.0)};
            Legs_<double> primalLegs;
            Vector_<Rec_> residuals;
            Vector_<Rec_> annRecs;
            residuals.reserve(m);
            annRecs.reserve(m);

            int segStart = 0;
            for (size_t j = 0; j < m; ++j) {
                const int segEnd = quotes[j].maturity_ - schedule.valuationDate_;
                const Rec_ segStartSurv = carry[0];
                const Rec_ prob = Rec_(1.0) - Dal::exp(-activeHazards[j] / 365.0);
                primalLegs = Advance(primalLegs, days, segStart, segEnd, hazards[j].hazard_, loss);
                const std::vector<double> outPrimals{primalLegs.survival_, primalLegs.protection_, primalLegs.accrued_, primalLegs.scheduled_};
                carry = scope->RecordLoop(loopBodyId, static_cast<size_t>(segEnd - segStart), 0, {prob}, carry,
                                          PackSegmentDayParams(days, segStart, segEnd), outPrimals);
                carry[0] = segStartSurv * Dal::exp(-activeHazards[j] * ((segEnd - segStart) / 365.0));
                const Rec_ annuity = carry[3] + carry[2];
                residuals.push_back(carry[1] - Rec_(quotes[j].spread_) * annuity);
                annRecs.push_back(annuity);
                segStart = segEnd;
            }
            for (size_t i = 0; i < m; ++i)
                scope->MarkOutput(residuals[i]);
            for (size_t i = 0; i < m; ++i)
                scope->MarkOutput(annRecs[i]);
        }

        bool TryComputeCdsJacobianJit(const CdsSchedule_& schedule,
                                      const Vector_<CdsQuote_>& quotes,
                                      const Vector_<HazardPillar_>& hazards,
                                      const Vector_<Day_>& days,
                                      Matrix_<>* jLambda,
                                      Vector_<>* annuities) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT")
                return false;
            try {
                AAD::Jit::RecordScope_ scope;
                scope.ShareOperations();
                const size_t loopBodyId = scope.AddLoopBody(BuildDailyCdsLoopBody(1.0 - schedule.recovery_));
                Vector_<AAD::Jit::RecordNumber_> activeHazards;
                activeHazards.reserve(quotes.size());
                for (size_t j = 0; j < quotes.size(); ++j)
                    activeHazards.push_back(scope.MarkInput(hazards[j].hazard_));
                RecordCdsSegmentsJit(schedule, quotes, hazards, days, loopBodyId, activeHazards, &scope);
                const AAD::Jit::Kernel_ kernel = scope.CompileWide();
                return kernel.lanes_ == 8 ? EvalCompiledCdsJacobianTyped<AAD::Jit::Pack512_>(kernel, hazards, jLambda, annuities)
                                          : EvalCompiledCdsJacobianTyped<AAD::Jit::Pack_>(kernel, hazards, jLambda, annuities);
            } catch (...) {
                return false;
            }
        }

        void ComputeCdsJacobianTapeFallback(const CdsSchedule_& schedule,
                                            const Vector_<CdsQuote_>& quotes,
                                            const Vector_<HazardPillar_>& hazards,
                                            const Vector_<Day_>& days,
                                            Matrix_<>* jLambda,
                                            Vector_<>* annuities) {
            const size_t m = quotes.size();
            const double loss = 1.0 - schedule.recovery_;
            for (size_t i = 0; i < m; ++i) {
                AAD::Clear(*AAD::Tape());
                Vector_<AAD::Number_> activeHazards;
                activeHazards.reserve(i + 1);
                for (size_t j = 0; j <= i; ++j)
                    activeHazards.emplace_back(hazards[j].hazard_);
                AAD::PutOnTape(activeHazards.begin(), activeHazards.end());
                AAD::NewRecording(*AAD::Tape());

                Legs_<AAD::Number_> legs;
                int segStart = 0;
                for (size_t j = 0; j <= i; ++j) {
                    const int segEnd = quotes[j].maturity_ - schedule.valuationDate_;
                    legs = Advance(legs, days, segStart, segEnd, activeHazards[j], loss);
                    segStart = segEnd;
                }
                const AAD::Number_ annuity = legs.Annuity();
                const AAD::Number_ residual = legs.protection_ - quotes[i].spread_ * annuity;
                (*annuities)[i] = AAD::Value(annuity);
                AAD::Adjoint(residual) = 1.0;
                AAD::PropagateToStart(*AAD::Tape());
                for (size_t j = 0; j <= i; ++j)
                    (*jLambda)(static_cast<int>(i), static_cast<int>(j)) = AAD::Adjoint(activeHazards[j]);
            }
        }

        Matrix_<> SolveLowerTriangularInverseColumns(const Matrix_<>& jLambda, const Vector_<>& annuities) {
            const size_t m = annuities.size();
            Matrix_<> dHazardDSpread(static_cast<int>(m), static_cast<int>(m), 0.0);
            for (size_t col = 0; col < m; ++col) {
                for (size_t row = col; row < m; ++row) {
                    double rhs = (row == col) ? annuities[row] : 0.0;
                    for (size_t k = col; k < row; ++k)
                        rhs -= jLambda(static_cast<int>(row), static_cast<int>(k)) * dHazardDSpread(static_cast<int>(k), static_cast<int>(col));
                    const double diag = jLambda(static_cast<int>(row), static_cast<int>(row));
                    REQUIRE(std::isfinite(diag) && std::abs(diag) > 1e-14, "SingularCdsJacobian: zero diagonal sensitivity in CDS bootstrap");
                    dHazardDSpread(static_cast<int>(row), static_cast<int>(col)) = rhs / diag;
                }
            }
            return dHazardDSpread;
        }
    } // namespace

    CdsValue_ PriceCreditDefaultSwap(const CdsSchedule_& schedule,
                                     double notional,
                                     double spread,
                                     const Vector_<HazardPillar_>& hazards,
                                     const DiscountCurve_& discount) {
        ValidateCreditInputs(schedule, hazards, notional, spread);
        const auto days = Days(schedule, discount);
        CdsValue_ value{};
        value.periods_.reserve(schedule.premiumDates_.size());
        const auto today = schedule.valuationDate_;
        auto start = today;
        auto pillar = hazards.begin();
        double survival = 1.;
        for (const auto& end : schedule.premiumDates_) {
            Legs_<double> legs;
            legs.survival_ = survival;
            while (start < end) {
                const auto stop = std::min(end, pillar->through_);
                legs = Advance(legs, days, start - today, stop - today, pillar->hazard_, 1. - schedule.recovery_);
                start = stop;
                if (stop == pillar->through_)
                    ++pillar;
            }
            survival = legs.survival_;
            value.periods_.push_back(
                {end, survival, legs.defaults_, notional * legs.scheduled_, notional * legs.accrued_, notional * legs.protection_});
            value.premiumAnnuity_ += notional * legs.Annuity();
            value.protectionPv_ += notional * legs.protection_;
        }
        REQUIRE(value.premiumAnnuity_ > 0. && std::isfinite(value.premiumAnnuity_), "Invalid CDS premium annuity");
        value.fairSpread_ = value.protectionPv_ / value.premiumAnnuity_;
        value.spreadPv01_ = -value.premiumAnnuity_ * 1e-4;
        value.pv_ = value.protectionPv_ - spread * value.premiumAnnuity_;
        REQUIRE(std::isfinite(value.pv_) && std::isfinite(value.fairSpread_), "Non-finite CDS value");
        return value;
    }

    Vector_<HazardPillar_> BootstrapCdsHazards(const CdsSchedule_& schedule, const Vector_<CdsQuote_>& quotes, const DiscountCurve_& discount) {
        const auto days = Days(schedule, discount);
        const auto& dates = schedule.premiumDates_;
        REQUIRE(!quotes.empty() && quotes.back().maturity_ == dates.back(), "Last quote must cover the final premium");
        Vector_<HazardPillar_> curve;
        Legs_<double> fitted;
        int start = 0;
        for (const auto& quote : quotes) {
            const int end = quote.maturity_ - schedule.valuationDate_;
            REQUIRE(end > start && std::binary_search(dates.begin(), dates.end(), quote.maturity_), "Expected increasing quoted premium dates");
            REQUIRE(std::isfinite(quote.spread_) && quote.spread_ >= 0., "Invalid CDS par spread");
            const auto price = [&](double hazard) { return Advance(fitted, days, start, end, hazard, 1. - schedule.recovery_); };
            const double hazard = FitHazard(price, quote.spread_);
            fitted = price(hazard);
            REQUIRE(fitted.Annuity() > 0. && std::abs(fitted.protection_ / fitted.Annuity() - quote.spread_) <= 1e-12 * (1. + quote.spread_),
                    "Unable to reprice CDS quote");
            curve.push_back({quote.maturity_, hazard});
            start = end;
        }
        return curve;
    }

    CdsHazardJacobian_ BootstrapCdsHazardJacobian(const CdsSchedule_& schedule, const Vector_<CdsQuote_>& quotes, const DiscountCurve_& discount) {
        const auto hazards = BootstrapCdsHazards(schedule, quotes, discount);
        const auto days = Days(schedule, discount);
        const size_t m = quotes.size();
        Matrix_<> jLambda(static_cast<int>(m), static_cast<int>(m), 0.0);
        Vector_<> annuities(m, 0.0);

        const bool usedJit = TryComputeCdsJacobianJit(schedule, quotes, hazards, days, &jLambda, &annuities);
        if (!usedJit)
            ComputeCdsJacobianTapeFallback(schedule, quotes, hazards, days, &jLambda, &annuities);

        return {hazards, SolveLowerTriangularInverseColumns(jLambda, annuities), usedJit};
    }
} // namespace Dal
