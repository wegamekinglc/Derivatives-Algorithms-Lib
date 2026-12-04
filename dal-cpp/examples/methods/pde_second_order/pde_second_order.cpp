#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/math/aad/sharedsecondorder.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/specialfunctions.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"

namespace {
    using namespace Dal;

    constexpr double SPOT = 100.0;
    constexpr double STRIKE = 110.0;
    constexpr double RATE = 0.05;
    constexpr double DIVIDEND = 0.02;
    constexpr double VOLATILITY = 0.20;
    constexpr double EXPIRY = 1.0;
    constexpr double LOG_HALF_WIDTH = 1.28;
    constexpr int STRIKE_NODE = 640;
    constexpr int SPACE_POINTS = 2 * STRIKE_NODE + 1;
    constexpr double LOG_STEP = LOG_HALF_WIDTH / STRIKE_NODE;
    constexpr int TIME_STEPS = 200;
    constexpr double SPOT_BUMP = 0.05; // Keep both bumps inside the base spot's interpolation cell.
    constexpr double VOL_BUMP = 0.001;

    double LogMoneyness(int node) { return (node - STRIKE_NODE) * LOG_STEP; }

    template <class T_> T_ CallPrice(const Vector_<T_>& point) {
        const auto& spot = point[0];
        const auto& volatility = point[1];
        Vector_<T_> values(SPACE_POINTS), next(SPACE_POINTS);
        for (int node = 0; node < SPACE_POINTS; ++node)
            values[node] = T_(STRIKE * std::max(std::expm1(LogMoneyness(node)), 0.0));

        const T_ halfVariance = 0.5 * volatility * volatility;
        const T_ diffusion = halfVariance / (LOG_STEP * LOG_STEP);
        const T_ drift = (RATE - DIVIDEND - halfVariance) / (2.0 * LOG_STEP);
        const T_ lower = diffusion - drift;
        const T_ diagonal = -2.0 * diffusion - RATE;
        const T_ upper = diffusion + drift;
        constexpr int LAST_INTERIOR = SPACE_POINTS - 2;
        const double upperSpot = STRIKE * std::exp(LogMoneyness(SPACE_POINTS - 1));

        const auto rollback = [&](double theta, double dt, int steps, double start) {
            const T_ implicitLower = -dt * theta * lower;
            const T_ implicitDiagonal = 1.0 - dt * theta * diagonal;
            const T_ implicitUpper = -dt * theta * upper;
            const T_ explicitLower = dt * (1.0 - theta) * lower;
            const T_ explicitDiagonal = 1.0 + dt * (1.0 - theta) * diagonal;
            const T_ explicitUpper = dt * (1.0 - theta) * upper;

            // The active Thomas factors are shared by every time step of this stage.
            Vector_<T_> inversePivot(SPACE_POINTS), scaledUpper(SPACE_POINTS);
            for (int node = 1; node <= LAST_INTERIOR; ++node) {
                inversePivot[node] = 1.0 / (implicitDiagonal - implicitLower * scaledUpper[node - 1]);
                scaledUpper[node] = implicitUpper * inversePivot[node];
            }
            for (int step = 1; step <= steps; ++step) {
                const double tau = start + step * dt;
                next.back() = T_(upperSpot * std::exp(-DIVIDEND * tau) - STRIKE * std::exp(-RATE * tau));
                for (int node = 1; node <= LAST_INTERIOR; ++node)
                    next[node] = (explicitLower * values[node - 1] + explicitDiagonal * values[node] + explicitUpper * values[node + 1] -
                                  implicitLower * next[node - 1]) *
                                 inversePivot[node];
                for (int node = LAST_INTERIOR; node > 0; --node)
                    next[node] -= scaledUpper[node] * next[node + 1];
                values.Swap(&next);
            }
        };
        const double dt = EXPIRY / TIME_STEPS;
        // Dampen the terminal payoff kink before the Crank–Nicolson steps.
        rollback(1.0, 0.5 * dt, 4, 0.0);
        rollback(0.5, dt, TIME_STEPS - 2, 2.0 * dt);

        // Fix the four interpolation nodes at the base spot. The evaluation location is active.
        using std::log;
        const int left = STRIKE_NODE + static_cast<int>(std::floor(log(SPOT / STRIKE) / LOG_STEP));
        const T_ t = (log(spot / STRIKE) - LogMoneyness(left)) / LOG_STEP;
        const auto& center = values[left];
        const T_ cubic = (values[left + 2] - 3.0 * values[left + 1] + 3.0 * center - values[left - 1]) / 6.0;
        const T_ quadratic = (values[left + 1] - 2.0 * center + values[left - 1]) / 2.0;
        const T_ linear = (values[left + 1] - values[left - 1]) / 2.0 - cubic;
        return T_(center + t * (linear + t * (quadratic + t * cubic)));
    }

    struct Risk_ {
        double price_, delta_, vega_, gamma_, vanna_, volga_;
    };

    Risk_ FiniteDifferenceRisk(const Vector_<>& point) {
        const auto priceAt = [&point](double spotShift, double volShift) { return CallPrice(Vector_<>{point[0] + spotShift, point[1] + volShift}); };
        const double price = priceAt(0.0, 0.0);
        const double spotUp = priceAt(SPOT_BUMP, 0.0);
        const double spotDown = priceAt(-SPOT_BUMP, 0.0);
        const double volUp = priceAt(0.0, VOL_BUMP);
        const double volDown = priceAt(0.0, -VOL_BUMP);
        const double delta = (spotUp - spotDown) / (2.0 * SPOT_BUMP);
        const double vega = (volUp - volDown) / (2.0 * VOL_BUMP);
        const double gamma = (spotUp - 2.0 * price + spotDown) / (SPOT_BUMP * SPOT_BUMP);
        const double spotDiffVolUp = priceAt(SPOT_BUMP, VOL_BUMP) - priceAt(-SPOT_BUMP, VOL_BUMP);
        const double spotDiffVolDown = priceAt(SPOT_BUMP, -VOL_BUMP) - priceAt(-SPOT_BUMP, -VOL_BUMP);
        const double vanna = (spotDiffVolUp - spotDiffVolDown) / (4.0 * SPOT_BUMP * VOL_BUMP);
        const double volga = (volUp - 2.0 * price + volDown) / (VOL_BUMP * VOL_BUMP);
        return {price, delta, vega, gamma, vanna, volga};
    }

    Risk_ AnalyticRisk() {
        const double rootTime = std::sqrt(EXPIRY);
        const double totalVol = VOLATILITY * rootTime;
        const double forward = SPOT * std::exp((RATE - DIVIDEND) * EXPIRY);
        const double d1 = std::log(forward / STRIKE) / totalVol + 0.5 * totalVol;
        const double d2 = d1 - totalVol;
        const double dividendDiscount = std::exp(-DIVIDEND * EXPIRY);
        const double delta = dividendDiscount * NCDF(d1);
        const double vega = SPOT * dividendDiscount * NPDF(d1) * rootTime;
        const double price = std::exp(-RATE * EXPIRY) * Distribution::BlackOpt(forward, totalVol, STRIKE, OptionType_::Value_::CALL);
        const double gamma = vega / (SPOT * SPOT * VOLATILITY * EXPIRY);
        const double vanna = -vega * d2 / (SPOT * totalVol);
        const double volga = vega * d1 * d2 / VOLATILITY;
        return {price, delta, vega, gamma, vanna, volga};
    }

    void Show(const char* label, double aad, double finiteDifference, double exact, double exactTolerance, double fdTolerance) {
        const double aadMinusFd = aad - finiteDifference;
        const double aadMinusExact = aad - exact;
        const double fdMinusExact = finiteDifference - exact;
        std::cout << std::left << std::setw(24) << label << std::right << std::setw(18) << ExampleFloat(aad, 8) << std::setw(18)
                  << ExampleFloat(finiteDifference, 8) << std::setw(20) << ExampleFloat(exact, 8) << std::setw(18) << ExampleFloat(aadMinusExact, 8)
                  << std::setw(18) << ExampleFloat(fdMinusExact, 8) << '\n';
        REQUIRE(std::abs(aadMinusFd) < fdTolerance, std::string(label) + " differs between AAD and finite differences");
        REQUIRE(std::abs(aadMinusExact) < exactTolerance && std::abs(fdMinusExact) < exactTolerance,
                std::string(label) + " differs from the Black-Scholes reference");
    }
} // namespace

int main() {
    using namespace Dal;
    RegisterAll_::Init(1);
    const Vector_<> point{SPOT, VOLATILITY};
    Matrix_<> directions(2, 2, 0.0);
    directions(0, 0) = 1.0;
    directions(1, 1) = 1.0;
    const auto risk = AAD::EvaluateSharedSecondOrder([](const auto& inputs) { return CallPrice(inputs); }, point, directions);
    const auto& gradient = risk.Gradient();
    const auto& hessian = risk.HessianProducts();
    const auto& work = risk.Execution();
    REQUIRE(std::abs(hessian(0, 1) - hessian(1, 0)) < 1e-10, "Mixed PDE derivatives should agree");

    const auto fd = FiniteDifferenceRisk(point);
    const auto analytic = AnalyticRisk();
    std::cout << "\nEuropean call first- and second-order PDE risk\n"
              << "S=" << SPOT << ", K=" << STRIKE << ", r=" << RATE << ", q=" << DIVIDEND << ", sigma=" << VOLATILITY << ", T=" << EXPIRY << " year\n"
              << SPACE_POINTS << " fixed log-moneyness nodes, " << TIME_STEPS << " time intervals, Crank–Nicolson with Rannacher damping\n"
              << work.method_ << ", shared recordings " << work.sharedRecordings_ << ", pointwise recordings " << work.pointwiseRecordings_ << '\n'
              << "Central bumps on the same PDE grid, spot " << SPOT_BUMP << " and absolute decimal volatility " << VOL_BUMP << "\n\n"
              << std::left << std::setw(24) << "Quantity" << std::right << std::setw(18) << "PDE AAD" << std::setw(18) << "PDE finite diff."
              << std::setw(20) << "Black-Scholes exact" << std::setw(18) << "AAD - exact" << std::setw(18) << "FD - exact" << '\n'
              << std::string(116, '-') << '\n';
    Show("PV", risk.Value(), fd.price_, analytic.price_, 1e-4, 1e-10);
    Show("Delta (spot)", gradient[0], fd.delta_, analytic.delta_, 0.0002, 2e-6);
    Show("Vega (vol)", gradient[1], fd.vega_, analytic.vega_, 0.02, 0.001);
    Show("Gamma (spot, spot)", hessian(0, 0), fd.gamma_, analytic.gamma_, 0.00002, 2e-7);
    Show("Vanna (spot, vol)", hessian(0, 1), fd.vanna_, analytic.vanna_, 0.002, 0.0002);
    Show("Volga (vol, vol)", hessian(1, 1), fd.volga_, analytic.volga_, 0.05, 0.002);
}
