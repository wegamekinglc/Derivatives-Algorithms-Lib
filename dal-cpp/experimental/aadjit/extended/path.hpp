#pragma once

#include <dal/math/random/sobol.hpp>

#include "contract.hpp"

namespace Dal::JitStudy::Extended {
    inline auto Draws(const Contract_& c, size_t first) {
        auto rng = NewSobol(static_cast<int>(c.steps_), 2048);
        rng->SkipNormalTo(first + c.offset_);
        return rng;
    }

    template <class T_> T_ Greater(const T_& a, const T_& b) { return a < b ? b : a; }
    template <class T_> T_ Lesser(const T_& a, const T_& b) { return a > b ? b : a; }
    template <class T_> T_ Constant(const T_&, double x) { return T_(x); }

    template <class T_> void ApplyConstant(const Instruction_& op, T_* value) {
        switch (op.op_) {
        case Script::Max2Const:
            (*value) = Greater((*value), Constant((*value), op.value_));
            break;
        case Script::SubConst:
            (*value) = (*value) - op.value_;
            break;
        case Script::ConstSub:
            (*value) = op.value_ - (*value);
            break;
        case Script::MultiConst:
            (*value) = (*value) * op.value_;
            break;
        default:
            THROW("Unexpected decoded operation");
        }
    }

    template <class T_> T_ Amount(const Event_& e, const std::array<T_, 4>& observations) {
        std::array<T_, 4> stack;
        size_t n = 0;
        for (const auto& op : e.ops_) {
            switch (op.op_) {
            case Script::Spot:
            case Script::LoadObservation:
                stack[n++] = observations[op.slot_];
                break;
            case Script::Add:
                stack[n - 2] = stack[n - 2] + stack[n - 1];
                --n;
                break;
            case Script::Sub:
                stack[n - 2] = stack[n - 2] - stack[n - 1];
                --n;
                break;
            case Script::Max2:
                stack[n - 2] = Greater(stack[n - 2], stack[n - 1]);
                --n;
                break;
            case Script::Min2:
                stack[n - 2] = Lesser(stack[n - 2], stack[n - 1]);
                --n;
                break;
            default:
                ApplyConstant(op, &stack[n - 1]);
            }
        }
        return stack[0];
    }

    template <class T_> T_ Exercise(const Fit_& fit, const T_& spot, const T_& h, const T_& hold) {
        const auto& coefficients = fit.coefficients_;
        T_ continuation = Constant(spot, coefficients.back());
        if (coefficients.size() > 1) {
            const T_ u = (spot - fit.mean_) / fit.sigma_;
            for (size_t j = coefficients.size() - 1; j > 0; --j)
                continuation = continuation * u + coefficients[j - 1];
        }
        const auto clamp = [&](const T_& t) { return Lesser(Greater(t, Constant(t, 0.0)), Constant(t, 1.0)); };
        const T_ degree = clamp((h - continuation + 0.5 * WIDTH) / WIDTH) * clamp(h / WIDTH);
        return degree * h + (1.0 - degree) * hold;
    }

    template <class T_> struct Bond_ {
        double first_, second_;
        T_ intercept_;
    };

    template <class T_> struct Step_ {
        T_ drift_, driftB_, vol_, volB_, numeraire_;
        std::vector<Bond_<T_>> bonds_;
    };

    // Constant two-factor covariance and two loading intervals, with all fixing dates in the first interval.
    template <class T_> void RateStep(const Event_& e, const std::array<T_, 4>& x, Step_<T_>* step) {
        const double t = e.t_, dt = e.dt_, previous = t - dt;
        const T_ c00 = x[2] * x[2], c11 = x[3] * x[3], c01 = GSR_RHO * x[2] * x[3];
        const T_ h0 = c00 - 0.4 * c01, h1 = c01 - 0.4 * c11;
        step->vol_ = x[2] * std::sqrt(dt);
        step->volB_ = x[3] * std::sqrt(dt);
        step->drift_ = 0.5 * (dt * previous * t + 0.25 * dt * dt * dt) * (h0 - 0.4 * h1) - dt * x[0];
        for (double maturity : e.maturities_) {
            const double near = std::min(1.0, maturity) - t, far = std::max(maturity - 1.0, 0.0);
            const double b0 = near + 0.8 * far, b1 = -0.4 * near + 0.6 * far;
            const T_ curve = std::min(1.0, maturity) * x[0] + (far / 4.0) * (x[1] - x[0]);
            const T_ variance = b0 * b0 * c00 + 2.0 * b0 * b1 * c01 + b1 * b1 * c11;
            const T_ intercept = curve - t * x[0] - 0.5 * t * t * (b0 * h0 + b1 * h1) - 0.5 * t * variance;
            step->bonds_.push_back({b0, b1, intercept});
        }
    }

    template <class T_> class Path_ {
        const Contract_& contract_;
        T_ a_, b_, zero_;
        std::vector<Step_<T_>> steps_;

    public:
        Path_(const Contract_& c, const std::array<T_, 4>& x) : contract_(c), zero_(Constant(x[0], 0.0)), steps_(c.events_.size()) {
            using std::exp;
            using std::log;
            if (c.family_ != Family_::RATES)
                a_ = log(x[0]);
            if (c.family_ == Family_::EQUITY)
                b_ = log(x[1]);
            for (size_t i = 0; i < steps_.size(); ++i) {
                auto& s = steps_[i];
                const auto& e = c.events_[i];
                if (c.family_ == Family_::RATES) {
                    RateStep(e, x, &s);
                } else if (c.family_ == Family_::EQUITY) {
                    s.drift_ = (0.03 - 0.01 - 0.5 * x[2] * x[2]) * e.dt_;
                    s.driftB_ = (0.03 - 0.02 - 0.5 * x[3] * x[3]) * e.dt_;
                    s.vol_ = x[2] * std::sqrt(e.dt_);
                    s.volB_ = x[3] * std::sqrt(e.dt_);
                    s.numeraire_ = Constant(x[0], std::exp(0.03 * e.t_));
                } else {
                    s.drift_ = (x[2] - x[3] - 0.5 * x[1] * x[1]) * e.dt_;
                    s.vol_ = x[1] * std::sqrt(e.dt_);
                    s.numeraire_ = exp(x[2] * e.t_);
                }
            }
        }

        template <class Z_> T_ ExercisePath(const Z_* z) const {
            using std::exp;
            std::array<T_, 4> obs;
            std::array<T_, 8> spots, amounts;
            T_ level = a_;
            for (size_t i = 0; i < steps_.size(); ++i) {
                level = level + (steps_[i].drift_ + steps_[i].vol_ * z[i]);
                spots[i] = exp(level);
                obs[0] = spots[i];
                amounts[i] = Amount(contract_.events_[i], obs);
            }
            T_ value = amounts[steps_.size() - 1];
            for (size_t i = steps_.size() - 1; i-- > 0;) {
                const T_ hold = value * (steps_[i].numeraire_ / steps_[i + 1].numeraire_);
                value = Exercise(contract_.policy_[i], spots[i], amounts[i], hold);
            }
            return value / steps_[0].numeraire_;
        }

        template <class Z_> T_ operator()(const Z_* z) const {
            using std::exp;
            const auto& events = contract_.events_;
            std::array<T_, 4> obs;
            if (contract_.family_ == Family_::EXERCISE)
                return ExercisePath(z);
            const bool rates = contract_.family_ == Family_::RATES;
            const double rho = rates ? GSR_RHO : EQUITY_RHO;
            T_ a = rates ? zero_ : a_, b = rates ? zero_ : b_, logN = zero_, value = zero_;
            for (size_t i = 0; i < steps_.size(); ++i) {
                const auto& s = steps_[i];
                const auto& e = events[i];
                const Z_ second = rho * z[2 * i] + std::sqrt(1 - rho * rho) * z[2 * i + 1];
                if (rates) {
                    const T_ da = s.vol_ * z[2 * i], db = s.volB_ * second;
                    logN = logN + s.drift_ + e.dt_ * (a - 0.4 * b) + 0.5 * e.dt_ * (da - 0.4 * db);
                    a = a + da;
                    b = b + db;
                    for (size_t j = 0; j < s.bonds_.size(); ++j) {
                        const auto& bond = s.bonds_[j];
                        obs[j] = exp(bond.intercept_ - bond.first_ * a - bond.second_ * b);
                    }
                    value = value + Amount(e, obs) / exp(logN);
                } else {
                    a = a + (s.drift_ + s.vol_ * z[2 * i]);
                    b = b + (s.driftB_ + s.volB_ * second);
                    obs[0] = exp(a);
                    obs[1] = exp(b);
                    value = value + Amount(e, obs) / s.numeraire_;
                }
            }
            return value;
        }
    };
} // namespace Dal::JitStudy::Extended
