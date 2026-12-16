#include <dal/platform/platform.hpp>

#include <limits>

#include <dal/curve/curveinstrumentcontext_internal.hpp>
#include <dal/curve/curveinstrumentevaluation_internal.hpp>
#include <dal/curve/termcurves_internal.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/script/preparation.hpp>

namespace Dal {
    namespace {
        struct TermOutput_ {
            String_ route_;
            Date_ start_, end_;
            DayBasis_ basis_;
        };
        struct TermSample_ {
            Date_ date_;
            bool discount_;
            Vector_<TermOutput_> outputs_;
        };

        class TermModel_ final : public AAD::Model_<double> {
            std::shared_ptr<const CandidateCurveGeometry_> geometry_;
            TermCollateral_ collateral_;
            String_ discount_;
            Date_ today_;
            Vector_<> initial_;
            Vector_<TermSample_> samples_;
            Vector_<double*> parameters_;
            Vector_<String_> labels_;

        public:
            TermModel_(const Handle_<CalibrationInstrument_>& instrument, const CurveInstrumentCalibrationSpec_& spec)
                : geometry_(CurveInstrumentInternal::PrepareCurvePrice(spec, instrument, "Price").geometry_),
                  collateral_(spec.market_.term_->collateral_), discount_(collateral_.DiscountRoute()), today_(spec.geometry_.today_),
                  initial_(ResolveCurveCalibrationInitialGuess(CurveInstrumentInternal::NativeGeometry(spec))) {}

            bool SupportsIndex(const Index_& index) const override {
                const auto* term = dynamic_cast<const Index::TermRate_*>(&index);
                return term && term->index_.currency_ == collateral_.currency_;
            }
            size_t MaxObservedIndices() const override { return std::numeric_limits<size_t>::max(); }
            size_t MaxOutputSlotsPerSample() const override { return MaxObservedIndices(); }
            size_t NumAssets() const override { return 0; }
            size_t NumFactors() const override { return 0; }
            size_t SimDim() const override { return 0; }
            bool NumeraireIsDeterministic() const override { return true; }
            std::optional<Date_> EvaluationDate() const override { return today_; }
            void Allocate(const Vector_<>& times, const Vector_<AAD::SampleDef_>& defs) override {
                ValidateTimeline(times, defs);
                samples_.clear();
                samples_.reserve(times.size());
            }
            void Init(const Vector_<>& times, const Vector_<AAD::SampleDef_>& defs) override {
                samples_.clear();
                for (size_t i = 0; i < times.size(); ++i) {
                    const auto date = today_.AddDays(static_cast<int>(std::lround(times[i] * DAYS_PER_YEAR)));
                    TermSample_ sample{date, defs[i].numeraire_, {}};
                    for (const auto& name : defs[i].indexNames_) {
                        const auto index = Index::Parse(name);
                        const auto& rate = dynamic_cast<const Index::TermRate_&>(*index);
                        sample.outputs_.push_back({collateral_.ProjectionRoute(rate.index_), rate.start_, rate.end_, rate.basis_});
                    }
                    samples_.push_back(std::move(sample));
                }
            }
            template <class T_> AAD::Scenario_<T_> Path(const Vector_<T_>& parameters) const {
                CandidateCurveProvider_<T_> provider(geometry_, parameters);
                AAD::Scenario_<T_> path(samples_.size());
                for (size_t i = 0; i < samples_.size(); ++i) {
                    const auto& sample = samples_[i];
                    path[i].Initialize();
                    if (sample.discount_)
                        path[i].numeraire_ = T_(1.) / provider.Discount(discount_, today_, sample.date_);
                    for (const auto& output : sample.outputs_)
                        path[i].observations_.push_back(provider.Forward(output.route_, output.start_, output.end_, output.basis_));
                }
                return path;
            }
            void GeneratePath(const Vector_<>&, AAD::Scenario_<>* path) const override { *path = Path(initial_); }
            std::unique_ptr<Model_<double>> Clone() const override { return std::make_unique<TermModel_>(*this); }
            const Vector_<double*>& Parameters() const override { return parameters_; }
            const Vector_<String_>& ParameterLabels() const override { return labels_; }
        };
    } // namespace

    struct PreparedTermScript_::Data_ {
        TermModel_ model_;
        Script::PreparedScript_ script_;
        Data_(const Handle_<CalibrationInstrument_>& instrument, const CurveInstrumentCalibrationSpec_& spec)
            : model_(instrument, spec), script_(Script::Detail::PrepareBoundScript(instrument->Product(), &model_, spec.valuation_, {}, {})) {}
    };

    PreparedTermScript_::PreparedTermScript_(const Handle_<CalibrationInstrument_>& instrument, const CurveInstrumentCalibrationSpec_& spec) {
        REQUIRE(spec.market_.term_, "Expected a named term market");
        data_ = std::make_shared<const Data_>(instrument, spec);
    }

    template <class T_> T_ PreparedTermScript_::Price(const Vector_<T_>& parameters, bool compiled) const {
        const auto& script = data_->script_;
        const auto path = data_->model_.Path(parameters);
        if (compiled) {
            auto state = script.BuildEvalState<T_>();
            script.CompiledProgram().Evaluate(path, state);
            return state.VarVals()[script.PayOffIdx()];
        }
        auto evaluator = script.BuildEvaluator<T_>();
        script.Evaluate(path, evaluator);
        return evaluator.VarVals()[script.PayOffIdx()];
    }

    template double PreparedTermScript_::Price(const Vector_<>&, bool) const;
    template AAD::Number_ PreparedTermScript_::Price(const Vector_<AAD::Number_>&, bool) const;
} // namespace Dal
