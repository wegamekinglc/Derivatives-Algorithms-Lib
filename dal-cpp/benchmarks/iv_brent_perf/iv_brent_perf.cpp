// Each timed sweep prices and inverts the same 10,000 options checked at preflight.

#include <cmath>
#include <limits>

#include <dal/platform/platform.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/vectors.hpp>
#include <dal/protocol/optiontype.hpp>
#include <dal/benchmarks/bench.hpp>

using namespace Dal;

namespace {
    constexpr int kNumMoneyness = 100;
    constexpr int kNumTte = 100;
} // namespace

int main() {
    constexpr int kRepeats = 10;
    Bench::PrintHeader();

    Vector_<> moneyness(kNumMoneyness);
    for (int i = 0; i < kNumMoneyness; ++i)
        moneyness[i] = 0.6 + 0.8 * (static_cast<double>(i) + 0.5) / static_cast<double>(kNumMoneyness);
    Vector_<> tte(kNumTte);
    for (int i = 0; i < kNumTte; ++i)
        tte[i] = 0.1 + 5.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(kNumTte);

    constexpr double fwd = 100.0;
    constexpr double baseVol = 0.20;
    const OptionType_ call(OptionType_::Value_::CALL);
    const OptionType_ put(OptionType_::Value_::PUT);

    // Black: lognormal vol; Bachelier: absolute normal vol (~ baseVol * fwd keeps the
    // two scales comparable across the moneyness grid, and ensures non-trivial premiums
    // on both sides so the intrinsic-value precondition in BachelierIV holds).
    constexpr double bachVol = baseVol * fwd;

    Vector_<> moneynessBlack = moneyness; // [0.6, 1.4]
    Vector_<> moneynessBach(kNumMoneyness);
    for (int i = 0; i < kNumMoneyness; ++i)
        moneynessBach[i] = 0.85 + 0.30 * (static_cast<double>(i) + 0.5) / static_cast<double>(kNumMoneyness);

    auto runCase = [&](const char* name, const auto& pricer, const auto& ivSolver, const auto& greeks, const OptionType_& type, double pricerVol,
                       const Vector_<>& moneynessGrid) {
        auto sweep = [&](const auto& consume) {
            for (int j = 0; j < kNumTte; ++j) {
                const double vol = pricerVol * std::sqrt(tte[j]);
                for (int i = 0; i < kNumMoneyness; ++i) {
                    const double strike = fwd / moneynessGrid[i];
                    const double price = pricer(fwd, vol, strike, type);
                    consume(vol, strike, price, ivSolver(fwd, strike, type, price));
                }
            }
        };
        sweep([&](double vol, double strike, double price, double implied) {
            const double timeValue = price - type.Payout(fwd, strike);
            REQUIRE(timeValue > 0.0, "IV preflight cannot identify volatility at intrinsic value");
            const double vega = greeks(fwd, vol, strike, type)[1];
            REQUIRE(vega > 0.0, "IV preflight requires a positive vega");
            // A rounded ITM price can lose several digits of implied volatility at low vega.
            const double resolution = 4.0 * std::numeric_limits<double>::epsilon() * std::max(fwd, strike);
            REQUIRE(std::abs(implied - vol) <= 1e-8 * vol + resolution / vega, "IV preflight failed volatility recovery");
            const double error = std::abs(pricer(fwd, implied, strike, type) - price);
            REQUIRE(error <= std::min(0.25 * timeValue, std::max(1e-9 * timeValue, resolution)), "IV preflight failed repricing");
        });
        double sink = 0.0;
        auto r = Bench::Run(name, [&] { sweep([&](double, double, double, double implied) { sink += implied; }); }, 1, kRepeats);
        Bench::Print(r);
        Bench::DoNotOptimize(&sink);
    };

    runCase("BlackIV call (1e4 solves, moneyness x TTE)",
            [](double f, double v, double k, const OptionType_& t) { return Distribution::BlackOpt(f, v, k, t); },
            [](double f, double k, const OptionType_& t, double p) { return Distribution::BlackIV(f, k, t, p); },
            Distribution::BlackGreeks, call, baseVol, moneynessBlack);
    runCase("BlackIV put (1e4 solves, moneyness x TTE)",
            [](double f, double v, double k, const OptionType_& t) { return Distribution::BlackOpt(f, v, k, t); },
            [](double f, double k, const OptionType_& t, double p) { return Distribution::BlackIV(f, k, t, p); },
            Distribution::BlackGreeks, put, baseVol, moneynessBlack);
    runCase("BachelierIV call (1e4 solves, moneyness x TTE)",
            [](double f, double v, double k, const OptionType_& t) { return Distribution::BachelierOpt(f, v, k, t); },
            [](double f, double k, const OptionType_& t, double p) { return Distribution::BachelierIV(f, k, t, p); },
            Distribution::BachelierGreeks, call, bachVol, moneynessBach);
    runCase("BachelierIV put (1e4 solves, moneyness x TTE)",
            [](double f, double v, double k, const OptionType_& t) { return Distribution::BachelierOpt(f, v, k, t); },
            [](double f, double k, const OptionType_& t, double p) { return Distribution::BachelierIV(f, k, t, p); },
            Distribution::BachelierGreeks, put, bachVol, moneynessBach);

    return 0;
}
