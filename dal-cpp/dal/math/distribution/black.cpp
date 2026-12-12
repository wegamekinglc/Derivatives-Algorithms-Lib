//
// Created by wegam on 2022/5/5.
//

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <dal/math/distribution/black.hpp>
#include <dal/math/rootfind.hpp>
#include <dal/math/specialfunctions.hpp>

#include <cmath>
#include <limits>
#include <utility>

namespace Dal {
    namespace Distribution {
        namespace {
            double PremiumTolerance(double price, double timeValue) {
                // Permit total-premium roundoff without losing a material fraction of time value.
                return min(0.25 * timeValue, max(1.0e-10 * timeValue, std::numeric_limits<double>::epsilon() * price));
            }

            template <class Pricer_>
            double SolveLegacyBlackIV(double fwd, double price, Pricer_ pricer, double logGuess) {
                static const int MAX_ITERATIONS = 30;
                static const double TOL = 1.0e-10;
                Brent_ task(logGuess);
                Converged_ done(TOL * max(1.0, std::abs(fwd)), TOL * max(1.0, price));
                for (int i = 0; i < MAX_ITERATIONS; ++i) {
                    const double vol = exp(task.NextX());
                    if (done(task, pricer(vol) - price))
                        return vol;
                }
                THROW("exhausted iterations in BlackIV");
            }

            double BlackUpperPrice(double fwd, double strike, const OptionType_& type) {
                switch (type.Switch()) {
                case OptionType_::Value_::CALL:
                    return fwd;
                case OptionType_::Value_::PUT:
                    return strike;
                case OptionType_::Value_::STRADDLE:
                    return fwd + strike;
                default:
                    THROW("invalid option type");
                }
            }

            double BachelierResidual(double fwd, double strike, const OptionType_& type, double price, double vol) {
                REQUIRE(std::isfinite(vol) && vol >= 0.0, "non-finite or negative volatility in BachelierIV");
                const double optionPrice = BachelierOpt(fwd, vol, strike, type);
                REQUIRE(std::isfinite(optionPrice), "unable to bracket Bachelier volatility: non-finite option price");
                const double value = optionPrice - price;
                REQUIRE(std::isfinite(value), "unable to bracket Bachelier volatility: non-finite residual");
                return value;
            }

            template <class Residual_> std::pair<double, double> HuntBachelierUpperBracket(double upperVol, Residual_ residual) {
                static constexpr double MAX_VOL = std::numeric_limits<double>::max();
                double upperResidual = residual(upperVol);
                for (int step = 0; step < 2 && upperResidual < 0.0 && upperVol < MAX_VOL; ++step) {
                    upperVol = upperVol > MAX_VOL / 2.0 ? MAX_VOL : upperVol * 2.0;
                    upperResidual = residual(upperVol);
                }
                REQUIRE(upperResidual >= 0.0, "unable to bracket Bachelier volatility with a finite upper endpoint");
                return {upperVol, upperResidual};
            }

            template <class Residual_>
            double TryBachelierNewton(double gap, double timeValue, double legs, double tolerance, Residual_ residual) {
                const double otmPrice = timeValue / legs;
                if (otmPrice <= 0.001 * gap)
                    return 0.0;

                // Invert the first two even terms of the straddle price near the money.
                const double atmVol = M_SQRT_2_PI * (otmPrice + 0.5 * gap);
                if (atmVol > std::numeric_limits<double>::max() / 2.0)
                    return 0.0;
                double vol = atmVol - 0.5 * gap * (gap / atmVol);
                for (int i = 0; i < 6 && vol > 0.0; ++i) {
                    const double error = residual(vol);
                    if (std::abs(error) <= tolerance)
                        return vol;
                    const double d = gap / vol;
                    const double vega = legs * std::exp(-0.5 * d * d) / M_SQRT_2_PI;
                    if (vega == 0.0)
                        break;
                    vol -= error / vega;
                }
                return 0.0;
            }

            double SolveBachelierIV(double fwd, double strike, const OptionType_& type, double price, double guess) {
                static const int MAX_SOLVE_ITERATIONS = 100;
                static constexpr double EPS = std::numeric_limits<double>::epsilon();

                REQUIRE(std::isfinite(fwd), "non-finite forward in BachelierIV");
                REQUIRE(std::isfinite(strike), "non-finite strike in BachelierIV");
                REQUIRE(std::isfinite(price), "non-finite price in BachelierIV");
                REQUIRE(std::isfinite(guess), "non-finite guess in BachelierIV");

                const double moneyness = fwd - strike;
                REQUIRE(std::isfinite(moneyness), "non-finite moneyness in BachelierIV");
                const double intrinsic = type.Payout(fwd, strike);
                REQUIRE(std::isfinite(intrinsic), "non-finite intrinsic value in BachelierIV");
                REQUIRE(price >= intrinsic, "value below intrinsic value in BachelierIV");
                if (price == intrinsic)
                    return 0.0;

                auto residual = [&](double vol) { return BachelierResidual(fwd, strike, type, price, vol); };
                const double timeValue = price - intrinsic;
                const double priceTolerance = PremiumTolerance(price, timeValue);
                const double legs = type.Switch() == OptionType_::Value_::STRADDLE ? 2.0 : 1.0;
                const double gap = std::abs(moneyness);
                const double candidate = TryBachelierNewton(gap, timeValue, legs, priceTolerance, residual);
                if (candidate > 0.0)
                    return candidate;

                const double scale = max(gap, price);
                // At four times this scale even the OTM leg is worth at least scale.
                const double initialUpperVol = guess > scale && guess / 4.0 <= scale ? guess : scale;
                const auto [upperVol, upperResidual] = HuntBachelierUpperBracket(initialUpperVol, residual);
                if (upperResidual <= priceTolerance)
                    return upperVol;

                // Normalize the search, but accept only a successful repricing in the original units.
                auto task = BracketedBrent_::WithSafeResiduals({0.0, -timeValue / upperVol}, {1.0, upperResidual / upperVol}, EPS);
                for (int i = 0; i < MAX_SOLVE_ITERATIONS; ++i) {
                    const double vol = task.NextX() * upperVol;
                    const double error = residual(vol);
                    if (std::abs(error) <= priceTolerance)
                        return vol;
                    task.PutY(error / upperVol);
                }
                THROW("exhausted iterations in BachelierIV");
            }

            Vector_<> GreeksFromD(double d, double vegaScale, double density, const OptionType_& type) {
                double fwdDelta = 0.0;
                double vega = 0.0;
                switch (type.Switch()) {
                case OptionType_::Value_::CALL:
                    fwdDelta = NCDF(d);
                    vega = vegaScale * density;
                    break;
                case OptionType_::Value_::PUT:
                    fwdDelta = -NCDF(-d);
                    vega = vegaScale * density;
                    break;
                case OptionType_::Value_::STRADDLE:
                    fwdDelta = NCDF(d) - NCDF(-d);
                    vega = 2.0 * vegaScale * density;
                    break;
                default:
                    THROW("invalid option type");
                }
                Vector_<> ret_val;
                ret_val.push_back(fwdDelta);
                ret_val.push_back(vega);
                return ret_val;
            }
        } // namespace

        double BlackIV(double fwd, double strike, const OptionType_& type, double price, double guess) {
            const double intrinsic = type.Payout(fwd, strike);
            REQUIRE(price >= intrinsic, "value below intrinsic value in BlackIV");
            if (price == intrinsic)
                return 0.0;
            auto pricer = [&](double vol) { return BlackOpt(fwd, vol, strike, type); };
            const double logGuess = guess > 0.0 ? log(guess) : -1.5;
            if (!(fwd > 0.0 && strike > 0.0 && std::isfinite(fwd) && std::isfinite(strike) && std::isfinite(price)))
                return SolveLegacyBlackIV(fwd, price, pricer, logGuess);

            REQUIRE(price < BlackUpperPrice(fwd, strike, type), "exhausted iterations in BlackIV");

            const double scale = max(fwd, max(strike, price));
            const double timeValue = price - intrinsic;
            static constexpr double EPS = std::numeric_limits<double>::epsilon();
            const double maxPriceError = 0.25 * timeValue;
            const double priceTolerance = PremiumTolerance(price, timeValue);
            // BlackOpt combines terms at forward and strike scale, even for a much smaller premium.
            const double priceResolution = min(maxPriceError, 4.0 * EPS * scale);
            static const int MAX_ITERATIONS = 100;
            auto task = Brent_::WithSafeResiduals(logGuess);
            double bestVol = 0.0;
            double bestError = std::numeric_limits<double>::infinity();
            for (int i = 0; i < MAX_ITERATIONS; ++i) {
                const double logVol = task.NextX();
                const double vol = exp(logVol);
                if (!std::isfinite(vol))
                    break;
                const double error = pricer(vol) - price;
                const double absError = std::abs(error);
                if (absError <= priceTolerance)
                    return vol;
                double residual = error / scale;
                if (error == std::numeric_limits<double>::infinity()) {
                    // An overflowing trial is above the finite quote. Recover its residual at a safe scale.
                    const double scaledError = BlackOpt(fwd / scale, vol, strike / scale, type) - price / scale;
                    residual = max(EPS, scaledError);
                }
                if (!std::isfinite(residual) || residual == 0.0)
                    break;
                if (absError < bestError) {
                    bestVol = vol;
                    bestError = absError;
                }
                task.PutY(residual);
                if (task.BracketWidth() <= 4.0 * EPS * max(1.0, std::abs(logVol))) {
                    if (bestError <= priceResolution)
                        return bestVol;
                    break;
                }
            }
            THROW("exhausted iterations in BlackIV");
        }

        Vector_<> BlackGreeks(double fwd, double vol, double strike, const OptionType_& type) {
            if (IsZero(vol)) {
                const double d = fwd == strike ? 0.0 : (fwd > strike ? std::numeric_limits<double>::infinity()
                                                                     : -std::numeric_limits<double>::infinity());
                return GreeksFromD(d, fwd, NPDF(d), type);
            }
            const double dMinus = log(fwd / strike) / vol - 0.5 * vol;
            const double dPlus = dMinus + vol;
            return GreeksFromD(dPlus, fwd, NPDF(dPlus), type);
        }

        double BachelierIV(double fwd, double strike, const OptionType_& type, double price, double guess) {
            return SolveBachelierIV(fwd, strike, type, price, guess);
        }

        Vector_<> BachelierGreeks(double fwd, double vol, double strike, const OptionType_& type) {
            const double diff = fwd - strike;
            if (vol == 0.0) {
                const double d = diff == 0.0 ? 0.0 : (diff > 0.0 ? std::numeric_limits<double>::infinity()
                                                                 : -std::numeric_limits<double>::infinity());
                return GreeksFromD(d, 1.0, NPDF(d), type);
            }
            const double d = diff / vol;
            return GreeksFromD(d, 1.0, std::exp(-0.5 * d * d) / M_SQRT_2_PI, type);
        }
    } // namespace Distribution

    double DistributionNormalLike_::VolVega(double strike, const OptionType_& type) const {
        Vector_<> greeks = Greeks(strike, type);
        return vol_ * greeks[1];
    }

    std::map<String_, double>
    DistributionNormalLike_::ParameterDerivatives(double strike, const OptionType_& type, const Vector_<String_>& to_report) const {
        Vector_<> greeks = Greeks(strike, type);
        std::map<String_, double> ret_val;
        for (const auto& name : to_report) {
            if (name == "delta")
                ret_val.insert({String_("delta"), greeks[0]});
            else if (name == "vega")
                ret_val.insert({String_("vega"), greeks[1]});
            else if (name == "volvega")
                ret_val.insert({String_("volvega"), vol_ * greeks[1]});
            else
                THROW("not known greek name " + name);
        }
        return ret_val;
    }
} // namespace Dal
