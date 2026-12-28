#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <cmath>
#include <limits>
#include <optional>
#include <type_traits>

#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/passivediscountcurve_internal.hpp>
#include <dal/curve/xccyrfrcalibration.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/implicitroot.hpp>
#include <dal/math/rootfind.hpp>

namespace Dal {
    namespace {
        struct Inputs_ {
            XccyRfrCalibrationSpec_ spec_;
            Vector_<Date_> starts_, pillars_;
            std::optional<XccyCashSchedule_> schedule_;

            explicit Inputs_(const XccyRfrCalibrationSpec_& spec) : spec_(spec) {
                REQUIRE(!spec.instruments_.empty(), "Expected at least one RFR calibration instrument");
                REQUIRE(spec.valuation_.IsValid(), "Expected a valid RFR calibration timestamp");
                REQUIRE(std::isfinite(spec.lowerForward_) && std::isfinite(spec.upperForward_) && spec.lowerForward_ < spec.upperForward_,
                        "Expected finite increasing bounds for RFR foreign forwards");
                const auto n = spec.instruments_.size();
                REQUIRE(n <= static_cast<size_t>(std::numeric_limits<int>::max()) / n, "RFR calibration Jacobian exceeds matrix index range");
                starts_.push_back(spec.valuation_.Date());
                const auto& csa = spec.instruments_.front().collateral_;
                if (csa.IsScheduled())
                    schedule_ = XccyCashSchedule_::FromRoute(csa.Agreement());
            }
        };

        template <class T_> Handle_<Tape::DiscountCurve_<T_>> Fixed(const Handle_<DiscountCurve_>& source) {
            REQUIRE(source, "Expected a nonempty RFR market curve");
            if constexpr (std::is_same_v<T_, double>)
                return source;
            else
                return Handle_<Tape::DiscountCurve_<T_>>(new Tape::PassiveDiscountCurve_<T_>(*source));
        }

        template <class T_> struct BoundMarket_ {
            XccyCashCurveBook_<T_> book_;
            XccyRfrMarket_<T_> market_;

            BoundMarket_(const Inputs_& inputs, const Vector_<T_>& rates) {
                const auto& spec = inputs.spec_;
                const auto& swap = spec.instruments_.front();
                const auto pair = swap.Pair();
                const Vector_<Date_> starts(inputs.starts_.begin(), inputs.starts_.begin() + rates.size());
                Handle_<Tape::DiscountCurve_<T_>> foreign;
                if constexpr (std::is_same_v<T_, AAD::Jit::RecordNumber_>) {
                    foreign = Handle_<Tape::DiscountCurve_<T_>>(new MemoizedRecordDiscountCurve_(
                        std::make_unique<Tape::DiscountPWC_<T_>>("RFR", pair.foreign_.String(), starts, rates), spec.valuation_.Date()));
                } else {
                    foreign = Handle_<Tape::DiscountCurve_<T_>>(new Tape::DiscountPWC_<T_>("RFR", pair.foreign_.String(), starts, rates));
                }
                for (const auto& [agreement, curve] : spec.domesticDiscounts_) {
                    REQUIRE(curve && curve->ccy_ == pair.domestic_, "Expected an RFR discount curve in the domestic currency");
                    book_.AddDiscount(agreement, Fixed<T_>(curve));
                    book_.AddDiscount(agreement, foreign);
                }
                if (inputs.schedule_)
                    book_ = book_.Scheduled(*inputs.schedule_, pair, spec.valuation_.Date());
                market_.cash_ = book_.Bind(swap.collateral_, pair, spec.valuation_, T_(spec.fxSpot_));
                for (const auto& [key, curve] : spec.projections_)
                    market_.projections_.emplace(key, Fixed<T_>(curve));
            }
        };

        double Solve(const Inputs_& inputs, const PreparedXccyRfr_& plan, const Vector_<>& prefix, double quote) {
            auto rates = prefix;
            rates.push_back(0.);
            const auto residual = [&](double x) {
                rates.back() = x;
                const BoundMarket_<double> candidate(inputs, rates);
                return plan.Evaluate(candidate.market_, 0.).ParSpread() - quote;
            };
            const auto lo = inputs.spec_.lowerForward_, hi = inputs.spec_.upperForward_;
            const double left = residual(lo), right = residual(hi);
            REQUIRE(left != right, "RFR quote does not identify the new foreign discount segment");
            if (left == 0.)
                return lo;
            if (right == 0.)
                return hi;
            REQUIRE((left < 0.) != (right < 0.), "RFR quote outside the foreign forward bracket");
            auto solver = BracketedBrent_::WithSafeResiduals({lo, left}, {hi, right}, 1.e-14);
            for (int i = 0; i < 100; ++i) {
                const double x = solver.NextX(), y = residual(x);
                if (std::abs(y) < 1.e-14)
                    return x;
                solver.PutY(y);
            }
            THROW("RFR forward calibration failed to converge");
        }
        std::optional<CompiledResidualKernel_>
        CompileRfrKernel(const Inputs_& inputs, const Vector_<PreparedXccyRfr_>& plans, const Vector_<>& probe) {
            return CompiledResidualKernel_::TryCompile(probe, [&](const Vector_<AAD::Jit::RecordNumber_>& active) {
                const BoundMarket_<AAD::Jit::RecordNumber_> market(inputs, active);
                Vector_<AAD::Jit::RecordNumber_> spreads;
                spreads.reserve(plans.size());
                for (const auto& plan : plans)
                    spreads.push_back(plan.Evaluate(market.market_, AAD::Jit::RecordNumber_(0.)).ParSpread());
                return spreads;
            });
        }
    } // namespace

    struct PreparedXccyRfrCalibration_::Data_ {
        std::shared_ptr<const Inputs_> inputs_;
        Vector_<PreparedXccyRfr_> plans_;
        Vector_<> quotes_;
        std::optional<CompiledResidualKernel_> kernel_;

        explicit Data_(const XccyRfrCalibrationSpec_& spec) {
            const MarketFixingSnapshot_ empty;
            auto inputs = std::make_shared<Inputs_>(spec);
            // Payment lags move the final foreign discount dependency beyond maturity.
            const BoundMarket_<double> probe(*inputs, {0.});
            for (const auto& trade : spec.instruments_) {
                plans_.emplace_back(trade, spec.valuation_, spec.fixings_ ? *spec.fixings_ : empty);
                const auto result = plans_.back().Evaluate(probe.market_, 0.);
                Date_ end;
                for (const auto& payment : result.payments_)
                    if (payment.currency_ == trade.foreign_.currency_)
                        end = payment.date_;
                REQUIRE(end.IsValid() && inputs->starts_.back() < end, "Expected strictly increasing future RFR foreign payment dates");
                inputs->pillars_.push_back(end);
                if (plans_.size() < spec.instruments_.size())
                    inputs->starts_.push_back(end);
                quotes_.push_back(trade.spread_);
            }
            inputs_ = std::move(inputs);
            kernel_ = CompileRfrKernel(*inputs_, plans_, Vector_<>(plans_.size(), 0.));
        }
    };

    namespace {
        void CopyJacobian(const Matrix_<>& src, SquareMatrix_<>* dst) {
            for (int i = 0; i < dst->Rows(); ++i)
                for (int j = 0; j < dst->Cols(); ++j)
                    (*dst)(i, j) = src(i, j);
        }

        bool FillCompiledRfrJacobian(const Inputs_& inputs,
                                     const Vector_<PreparedXccyRfr_>& plans,
                                     const std::optional<CompiledResidualKernel_>& cached,
                                     const Vector_<>& rates,
                                     SquareMatrix_<>* jacobian) {
            Matrix_<> jac;
            if (cached && cached->TryEvalJacobianMatrix(rates, &jac)) {
                CopyJacobian(jac, jacobian);
                return true;
            }
            const auto compiled = CompileRfrKernel(inputs, plans, rates);
            if (!compiled || !compiled->TryEvalJacobianMatrix(rates, &jac))
                return false;
            CopyJacobian(jac, jacobian);
            return true;
        }

        Vector_<> Derivatives(const Inputs_& inputs, const Vector_<>& rates, const PreparedXccyRfr_& plan) {
            AAD::RecordingScope_ recording;
            recording.EnablePassiveConstants();
            Vector_<AAD::Number_> active(rates.size());
            for (size_t i = 0; i < rates.size(); ++i)
                recording.RegisterInput(active[i], rates[i]);
            recording.StartRecording();
            const BoundMarket_<AAD::Number_> market(inputs, active);
            auto spread = plan.Evaluate(market.market_, AAD::Number_(0.)).ParSpread();
            recording.FinishRecording();
            AAD::Adjoint(spread) = 1.;
            recording.Reverse();
            Vector_<> result;
            for (const auto& rate : active)
                result.push_back(AAD::AdjointValue(rate));
            return result;
        }
    } // namespace

    struct XccyRfrCalibrationResult_::Data_ final : ImplicitRootEquation_ {
        std::shared_ptr<const Inputs_> inputs_;
        Vector_<> forwards_, quotes_, model_;
        BoundMarket_<double> bound_;
        ImplicitRootEvaluation_ equation_;
        ImplicitRootAccuracyPolicy_ policy_;

        Data_(std::shared_ptr<const Inputs_> inputs, const Vector_<>& rates, const Vector_<>& quotes)
            : inputs_(std::move(inputs)), forwards_(rates), quotes_(quotes), bound_(*inputs_, rates),
              policy_{Vector_<>(rates.size(), 1.e-12), 1.e-12} {
            const int n = static_cast<int>(rates.size());
            equation_.parameterJacobian_.Resize(n);
            equation_.inputJacobian_ = Matrix_<>(n, n, 0.);
        }

        ImplicitRootEvaluation_ Evaluate(const Vector_<>& rates, const Vector_<>& quotes) const override {
            REQUIRE(rates == forwards_ && quotes == quotes_, "Record RFR risk at the fitted quotes or refit the curve");
            return equation_;
        }
    };

    struct XccyRfrRecordedMarket_::Data_ {
        std::shared_ptr<const Inputs_> inputs_;
        BoundMarket_<AAD::Number_> bound_;

        Data_(std::shared_ptr<const Inputs_> inputs, const Vector_<AAD::Number_>& rates) : inputs_(std::move(inputs)), bound_(*inputs_, rates) {}
    };

    XccyRfrRecordedMarket_ XccyRfrCalibrationResult_::Record(AAD::RecordingScope_* recording, const Vector_<AAD::Number_>& quotes) const {
        REQUIRE(recording && quotes.size() == data_->quotes_.size(), "Expected a recording and one input per fitted RFR quote");
        const auto root = AAD::ImplicitRootWithAccuracy(recording, *data_, data_->forwards_, quotes, data_->policy_);
        return XccyRfrRecordedMarket_(std::make_shared<XccyRfrRecordedMarket_::Data_>(data_->inputs_, root.parameters_));
    }

    const XccyRfrMarket_<AAD::Number_>& XccyRfrRecordedMarket_::Market() const& { return data_->bound_.market_; }

    PreparedXccyRfrCalibration_::PreparedXccyRfrCalibration_(const XccyRfrCalibrationSpec_& spec) : data_(std::make_shared<Data_>(spec)) {}

    XccyRfrCalibrationResult_ PreparedXccyRfrCalibration_::Fit() const { return Fit(data_->quotes_); }

    XccyRfrCalibrationResult_ PreparedXccyRfrCalibration_::Fit(const Vector_<>& quotes) const {
        const auto& plans = data_->plans_;
        REQUIRE(!AAD::HasCallerRecording(), "Fit RFR spreads before starting an AADET recording");
        REQUIRE(quotes.size() == plans.size(), "Expected one spread per RFR calibration instrument");
        for (double q : quotes)
            REQUIRE(std::isfinite(q), "Expected finite RFR calibration spreads");
        const auto mode = AAD::SetNumResultsForAAD();
        Vector_<> rates;
        for (size_t i = 0; i < plans.size(); ++i)
            rates.push_back(Solve(*data_->inputs_, plans[i], rates, quotes[i]));
        const auto& inputs = data_->inputs_;
        auto result = std::make_shared<XccyRfrCalibrationResult_::Data_>(inputs, rates, quotes);
        const bool compiledJac = FillCompiledRfrJacobian(*inputs, plans, data_->kernel_, rates, &result->equation_.parameterJacobian_);
        for (int i = 0; i < result->equation_.parameterJacobian_.Rows(); ++i) {
            const double model = plans[i].Evaluate(result->bound_.market_, 0.).ParSpread();
            result->model_.push_back(model);
            result->equation_.residuals_.push_back(model - quotes[i]);
            result->equation_.inputJacobian_(i, i) = -1.;
            if (!compiledJac) {
                const auto row = Derivatives(*inputs, rates, plans[i]);
                for (int j = 0; j < result->equation_.parameterJacobian_.Cols(); ++j)
                    result->equation_.parameterJacobian_(i, j) = row[j];
            }
        }
        const ImplicitRootLinearization_ checked(*result, rates, quotes, result->policy_);
        REQUIRE(checked.ReciprocalJacobianConditionInfinity() > 1.e-12, "Ill-conditioned RFR calibration Jacobian");
        return XccyRfrCalibrationResult_(std::move(result));
    }

    const Vector_<Date_>& XccyRfrCalibrationResult_::Pillars() const { return data_->inputs_->pillars_; }
    const Vector_<>& XccyRfrCalibrationResult_::Forwards() const { return data_->forwards_; }
    const Vector_<>& XccyRfrCalibrationResult_::Quotes() const { return data_->quotes_; }
    const Vector_<>& XccyRfrCalibrationResult_::ModelSpreads() const { return data_->model_; }
    const XccyRfrMarket_<>& XccyRfrCalibrationResult_::Market() const& { return data_->bound_.market_; }
} // namespace Dal
