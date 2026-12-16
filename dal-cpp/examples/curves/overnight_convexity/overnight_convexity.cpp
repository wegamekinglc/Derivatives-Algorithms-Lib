#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/overnightfuture.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/rootfind.hpp>
#include <dal/platform/initall.hpp>
#include <dal/storage/json.hpp>
#include <dal/time/holidays.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    const Date_ START(2032, 1, 5), TODAY = START.AddDays(-5 * 365);
    constexpr double REVERSION = .03;
    constexpr double MARKET = 96.938400917314;

    PreparedOvernightFuture_ Contract(const char* method) {
        OvernightFutureSpec_ s;
        s.index_ = "GBP-EXAMPLE-ON";
        s.currency_ = Ccy_("GBP");
        s.method_ = OvernightFutureMethod_(method);
        s.basis_ = DayBasis_("ACT_365F");
        s.start_ = START;
        s.end_ = s.settlement_ = START.AddDays(91);
        s.contracts_ = 2.;
        s.pointValue_ = 2500.;
        s.referencePrice_ = 96.;
        for (auto day = START; day < s.end_;) {
            const auto next = Holidays::NextBus(Holidays::None(), day.AddDays(1));
            s.observations_.push_back({day, next, DateTime_(next, 9)});
            day = next;
        }
        return PreparedOvernightFuture_(s, DateTime_(TODAY), MarketFixingSnapshot_());
    }

    PreparedOvernightFutureScript_ Reload(const PreparedOvernightFuture_& future, const DiscountCurve_& curve) {
        const auto source = future.ExportHullWhite(curve, {REVERSION, .01});
        const auto archive = JSON::WriteString(*source);
        const auto loaded = handle_cast<Script::ScriptProductData_>(JSON::ReadString(archive, false));
        return PreparedOvernightFutureScript_(future, *loaded);
    }

    double FitVolatility(const PreparedOvernightFutureScript_& script, const DiscountCurve_& curve, double market) {
        const auto residual = [&](double sigma) { return script.EvaluateHullWhite(curve, true, {REVERSION, sigma}).price_ - market; };
        auto solver = BracketedBrent_::WithSafeResiduals({0., residual(0.)}, {.02, residual(.02)}, 1.e-13);
        for (int i = 0; i < 64; ++i) {
            const double sigma = solver.NextX();
            const double error = residual(sigma);
            if (std::abs(error) < 1.e-12)
                return sigma;
            solver.PutY(error);
        }
        THROW("Implied volatility did not converge");
    }

    double Show(const char* name,
                const PreparedOvernightFuture_& future,
                const PreparedOvernightFutureScript_& script,
                const DiscountCurve_& curve,
                double sigma) {
        const OvernightFutureHullWhite_<double> params{REVERSION, sigma};
        const auto native = future.EvaluateHullWhite(curve, params);
        const auto interpreted = script.EvaluateHullWhite(curve, false, params);
        REQUIRE(std::abs(native.margin_ - interpreted.margin_) < 1.e-6, "Interpreted margin mismatch");

        AAD::RecordingScope_ recording;
        AAD::Number_ rate;
        OvernightFutureHullWhite_<AAD::Number_> model;
        recording.RegisterInput(rate, .03);
        recording.RegisterInput(model.meanReversion_, REVERSION);
        recording.RegisterInput(model.volatility_, sigma);
        recording.StartRecording();
        const Tape::DiscountPWC_<AAD::Number_> active("forecast", "GBP", {TODAY}, {rate});
        auto result = script.EvaluateHullWhite(active, true, model);
        recording.FinishRecording();
        AAD::Adjoint(result.margin_) = 1.;
        recording.Reverse();
        REQUIRE(std::abs(AAD::Value(result.margin_) - native.margin_) < 1.e-6, "Compiled margin mismatch");
        const double vega = AAD::AdjointValue(model.volatility_);
        std::cout << std::left << std::setw(12) << name << std::right << std::setw(14) << ExampleFloat(native.price_, 8) << std::setw(14)
                  << ExampleFloat(AAD::Value(result.price_), 8) << std::setw(13) << ExampleFloat(native.adjustment_ * 1.e4, 6) << std::setw(14)
                  << ExampleFloat(AAD::AdjointValue(rate) * 1.e-4, 6) << std::setw(14)
                  << ExampleFloat(AAD::AdjointValue(model.meanReversion_) * 1.e-4, 6) << std::setw(14) << ExampleFloat(vega * 1.e-4, 6) << '\n';
        return vega;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const Tape::DiscountPWC_<double> curve("forecast", "GBP", {TODAY}, {.03});
    const auto compound = Contract("Compound"), average = Contract("Arithmetic");
    const auto calibration = Reload(compound, curve), trade = Reload(average, curve);
    const double sigma = FitVolatility(calibration, curve, MARKET);
    const double fitted = calibration.EvaluateHullWhite(curve, true, {REVERSION, sigma}).price_;
    REQUIRE(std::abs(sigma - .0065) < 1.e-10, "Incorrect implied volatility");
    std::cout << "Compound quote (points)   market " << ExampleFloat(MARKET, 8) << "   fitted " << ExampleFloat(fitted, 8) << "   residual "
              << ExampleFloat(fitted - MARKET, 8) << "   volatility " << ExampleFloat(sigma * 1.e4) << " bp\n"
              << "Method         Native (pt)    AADET (pt)       c (bp)   Curve GBP/bp      a GBP/bp  Sigma GBP/bp\n";
    const double calibrationVega = Show("Compound", compound, calibration, curve, sigma);
    const double tradeVega = Show("Arithmetic", average, trade, curve, sigma);
    const double quoteRisk = tradeVega / calibrationVega * 5000.;
    const auto reprice = [&](double quote) {
        return trade.EvaluateHullWhite(curve, true, {REVERSION, FitVolatility(calibration, curve, quote)}).margin_;
    };
    const double h = 1.e-5;
    const double bumped = (reprice(MARKET + h) - reprice(MARKET - h)) / (2. * h);
    REQUIRE(std::abs(quoteRisk - bumped) < .001, "Quote sensitivity mismatch");
    std::cout << "Arithmetic margin sensitivity (GBP per compound price point)   AADET " << ExampleFloat(quoteRisk, 4) << "   refit "
              << ExampleFloat(bumped, 4) << '\n';
}
