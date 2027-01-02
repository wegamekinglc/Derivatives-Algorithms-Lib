#pragma once

#include <vector>

#include <dal/math/aad/accumulate.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsrslvdata.hpp>

namespace Dal::AAD {
    template <class T_ = double> class GSRSLV_ final : public Model_<T_> {
        friend struct GsrSlvJitAccess_;
        struct Step_ {
            double time_, width_, sqrtWidth_;
            Vector_<T_> g_, h_, hg_, covarianceH_;
            Matrix_<T_> covariance_;
            T_ bankBase_, bridgeVariance_, bridgeStd_;
        };

        std::unique_ptr<GSR_<T_>> rates_;
        Vector_<> rateShifts_, leverageTimes_;
        Matrix_<T_> leverage_;
        T_ kappa_, volOfVol_;
        Matrix_<> driverLower_, standaloneCorrelations_;
        double maxStep_;
        Vector_<> timeline_, grid_;
        Vector_<size_t> sampleEnds_, observationCounts_;
        Vector_<Step_> steps_;
        Vector_<T_*> parameters_;
        Vector_<String_> labels_;

        [[nodiscard]] T_ LeverageAtTime(int row, double time) const {
            if (time <= leverageTimes_.front())
                return leverage_(row, 0);
            if (time >= leverageTimes_.back())
                return leverage_(row, leverage_.Cols() - 1);
            const int hi = static_cast<int>(std::upper_bound(leverageTimes_.begin(), leverageTimes_.end(), time) - leverageTimes_.begin());
            const double weight = (time - leverageTimes_[hi - 1]) / (leverageTimes_[hi] - leverageTimes_[hi - 1]);
            return (1.0 - weight) * leverage_(row, hi - 1) + weight * leverage_(row, hi);
        }

        void SetParameterPointers() {
            parameters_ = rates_->Parameters();
            labels_ = rates_->ParameterLabels();
            parameters_.push_back(&kappa_);
            labels_.push_back("kappa");
            parameters_.push_back(&volOfVol_);
            labels_.push_back("volOfVol");
            for (int row = 0; row < leverage_.Rows(); ++row)
                for (int col = 0; col < leverage_.Cols(); ++col) {
                    parameters_.push_back(&leverage_(row, col));
                    labels_.push_back("leverage:" + String_(std::to_string(row)) + ":" + String_(std::to_string(col)));
                }
        }

        [[nodiscard]] Step_ PrepareStep(double from, double to, const Matrix_<>& correlations) const {
            const int n = static_cast<int>(rates_->NumFactors());
            REQUIRE(correlations.Rows() == n && correlations.Cols() == n, "InvalidGSRSLVHybrid: correlation block must match the rate factors");
            Step_ step;
            step.time_ = from;
            step.width_ = to - from;
            step.sqrtWidth_ = std::sqrt(step.width_);
            step.g_ = rates_->FactorVolatilities(from);
            step.h_ = rates_->ShortRateLoadings(from);
            step.hg_ = Vector_<T_>(n);
            step.covariance_ = Matrix_<T_>(n, n, T_(0.0));
            step.covarianceH_ = Vector_<T_>(n, T_(0.0));
            step.bridgeVariance_ = T_(0.0);
            for (int i = 0; i < n; ++i) {
                step.hg_[i] = step.h_[i] * step.g_[i];
                for (int j = 0; j < n; ++j) {
                    step.covariance_(i, j) = step.g_[i] * step.g_[j] * T_(correlations(i, j));
                    step.covarianceH_[i] += step.covariance_(i, j) * step.h_[j];
                }
            }
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j) {
                    const T_ exposure = step.h_[i] * step.g_[i] * T_(correlations(i, j));
                    step.bridgeVariance_ += exposure * step.h_[j] * step.g_[j];
                }
            step.bankBase_ = rates_->InitialLogDiscount(from) - rates_->InitialLogDiscount(to);
            if constexpr (std::is_same_v<T_, Jit::RecordNumber_>) {
                const T_ bv = step.bridgeVariance_ * (step.width_ * step.width_ * step.width_ / 12.0);
                if (step.bridgeVariance_.Slot() == Jit::NO_OPERAND)
                    step.bridgeStd_ = Value(step.bridgeVariance_) > 0.0 ? T_(std::sqrt(Value(bv))) : T_(0.0);
                else
                    step.bridgeStd_ = Jit::Select(step.bridgeVariance_ > T_(0.0), Dal::sqrt(Dal::max(bv, T_(1e-300))), T_(0.0));
            } else {
                const T_ bv = step.bridgeVariance_ * (step.width_ * step.width_ * step.width_ / 12.0);
                step.bridgeStd_ = Value(step.bridgeVariance_) > 0.0 ? T_(Dal::sqrt(bv)) : T_(0.0);
            }
            return step;
        }

        [[nodiscard]] Vector_<> IntegrationKnots() const {
            auto knots = rates_->RateKnots(timeline_.back());
            for (double time : timeline_)
                knots.push_back(time);
            for (double time : leverageTimes_)
                if (time > 0.0 && time < timeline_.back())
                    knots.push_back(time);
            std::sort(knots.begin(), knots.end());
            knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
            return knots;
        }

        [[nodiscard]] Vector_<> Grid() const {
            const auto knots = IntegrationKnots();
            Vector_<> grid{0.0};
            for (size_t i = 1; i < knots.size(); ++i) {
                const double count = std::max(1.0, std::ceil((knots[i] - knots[i - 1]) / maxStep_));
                REQUIRE(std::isfinite(count) && count <= 1000000.0 && grid.size() + count <= 1000001.0,
                        "InvalidGSRSLVStep: integration grid exceeds one million steps");
                const auto divisions = static_cast<size_t>(count);
                for (size_t j = 1; j <= divisions; ++j)
                    grid.push_back(j == divisions ? knots[i] : knots[i - 1] + (knots[i] - knots[i - 1]) * j / divisions);
            }
            return grid;
        }

    public:
        struct State_ {
            Vector_<T_> x_;
            Matrix_<T_> y_;
            T_ variance_ = T_(1.0), latentVariance_ = T_(1.0), logNumeraire_ = T_(0.0);

            explicit State_(size_t factors) : x_(factors, T_(0.0)), y_(factors, factors, T_(0.0)) {}
        };

    private:
        template <class F_> void Correlate(const F_* gaussian, Vector_<F_>* correlated) const {
            std::fill(correlated->begin(), correlated->end(), F_(0.0));
            for (int i = 0; i < driverLower_.Rows(); ++i)
                for (int j = 0; j <= i; ++j) {
                    const double entry = driverLower_(i, j);
                    if constexpr (std::is_same_v<F_, Jit::RecordNumber_>) {
                        if (entry == 0.0)
                            continue;
                    }
                    (*correlated)[i] += entry * gaussian[j];
                }
        }

        template <size_t N_ = 1, class F_> static void WithFactorCount(size_t factors, const F_& evolve) {
            if (factors == N_)
                evolve(std::integral_constant<size_t, N_>{});
            else if constexpr (N_ < 3)
                WithFactorCount<N_ + 1>(factors, evolve);
            else
                evolve(std::integral_constant<size_t, 0>{});
        }

        template <size_t N_, class F_> [[nodiscard]] static T_ Sum(size_t factors, const F_& term) {
            if constexpr (N_ > 0)
                return Accumulate<N_>(0.0, term);
            else {
                T_ sum(0.0);
                for (size_t i = 0; i < factors; ++i)
                    sum += term(i);
                return sum;
            }
        }

        template <size_t N_> [[nodiscard]] T_ Shift(const Step_& step, const T_* x) const {
            return Sum<N_>(rates_->NumFactors(), [&](size_t i) { return step.h_[i] * x[i]; });
        }

        template <bool Indirect, size_t N_, class F_>
        [[nodiscard]] T_ AdvanceRatesCore(const Step_& step,
                                          const Vector_<F_>& drivers,
                                          const Vector_<size_t>* driverSlots,
                                          const T_& varianceScale,
                                          const T_& diffusion,
                                          T_* x,
                                          T_* y) const {
            const size_t n = N_ == 0 ? rates_->NumFactors() : N_;
            const auto driver = [&](size_t i) -> const F_& { return Indirect ? drivers[(*driverSlots)[i]] : drivers[i]; };
            const double dt = step.width_;
            T_ yHH(0.0);
            // Capture the old covariance rows before updating y.
            for (size_t i = 0; i < n; ++i) {
                const T_ drift = Sum<N_>(n, [&](size_t j) { return y[i * n + j] * step.h_[j]; });
                yHH += step.h_[i] * drift;
                x[i] += dt * drift + 0.5 * dt * dt * varianceScale * step.covarianceH_[i] + diffusion * step.sqrtWidth_ * step.g_[i] * driver(i);
            }
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j <= i; ++j) {
                    y[i * n + j] += dt * varianceScale * step.covariance_(i, j);
                    y[j * n + i] = y[i * n + j];
                }
            return yHH;
        }

        // Shared evolution on a flat state layout: x[n], y[n*n] row-major, variance, latentVariance,
        // logNumeraire. Drivers come either contiguously (standalone correlated vector) or through a
        // hybrid factor-slot indirection; the flag is a compile-time constant in both callers.
        template <bool Indirect, size_t N_, class F_>
        void AdvanceFixedCore(const Step_& step,
                              const Vector_<F_>& drivers,
                              const Vector_<size_t>* driverSlots,
                              const F_& bridge,
                              T_* x,
                              T_* y,
                              T_* variance,
                              T_* latentVariance,
                              T_* logNumeraire) const {
            const size_t n = N_ == 0 ? rates_->NumFactors() : N_;
            const auto driver = [&](size_t i) -> const F_& { return Indirect ? drivers[(*driverSlots)[i]] : drivers[i]; };
            const T_ shift = Shift<N_>(step, x);
            const T_ leverage = LocalLeverage(step.time_, shift);
            const T_ varianceScale = leverage * leverage * *variance;
            const T_ sqrtVariance = [&]() -> T_ {
                if constexpr (std::is_same_v<T_, Jit::RecordNumber_>)
                    return Jit::Select(*variance > T_(0.0), Dal::sqrt(Dal::max(*variance, T_(1e-300))), T_(0.0));
                else
                    return Value(*variance) > 0.0 ? T_(Dal::sqrt(*variance)) : T_(0.0);
            }();
            const T_ diffusion = leverage * sqrtVariance;
            const double dt = step.width_;
            const T_ noiseH = Sum<N_>(n, [&](size_t i) { return step.hg_[i] * driver(i); });
            const T_ yHH = AdvanceRatesCore<Indirect, N_>(step, drivers, driverSlots, varianceScale, diffusion, x, y);
            *logNumeraire += step.bankBase_ + dt * shift + 0.5 * dt * dt * yHH + varianceScale * step.bridgeVariance_ * (dt * dt * dt / 6.0) +
                             diffusion * (0.5 * dt * step.sqrtWidth_ * noiseH + step.bridgeStd_ * bridge);
            *latentVariance += dt * kappa_ * (1.0 - *variance) + volOfVol_ * step.sqrtWidth_ * sqrtVariance * driver(n);
            REQUIRE(std::isfinite(Value(*latentVariance)), "InvalidGSRSLVPath: nonfinite latent variance");
            if constexpr (std::is_same_v<T_, Jit::RecordNumber_>)
                *variance = Dal::max(*latentVariance, T_(0.0));
            else
                *variance = Value(*latentVariance) > 0.0 ? *latentVariance : T_(0.0);
        }

        template <bool Indirect, class F_>
        void AdvanceCore(const Step_& step,
                         const Vector_<F_>& drivers,
                         const Vector_<size_t>* driverSlots,
                         const F_& bridge,
                         T_* x,
                         T_* y,
                         T_* variance,
                         T_* latentVariance,
                         T_* logNumeraire) const {
            WithFactorCount(rates_->NumFactors(), [&](auto count) {
                AdvanceFixedCore<Indirect, decltype(count)::value>(step, drivers, driverSlots, bridge, x, y, variance, latentVariance, logNumeraire);
            });
        }

        void Advance(const Step_& step, const Vector_<>& correlated, double bridge, State_* state) const {
            const size_t n = rates_->NumFactors();
            AdvanceCore<false>(step, correlated, nullptr, bridge, &state->x_[0], &state->y_(0, 0), &state->variance_, &state->latentVariance_,
                               &state->logNumeraire_);
        }

        void WriteSample(size_t sample, const State_& state, Scenario_<T_>* path) const {
            auto& output = (*path)[sample];
            REQUIRE(output.observations_.size() == observationCounts_[sample], "InvalidGSRSLVPath: observation dimension mismatch");
            output.spot_ = T_(0.0);
            output.numeraire_ = Dal::exp(state.logNumeraire_);
            REQUIRE(std::isfinite(Value(output.numeraire_)) && Value(output.numeraire_) > 0.0,
                    "InvalidGSRSLVPath: bank account overflow or underflow");
            const bool batched = rates_->FillHJMObservations(sample, state.x_, state.y_, &output);
            for (size_t slot = 0; slot < output.observations_.size(); ++slot) {
                if (!batched)
                    output.observations_[slot] = rates_->ObserveHJM(sample, slot, state.x_, state.y_);
                REQUIRE(std::isfinite(Value(output.observations_[slot])), "InvalidGSRSLVPath: nonfinite rate observation");
            }
        }

        static void ValidateGaussian(const Vector_<>& gaussian, size_t dimension) {
            REQUIRE(gaussian.size() == dimension, "InvalidGSRSLVPath: Gaussian dimension mismatch");
            REQUIRE(std::all_of(gaussian.begin(), gaussian.end(), [](double x) { return std::isfinite(x); }),
                    "InvalidGSRSLVPath: Gaussian values must be finite");
        }

        void ValidateState(const State_& initial) const {
            const size_t n = rates_->NumFactors();
            REQUIRE(initial.x_.size() == n && initial.y_.Rows() == n && initial.y_.Cols() == n,
                    "InvalidGSRSLVPath: continuation state dimensions mismatch");
            REQUIRE(std::isfinite(Value(initial.latentVariance_)) && std::isfinite(Value(initial.logNumeraire_)) &&
                        Value(initial.variance_) == std::max(0.0, Value(initial.latentVariance_)),
                    "InvalidGSRSLVPath: invalid continuation variance or bank account");
            for (const auto& x : initial.x_)
                REQUIRE(std::isfinite(Value(x)), "InvalidGSRSLVPath: nonfinite continuation state");
            for (const auto& y : initial.y_)
                REQUIRE(std::isfinite(Value(y)), "InvalidGSRSLVPath: nonfinite continuation state");
        }

        template <class F_> void CheckGaussianInput(const Vector_<F_>& gaussian) const {
            if constexpr (std::is_same_v<F_, Jit::RecordNumber_>)
                REQUIRE(gaussian.size() == SimDim(), "InvalidGSRSLVPath: Gaussian dimension mismatch");
            else
                ValidateGaussian(gaussian, SimDim());
        }

        struct RecordedLoopInputs_ {
            Jit::Scalar_ kappa_;
            Jit::Scalar_ volOfVol_;
            std::vector<Jit::Scalar_> carry_;
            Jit::Scalar_ time_;
            Jit::Scalar_ dt_;
            Jit::Scalar_ sqrtDt_;
            std::vector<Jit::Scalar_> h_;
            std::vector<Jit::Scalar_> g_;
            std::vector<Jit::Scalar_> hg_;
            std::vector<Jit::Scalar_> covH_;
            std::vector<Jit::Scalar_> cov_;
            Jit::Scalar_ bankBase_;
            Jit::Scalar_ bridgeVar_;
            Jit::Scalar_ bridgeStd_;
            std::vector<Jit::Scalar_> rawZ_;
        };

        [[nodiscard]] static bool IsConstSlot(const Jit::RecordNumber_& value) { return value.Slot() == Jit::NO_OPERAND; }

        [[nodiscard]] static std::vector<Jit::Scalar_> ReadGraphInputs(Jit::Graph_* bg, size_t* cursor, size_t count) {
            std::vector<Jit::Scalar_> out;
            out.reserve(count);
            for (size_t i = 0; i < count; ++i)
                out.push_back(bg->Input((*cursor)++));
            return out;
        }

        static void AppendStepValues(const Vector_<T_>& values, size_t n, std::vector<double>* params) {
            for (size_t i = 0; i < n; ++i)
                params->push_back(Value(values[i]));
        }

        [[nodiscard]] bool HasContiguousRecordedNormals(const Jit::RecordScope_& scope,
                                                        const Vector_<Jit::RecordNumber_>& gaussian,
                                                        size_t* baseNorm) const {
            if (gaussian.empty() || gaussian.size() != steps_.size() * NumFactors())
                return false;
            *baseNorm = scope.VaryingIndexOf(gaussian[0]);
            if (*baseNorm == Jit::NO_OPERAND)
                return false;
            for (size_t k = 1; k < gaussian.size(); ++k)
                if (scope.VaryingIndexOf(gaussian[k]) != *baseNorm + k)
                    return false;
            return true;
        }

        [[nodiscard]] static bool IsRecordedStepVectorsConstant(const Step_& st, size_t n) {
            for (size_t i = 0; i < n; ++i) {
                if (!IsConstSlot(st.g_[i]) || !IsConstSlot(st.h_[i]))
                    return false;
                if (!IsConstSlot(st.hg_[i]) || !IsConstSlot(st.covarianceH_[i]))
                    return false;
            }
            return true;
        }

        [[nodiscard]] static bool IsRecordedStepCovConstant(const Step_& st, size_t n) {
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j <= i; ++j)
                    if (!IsConstSlot(st.covariance_(static_cast<int>(i), static_cast<int>(j))))
                        return false;
            return true;
        }

        [[nodiscard]] bool HasConstantRecordedSteps(size_t n) const {
            for (const auto& st : steps_) {
                if (!IsConstSlot(st.bankBase_) || !IsConstSlot(st.bridgeVariance_) || !IsConstSlot(st.bridgeStd_))
                    return false;
                if (!IsRecordedStepVectorsConstant(st, n) || !IsRecordedStepCovConstant(st, n))
                    return false;
            }
            return true;
        }

        [[nodiscard]] bool ResolveRecordedLeverage(const Jit::RecordScope_& scope, bool* scalarLev, size_t* levBase) const {
            const size_t rows = static_cast<size_t>(leverage_.Rows());
            const size_t cols = static_cast<size_t>(leverage_.Cols());
            if (rows == 0 || cols == 0)
                return false;
            *scalarLev = rows == 1 && cols == 1;
            if (*scalarLev)
                return true;
            const auto at = [&](size_t idx) -> const Jit::RecordNumber_& {
                return leverage_(static_cast<int>(idx / cols), static_cast<int>(idx % cols));
            };
            return scope.TryContiguousActiveBase(rows * cols, at, levBase);
        }

        [[nodiscard]] bool CanGenerateRecordedLoop(const Jit::RecordScope_* scope,
                                                   const Scenario_<T_>* path,
                                                   const Vector_<Jit::RecordNumber_>& gaussian,
                                                   size_t* baseNorm,
                                                   bool* scalarLev,
                                                   size_t* levBase) const {
            // Unrolled graphs fold per-step constants and specialize Table2D time slices; use Op_::LOOP for very long grids.
            if (!scope || !path || steps_.size() < 256)
                return false;
            if (!HasContiguousRecordedNormals(*scope, gaussian, baseNorm))
                return false;
            if (!HasConstantRecordedSteps(rates_->NumFactors()))
                return false;
            return ResolveRecordedLeverage(*scope, scalarLev, levBase);
        }

        [[nodiscard]] static RecordedLoopInputs_ ReadRecordedLoopInputs(Jit::Graph_* bg,
                                                                        size_t nInv,
                                                                        size_t nCarry,
                                                                        size_t n,
                                                                        size_t symY,
                                                                        size_t nNorm) {
            RecordedLoopInputs_ in;
            in.kappa_ = bg->Input(0);
            in.volOfVol_ = bg->Input(1);
            size_t carryCur = nInv;
            in.carry_ = ReadGraphInputs(bg, &carryCur, nCarry);
            size_t pCur = nInv + nCarry;
            in.time_ = bg->Input(pCur++);
            in.dt_ = bg->Input(pCur++);
            in.sqrtDt_ = bg->Input(pCur++);
            in.h_ = ReadGraphInputs(bg, &pCur, n);
            in.g_ = ReadGraphInputs(bg, &pCur, n);
            in.hg_ = ReadGraphInputs(bg, &pCur, n);
            in.covH_ = ReadGraphInputs(bg, &pCur, n);
            in.cov_ = ReadGraphInputs(bg, &pCur, symY);
            in.bankBase_ = bg->Input(pCur++);
            in.bridgeVar_ = bg->Input(pCur++);
            in.bridgeStd_ = bg->Input(pCur++);
            in.rawZ_ = ReadGraphInputs(bg, &pCur, nNorm);
            return in;
        }

        [[nodiscard]] std::vector<Jit::Scalar_> BuildRecordedDrivers(Jit::Graph_* bg,
                                                                     const std::vector<Jit::Scalar_>& rawZ,
                                                                     size_t n) const {
            const auto zero = bg->Literal(0.0);
            std::vector<Jit::Scalar_> drivers(n + 1, zero);
            for (int i = 0; i < driverLower_.Rows(); ++i)
                for (int j = 0; j <= i; ++j)
                    if (driverLower_(i, j) != 0.0)
                        drivers[static_cast<size_t>(i)] =
                            drivers[static_cast<size_t>(i)] + rawZ[static_cast<size_t>(j)] * driverLower_(i, j);
            return drivers;
        }

        static Jit::Scalar_ UpdateRecordedRateCarry(const RecordedLoopInputs_& in,
                                                    const std::vector<Jit::Scalar_>& drivers,
                                                    size_t n,
                                                    size_t symY,
                                                    const Jit::Scalar_& zero,
                                                    const Jit::Scalar_& halfDt2,
                                                    const Jit::Scalar_& varScale,
                                                    const Jit::Scalar_& diff,
                                                    std::vector<Jit::Scalar_>* carry) {
            auto yHH = zero;
            for (size_t i = 0; i < n; ++i) {
                auto drift = zero;
                for (size_t j = 0; j < n; ++j) {
                    const size_t a = std::max(i, j), b = std::min(i, j);
                    drift = drift + (*carry)[n + (a * (a + 1)) / 2 + b] * in.h_[j];
                }
                yHH = yHH + in.h_[i] * drift;
                (*carry)[i] = (*carry)[i] + in.dt_ * drift + halfDt2 * varScale * in.covH_[i] + diff * in.sqrtDt_ * in.g_[i] * drivers[i];
            }
            for (size_t k = 0; k < symY; ++k)
                (*carry)[n + k] = (*carry)[n + k] + in.dt_ * varScale * in.cov_[k];
            return yHH;
        }

        [[nodiscard]] Jit::Graph_ BuildRecordedLoopBody(size_t n, size_t symY, size_t nNorm, bool scalarLev, size_t levBase) const {
            const size_t nInv = scalarLev ? 3U : 2U;
            const size_t nCarry = n + symY + 3U;
            const size_t nStepParams = 3U + 4U * n + symY + 3U;
            Jit::Graph_ bg{nInv + nCarry, nStepParams + nNorm};
            const size_t rows = static_cast<size_t>(leverage_.Rows());
            const size_t cols = static_cast<size_t>(leverage_.Cols());
            const size_t levTid =
                scalarLev ? 0U
                          : Jit::AddTable2D(&bg, {levBase, rows, cols, std::vector<double>(rateShifts_.begin(), rateShifts_.end()),
                                                  std::vector<double>(leverageTimes_.begin(), leverageTimes_.end())});
            auto in = ReadRecordedLoopInputs(&bg, nInv, nCarry, n, symY, nNorm);
            const auto zero = bg.Literal(0.0);
            const auto drivers = BuildRecordedDrivers(&bg, in.rawZ_, n);
            auto shift = zero;
            auto noiseH = zero;
            for (size_t i = 0; i < n; ++i) {
                shift = shift + in.h_[i] * in.carry_[i];
                noiseH = noiseH + in.hg_[i] * drivers[i];
            }
            const auto lev = scalarLev ? bg.Input(2) : Jit::Lookup2D(shift, in.time_, levTid);
            const auto var = in.carry_[n + symY];
            const auto varScale = (lev * lev) * var;
            const auto sqrtVar = Jit::Select(Jit::CmpGt(var, zero), Jit::Sqrt(Jit::Max(var, bg.Literal(1e-300))), zero);
            const auto diff = lev * sqrtVar;
            const auto halfDt2 = in.dt_ * in.dt_ * 0.5;
            const auto yHH = UpdateRecordedRateCarry(in, drivers, n, symY, zero, halfDt2, varScale, diff, &in.carry_);
            const auto dt3Over6 = (in.dt_ * in.dt_ * in.dt_) * (1.0 / 6.0);
            in.carry_[n + symY + 2] = in.carry_[n + symY + 2] + in.bankBase_ + in.dt_ * shift + halfDt2 * yHH +
                                      varScale * in.bridgeVar_ * dt3Over6 + diff * (in.dt_ * 0.5 * in.sqrtDt_ * noiseH + in.bridgeStd_ * in.rawZ_[n + 1]);
            const auto latVar =
                in.carry_[n + symY + 1] + in.dt_ * in.kappa_ * (bg.Literal(1.0) - var) + in.volOfVol_ * in.sqrtDt_ * sqrtVar * drivers[n];
            in.carry_[n + symY + 1] = latVar;
            in.carry_[n + symY] = Jit::Max(latVar, zero);
            for (const auto& c : in.carry_)
                bg.AddOutput(c.slot_);
            return bg;
        }

        void AppendRecordedStepParams(const Step_& st, size_t n, std::vector<double>* params) const {
            params->push_back(st.time_);
            params->push_back(st.width_);
            params->push_back(st.sqrtWidth_);
            AppendStepValues(st.h_, n, params);
            AppendStepValues(st.g_, n, params);
            AppendStepValues(st.hg_, n, params);
            AppendStepValues(st.covarianceH_, n, params);
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j <= i; ++j)
                    params->push_back(Value(st.covariance_(static_cast<int>(i), static_cast<int>(j))));
            params->push_back(Value(st.bankBase_));
            params->push_back(Value(st.bridgeVariance_));
            params->push_back(Value(st.bridgeStd_));
        }

        [[nodiscard]] std::vector<double> PackRecordedIntervalParams(size_t cursor, size_t target, size_t n, size_t nStepParams) const {
            std::vector<double> params;
            params.reserve((target - cursor) * nStepParams);
            for (size_t s = cursor; s < target; ++s)
                AppendRecordedStepParams(steps_[s], n, &params);
            return params;
        }

        static void UnpackRecordedState(const std::vector<Jit::RecordNumber_>& carries, size_t n, size_t symY, State_* state) {
            for (size_t i = 0; i < n; ++i)
                state->x_[i] = carries[i];
            size_t symCur = 0;
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j <= i; ++j) {
                    const auto& v = carries[n + symCur++];
                    state->y_(static_cast<int>(i), static_cast<int>(j)) = v;
                    state->y_(static_cast<int>(j), static_cast<int>(i)) = v;
                }
            state->variance_ = carries[n + symY];
            state->latentVariance_ = carries[n + symY + 1];
            state->logNumeraire_ = carries[n + symY + 2];
        }

        void RecordLoopSamples(Jit::RecordScope_* scope,
                               size_t bodyId,
                               size_t baseNorm,
                               size_t n,
                               size_t symY,
                               size_t nNorm,
                               size_t nStepParams,
                               const std::vector<Jit::RecordNumber_>& invs,
                               std::vector<Jit::RecordNumber_> carries,
                               const std::vector<double>& outPrimals,
                               Scenario_<T_>* path) const {
            size_t cursor = 0;
            State_ state(n);
            for (size_t sample = 0; sample < timeline_.size(); ++sample) {
                const size_t target = sampleEnds_[sample];
                if (target > cursor) {
                    auto params = PackRecordedIntervalParams(cursor, target, n, nStepParams);
                    carries = scope->RecordLoop(bodyId, target - cursor, baseNorm + cursor * nNorm, invs, carries, std::move(params), outPrimals);
                    cursor = target;
                }
                UnpackRecordedState(carries, n, symY, &state);
                WriteSample(sample, state, path);
            }
        }

        template <class F_>
        [[nodiscard]] bool TryGenerateRecordedLoop(const Vector_<F_>& gaussian, Scenario_<T_>* path) const {
            if constexpr (!std::is_same_v<T_, Jit::RecordNumber_> || !std::is_same_v<F_, Jit::RecordNumber_>) {
                return false;
            } else {
                auto* scope = Jit::RecordScope_::Current();
                size_t baseNorm = 0, levBase = 0;
                bool scalarLev = false;
                if (!CanGenerateRecordedLoop(scope, path, gaussian, &baseNorm, &scalarLev, &levBase))
                    return false;

                const size_t n = rates_->NumFactors();
                const size_t symY = (n * (n + 1)) / 2;
                const size_t nNorm = NumFactors();
                const size_t nInv = scalarLev ? 3U : 2U;
                const size_t nCarry = n + symY + 3U;
                const size_t nStepParams = 3U + 4U * n + symY + 3U;
                const size_t bodyId =
                    scope->AddLoopBody({nInv, nCarry, nStepParams, nNorm, BuildRecordedLoopBody(n, symY, nNorm, scalarLev, levBase), 0U});

                std::vector<Jit::RecordNumber_> invs{kappa_, volOfVol_};
                if (scalarLev)
                    invs.push_back(leverage_(0, 0));
                std::vector<Jit::RecordNumber_> carries(nCarry, Jit::RecordNumber_(0.0));
                carries[n + symY] = Jit::RecordNumber_(1.0);
                carries[n + symY + 1] = Jit::RecordNumber_(1.0);
                std::vector<double> outPrimals(nCarry, 0.0);
                outPrimals[n + symY] = 1.0;
                outPrimals[n + symY + 1] = 1.0;
                RecordLoopSamples(scope, bodyId, baseNorm, n, symY, nNorm, nStepParams, invs, std::move(carries), outPrimals, path);
                return true;
            }
        }

        template <class F_>
        [[nodiscard]] State_ GenerateCore(const Vector_<F_>& gaussian, Scenario_<T_>* path, Vector_<State_>* states = nullptr) const {
            REQUIRE(!timeline_.empty() && sampleEnds_.size() == timeline_.size() && steps_.size() + 1 == grid_.size(),
                    "InvalidGSRSLVPath: model not initialized");
            CheckGaussianInput(gaussian);
            if constexpr (std::is_same_v<T_, Jit::RecordNumber_> && std::is_same_v<F_, Jit::RecordNumber_>) {
                if (path && !states && TryGenerateRecordedLoop(gaussian, path))
                    return State_(rates_->NumFactors());
            }
            State_ state(rates_->NumFactors());
            Vector_<F_> correlated(rates_->NumFactors() + 1);
            size_t cursor = 0;
            for (size_t sample = 0; sample < timeline_.size(); ++sample) {
                while (cursor < sampleEnds_[sample]) {
                    const auto* normal = &gaussian[cursor * NumFactors()];
                    Correlate(normal, &correlated);
                    AdvanceCore<false>(steps_[cursor], correlated, nullptr, normal[NumFactors() - 1], &state.x_[0], &state.y_(0, 0),
                                       &state.variance_, &state.latentVariance_, &state.logNumeraire_);
                    ++cursor;
                }
                REQUIRE(std::isfinite(Value(state.variance_)) && std::isfinite(Value(state.logNumeraire_)),
                        "InvalidGSRSLVPath: nonfinite variance or bank account; refine the integration step");
                if (path)
                    WriteSample(sample, state, path);
                if (states)
                    states->push_back(state);
            }
            return state;
        }

        [[nodiscard]] State_ Generate(const Vector_<>& gaussian, Scenario_<T_>* path, Vector_<State_>* states = nullptr) const {
            return GenerateCore(gaussian, path, states);
        }

    public:
        explicit GSRSLV_(const GSRSLVModelData_& data)
            : rates_(std::make_unique<GSR_<T_>>(*data.gaussian_)), rateShifts_(data.leverage_->rateShifts_), leverageTimes_(data.leverage_->times_),
              leverage_(data.leverage_->values_.Rows(), data.leverage_->values_.Cols()), kappa_(data.kappa_), volOfVol_(data.volOfVol_),
              driverLower_(CovarianceFactor(data.DriverCorrelation())), maxStep_(data.maxStep_) {
            const int n = static_cast<int>(rates_->NumFactors());
            standaloneCorrelations_ = Matrix_<>(n, n, 0.0);
            const auto& drivers = data.DriverCorrelation();
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j)
                    standaloneCorrelations_(i, j) = drivers(i, j);
            for (int row = 0; row < leverage_.Rows(); ++row)
                for (int col = 0; col < leverage_.Cols(); ++col)
                    leverage_(row, col) = T_(data.leverage_->values_(row, col));
            SetParameterPointers();
        }
        GSRSLV_(const GSRSLV_& other)
            : rates_(other.rates_->CloneRateKernel()), rateShifts_(other.rateShifts_), leverageTimes_(other.leverageTimes_),
              leverage_(other.leverage_), kappa_(other.kappa_), volOfVol_(other.volOfVol_), driverLower_(other.driverLower_),
              standaloneCorrelations_(other.standaloneCorrelations_), maxStep_(other.maxStep_), timeline_(other.timeline_), grid_(other.grid_),
              sampleEnds_(other.sampleEnds_), observationCounts_(other.observationCounts_), steps_(other.steps_) {
            SetParameterPointers();
        }

        [[nodiscard]] double LeverageAtTimeValue(int row, double time) const {
            if (leverageTimes_.size() == 1 || time <= leverageTimes_.front())
                return Value(leverage_(row, 0));
            if (time >= leverageTimes_.back())
                return Value(leverage_(row, leverage_.Cols() - 1));
            const int hi = static_cast<int>(std::upper_bound(leverageTimes_.begin(), leverageTimes_.end(), time) - leverageTimes_.begin());
            const double w = (time - leverageTimes_[hi - 1]) / (leverageTimes_[hi] - leverageTimes_[hi - 1]);
            return (1.0 - w) * Value(leverage_(row, hi - 1)) + w * Value(leverage_(row, hi));
        }

        [[nodiscard]] double LocalLeverageScalar(double time, double shift) const {
            if (rateShifts_.size() == 1 || shift <= rateShifts_.front())
                return LeverageAtTimeValue(0, time);
            if (shift >= rateShifts_.back())
                return LeverageAtTimeValue(leverage_.Rows() - 1, time);
            const int hi = static_cast<int>(std::upper_bound(rateShifts_.begin(), rateShifts_.end(), shift) - rateShifts_.begin());
            const double w = (shift - rateShifts_[hi - 1]) / (rateShifts_[hi] - rateShifts_[hi - 1]);
            return (1.0 - w) * LeverageAtTimeValue(hi - 1, time) + w * LeverageAtTimeValue(hi, time);
        }

        [[nodiscard]] T_ LocalLeverageRecorded(double time, const T_& shift) const {
            if constexpr (std::is_same_v<T_, Jit::RecordNumber_>) {
                auto* scope = Jit::RecordScope_::Current();
                const size_t rows = static_cast<size_t>(leverage_.Rows());
                const size_t cols = static_cast<size_t>(leverage_.Cols());
                size_t base = 0;
                const auto at = [&](size_t idx) -> const Jit::RecordNumber_& {
                    return leverage_(static_cast<int>(idx / cols), static_cast<int>(idx % cols));
                };
                if (scope && rows > 0 && cols > 0 && scope->TryContiguousActiveBase(rows * cols, at, &base)) {
                    const double primal = LocalLeverageScalar(time, Value(shift));
                    return scope->RecordLookup2D(shift, time, base, rows, cols,
                                                 std::vector<double>(rateShifts_.begin(), rateShifts_.end()),
                                                 std::vector<double>(leverageTimes_.begin(), leverageTimes_.end()), primal);
                }
            }
            T_ result = LeverageAtTime(0, time);
            for (size_t i = 0; i + 1 < rateShifts_.size(); ++i) {
                const double width = rateShifts_[i + 1] - rateShifts_[i];
                const T_ slope = (LeverageAtTime(static_cast<int>(i + 1), time) - LeverageAtTime(static_cast<int>(i), time)) / width;
                const T_ shifted = shift - rateShifts_[i];
                const T_ clamped = Dal::min(width, i == 0 ? Dal::max(0.0, shifted) : Dal::max(shifted, 0.0));
                result += slope * clamped;
            }
            return result;
        }

        [[nodiscard]] T_ LocalLeverage(double time, const T_& shift) const {
            REQUIRE(std::isfinite(time) && std::isfinite(Value(shift)), "InvalidGSRLeverage: query time and shift must be finite");
            if constexpr (std::is_same_v<T_, Jit::RecordNumber_>)
                return LocalLeverageRecorded(time, shift);
            if (Value(shift) <= rateShifts_.front())
                return LeverageAtTime(0, time);
            if (Value(shift) >= rateShifts_.back())
                return LeverageAtTime(leverage_.Rows() - 1, time);
            const int hi = static_cast<int>(std::upper_bound(rateShifts_.begin(), rateShifts_.end(), Value(shift)) - rateShifts_.begin());
            const T_ weight = (shift - rateShifts_[hi - 1]) / (rateShifts_[hi] - rateShifts_[hi - 1]);
            return (1.0 - weight) * LeverageAtTime(hi - 1, time) + weight * LeverageAtTime(hi, time);
        }
        [[nodiscard]] size_t NumAssets() const override { return 0; }
        [[nodiscard]] size_t NumFactors() const override { return rates_->NumFactors() + 2; }
        [[nodiscard]] bool SupportsBrownianBridge() const override { return true; }
        [[nodiscard]] bool NumeraireIsDeterministic() const override { return rates_->NumeraireIsDeterministic(); }
        [[nodiscard]] std::optional<Date_> EvaluationDate() const override { return rates_->EvaluationDate(); }
        [[nodiscard]] bool SupportsIndex(const Index_& index) const override { return rates_->SupportsIndex(index); }
        [[nodiscard]] size_t MaxObservedIndices() const override { return rates_->MaxObservedIndices(); }
        [[nodiscard]] size_t MaxOutputSlotsPerSample() const override { return rates_->MaxOutputSlotsPerSample(); }
        [[nodiscard]] const Vector_<T_*>& Parameters() const override { return parameters_; }
        [[nodiscard]] const Vector_<String_>& ParameterLabels() const override { return labels_; }
        [[nodiscard]] bool ValidParameterValue(size_t parameter, double value) const override {
            if (parameter < rates_->NumParams())
                return rates_->ValidParameterValue(parameter, value);
            return Model_<T_>::ValidParameterValue(parameter, value) && (parameter < rates_->NumParams() + 2 ? value >= 0.0 : value > 0.0);
        }
        [[nodiscard]] std::unique_ptr<Model_<T_>> Clone() const override { return std::make_unique<GSRSLV_<T_>>(*this); }
        [[nodiscard]] std::unique_ptr<GSRSLV_<T_>> CloneSLVKernel() const { return std::make_unique<GSRSLV_<T_>>(*this); }
        void ResetAnchorsForRecording() { rates_->ResetAnchorsForRecording(); }
        [[nodiscard]] T_ InitialLogDiscount(double time) const { return rates_->InitialLogDiscount(time); }
        [[nodiscard]] double MaxStep() const { return maxStep_; }
        [[nodiscard]] size_t HybridStateDim() const {
            const size_t n = rates_->NumFactors();
            return n + n * n + 3;
        }
        void PrepareHybrid(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions, const Matrix_<>& rateCorrelations) {
            this->ValidateTimeline(timeline, definitions);
            timeline_ = timeline;
            rates_->Allocate(timeline, definitions);
            rates_->InitHJM(timeline, definitions);
            steps_.clear();
            sampleEnds_.clear();
            grid_.clear();
            for (size_t i = 1; i < timeline.size(); ++i)
                steps_.push_back(PrepareStep(timeline[i - 1], timeline[i], rateCorrelations));
        }
        void ResetHybridState(Vector_<T_>* state, size_t offset) const {
            const size_t n = rates_->NumFactors();
            for (size_t i = 0; i < n + n * n + 3; ++i)
                (*state)[offset + i] = i >= n + n * n && i < n + n * n + 2 ? T_(1.0) : T_(0.0);
        }
        template <class F_>
        void EvolveHybrid(size_t step, const Vector_<F_>& factors, const Vector_<size_t>& factorSlots, Vector_<T_>* state, size_t offset) const {
            REQUIRE(step < steps_.size(), "InvalidGSRSLVHybrid: step was not prepared");
            REQUIRE(factorSlots.size() == NumFactors() && factors.size() >= NumFactors(),
                    "InvalidGSRSLVHybrid: one named factor per rate, variance and bridge driver is required");
            const size_t n = rates_->NumFactors();
            // The bridge driver reuses no other Gaussian in standalone stepping; as a named hybrid
            // factor it occupies its own independent correlation slot.
            AdvanceCore<true>(steps_[step], factors, &factorSlots, factors[factorSlots[n + 1]], &(*state)[offset], &(*state)[offset + n],
                              &(*state)[offset + n + n * n], &(*state)[offset + n + n * n + 1], &(*state)[offset + n + n * n + 2]);
        }
        [[nodiscard]] T_ ObserveHybrid(size_t sample, size_t slot, const Vector_<T_>& state, size_t offset) const {
            const size_t n = rates_->NumFactors();
            return rates_->ObserveHJMFlat(sample, slot, &state[offset], &state[offset + n]);
        }
        [[nodiscard]] bool UsesHybridObservationBatch(size_t sample) const { return rates_->UsesHybridObservationBatch(sample); }
        bool FillHybridObservationBatch(size_t sample,
                                        const Vector_<std::pair<size_t, size_t>>& slots,
                                        const Vector_<T_>& state,
                                        size_t offset,
                                        Sample_<T_>* output,
                                        size_t scratchPrefix) const {
            return rates_->FillHybridHJMObservationBatch(sample, slots, state, offset, output, scratchPrefix);
        }
        [[nodiscard]] T_ HybridLogNumeraire(const Vector_<T_>& state, size_t offset) const {
            const size_t n = rates_->NumFactors();
            return state[offset + n + n * n + 2];
        }
        void Allocate(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions) override {
            this->ValidateTimeline(timeline, definitions);
            timeline_ = timeline;
            rates_->Allocate(timeline, definitions);
            grid_ = Grid();
            steps_.clear();
            sampleEnds_.clear();
            observationCounts_.clear();
            for (const auto& definition : definitions)
                observationCounts_.push_back(definition.indexNames_.size());
        }
        void Init(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions) override {
            REQUIRE(timeline == timeline_, "InvalidGSRSLVTimeline: Allocate and Init timelines differ");
            rates_->InitHJM(timeline, definitions);
            steps_.clear();
            sampleEnds_.clear();
            for (size_t i = 1; i < grid_.size(); ++i)
                steps_.push_back(PrepareStep(grid_[i - 1], grid_[i], standaloneCorrelations_));
            for (double time : timeline)
                sampleEnds_.push_back(static_cast<size_t>(std::lower_bound(grid_.begin(), grid_.end(), time) - grid_.begin()));
        }
        [[nodiscard]] size_t SimDim() const override { return grid_.empty() ? 0 : (grid_.size() - 1) * NumFactors(); }
        [[nodiscard]] State_ StateAfter(const Vector_<>& gaussian) const { return Generate(gaussian, nullptr); }
        void GenerateRecordedPath(const Vector_<Jit::RecordNumber_>& gaussian, Scenario_<T_>* path) const {
            REQUIRE(path && path->size() == timeline_.size(), "InvalidGSRSLVPath: scenario dimension mismatch");
            static_cast<void>(GenerateCore(gaussian, path));
        }
        void GeneratePath(const Vector_<>& gaussian, Scenario_<T_>* path) const override {
            REQUIRE(path && path->size() == timeline_.size(), "InvalidGSRSLVPath: scenario dimension mismatch");
            static_cast<void>(Generate(gaussian, path));
        }
        void GeneratePathWithStates(const Vector_<>& gaussian, Scenario_<T_>* path, Vector_<State_>* states) const {
            REQUIRE(path && path->size() == timeline_.size() && states, "InvalidGSRSLVPath: scenario and state output required");
            states->clear();
            static_cast<void>(Generate(gaussian, path, states));
        }
        [[nodiscard]] size_t SimDimFrom(size_t sample) const {
            REQUIRE(sample < sampleEnds_.size() && steps_.size() + 1 == grid_.size(), "InvalidGSRSLVPath: invalid continuation sample");
            return (steps_.size() - sampleEnds_[sample]) * NumFactors();
        }
        void GeneratePathFrom(size_t sample, const State_& initial, const Vector_<>& gaussian, Scenario_<T_>* path) const {
            ValidateGaussian(gaussian, SimDimFrom(sample));
            REQUIRE(path && path->size() == timeline_.size(), "InvalidGSRSLVPath: continuation dimensions mismatch");
            ValidateState(initial);
            const size_t n = rates_->NumFactors();
            auto state = initial;
            Vector_<> correlated(n + 1);
            size_t cursor = sampleEnds_[sample], offset = 0;
            for (; sample < timeline_.size(); ++sample) {
                while (cursor < sampleEnds_[sample]) {
                    const auto* normal = &gaussian[offset];
                    Correlate(normal, &correlated);
                    Advance(steps_[cursor], correlated, normal[NumFactors() - 1], &state);
                    ++cursor;
                    offset += NumFactors();
                }
                WriteSample(sample, state, path);
            }
        }
    };
} // namespace Dal::AAD
