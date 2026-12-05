#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

#include <dal/math/aad/sharedsecondorder.hpp>
#include <dal/math/compensatedsum.hpp>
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
    constexpr double VOL_BUMP = 0.001;

    struct Grid_ {
        int strikeNode_, timeSteps_;
        double spotBump_;

        int SpacePoints() const { return 2 * strikeNode_ + 1; }
        double LogStep() const { return LOG_HALF_WIDTH / strikeNode_; }
        double LogMoneyness(int node) const { return (node - strikeNode_) * LogStep(); }
        int InterpolationLeft() const { return strikeNode_ + static_cast<int>(std::floor(std::log(SPOT / STRIKE) / LogStep())); }
    };

    Grid_ SelectGrid(int argc, char** argv) {
        if (argc == 1)
            return {640, 200, 0.05};
        const std::string_view option = argv[1];
        REQUIRE(argc == 2 && (option == "--wide" || option == "--refined"), "Usage: pde_second_order [--wide|--refined]");
        return {1280, option == "--wide" ? 200 : 800, 0.025};
    }

    double AddProduct(double weight, double value, Detail::CompensatedSum_* sum) {
        const double product = weight * value;
        sum->Add(product);
        sum->Add(std::fma(weight, value, -product));
        return product;
    }

    struct Stencil_ {
        double lower_, diagonal_, upper_;

        double Apply(const Vector_<>& values, int node) const {
            return lower_ * values[node - 1] + diagonal_ * values[node] + upper_ * values[node + 1];
        }
        void Accumulate(const Vector_<>& values, int node, Detail::CompensatedSum_* sum) const {
            AddProduct(lower_, values[node - 1], sum);
            AddProduct(diagonal_, values[node], sum);
            AddProduct(upper_, values[node + 1], sum);
        }
    };

    struct DifferenceStencil_ {
        double lower_, upper_;

        DifferenceStencil_ Scaled(double weight) const { return {weight * lower_, weight * upper_}; }

        void Accumulate(const Vector_<>& values, int node, Detail::CompensatedSum_* sum) const {
            // The volatility derivatives of the generator have zero row sum.
            AddProduct(lower_, values[node - 1] - values[node], sum);
            AddProduct(upper_, values[node + 1] - values[node], sum);
        }
    };

    class ThomasFactors_ {
        Stencil_ implicit_;
        Vector_<> inversePivot_, scaledUpper_;

        template <class F_> bool Residual(const F_& rhs, const Vector_<>& solution, Vector_<>* residual) const {
            constexpr double RELATIVE_TOLERANCE = 0x1p-44;
            constexpr double UNDERFLOW_TOLERANCE = 4.0 * std::numeric_limits<double>::denorm_min();
            bool accurate = true;
            for (int node = 1; node < static_cast<int>(solution.size()) - 1; ++node) {
                const double rowRhs = rhs(node);
                Detail::CompensatedSum_ difference;
                difference.Add(rowRhs);
                const double lower = AddProduct(-implicit_.lower_, solution[node - 1], &difference);
                const double diagonal = AddProduct(-implicit_.diagonal_, solution[node], &difference);
                const double upper = AddProduct(-implicit_.upper_, solution[node + 1], &difference);
                const double scale = std::abs(rowRhs) + std::abs(lower) + std::abs(diagonal) + std::abs(upper);
                const double error = difference.Value();
                // At subnormal scale the row products cannot resolve arbitrary fractions of an ulp.
                accurate &= std::isfinite(scale) && std::abs(error) <= RELATIVE_TOLERANCE * scale + UNDERFLOW_TOLERANCE;
                (*residual)[node] = error;
            }
            return accurate;
        }

    public:
        ThomasFactors_(const Stencil_& implicit, int nodes) : implicit_(implicit), inversePivot_(nodes), scaledUpper_(nodes) {
            REQUIRE(std::isfinite(implicit.diagonal_) && implicit.lower_ <= 0.0 && implicit.upper_ <= 0.0 &&
                        implicit.diagonal_ > std::abs(implicit.lower_) + std::abs(implicit.upper_),
                    "PDE rollback requires a finite, strictly diagonally dominant implicit stencil");
            const double pivotTolerance = 64.0 * std::numeric_limits<double>::epsilon() * implicit.diagonal_;
            for (int node = 1; node < nodes - 1; ++node) {
                const double pivot = implicit.diagonal_ - implicit.lower_ * scaledUpper_[node - 1];
                REQUIRE(std::isfinite(pivot) && pivot > pivotTolerance, "PDE rollback Thomas pivot is outside the supported range");
                inversePivot_[node] = 1.0 / pivot;
                scaledUpper_[node] = implicit.upper_ * inversePivot_[node];
            }
        }

        template <class F_> void Solve(const F_& rhs, Vector_<>* solution) const {
            const int lastInterior = static_cast<int>(solution->size()) - 2;
            for (int node = 1; node <= lastInterior; ++node)
                (*solution)[node] = (rhs(node) - implicit_.lower_ * (*solution)[node - 1]) * inversePivot_[node];
            for (int node = lastInterior; node > 0; --node)
                (*solution)[node] -= scaledUpper_[node] * (*solution)[node + 1];
        }

        template <class F_> void SolveChecked(const F_& rhs, Vector_<>* solution, Vector_<>* residual) const {
            Solve(rhs, solution);
            if (Residual(rhs, *solution, residual))
                return;
            REQUIRE(std::all_of(residual->begin(), residual->end(), [](double value) { return std::isfinite(value); }),
                    "PDE rollback residual is outside the finite range");
            // The correction has homogeneous boundaries and reuses the stage factors.
            Solve([residual](int node) { return (*residual)[node]; }, residual);
            for (int node = 1; node < static_cast<int>(solution->size()) - 1; ++node)
                (*solution)[node] += (*residual)[node];
            REQUIRE(Residual(rhs, *solution, residual), "PDE rollback solve fails the backward error check after refinement");
        }
    };

    template <class F_> Vector_<> Rollback(const Grid_& grid, double volatility, Vector_<>* residual, const F_& differentiate) {
        Vector_<> values(grid.SpacePoints()), next(grid.SpacePoints());
        for (int node = 0; node < grid.SpacePoints(); ++node)
            values[node] = STRIKE * std::max(std::expm1(grid.LogMoneyness(node)), 0.0);

        const double h = grid.LogStep();
        const double halfVariance = 0.5 * volatility * volatility;
        const double diffusion = halfVariance / (h * h);
        const double drift = (RATE - DIVIDEND - halfVariance) / (2.0 * h);
        const Stencil_ generator{diffusion - drift, -2.0 * diffusion - RATE, diffusion + drift};
        const double upperSpot = STRIKE * std::exp(grid.LogMoneyness(grid.SpacePoints() - 1));
        const auto stage = [&](double theta, double dt, int steps, double start) {
            const double implicitWeight = -dt * theta, explicitWeight = dt * (1.0 - theta);
            const Stencil_ implicit{implicitWeight * generator.lower_, 1.0 + implicitWeight * generator.diagonal_, implicitWeight * generator.upper_};
            const Stencil_ explicitPart{explicitWeight * generator.lower_, 1.0 + explicitWeight * generator.diagonal_,
                                        explicitWeight * generator.upper_};
            const ThomasFactors_ factors(implicit, grid.SpacePoints());
            for (int step = 1; step <= steps; ++step) {
                const double tau = start + step * dt;
                next.back() = upperSpot * std::exp(-DIVIDEND * tau) - STRIKE * std::exp(-RATE * tau);
                const auto rhs = [&](int node) { return explicitPart.Apply(values, node); };
                if (residual)
                    factors.SolveChecked(rhs, &next, residual);
                else
                    factors.Solve(rhs, &next);
                differentiate(factors, explicitPart, explicitWeight, -implicitWeight, values, next);
                values.Swap(&next);
            }
        };
        const double dt = EXPIRY / grid.timeSteps_;
        // Dampen the terminal payoff kink before the Crank–Nicolson steps.
        stage(1.0, 0.5 * dt, 4, 0.0);
        stage(0.5, dt, grid.timeSteps_ - 2, 2.0 * dt);
        return values;
    }

    std::array<double, 4> InterpolationNodes(const Grid_& grid, const Vector_<>& values) {
        const int left = grid.InterpolationLeft();
        return {values[left - 1], values[left], values[left + 1], values[left + 2]};
    }

    template <class T_> T_ Interpolate(const Grid_& grid, const T_& spot, const std::array<T_, 4>& nodes) {
        using std::log;
        const T_ t = (log(spot / STRIKE) - grid.LogMoneyness(grid.InterpolationLeft())) / grid.LogStep();
        const auto& center = nodes[1];
        const T_ cubic = (nodes[3] - 3.0 * nodes[2] + 3.0 * center - nodes[0]) / 6.0;
        const T_ quadratic = (nodes[2] - 2.0 * center + nodes[0]) / 2.0;
        const T_ linear = (nodes[2] - nodes[0]) / 2.0 - cubic;
        return T_(center + t * (linear + t * (quadratic + t * cubic)));
    }

    double CallPrice(const Grid_& grid, double spot, double volatility) {
        const auto values = Rollback(grid, volatility, nullptr, [](const auto&...) {});
        return Interpolate(grid, spot, InterpolationNodes(grid, values));
    }

    AAD::SharedSecondOrderResult_ RollbackRisk(const Grid_& grid, const Vector_<>& point, const Matrix_<>& directions) {
        const double volatility = point[1];
        const double h = grid.LogStep();
        const DifferenceStencil_ generatorVolga{1.0 / (h * h) + 1.0 / (2.0 * h), 1.0 / (h * h) - 1.0 / (2.0 * h)};
        const int nodes = grid.SpacePoints();
        // Payoff and boundary values are independent of volatility.
        Vector_<> vega(nodes), nextVega(nodes), volga(nodes), nextVolga(nodes), residual(nodes), riskRhs(nodes);
        const auto differentiate = [&](const ThomasFactors_& factors, const Stencil_& explicitPart, double oldWeight, double nextWeight,
                                       const Vector_<>& values, const Vector_<>& nextValues) {
            const auto oldVolga = generatorVolga.Scaled(oldWeight), newVolga = generatorVolga.Scaled(nextWeight);
            const auto oldVega = oldVolga.Scaled(volatility), newVega = newVolga.Scaled(volatility);
            const auto oldMixed = oldVega.Scaled(2.0), newMixed = newVega.Scaled(2.0);
            const auto rhs = [&](int node) { return riskRhs[node]; };

            for (int node = 1; node < nodes - 1; ++node) {
                Detail::CompensatedSum_ sum;
                explicitPart.Accumulate(vega, node, &sum);
                oldVega.Accumulate(values, node, &sum);
                newVega.Accumulate(nextValues, node, &sum);
                riskRhs[node] = sum.Value();
            }
            factors.SolveChecked(rhs, &nextVega, &residual);

            for (int node = 1; node < nodes - 1; ++node) {
                Detail::CompensatedSum_ sum;
                explicitPart.Accumulate(volga, node, &sum);
                oldMixed.Accumulate(vega, node, &sum);
                newMixed.Accumulate(nextVega, node, &sum);
                oldVolga.Accumulate(values, node, &sum);
                newVolga.Accumulate(nextValues, node, &sum);
                riskRhs[node] = sum.Value();
            }
            factors.SolveChecked(rhs, &nextVolga, &residual);
            vega.Swap(&nextVega);
            volga.Swap(&nextVolga);
        };
        const auto values = Rollback(grid, volatility, &residual, differentiate);
        const auto prices = InterpolationNodes(grid, values), vegas = InterpolationNodes(grid, vega), volgas = InterpolationNodes(grid, volga);
        return AAD::EvaluateSharedSecondOrder(
            [&](const auto& inputs) {
                using T_ = std::decay_t<decltype(inputs[0])>;
                const T_ bump = inputs[1] - volatility;
                std::array<T_, 4> interpolation;
                // Only the value and two volatility derivatives at the base point feed the interpolation.
                for (size_t node = 0; node < interpolation.size(); ++node)
                    interpolation[node] = prices[node] + bump * (vegas[node] + (0.5 * volgas[node]) * bump);
                return Interpolate(grid, inputs[0], interpolation);
            },
            point, directions);
    }

    struct Risk_ {
        double price_, delta_, vega_, gamma_, vanna_, volga_;
    };

    Risk_ FiniteDifferenceRisk(const Grid_& grid, const Vector_<>& point) {
        const double spotBump = grid.spotBump_;
        const double cellLeft = grid.LogMoneyness(grid.InterpolationLeft());
        REQUIRE(std::log((point[0] - spotBump) / STRIKE) > cellLeft && std::log((point[0] + spotBump) / STRIKE) < cellLeft + grid.LogStep(),
                "PDE spot bumps must stay inside the base interpolation cell");
        const auto priceAt = [&](double spotShift, double volShift) { return CallPrice(grid, point[0] + spotShift, point[1] + volShift); };
        const double price = priceAt(0.0, 0.0);
        const double spotUp = priceAt(spotBump, 0.0);
        const double spotDown = priceAt(-spotBump, 0.0);
        const double volUp = priceAt(0.0, VOL_BUMP);
        const double volDown = priceAt(0.0, -VOL_BUMP);
        const double delta = (spotUp - spotDown) / (2.0 * spotBump);
        const double vega = (volUp - volDown) / (2.0 * VOL_BUMP);
        const double gamma = (spotUp - 2.0 * price + spotDown) / (spotBump * spotBump);
        const double spotDiffVolUp = priceAt(spotBump, VOL_BUMP) - priceAt(-spotBump, VOL_BUMP);
        const double spotDiffVolDown = priceAt(spotBump, -VOL_BUMP) - priceAt(-spotBump, -VOL_BUMP);
        const double vanna = (spotDiffVolUp - spotDiffVolDown) / (4.0 * spotBump * VOL_BUMP);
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

int main(int argc, char** argv) {
    using namespace Dal;
    const auto grid = SelectGrid(argc, argv);
    RegisterAll_::Init(1);
    const Vector_<> point{SPOT, VOLATILITY};
    Matrix_<> directions(2, 2, 0.0);
    directions(0, 0) = 1.0;
    directions(1, 1) = 1.0;
    const auto risk = RollbackRisk(grid, point, directions);
    const auto& gradient = risk.Gradient();
    const auto& hessian = risk.HessianProducts();
    const auto& work = risk.Execution();
    REQUIRE(std::abs(hessian(0, 1) - hessian(1, 0)) < 1e-10, "Mixed PDE derivatives should agree");

    const auto fd = FiniteDifferenceRisk(grid, point);
    const auto analytic = AnalyticRisk();
    std::cout << "\nEuropean call first- and second-order PDE risk\n"
              << "S=" << SPOT << ", K=" << STRIKE << ", r=" << RATE << ", q=" << DIVIDEND << ", sigma=" << VOLATILITY << ", T=" << EXPIRY << " year\n"
              << grid.SpacePoints() << " fixed log-moneyness nodes, " << grid.timeSteps_ << " time intervals, Crank–Nicolson with Rannacher damping\n"
              << "Differentiated tridiagonal rollback with " << work.method_ << " interpolation, shared recordings " << work.sharedRecordings_
              << ", pointwise recordings " << work.pointwiseRecordings_ << '\n'
              << "Central bumps on the same PDE grid, spot " << grid.spotBump_ << " and absolute decimal volatility " << VOL_BUMP << "\n\n"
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
