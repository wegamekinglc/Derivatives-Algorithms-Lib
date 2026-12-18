#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

#include <dal-public/src/exercisepolicyrisk.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/script/amcsource.hpp>

namespace Dal {
    namespace {
        using Axis_ = Vector_<Script::RiskCoordinate_>;
        using Levels_ = std::map<String_, double>;

        void CheckExercise(const ExerciseInputs_& inputs, const ScriptValuationSettings_& valuation) {
            REQUIRE(inputs.product_ && inputs.model_, "Exercise analysis requires a product and model");
            const auto& product = *inputs.product_;
            if (product.HasAmcSource()) {
                const auto source = Script::ParseAmcSource(product);
                REQUIRE(source && !source->exercises_.empty() && valuation.amcExercisedStream_.empty() &&
                            source->exercises_.back().date_ > *valuation.evaluationDate_,
                        "Expected pending physical exercise");
            } else
                REQUIRE(product.Product().ContainsExercise(), "Expected a script with EXERCISE");
        }

        Script::RiskResult_ Smooth(const ExercisePolicyRequest_& request, const ExerciseInputs_& inputs, const String_& mode) {
            auto simulation = request.simulation_;
            simulation.enableAad_ = true;
            simulation.lsmcPolicyRiskMode_ = mode;
            return ValueByMonteCarloWithRisk(inputs.product_, inputs.model_, request.paths_, {}, request.valuation_, simulation);
        }

        void CheckAxis(const Axis_& base, const Axis_& observed, const Levels_& levels) {
            REQUIRE(base.size() == observed.size(), "Exercise risk dimension changed");
            for (size_t i = 0; i < base.size(); ++i) {
                const auto& axis = base[i];
                const auto shifted = levels.find(axis.id_);
                const auto expected = shifted == levels.end() ? axis.value_ : shifted->second;
                REQUIRE(observed[i].id_ == axis.id_ && observed[i].label_ == axis.label_ && observed[i].value_ == expected,
                        "Unexpected exercise input after rebuild " + axis.id_);
            }
        }

        ExerciseInputs_ Shifted(const ExercisePolicyRequest_& request, const Levels_& levels) {
            if (request.rebuild_)
                return request.rebuild_(levels);
            const auto* model = dynamic_cast<const BSModelData_*>(request.inputs_.model_.get());
            REQUIRE(model, "Supply a rebuild function for non-Black-Scholes bumps");
            auto value = [&](const String_& key, double initial) {
                const auto found = levels.find(key);
                return found == levels.end() ? initial : found->second;
            };
            Handle_<ModelData_> shifted(new BSModelData_(model->Name(), value("model:0", model->spot_), value("model:1", model->vol_),
                                                       value("model:2", model->rate_), value("model:3", model->div_)));
            return {request.inputs_.product_, shifted};
        }

        struct Bounds_ {
            String_ id_;
            double lower_, upper_;
        };

        Vector_<Bounds_> Bounds(const ExercisePolicyRequest_& request, const Axis_& axis) {
            Vector_<Bounds_> result;
            std::set<String_> seen;
            for (const auto& bump : request.bumps_) {
                REQUIRE(seen.insert(bump.input_).second, "Duplicate exercise risk bump " + bump.input_);
                const auto pos = std::find_if(axis.begin(), axis.end(), [&](const auto& entry) { return entry.id_ == bump.input_; });
                REQUIRE(pos != axis.end(), "Unknown exercise risk input " + bump.input_);
                REQUIRE(request.rebuild_ || pos->family_ == "model", "Supply a rebuild function for script constants");
                const double lo = pos->value_ - bump.step_, hi = pos->value_ + bump.step_;
                REQUIRE(std::isfinite(lo) && std::isfinite(hi) && lo < pos->value_ && hi > pos->value_, "Invalid central step for " + bump.input_);
                result.push_back({bump.input_, lo, hi});
            }
            return result;
        }

        double Checked(double value) {
            REQUIRE(std::isfinite(value), "Nonfinite exercise risk difference");
            return value;
        }

        void Reprice(const ExercisePolicyRequest_& request, const Axis_& axis, ExercisePolicyReport_* report) {
            const auto bounds = Bounds(request, axis);
            REQUIRE(bounds.size() <= static_cast<size_t>(std::numeric_limits<int>::max()), "Too many exercise risk inputs");
            const int n = static_cast<int>(bounds.size());
            report->hessian_ = Matrix_<>(n, n);
            const auto price = [&](const Levels_& levels) {
                const auto inputs = Shifted(request, levels);
                CheckExercise(inputs, request.valuation_);
                REQUIRE(inputs.model_->Type() == request.inputs_.model_->Type(), "Model type changed on exercise risk rebuild");
                const auto value = Smooth(request, inputs, "Frozen");
                CheckAxis(axis, value.InputAxis(), levels);
                return value.Values().front();
            };
            for (int i = 0; i < n; ++i) {
                const auto& x = bounds[i];
                const double lo = price({{x.id_, x.lower_}}), hi = price({{x.id_, x.upper_}});
                const double h = request.bumps_[i].step_;
                const double right = (hi - report->smoothPrice_) / h, left = (report->smoothPrice_ - lo) / h;
                report->differences_.push_back({request.bumps_[i], lo, hi, Checked((hi - lo) / h / 2.0)});
                report->hessian_(i, i) = Checked((right - left) / h);
                for (int j = 0; j < i; ++j) {
                    const auto& y = bounds[j];
                    const auto delta = [&](double level) {
                        return (price({{x.id_, level}, {y.id_, y.upper_}}) - price({{x.id_, level}, {y.id_, y.lower_}})) /
                               request.bumps_[j].step_ / 2.0;
                    };
                    report->hessian_(j, i) = report->hessian_(i, j) = Checked((delta(x.upper_) - delta(x.lower_)) / h / 2.0);
                }
            }
        }
    } // namespace

    ExercisePolicyReport_ AnalyzeExercisePolicy(const ExercisePolicyRequest_& input) {
        auto request = input;
        auto& valuation = request.valuation_;
        REQUIRE(valuation.evaluationDate_ && valuation.evaluationDate_->IsValid(), "Exercise analysis requires an explicit valuation date");
        if (!valuation.fixings_)
            valuation.fixings_.reset(new MarketFixingSnapshot_());
        CheckExercise(request.inputs_, valuation);
        auto simulation = request.simulation_;
        REQUIRE(simulation.lsmcPolicyRiskMode_ == "Frozen" || simulation.lsmcPolicyRiskMode_ == "RetrainedBump",
                "Expected Frozen or RetrainedBump for exercise analysis");
        REQUIRE(simulation.secondOrderInputs_.empty() && !simulation.lsmcSecondOrderRecordingCapacityBudgetBytes_,
                "Use exercise bump inputs for fully retrained curvature");
        simulation.enableAad_ = false;
        simulation.lsmcPolicyRiskMode_ = "Frozen";
        const auto& inputs = request.inputs_;
        ExercisePolicyReport_ report;
        report.hardPrice_ = ValueByMonteCarlo(inputs.product_, inputs.model_, request.paths_, valuation, simulation).at("PV");
        const auto frozen = Smooth(request, inputs, "Frozen");
        const auto retrained = Smooth(request, inputs, "RetrainedBump");
        REQUIRE(retrained.Provenance().method_ == "NativeAADWithRetrainedPolicySecant", "Expected active exercise policy risk");
        REQUIRE(frozen.Values() == retrained.Values(), "Exercise policy mode changed the base price");
        CheckAxis(frozen.InputAxis(), retrained.InputAxis(), {});
        report.smoothPrice_ = frozen.Values().front();
        report.provenance_ = retrained.Provenance();
        for (int i = 0; i < frozen.Jacobian().Cols(); ++i) {
            const double direct = frozen.Jacobian()(0, i), total = retrained.Jacobian()(0, i);
            report.risks_.push_back({frozen.InputAxis()[i], direct, Checked(total - direct), total});
        }
        Reprice(request, frozen.InputAxis(), &report);
        return report;
    }
} // namespace Dal
