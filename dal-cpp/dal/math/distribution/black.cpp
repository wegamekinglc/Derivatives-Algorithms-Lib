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
                static const int MAX_BRACKET_EXPANSIONS = 1024;
                static const double EXPANSION_FACTOR = 2.0;
                double upperResidual = residual(upperVol);
                int expansion = 0;
                while (upperResidual < 0.0 && expansion < MAX_BRACKET_EXPANSIONS) {
                    if (upperVol > std::numeric_limits<double>::max() / EXPANSION_FACTOR)
                        THROW("unable to bracket Bachelier volatility before endpoint overflow");
                    upperVol *= EXPANSION_FACTOR;
                    upperResidual = residual(upperVol);
                    ++expansion;
                }
                REQUIRE(upperResidual >= 0.0, "unable to bracket Bachelier volatility with a finite upper endpoint");
                return {upperVol, upperResidual};
            }

            double SolveBachelierIV(double fwd, double strike, const OptionType_& type, double price, double guess) {
                static const int MAX_SOLVE_ITERATIONS = 100;
                static const double TOL = 1.0e-10;
                static const double MIN_UPPER_VOL = 0.01;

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
                const double lowerResidual = intrinsic - price;
                const double invariantScale = max(1.0, max(std::abs(moneyness), price));
                double initialUpperVol = max(MIN_UPPER_VOL, max(std::abs(moneyness), price));
                if (guess > 0.0)
                    initialUpperVol = max(initialUpperVol, guess);
                REQUIRE(std::isfinite(initialUpperVol) && initialUpperVol > 0.0, "unable to bracket Bachelier volatility: invalid upper endpoint");
                const auto [upperVol, upperResidual] = HuntBachelierUpperBracket(initialUpperVol, residual);

                const double volTolerance = TOL * invariantScale;
                const double priceTolerance = TOL * max(1.0, price);
                BracketedBrent_ task({0.0, lowerResidual}, {upperVol, upperResidual}, volTolerance);
                Converged_ done(volTolerance, priceTolerance);
                for (int i = 0; i < MAX_SOLVE_ITERATIONS; ++i) {
                    const double vol = task.NextX();
                    if (done(task, residual(vol)))
                        return vol;
                }
                THROW("exhausted iterations in BachelierIV");
            }

            // Shared OptionType_ switch + push_back scaffolding for the (delta, vega) pair.
            // vegaScale is `fwd` for Black and `1.0` for Bachelier, reproducing the original
            // `fwd * NPDF(dPlus)` / `NPDF(d)` expressions verbatim.
            Vector_<> GreeksFromD(double d, double vegaScale, const OptionType_& type) {
                double fwdDelta = 0.0;
                double vega = 0.0;
                switch (type.Switch()) {
                case OptionType_::Value_::CALL:
                    fwdDelta = NCDF(d);
                    vega = vegaScale * NPDF(d);
                    break;
                case OptionType_::Value_::PUT:
                    fwdDelta = -NCDF(-d);
                    vega = vegaScale * NPDF(d);
                    break;
                case OptionType_::Value_::STRADDLE:
                    fwdDelta = NCDF(d) - NCDF(-d);
                    vega = 2.0 * vegaScale * NPDF(d);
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
            // Permit roundoff in the total premium without accepting a material fraction of time value.
            static constexpr double EPS = std::numeric_limits<double>::epsilon();
            const double maxPriceError = 0.25 * timeValue;
            const double priceTolerance = min(maxPriceError, max(1.0e-10 * timeValue, EPS * price));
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
                return GreeksFromD(d, fwd, type);
            }
            const double dMinus = log(fwd / strike) / vol - 0.5 * vol;
            const double dPlus = dMinus + vol;
            return GreeksFromD(dPlus, fwd, type);
        }

        double BachelierIV(double fwd, double strike, const OptionType_& type, double price, double guess) {
            return SolveBachelierIV(fwd, strike, type, price, guess);
        }

        Vector_<> BachelierGreeks(double fwd, double vol, double strike, const OptionType_& type) {
            const double diff = fwd - strike;
            if (IsZero(vol)) {
                const double d = diff == 0.0 ? 0.0 : (diff > 0.0 ? std::numeric_limits<double>::infinity()
                                                                 : -std::numeric_limits<double>::infinity());
                return GreeksFromD(d, 1.0, type);
            }
            const double d = diff / vol;
            return GreeksFromD(d, 1.0, type);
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
