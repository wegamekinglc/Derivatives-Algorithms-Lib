#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>
#include <type_traits>

#include <dal/math/aad/secondorder.hpp>
#include <dal/math/aad/sharedsecondorder.hpp>
#include <dal/math/specialfunctions.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"

namespace {
    using namespace Dal;

    constexpr double STRIKE = 100.0;
    constexpr double MATURITY = 1.7;
    constexpr double RATE = 0.03;
    constexpr double DIVIDEND = 0.01;

    struct Greeks_ {
        double price_, delta_, vega_, gamma_, vanna_, volga_;
    };

    Greeks_ AnalyticGreeks(double spot, double vol) {
        const double rootTime = std::sqrt(MATURITY);
        const double discountedSpot = spot * std::exp(-DIVIDEND * MATURITY);
        const double d1 = (std::log(spot / STRIKE) + (RATE - DIVIDEND + 0.5 * vol * vol) * MATURITY) / (vol * rootTime);
        const double d2 = d1 - vol * rootTime;
        const double delta = std::exp(-DIVIDEND * MATURITY) * Dal::NCDF(d1);
        const double vega = discountedSpot * Dal::NPDF(d1) * rootTime;
        return {discountedSpot * Dal::NCDF(d1) - STRIKE * std::exp(-RATE * MATURITY) * Dal::NCDF(d2),
                delta,
                vega,
                vega / (spot * spot * vol * MATURITY),
                -vega * d2 / (spot * vol * rootTime),
                vega * d1 * d2 / vol};
    }

    void PrintComparison(const char* label, double aad, double analytic) {
        REQUIRE(std::abs(aad - analytic) < 1e-9, std::string("Second-order Black-Scholes result differs for ") + label);
        std::cout << std::left << std::setw(24) << label << std::right << std::setw(16) << ExampleFloat(aad, 8) << std::setw(16)
                  << ExampleFloat(analytic, 8) << '\n';
    }

    void PrintHeader(const char* title) {
        std::cout << '\n'
                  << title << '\n'
                  << std::left << std::setw(24) << "Quantity" << std::right << std::setw(16) << "AAD" << std::setw(16) << "Analytic" << '\n';
    }
} // namespace

int main() {
    using namespace Dal;
    RegisterAll_::Init(1);

    const Vector_<> point{103.0, 0.24}; // spot, decimal volatility
    const auto price = [](const auto& x) {
        using Number_ = std::decay_t<decltype(x[0])>;
        const auto& spot = x[0];
        const auto& vol = x[1];
        const Number_ totalVol = vol * std::sqrt(MATURITY);
        const Number_ d1 = (log(spot / STRIKE) + (RATE - DIVIDEND + 0.5 * vol * vol) * MATURITY) / totalVol;
        const Number_ d2 = d1 - totalVol;
        return Number_(spot * std::exp(-DIVIDEND * MATURITY) * NCDF(d1) - STRIKE * std::exp(-RATE * MATURITY) * NCDF(d2));
    };
    const auto analytic = AnalyticGreeks(point[0], point[1]);

    Matrix_<> volDirection(1, 2, 0.0);
    volDirection(0, 1) = 1.0; // v = (0, 1) in (spot, vol) order
    const auto pointwise = AAD::EvaluateSecondOrder(price, point, volDirection);
    const double volga = pointwise.HessianProducts()(0, 1);
    PrintHeader("Pointwise Black-Scholes call, v = (0, 1)");
    PrintComparison("PV", pointwise.Value(), analytic.price_);
    PrintComparison("Vega = g^T v", pointwise.DirectionalDerivatives()[0], analytic.vega_);
    PrintComparison("Vanna = (Hv)[spot]", pointwise.HessianProducts()(0, 0), analytic.vanna_);
    PrintComparison("Volga = (Hv)[vol]", volga, analytic.volga_);
    std::cout << "Method: " << pointwise.Execution().method_ << ", recordings: " << pointwise.Execution().recordings_ << '\n';

    Matrix_<> directions(3, 2, 0.0);
    directions(0, 0) = 1.0;
    directions(1, 1) = 1.0;
    directions(2, 0) = -2.0;
    directions(2, 1) = 0.5;

    const auto risk = AAD::EvaluateSharedSecondOrder(price, point, directions);
    const auto& hvp = risk.HessianProducts();

    PrintHeader("Shared Black-Scholes call, spot basis, vol basis and mixed direction");
    PrintComparison("PV", risk.Value(), analytic.price_);
    PrintComparison("Delta", risk.Gradient()[0], analytic.delta_);
    PrintComparison("Vega", risk.Gradient()[1], analytic.vega_);
    PrintComparison("Gamma", hvp(0, 0), analytic.gamma_);
    PrintComparison("Vanna", hvp(0, 1), analytic.vanna_);
    PrintComparison("Vanna (vol basis)", hvp(1, 0), analytic.vanna_);
    PrintComparison("Volga", hvp(1, 1), analytic.volga_);

    const auto& slope = risk.DirectionalDerivatives();
    PrintComparison("g^T (-2, 0.5)", slope[2], -2.0 * analytic.delta_ + 0.5 * analytic.vega_);
    PrintComparison("H (-2, 0.5), spot", hvp(2, 0), -2.0 * analytic.gamma_ + 0.5 * analytic.vanna_);
    PrintComparison("H (-2, 0.5), vol", hvp(2, 1), -2.0 * analytic.vanna_ + 0.5 * analytic.volga_);
    const auto& work = risk.Execution();
    REQUIRE(work.sharedRecordings_ == 1 && work.sharedReverseSweeps_ == 1 && work.replayDirections_ == 0, "Expected one shared recording and sweep");
    std::cout << "Method: " << work.method_ << ", recordings: " << work.sharedRecordings_ << ", reverse sweeps: " << work.sharedReverseSweeps_
              << '\n';
}
