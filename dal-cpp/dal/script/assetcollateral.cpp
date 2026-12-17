#include <dal/platform/platform.hpp>

#include <cmath>

#include <dal/script/assetcollateral.hpp>
#include <dal/script/preparation.hpp>
#include <dal/storage/archive.hpp>

namespace Dal::Script {
#include <dal/auto/MG_AssetCollateralScript_v1_Read.inc>
#include <dal/auto/MG_AssetCollateralScript_v1_Write.inc>

    Storable_* AssetCollateralScript_v1::Reader_::Build() const {
        return new AssetCollateralScript_(name_, {Ccy_(currency_), agreement_, asset_, gearing_}, source_);
    }

    AssetCollateralScript_::AssetCollateralScript_(const String_& name, const AssetCollateral_& terms, const Handle_<ScriptProductData_>& source)
        : Storable_("AssetCollateralScript", name), terms_(terms), source_(source) {
        REQUIRE(source_, "Asset collateral requires a script");
    }

    void AssetCollateralScript_::Write(Archive::Store_& dst) const {
        AssetCollateralScript_v1::XWrite(dst, name_, terms_.currency_.String(), terms_.agreement_, terms_.asset_, terms_.gearing_, source_);
    }

    namespace {
        struct SampleDates_ {
            Date_ event_;
            Vector_<Date_> payments_;
        };

        template <class T_>
        AAD::Scenario_<T_> Path(const Vector_<SampleDates_>& grid, const Date_& today, const Tape::AssetCollateralCurve_<T_>& curve) {
            AAD::Scenario_<T_> path(grid.size());
            for (size_t i = 0; i < grid.size(); ++i) {
                auto& sample = path[i];
                sample.Initialize();
                sample.numeraire_ = T_(1.) / curve(today, grid[i].event_);
                REQUIRE(std::isfinite(AAD::Value(sample.numeraire_)), "Invalid asset collateral numeraire");
                for (const auto& date : grid[i].payments_)
                    sample.discounts_.push_back(curve(grid[i].event_, date));
            }
            return path;
        }

        class DiscountModel_ final : public AAD::Model_<double> {
            const Tape::AssetCollateralCurve_<>& curve_;
            Date_ today_;
            Vector_<double*> parameters_;
            Vector_<String_> labels_;

        public:
            Vector_<SampleDates_> grid_;

            DiscountModel_(const Tape::AssetCollateralCurve_<>& curve, const Date_& today) : curve_(curve), today_(today) {}
            bool SupportsDiscountFactors() const override { return true; }
            bool NumeraireIsDeterministic() const override { return true; }
            size_t NumAssets() const override { return 0; }
            size_t NumFactors() const override { return 0; }
            size_t SimDim() const override { return 0; }
            std::optional<Date_> EvaluationDate() const override { return today_; }
            void Allocate(const Vector_<>& times, const Vector_<AAD::SampleDef_>& defs) override {
                ValidateTimeline(times, defs);
                grid_.reserve(times.size());
            }
            void Init(const Vector_<>& times, const Vector_<AAD::SampleDef_>& defs) override {
                const auto date = [&](double t) { return today_.AddDays(static_cast<int>(std::lround(t * DAYS_PER_YEAR))); };
                grid_.clear();
                for (size_t i = 0; i < times.size(); ++i) {
                    SampleDates_ sample{date(times[i]), {}};
                    for (double maturity : defs[i].discountMats_)
                        sample.payments_.push_back(date(maturity));
                    grid_.push_back(std::move(sample));
                }
            }
            void GeneratePath(const Vector_<>&, AAD::Scenario_<>* path) const override { *path = Path(grid_, today_, curve_); }
            std::unique_ptr<Model_<double>> Clone() const override { return std::make_unique<DiscountModel_>(*this); }
            const Vector_<double*>& Parameters() const override { return parameters_; }
            const Vector_<String_>& ParameterLabels() const override { return labels_; }
        };

        template <class T_> T_ Evaluate(const PreparedScript_& script, const AAD::Scenario_<T_>& path, bool compiled) {
            if (script.AllExpired())
                return T_(0.);
            T_ pv;
            if (compiled) {
                auto state = script.BuildEvalState<T_>();
                script.CompiledProgram().Evaluate(path, state);
                pv = state.VarVals()[script.PayOffIdx()];
            } else {
                auto evaluator = script.BuildEvaluator<T_>();
                script.Evaluate(path, evaluator);
                pv = evaluator.VarVals()[script.PayOffIdx()];
            }
            REQUIRE(std::isfinite(AAD::Value(pv)), "Invalid asset collateral payoff");
            return pv;
        }
    } // namespace

    struct PreparedAssetCollateralScript_::Data_ {
        AssetCollateral_ terms_;
        PreparedScript_ script_;
        Vector_<SampleDates_> grid_;
        AAD::Scenario_<> path_;

        Data_(const AssetCollateralScript_& contract, DiscountModel_* model, const ScriptValuationSettings_& valuation)
            : terms_(contract.terms_), script_(PrepareScript(*contract.source_, model, valuation, {})) {
            REQUIRE(!script_.Product().ContainsExercise(), "Asset collateral requires a script without exercise");
            model->GeneratePath({}, &path_);
            grid_ = std::move(model->grid_);
        }
    };

    PreparedAssetCollateralScript_::PreparedAssetCollateralScript_(const AssetCollateralScript_& contract,
                                                                   const Tape::AssetCollateralCurve_<>& discount,
                                                                   const ScriptValuationSettings_& valuation) {
        REQUIRE(contract.terms_ == discount.Terms(), "Asset collateral terms do not match the script");
        REQUIRE(valuation.evaluationDate_ && valuation.evaluationDate_->IsValid(), "Asset collateral requires an explicit valuation date");
        DiscountModel_ model(discount, *valuation.evaluationDate_);
        data_ = std::make_shared<const Data_>(contract, &model, valuation);
    }

    double PreparedAssetCollateralScript_::Price(bool compiled) const { return Evaluate(data_->script_, data_->path_, compiled); }

    template <class T_> T_ PreparedAssetCollateralScript_::Price(const Tape::AssetCollateralCurve_<T_>& discount, bool compiled) const {
        REQUIRE(data_->terms_ == discount.Terms(), "Asset collateral terms do not match the script");
        return Evaluate(data_->script_, Path(data_->grid_, data_->script_.EvaluationDate(), discount), compiled);
    }

    template double PreparedAssetCollateralScript_::Price(const Tape::AssetCollateralCurve_<>&, bool) const;
    template AAD::Number_ PreparedAssetCollateralScript_::Price(const Tape::AssetCollateralCurve_<AAD::Number_>&, bool) const;
} // namespace Dal::Script
