#include <dal/platform/platform.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numeric>
#include <optional>
#include <variant>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/optimization/boundedgn.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsrcalibration.hpp>
#include <dal/model/gsreuropeaninternal.hpp>

namespace Dal {
    namespace {
        using namespace BoundedGaussNewton;

        void ValidateSettings(const GSRCalibrationSettings_& settings) {
            REQUIRE(settings.maxIterations_ > 0, "InvalidGSRCalibration: max iterations must be positive");
            for (const auto value : {settings.gradientTolerance_, settings.stepTolerance_, settings.finiteDifferenceStep_, settings.parameterScale_})
                REQUIRE(std::isfinite(value) && value > 0.0,
                        "InvalidGSRCalibration: tolerances, difference step and parameter scale must be finite and positive");
            for (const auto value : {settings.priorWeight_, settings.smoothingWeight_, settings.numericalErrorFraction_})
                REQUIRE(std::isfinite(value) && value >= 0.0,
                        "InvalidGSRCalibration: penalty weights and numerical error fraction must be finite and nonnegative");
            REQUIRE(settings.pricing_.quadratureOrder_ >= 2 && settings.pricing_.quadratureOrder_ <= 32,
                    "InvalidGSRCalibration: pricing quadrature order must be between 2 and 32");
        }

        void ValidateQuotes(const Vector_<CalibrationQuote_>& quotes) {
            REQUIRE(!quotes.empty(), "InvalidGSRCalibration: quotes must be nonempty");
            Vector_<String_> names;
            for (const auto& quote : quotes) {
                REQUIRE(!quote.name_.empty() && std::find(names.begin(), names.end(), quote.name_) == names.end(),
                        "InvalidGSRCalibration: quote names must be nonempty and unique");
                REQUIRE(std::isfinite(quote.price_) && quote.price_ >= 0.0 && std::isfinite(quote.priceScale_) && quote.priceScale_ > 0.0,
                        "InvalidGSRCalibration: quote prices must be finite and nonnegative and price scales finite and positive");
                names.push_back(quote.name_);
            }
        }

        void ValidateParameter(const GSRCalibrationParameter_& parameter, const Matrix_<>& values) {
            REQUIRE(parameter.factor_ >= 0 && parameter.factor_ < values.Rows() && parameter.knot_ >= 0 && parameter.knot_ < values.Cols(),
                    "InvalidGSRCalibration: parameter factor or knot index is out of range");
            REQUIRE(std::isfinite(parameter.lower_) && std::isfinite(parameter.upper_) && parameter.lower_ >= 0.0 &&
                        parameter.upper_ > parameter.lower_,
                    "InvalidGSRCalibration: bounds must be finite with 0 <= lower < upper");
        }

        Vector_<std::pair<int, int>> SmoothingPairs(const Vector_<std::pair<int, int>>& selected, int factors, int knots) {
            Vector_<std::pair<int, int>> pairs;
            for (int factor = 0; factor < factors; ++factor)
                for (int knot = 1; knot < knots; ++knot)
                    if (std::find(selected.begin(), selected.end(), std::make_pair(factor, knot)) != selected.end() ||
                        std::find(selected.begin(), selected.end(), std::make_pair(factor, knot - 1)) != selected.end())
                        pairs.push_back({factor, knot});
            return pairs;
        }

        using Rec_ = AAD::Jit::RecordNumber_;

        Rec_ QuadraticForm(const Vector_<Rec_>& a, const Matrix_<Rec_>& m, const Vector_<Rec_>& b) {
            Rec_ sum(0.0);
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    sum = sum + a[static_cast<size_t>(i)] * m(i, j) * b[static_cast<size_t>(j)];
            return sum;
        }

        Rec_ RecordBlackOption(const Rec_& fwd, const Rec_& stdDev, double strike, const OptionType_& type) {
            const Rec_ dMinus = Dal::log(fwd / Rec_(strike)) / stdDev - Rec_(0.5) * stdDev;
            const Rec_ dPlus = dMinus + stdDev;
            if (type == OptionType_::Value_::CALL)
                return fwd * AAD::Jit::NCDF(dPlus) - Rec_(strike) * AAD::Jit::NCDF(dMinus);
            return Rec_(strike) * AAD::Jit::NCDF(-dMinus) - fwd * AAD::Jit::NCDF(-dPlus);
        }

        bool IsPositiveFinite(double value) { return std::isfinite(value) && value > 0.0; }

        bool IsCallOrPut(const OptionType_& type) { return type == OptionType_::Value_::CALL || type == OptionType_::Value_::PUT; }

        bool IsValidBondOptionForJit(const BondOption_& opt, const Date_& today, const Date_& lastDate) {
            if (!IsCallOrPut(opt.type_) || !IsPositiveFinite(opt.strike_))
                return false;
            if (!opt.expiry_.IsValid() || !opt.maturity_.IsValid())
                return false;
            return opt.expiry_ > today && opt.maturity_ > opt.expiry_ && opt.maturity_ <= lastDate;
        }

        bool AreValidCapletDates(const Caplet_& opt, const Date_& today, const Date_& lastDate) {
            if (!(opt.expiry_ > today) || !(opt.expiry_ <= opt.start_))
                return false;
            return opt.start_ < opt.end_ && opt.end_ <= opt.payment_ && opt.payment_ <= lastDate;
        }

        bool IsValidCapletForJit(const Caplet_& opt, const Date_& today, const Date_& lastDate) {
            if (!IsCallOrPut(opt.type_) || !std::isfinite(opt.strike_))
                return false;
            if (!IsPositiveFinite(opt.indexAccrual_) || !IsPositiveFinite(opt.couponAccrual_))
                return false;
            if (!IsPositiveFinite(1.0 + opt.indexAccrual_ * opt.strike_))
                return false;
            if (opt.tenor_.empty() || PeriodLength_(opt.tenor_).Months() <= 0)
                return false;
            return AreValidCapletDates(opt, today, lastDate);
        }

        bool AllValidClosedFormQuotes(const Vector_<CalibrationQuote_>& quotes, const Date_& today, const Date_& lastDate) {
            if (quotes.empty())
                return false;
            for (const auto& q : quotes) {
                if (const auto* bo = std::get_if<BondOption_>(&q.option_)) {
                    if (!IsValidBondOptionForJit(*bo, today, lastDate))
                        return false;
                } else if (const auto* cap = std::get_if<Caplet_>(&q.option_)) {
                    if (!IsValidCapletForJit(*cap, today, lastDate))
                        return false;
                } else {
                    return false;
                }
            }
            return true;
        }

        std::optional<Rec_> RecordBondOptionPrice(const AAD::GSR_<Rec_>& model, const Date_& today, const BondOption_& opt) {
            const double expiry = (opt.expiry_ - today) / DAYS_PER_YEAR;
            const double maturity = (opt.maturity_ - today) / DAYS_PER_YEAR;
            const auto loading = model.GaussianBondLoading(expiry, maturity);
            const auto cov = model.GaussianVariance(expiry);
            const Rec_ var = QuadraticForm(loading, cov, loading);
            if (!(var.PrimalValue() > 0.0))
                return std::nullopt;
            const Rec_ forward = Dal::exp(model.InitialLogDiscount(maturity) - model.InitialLogDiscount(expiry));
            const Rec_ discount = Dal::exp(model.InitialLogDiscount(expiry));
            return discount * RecordBlackOption(forward, Dal::sqrt(var), opt.strike_, opt.type_);
        }

        std::optional<Rec_> RecordCapletPrice(const AAD::GSR_<Rec_>& model, const Date_& today, const Caplet_& opt) {
            const double expiry = (opt.expiry_ - today) / DAYS_PER_YEAR;
            const double start = (opt.start_ - today) / DAYS_PER_YEAR;
            const double end = (opt.end_ - today) / DAYS_PER_YEAR;
            const double pay = (opt.payment_ - today) / DAYS_PER_YEAR;
            const auto covE = model.GaussianVariance(expiry);
            const auto lStart = model.GaussianBondLoading(expiry, start);
            const auto lEnd = model.GaussianBondLoading(expiry, end);
            const auto lPay = model.GaussianBondLoading(expiry, pay);
            Vector_<Rec_> diff(lStart.size());
            for (size_t i = 0; i < diff.size(); ++i)
                diff[i] = lStart[i] - lEnd[i];
            const Rec_ var = QuadraticForm(diff, covE, diff);
            if (!(var.PrimalValue() > 0.0))
                return std::nullopt;
            const Rec_ payCov = QuadraticForm(diff, covE, lPay);
            const Rec_ sNorm = QuadraticForm(lStart, covE, lStart);
            const Rec_ eNorm = QuadraticForm(lEnd, covE, lEnd);
            const Rec_ logFwd = model.InitialLogProjection(start, opt.tenor_) - model.InitialLogProjection(end, opt.tenor_) -
                                Rec_(0.5) * (sNorm - eNorm) + Rec_(0.5) * var + payCov;
            const Rec_ payDF = Dal::exp(model.InitialLogDiscount(pay));
            const double strike = 1.0 + opt.indexAccrual_ * opt.strike_;
            return payDF * Rec_(opt.couponAccrual_ / opt.indexAccrual_) * RecordBlackOption(Dal::exp(logFwd), Dal::sqrt(var), strike, opt.type_);
        }

        bool RecordQuoteResiduals(const AAD::GSR_<Rec_>& model,
                                  const Date_& today,
                                  const Vector_<CalibrationQuote_>& quotes,
                                  AAD::Jit::RecordScope_* scope) {
            for (const auto& q : quotes) {
                const auto price = std::holds_alternative<BondOption_>(q.option_)
                                       ? RecordBondOptionPrice(model, today, std::get<BondOption_>(q.option_))
                                       : RecordCapletPrice(model, today, std::get<Caplet_>(q.option_));
                if (!price || !std::isfinite(price->PrimalValue()))
                    return false;
                scope->MarkOutput((*price - Rec_(q.price_)) / Rec_(q.priceScale_));
            }
            return true;
        }

        bool PositiveParameters(const Vector_<>& x) {
            for (const double v : x)
                if (!std::isfinite(v) || !(v > 0.0))
                    return false;
            return true;
        }

        struct CompiledGsrBlackKernel_ {
            AAD::Jit::Kernel_ kernel_;
            size_t nParams_ = 0;
            size_t nQuotes_ = 0;

            static std::optional<CompiledGsrBlackKernel_> TryBuild(const MultiFactorGSRModelData_& initial,
                                                                   const Vector_<CalibrationQuote_>& quotes,
                                                                   const Vector_<GSRCalibrationParameter_>& parameters,
                                                                   const Vector_<>& guess,
                                                                   double paramScale) {
                const Date_ today = initial.curve_->evaluationDate_;
                const Date_ lastDate = initial.curve_->nodeDates_.back();
                if (!AAD::Jit::Available() || !AllValidClosedFormQuotes(quotes, today, lastDate))
                    return std::nullopt;
                try {
                    const size_t gBase = (initial.curve_->nodeDates_.size() - 1) * (1 + initial.curve_->projectionTenors_.size());
                    const size_t nGKnots = initial.vol_->gKnotDates_.size();
                    AAD::Jit::RecordScope_ scope;
                    scope.ShareOperations();
                    AAD::GSR_<Rec_> model(initial);
                    auto params = model.Parameters();
                    for (size_t i = 0; i < parameters.size(); ++i) {
                        const size_t idx = gBase + static_cast<size_t>(parameters[i].factor_) * nGKnots + static_cast<size_t>(parameters[i].knot_);
                        const double probe = std::max(guess[i], 1e-4 / paramScale);
                        *params[idx] = scope.MarkInput(probe) * Rec_(paramScale);
                    }
                    if (!RecordQuoteResiduals(model, today, quotes, &scope))
                        return std::nullopt;
                    return CompiledGsrBlackKernel_{scope.CompileWide(), parameters.size(), quotes.size()};
                } catch (...) {
                    return std::nullopt;
                }
            }

            template <class PackT_> bool EvalForwardTyped(const Vector_<>& x, Vector_<>* out) const {
                std::vector<PackT_> space(kernel_.workspacePacks_);
                for (size_t i = 0; i < nParams_; ++i)
                    space[i].fill(x[i]);
                kernel_.Prepare(space.data());
                kernel_.Forward(space.data());
                out->Resize(nQuotes_);
                for (size_t q = 0; q < nQuotes_; ++q) {
                    const double v = space[kernel_.outputs_[q]][0];
                    if (!std::isfinite(v))
                        return false;
                    (*out)[q] = v;
                }
                return true;
            }

            template <class PackT_> bool ExtractJacobianBatch(const std::vector<PackT_>& space, size_t baseQ, size_t count, Matrix_<>* jac) const {
                for (size_t l = 0; l < count; ++l) {
                    for (size_t p = 0; p < nParams_; ++p) {
                        const double d = space[kernel_.primalPacks_ + p][l];
                        if (!std::isfinite(d))
                            return false;
                        (*jac)(static_cast<int>(baseQ + l), static_cast<int>(p)) = d;
                    }
                }
                return true;
            }

            template <class PackT_> bool EvalJacobianTyped(const Vector_<>& x, Matrix_<>* jac) const {
                constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
                std::vector<PackT_> space(kernel_.workspacePacks_);
                for (size_t i = 0; i < nParams_; ++i)
                    space[i].fill(x[i]);
                kernel_.Prepare(space.data());
                kernel_.Forward(space.data());
                kernel_.ClearSeeds(space.data());
                for (size_t baseQ = 0; baseQ < nQuotes_; baseQ += LANES) {
                    const size_t count = std::min(LANES, nQuotes_ - baseQ);
                    for (size_t l = 0; l < count; ++l)
                        space[kernel_.outputSeeds_[baseQ + l]][l] = 1.0;
                    kernel_.ClearAdjoints(space.data());
                    kernel_.Reverse(space.data());
                    for (size_t l = 0; l < count; ++l)
                        space[kernel_.outputSeeds_[baseQ + l]].fill(0.0);
                    if (!ExtractJacobianBatch(space, baseQ, count, jac))
                        return false;
                }
                AAD::Jit::CountSweep(true);
                return true;
            }

            bool TryResiduals(const Vector_<>& x, Vector_<>* out) const {
                return kernel_.lanes_ == 8 ? EvalForwardTyped<AAD::Jit::Pack512_>(x, out) : EvalForwardTyped<AAD::Jit::Pack_>(x, out);
            }

            bool TryJacobian(const Vector_<>& x, Matrix_<>* jac) const {
                return kernel_.lanes_ == 8 ? EvalJacobianTyped<AAD::Jit::Pack512_>(x, jac) : EvalJacobianTyped<AAD::Jit::Pack_>(x, jac);
            }
        };

        struct EvaluationCounts_ {
            int lastJacobian_ = 0;
            std::atomic<int> residualReprices_{0};
        };

        class Problem_ {
            const MultiFactorGSRModelData_& initial_;
            const Vector_<CalibrationQuote_>& quotes_;
            Vector_<EuropeanRateOption_> options_;
            const Vector_<GSRCalibrationParameter_>& parameters_;
            const GSRCalibrationSettings_& settings_;
            Vector_<> guess_;
            Vector_<std::pair<int, int>> smoothPairs_;
            std::optional<CompiledGsrBlackKernel_> compiled_;
            EvaluationCounts_* counts_;

            [[nodiscard]] bool CanRunJit(const Vector_<>& x) const { return compiled_ && PositiveParameters(x); }

            void AppendPenaltyResiduals(const Vector_<>& x, Vector_<>* result) const {
                if (settings_.priorWeight_ > 0.0) {
                    const double rootW = std::sqrt(settings_.priorWeight_);
                    for (size_t i = 0; i < x.size(); ++i)
                        result->push_back(rootW * (x[i] - guess_[i]));
                }
                if (smoothPairs_.empty())
                    return;
                auto g = initial_.vol_->gValues_;
                for (size_t i = 0; i < x.size(); ++i)
                    g(parameters_[i].factor_, parameters_[i].knot_) = x[i] * settings_.parameterScale_;
                for (const auto& pair : smoothPairs_) {
                    const auto [factor, knot] = pair;
                    const double gap = (initial_.vol_->gKnotDates_[knot] - initial_.vol_->gKnotDates_[knot - 1]) / DAYS_PER_YEAR;
                    const double change = g(factor, knot) - initial_.vol_->gValues_(factor, knot);
                    const double previous = g(factor, knot - 1) - initial_.vol_->gValues_(factor, knot - 1);
                    result->push_back(std::sqrt(settings_.smoothingWeight_ / gap) * (change - previous) / settings_.parameterScale_);
                }
            }

            void FillSmoothingJacobianRow(size_t row, int factor, int knot, Matrix_<>* jac) const {
                const double gap = (initial_.vol_->gKnotDates_[knot] - initial_.vol_->gKnotDates_[knot - 1]) / DAYS_PER_YEAR;
                const double weight = std::sqrt(settings_.smoothingWeight_ / gap);
                for (size_t i = 0; i < parameters_.size(); ++i) {
                    if (parameters_[i].factor_ != factor)
                        continue;
                    if (parameters_[i].knot_ == knot)
                        (*jac)(static_cast<int>(row), static_cast<int>(i)) = weight;
                    else if (parameters_[i].knot_ == knot - 1)
                        (*jac)(static_cast<int>(row), static_cast<int>(i)) = -weight;
                }
            }

            void FillPenaltyJacobian(size_t rows, Matrix_<>* jac) const {
                size_t row = quotes_.size();
                if (settings_.priorWeight_ > 0.0) {
                    const double rootW = std::sqrt(settings_.priorWeight_);
                    for (size_t i = 0; i < parameters_.size() && row < rows; ++i, ++row)
                        (*jac)(static_cast<int>(row), static_cast<int>(i)) = rootW;
                }
                for (size_t s = 0; s < smoothPairs_.size() && row < rows; ++s, ++row)
                    FillSmoothingJacobianRow(row, smoothPairs_[s].first, smoothPairs_[s].second, jac);
            }

            [[nodiscard]] Matrix_<> ParallelDifferenceJacobian(const Vector_<>& x, size_t rows) const {
                auto* pool = ThreadPool_::GetInstance();
                if (x.size() < 2 || pool->NumThreads() <= 1)
                    return DifferenceJacobian(*this, x, rows, settings_.finiteDifferenceStep_);
                Matrix_<> result(rows, x.size(), 0.0);
                pool->ParallelFor(
                    x.size(),
                    [&](size_t begin, size_t end) {
                        for (size_t col = begin; col < end; ++col) {
                            auto up = x, down = x;
                            const double step = settings_.finiteDifferenceStep_ * std::max(1.0, std::abs(x[col]));
                            up[col] = std::min(Bound(col, true), x[col] + step);
                            down[col] = std::max(Bound(col, false), x[col] - step);
                            REQUIRE(std::isfinite(step) && up[col] > down[col],
                                    "InvalidBoundedGaussNewton: difference step is unresolved or nonfinite");
                            const auto high = Residuals(up), low = Residuals(down);
                            for (size_t row = 0; row < rows; ++row)
                                result(row, col) = (high[row] - low[row]) / (up[col] - down[col]);
                        }
                    },
                    1U);
                return result;
            }

        public:
            Problem_(const MultiFactorGSRModelData_& initial,
                     const Vector_<CalibrationQuote_>& quotes,
                     const Vector_<GSRCalibrationParameter_>& parameters,
                     const GSRCalibrationSettings_& settings,
                     EvaluationCounts_* counts)
                : initial_(initial), quotes_(quotes), parameters_(parameters), settings_(settings), counts_(counts) {
                REQUIRE(!parameters.empty(), "InvalidGSRCalibration: selected parameters must be nonempty");
                options_.reserve(quotes.size());
                for (const auto& quote : quotes)
                    options_.push_back(quote.option_);
                Vector_<std::pair<int, int>> used;
                for (const auto& parameter : parameters) {
                    ValidateParameter(parameter, initial.vol_->gValues_);
                    const std::pair<int, int> key{parameter.factor_, parameter.knot_};
                    REQUIRE(std::find(used.begin(), used.end(), key) == used.end(), "InvalidGSRCalibration: duplicate parameter");
                    used.push_back(key);
                    REQUIRE(std::isfinite(parameter.upper_ / settings.parameterScale_), "InvalidGSRCalibration: normalized bound overflow");
                    const double value = initial.vol_->gValues_(parameter.factor_, parameter.knot_);
                    REQUIRE(value >= parameter.lower_ && value <= parameter.upper_, "InvalidGSRCalibration: initial g lies outside parameter bounds");
                    guess_.push_back(value / settings.parameterScale_);
                }
                if (settings.smoothingWeight_ > 0.0)
                    smoothPairs_ = SmoothingPairs(used, initial.vol_->gValues_.Rows(), initial.vol_->gValues_.Cols());
                compiled_ = CompiledGsrBlackKernel_::TryBuild(initial, quotes, parameters, guess_, settings.parameterScale_);
            }

            [[nodiscard]] const Vector_<>& Guess() const { return guess_; }

            [[nodiscard]] double Bound(size_t i, bool upper) const {
                return (upper ? parameters_[i].upper_ : parameters_[i].lower_) / settings_.parameterScale_;
            }

            [[nodiscard]] Handle_<MultiFactorGSRModelData_> Model(const Vector_<>& x) const {
                MultiFactorGSRVolSettings_ vol;
                vol.factorNames_ = initial_.vol_->factorNames_;
                vol.gKnotDates_ = initial_.vol_->gKnotDates_;
                vol.gValues_ = initial_.vol_->gValues_;
                vol.hKnotDates_ = initial_.vol_->hKnotDates_;
                vol.hValues_ = initial_.vol_->hValues_;
                vol.correlations_ = initial_.vol_->correlations_;
                for (size_t i = 0; i < x.size(); ++i)
                    vol.gValues_(parameters_[i].factor_, parameters_[i].knot_) = x[i] * settings_.parameterScale_;
                return Handle_<MultiFactorGSRModelData_>(new MultiFactorGSRModelData_(
                    initial_.name_, initial_.curve_, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_(initial_.vol_->name_, vol))));
            }

            // Fit counts one basket per residual. Parallel bumps can each require a second basket.
            [[nodiscard]] Vector_<> Residuals(const Vector_<>& x) const {
                Vector_<> result;
                const bool useJit = CanRunJit(x);
                if (!useJit || !compiled_->TryResiduals(x, &result)) {
                    if (useJit)
                        counts_->residualReprices_.fetch_add(1, std::memory_order_relaxed);
                    const auto model = Model(x);
                    auto pricing = settings_.pricing_;
                    pricing.estimateError_ = false;
                    const auto prices = GSRInternal::PriceEuropeanOptions(*model, options_, pricing);
                    result.Resize(quotes_.size());
                    for (size_t i = 0; i < quotes_.size(); ++i)
                        result[i] = (prices[i].price_ - quotes_[i].price_) / quotes_[i].priceScale_;
                }
                AppendPenaltyResiduals(x, &result);
                return result;
            }

            [[nodiscard]] int JacobianEvaluations(size_t) const { return counts_->lastJacobian_; }

            // Fit queries the cost after each Jacobian, including any forward discarded before differencing.
            [[nodiscard]] Matrix_<> Jacobian(const Vector_<>& x, size_t rows) const {
                const bool useJit = CanRunJit(x);
                counts_->lastJacobian_ = useJit ? 1 : 0;
                if (useJit) {
                    Matrix_<> jac(rows, x.size(), 0.0);
                    if (compiled_->TryJacobian(x, &jac)) {
                        FillPenaltyJacobian(rows, &jac);
                        return jac;
                    }
                }
                counts_->lastJacobian_ += 2 * static_cast<int>(x.size());
                return ParallelDifferenceJacobian(x, rows);
            }
        };

    } // namespace

    GSRCalibrationResult_ CalibrateGSRVolatility(const MultiFactorGSRModelData_& initial,
                                                 const Vector_<CalibrationQuote_>& quotes,
                                                 const Vector_<GSRCalibrationParameter_>& parameters,
                                                 const GSRCalibrationSettings_& settings) {
        ValidateSettings(settings);
        ValidateQuotes(quotes);
        EvaluationCounts_ counts;
        const Problem_ problem(initial, quotes, parameters, settings, &counts);
        GSRCalibrationResult_ result;
        auto x = problem.Guess();
        Fit(problem, {settings.maxIterations_, settings.gradientTolerance_, settings.stepTolerance_}, &x, &result);
        result.model_ = problem.Model(x);
        result.fitWithinTolerance_ = result.numericalValidationPassed_ = true;
        for (size_t i = 0; i < x.size(); ++i) {
            result.parameters_.push_back(x[i] * settings.parameterScale_);
            result.activeBounds_.push_back(x[i] == problem.Bound(i, false) || x[i] == problem.Bound(i, true));
        }
        auto pricing = settings.pricing_;
        pricing.quadratureOrder_ *= 2;
        pricing.estimateError_ = true;
        for (const auto& quote : quotes) {
            const auto refined = PriceGSREuropeanOption(*result.model_, quote.option_, pricing);
            auto fittedSettings = settings.pricing_;
            fittedSettings.estimateError_ = false;
            const double fitted = PriceGSREuropeanOption(*result.model_, quote.option_, fittedSettings).price_;
            const double error = std::max(refined.numericalError_, std::abs(refined.price_ - fitted));
            result.modelPrices_.push_back(refined.price_);
            result.residuals_.push_back(refined.price_ - quote.price_);
            result.numericalErrors_.push_back(error);
            result.fitWithinTolerance_ = result.fitWithinTolerance_ && std::abs(result.residuals_.back()) <= quote.priceScale_;
            result.numericalValidationPassed_ = result.numericalValidationPassed_ && error <= settings.numericalErrorFraction_ * quote.priceScale_;
        }
        const auto jacobian = problem.Jacobian(x, quotes.size());
        result.evaluations_ += counts.lastJacobian_ + counts.residualReprices_.load(std::memory_order_relaxed);
        RankDiagnostics(jacobian, &result);
        result.quoteJacobian_ = jacobian;
        for (int row = 0; row < jacobian.Rows(); ++row)
            for (int col = 0; col < jacobian.Cols(); ++col)
                result.quoteJacobian_(row, col) *= quotes[row].priceScale_ / settings.parameterScale_;
        return result;
    }
} // namespace Dal
