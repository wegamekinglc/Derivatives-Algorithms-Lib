#pragma once

#include <dal/curve/curveinstrumentcalibration.hpp>
#include <dal/curve/curvescript_internal.hpp>

namespace Dal {
    inline void ValidateCandidateDiscountDates(const Date_& today,
                                               const std::optional<std::pair<Date_, Date_>>& domain,
                                               const String_& routeId,
                                               const Date_& from,
                                               const Date_& to) {
        if (!(from.IsValid() && to.IsValid() && from >= today && to >= from))
            CalibrationInternal::Fail("CalibrationContextMismatch", "/candidate/dates",
                                      "ordered dates on or after valuation; history is resolved before evaluation");
        if (domain && (from < domain->first || to > domain->second))
            CalibrationInternal::Fail("CalibrationContextMismatch", "/routes/" + routeId + "/horizon",
                                      "live rate intervals and actual payments within explicit curve coverage");
    }
    template <class T_>
    T_ CandidateCurveProvider_<T_>::Discount(const CurveBinding_& binding, const CurveScriptRoute_& route, const Date_& from, const Date_& to) const {
        ValidateCandidateDiscountDates(geometry_->geometry_.today_, binding.domain_, route.id_, from, to);
        T_ value = binding.target_ ? (*binding.target_)(from, to) : T_((*binding.background_)(from, to));
        if (binding.factor_)
            value *= (*binding.factor_)(from, to);
        if (!(std::isfinite(Dal::Value(value)) && Dal::Value(value) > 0.))
            CalibrationInternal::Fail("CalibrationNumericalFailure", "/routes/" + route.id_, "finite positive discount factor");
        return value;
    }
    template <class T_>
    T_ CandidateCurveProvider_<T_>::Forward(
        const CurveBinding_& binding, const CurveScriptRoute_& route, const Date_& start, const Date_& end, const DayBasis_& basis) const {
        const double accrual = basis(start, end, nullptr);
        if (!(std::isfinite(accrual) && accrual > 0.))
            CalibrationInternal::Fail("InvalidCalibrationPlan", "/routes/" + route.id_ + "/accrual", "explicit positive accrual");
        const T_ value = (T_(1.) / Discount(binding, route, start, end) - T_(1.)) / accrual;
        if (!std::isfinite(Dal::Value(value))) {
            CalibrationDiagnostic_ d;
            d.stage_ = CalibrationStage_::Value_::Evaluate;
            CalibrationInternal::Fail("CalibrationNumericalFailure", "/routes/" + route.id_ + "/forward", "finite forward in native rate units",
                                      CalibrationInternal::NumberText(Dal::Value(value)), d);
        }
        return value;
    }
} // namespace Dal

namespace Dal::CurveScriptInternal {
    template <class T_, class F_> T_ ObserveChecked(const CalibrationCurveObservation_& observation, F_&& evaluate) {
        try {
            return evaluate();
        } catch (const CalibrationError_& error) {
            auto d = error.Failure().diagnostic_;
            d.stage_ = CalibrationStage_::Value_::Evaluate;
            d.sourceRow_ = observation.source_.sourceRow_;
            d.eventDate_ = observation.source_.eventDate_;
            d.statement_ = observation.source_.statement_;
            CalibrationInternal::Fail(d.code_, d.field_.value_or(Field(d)), d.expected_.value_or("resolvable explicit curve observation"),
                                      observation.index_ + "; fixing=" + Date::ToString(observation.fixing_) + "; " + d.actual_.value_or(""), d);
        }
    }
    template <class T_> T_ Observe(const CalibrationCurveObservation_& observation, const CandidateCurveProvider_<T_>& provider) {
        return ObserveChecked<T_>(observation, [&]() -> T_ {
            if (observation.known_)
                return T_(*observation.known_);
            const auto& route = provider.Route(observation.route_, observation.projection_);
            const auto curve = provider.Bind(route);
            return observation.projection_ ? provider.Forward(curve, route, observation.start_, observation.end_, observation.basis_)
                                           : provider.Discount(curve, route, observation.start_, observation.end_);
        });
    }
    template <class T_>
    T_ Observe(const CalibrationCurveObservation_& observation,
               const CandidateCurveProvider_<T_>& provider,
               const CurveScriptRoute_& route,
               const typename CandidateCurveProvider_<T_>::CurveBinding_& curve) {
        return ObserveChecked<T_>(observation, [&]() -> T_ {
            if (observation.known_)
                return T_(*observation.known_);
            return observation.projection_ ? provider.Forward(curve, route, observation.start_, observation.end_, observation.basis_)
                                           : provider.Discount(curve, route, observation.start_, observation.end_);
        });
    }
    template <class T_> struct ObservationBinding_ {
        const CurveScriptRoute_* route_ = nullptr;
        typename CandidateCurveProvider_<T_>::CurveBinding_ curve_;
    };
    template <class T_>
    void BindObservations(const CalibrationCurveFamilyDescriptor_& descriptor,
                          const CandidateCurveProvider_<T_>& provider,
                          Vector_<ObservationBinding_<T_>>* bindings) {
        bindings->clear();
        bindings->reserve(descriptor.observations_.size());
        ObservationBinding_<T_> previous;
        for (const auto& observation : descriptor.observations_) {
            if (observation.known_)
                bindings->push_back({});
            else {
                if (!previous.route_ || previous.route_->projection_ != observation.projection_ ||
                    !std::equal(previous.route_->id_.begin(), previous.route_->id_.end(), observation.route_.begin(), observation.route_.end())) {
                    const auto& route = provider.Route(observation.route_, observation.projection_);
                    previous = {&route, provider.Bind(route)};
                }
                bindings->push_back(previous);
            }
        }
    }
    template <class T_> struct EvaluationScratch_ {
        ProgramValues_<Affine_<T_>> affine_;
        ProgramValues_<T_> independent_;
        SmallProgramValues_<Affine_<T_>> affineSmall_;
        SmallProgramValues_<T_> independentSmall_;
        Vector_<ObservationBinding_<T_>> observations_;
    };
    template <class T_, class F_>
    Affine_<T_> EvaluatePayment(const CalibrationCurvePayment_& flow, const F_& fixing, EvaluationScratch_<T_>* scratch) {
        const bool small = flow.program_.size() <= SmallProgramValues_<Affine_<T_>>::LOCAL_SIZE;
        if (flow.program_.back().dependent_) {
            if (small)
                return Evaluate<T_>(flow, fixing, CalibrationStage_::Value_::Evaluate, &scratch->affineSmall_);
            return Evaluate<T_>(flow, fixing, CalibrationStage_::Value_::Evaluate, &scratch->affine_);
        }
        if (small)
            return {T_(0.), EvaluateIndependent<T_>(flow, fixing, CalibrationStage_::Value_::Evaluate, &scratch->independentSmall_)};
        return {T_(0.), EvaluateIndependent<T_>(flow, fixing, CalibrationStage_::Value_::Evaluate, &scratch->independent_)};
    }
    template <class T_>
    Affine_<T_> Coefficients(const PreparedCalibrationInstrument_& plan,
                             const CandidateCurveProvider_<T_>& provider,
                             const Date_& today,
                             EvaluationScratch_<T_>* scratch = nullptr) {
        const auto& descriptor = *std::get<CalibrationCurveFamily_>(plan.Descriptor());
        Affine_<T_> total;
        EvaluationScratch_<T_> local;
        auto& workspace = scratch ? *scratch : local;
        const auto& route = provider.Route(plan.Instrument()->Definition()->Spec().header_.discountRoute_, false);
        const auto curve = provider.Bind(route);
        auto& observations = workspace.observations_;
        BindObservations(descriptor, provider, &observations);
        for (const auto& flow : descriptor.payments_) {
            const auto fixing = [&](size_t index) -> T_ {
                const auto& observation = descriptor.observations_[index];
                if (observation.known_)
                    return T_(*observation.known_);
                const auto& bound = observations[index];
                return Observe(observation, provider, *bound.route_, bound.curve_);
            };
            const auto ab = EvaluatePayment<T_>(flow, fixing, &workspace);
            const auto discount = provider.Discount(curve, route, today, flow.payment_);
            total.a_ += ab.a_ * discount;
            total.b_ += ab.b_ * discount;
        }
        CheckCompoundedAnnuity(descriptor, Dal::Value(total.a_));
        return total;
    }
    template <class T_> T_ Measure(const PreparedCalibrationInstrument_& plan, const Affine_<T_>& total) {
        const auto& descriptor = *std::get<CalibrationCurveFamily_>(plan.Descriptor());
        if (plan.Measure().kind_ == CalibrationMeasureKind_::Value_::Price)
            return total.b_ + descriptor.coupon_ * total.a_;
        const auto& measure = plan.Measure();
        CalibrationInternal::Check(measure.annuitySign_ && measure.minAbsAnnuity_, "InvalidCalibrationAnnuity", "/annuity", "annuity sign and floor");
        CheckSignedAnnuity(Dal::Value(total.a_), *measure.annuitySign_, *measure.minAbsAnnuity_);
        return -total.b_ / total.a_;
    }
    template <class T_>
    T_ Measure(const PreparedCalibrationInstrument_& plan,
               const CandidateCurveProvider_<T_>& provider,
               const Date_& today,
               EvaluationScratch_<T_>* scratch = nullptr) {
        return Measure(plan, Coefficients(plan, provider, today, scratch));
    }
    inline bool CanShareCoefficients(const PreparedCalibrationInstrument_& left, const PreparedCalibrationInstrument_& right) {
        const auto* lhs = std::get_if<CalibrationCurveFamily_>(&left.Descriptor());
        const auto* rhs = std::get_if<CalibrationCurveFamily_>(&right.Descriptor());
        return lhs && rhs && (*lhs)->compounded_ && (*rhs)->compounded_ &&
               left.Instrument()->InstrumentIdentity() == right.Instrument()->InstrumentIdentity() &&
               left.ContextIdentity() == right.ContextIdentity() && left.CompilerIdentity() == right.CompilerIdentity();
    }
} // namespace Dal::CurveScriptInternal
