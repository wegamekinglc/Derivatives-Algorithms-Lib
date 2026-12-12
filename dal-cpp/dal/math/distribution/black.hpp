//
// Created by wegam on 2022/5/5.
//

#pragma once

#include <dal/math/operators.hpp>
#include <dal/math/distribution/base.hpp>
#include <dal/protocol/optiontype.hpp>

namespace Dal {
    namespace Distribution {
        template <class T_>
        T_ BlackOpt(const T_& fwd, const T_& vol, const T_& strike, const OptionType_& type) {
            if (IsZero(vol) || (!(fwd > 0.0 && strike > 0.0) && !IsPositive(fwd * strike)))
                return type.Payout(fwd, strike);
            T_ dMinus = log(fwd / strike) / vol - 0.5 * vol;
            T_ dPlus = dMinus + vol;
            switch (type.Switch()) {
            case OptionType_::Value_::CALL:
                return fwd * NCDF(dPlus) - strike * NCDF(dMinus);
            case OptionType_::Value_::PUT:
                return strike * NCDF(T_(-dMinus)) - fwd * NCDF(T_(-dPlus));
            case OptionType_::Value_::STRADDLE:
                return fwd * (1.0 - 2.0 * NCDF(T_(-dPlus))) + strike * (1.0 - 2.0 * NCDF(dMinus));
            default:
                THROW("invalid option type");
            }
        }

        double BlackIV(double fwd, double strike, const OptionType_& type, double price, double guess = 0.0);
        Vector_<> BlackGreeks(double fwd, double vol, double strike, const OptionType_& type);

        template <class T_>
        T_ BachelierOpt(const T_& fwd, const T_& vol, const T_& strike, const OptionType_& type) {
            if (vol == 0.0)
                return type.Payout(fwd, strike);
            const T_ diff = fwd - strike;
            const bool callItm = diff > 0.0;
            // Price the smaller leg first so rounding the ITM CDF cannot take the price below intrinsic.
            const T_ otmDiff = callItm ? T_(-diff) : diff;
            const T_ d = otmDiff / vol;
            // Keep the same Gaussian tail in both terms and their adjoints.
            const auto density = exp(-0.5 * d * d) / M_SQRT_2_PI;
            const T_ timeValue = otmDiff * (0.5 * erfc(-d / M_SQRT_2)) + vol * density;
            if (timeValue < 0.0 && vol > 0.0)
                return type.Payout(fwd, strike);
            switch (type.Switch()) {
            case OptionType_::Value_::CALL:
                return callItm ? T_(diff + timeValue) : timeValue;
            case OptionType_::Value_::PUT:
                return callItm ? timeValue : T_(timeValue - diff);
            case OptionType_::Value_::STRADDLE:
                return 2.0 * timeValue - otmDiff;
            default:
                THROW("invalid option type");
            }
        }

        double BachelierIV(double fwd, double strike, const OptionType_& type, double price, double guess = 0.0);
        Vector_<> BachelierGreeks(double fwd, double vol, double strike, const OptionType_& type);
    } // namespace Distribution

    // Shared storage and reporting for lognormal (Black) and normal (Bachelier) distributions.
    // The two public types remain distinct because their pricing math differs; only the
    // vol/forward storage, VolVega, ParameterNames, and the ParameterDerivatives dispatch
    // (which depend solely on the greeks vector) are shared here.
    class DistributionNormalLike_: public Distribution_ {
    protected:
        double f_;
        double vol_;

        [[nodiscard]] virtual Vector_<> Greeks(double strike, const OptionType_& type) const = 0;

    public:
        DistributionNormalLike_(double fwd, double deannVol): f_(fwd), vol_(deannVol) {}

        [[nodiscard]] double Forward() const override { return f_; }
        double& Vol() override { return vol_; }
        [[nodiscard]] const double& Vol() const override { return vol_; }
        [[nodiscard]] double VolVega(double strike, const OptionType_& type) const override;
        [[nodiscard]] Vector_<String_> ParameterNames() const override {
            Vector_<String_> ret_val;
            ret_val.push_back("forward");
            ret_val.push_back("vol");
            return ret_val;
        }

        [[nodiscard]] std::map<String_, double> ParameterDerivatives(double strike,
                                                                     const OptionType_& type,
                                                                     const Vector_<String_>& to_report) const override;
    };

    class DistributionBlack_: public DistributionNormalLike_ {
    public:
        DistributionBlack_(double fwd, double deannVol): DistributionNormalLike_(fwd, deannVol) {}

        [[nodiscard]] double OptionPrice(double strike, const OptionType_& type) const override {
            return Distribution::BlackOpt(f_, vol_, strike, type);
        }

    protected:
        [[nodiscard]] Vector_<> Greeks(double strike, const OptionType_& type) const override {
            return Distribution::BlackGreeks(f_, vol_, strike, type);
        }
    };

    class DistributionBachelier_: public DistributionNormalLike_ {
    public:
        DistributionBachelier_(double fwd, double deannVol): DistributionNormalLike_(fwd, deannVol) {}

        [[nodiscard]] double OptionPrice(double strike, const OptionType_& type) const override {
            return Distribution::BachelierOpt(f_, vol_, strike, type);
        }

    protected:
        [[nodiscard]] Vector_<> Greeks(double strike, const OptionType_& type) const override {
            return Distribution::BachelierGreeks(f_, vol_, strike, type);
        }
    };
} // namespace Dal
