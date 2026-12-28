#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <dal/indice/index.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/script/settings.hpp>
#include <dal/storage/globals.hpp>

namespace Dal {
#include <dal/auto/MG_TodayFixingPolicy_enum.inc>

    namespace Script {
        namespace {
            void ValidatePassiveConstantSettings(const MonteCarloSettings_& settings) {
                if (!settings.usePassiveConstants_)
                    return;
                REQUIRE2(settings.enableAad_ && settings.compiled_.value_or(DEFAULT_COMPILED), "UnsupportedPassiveConstants: requires compiled AAD",
                         ScriptError_);
                REQUIRE2(settings.rsg_ == "sobol" && !settings.useBb_ && settings.normalPrecision_ == "Default",
                         "UnsupportedPassiveConstants: requires default Sobol without a Brownian bridge", ScriptError_);
            }
        } // namespace

        String_ DefaultAadEngine() { return AAD::CurrentEngine(); }

        void ValidateAadEngine(const String_& engine) {
            REQUIRE2(engine == "JIT" || engine == "AADET",
                     "InvalidSetting: simulation.aadEngine_=" + engine + "; expected JIT or AADET", ScriptError_);
        }

        Date_ CaptureScriptEvaluationDate() { return Global::Dates_::EvaluationDate(); }

        Handle_<Index_> ParseSettingIndex(const String_& name, const String_& field) {
            const String_ context = "; " + field + "=" + name + "; expected a non-empty, fully parsed index name";
            try {
                const Handle_<Index_> result(Index::Parse(name));
                REQUIRE2(result, "InvalidIndex: null parsed index", ScriptError_);
                return result;
            } catch (const Exception_& error) {
                THROW2("InvalidIndex: " + String_(error.what()) + context, ScriptError_);
            }
        }

        bool TryParseTodayFixingPolicy(const String_& name, TodayFixingPolicy_* policy) {
            //  String_ comparison is case-insensitive (ci_traits); compare through std::string
            const std::string exact(name.data(), name.size());
            if (exact == "Model") {
                *policy = TodayFixingPolicy_::Value_::MODEL;
                return true;
            }
            if (exact == "RequireHistorical") {
                *policy = TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
                return true;
            }
            return false;
        }

        ScriptValuationSettings_ ResolveValuationSettings(const ScriptValuationSettings_& settings, const Handle_<MarketFixingSnapshot_>& snapshot) {
            auto result = settings;
            REQUIRE2(!snapshot || !result.fixings_ || snapshot == result.fixings_,
                     "InvalidSetting: valuation.fixings_ and snapshot; expected one explicit snapshot", ScriptError_);
            if (snapshot)
                result.fixings_ = snapshot;
            if (!result.evaluationDate_)
                result.evaluationDate_ = CaptureScriptEvaluationDate();
            REQUIRE2(result.evaluationDate_->IsValid(), "InvalidSetting: valuation.evaluationDate_=invalid Date; expected a valid date",
                     ScriptError_);
            REQUIRE2(result.todayFixingPolicy_ == TodayFixingPolicy_::Value_::MODEL ||
                         result.todayFixingPolicy_ == TodayFixingPolicy_::Value_::REQUIREHISTORICAL,
                     "InvalidSetting: InvalidTodayFixingPolicy; valuation.todayFixingPolicy_=" +
                         String_(std::to_string(static_cast<int>(result.todayFixingPolicy_.val_))) + "; expected Model or RequireHistorical",
                     ScriptError_);
            return result;
        }

        void ValidateRNG(const String_& method) {
            REQUIRE2(method == "sobol" || method == "mrg32" || method == "irn",
                     "InvalidSetting: simulation.rsg_=" + method + "; expected sobol, mrg32 or irn; rng method is not known", ScriptError_);
        }

        void ValidateSmoothing(double smooth) {
            REQUIRE2(std::isfinite(smooth) && smooth > 0.0,
                     "InvalidSetting: InvalidSmoothing; simulation.smooth_=" + String_(std::to_string(smooth)) + "; expected a finite positive width",
                     ScriptError_);
        }

        void ValidateNormalPrecision(const String_& precision) {
            const std::string exact(precision.data(), precision.size());
            REQUIRE2(exact == "Default" || exact == "Fast" || exact == "Precise",
                     "InvalidSetting: simulation.normalPrecision_=" + precision + "; expected Default, Fast or Precise", ScriptError_);
        }

        void ValidateLsmcBasisDegree(int degree) {
            REQUIRE2(degree >= 1 && degree <= 8,
                     "InvalidSetting: InvalidLsmcBasisDegree; simulation.lsmcBasisDegree_=" + String_(std::to_string(degree)) +
                         "; expected an integer between 1 and 8",
                     ScriptError_);
        }

        void ValidateLsmcTrainingPaths(int count) {
            REQUIRE2(count > 0,
                     "InvalidSetting: InvalidLsmcTrainingPaths; simulation.lsmcTrainingPaths_=" + String_(std::to_string(count)) +
                         "; expected a positive integer",
                     ScriptError_);
        }

        void ValidateLsmcValidationPaths(int count) {
            REQUIRE2(count > 0,
                     "InvalidSetting: InvalidLsmcValidationPaths; simulation.lsmcValidationPaths_=" + String_(std::to_string(count)) +
                         "; expected a positive integer",
                     ScriptError_);
        }

        void ValidateLsmcRqmcReplicates(int count) {
            REQUIRE2(count >= 2,
                     "InvalidSetting: InvalidLsmcRqmcReplicates; simulation.lsmcRqmcReplicates_=" + String_(std::to_string(count)) +
                         "; expected an integer of at least 2",
                     ScriptError_);
        }

        void ValidateLsmcSeed(int seed, const String_& field) {
            REQUIRE2(seed >= 0,
                     "InvalidSetting: InvalidLsmcSeed; simulation." + field + "=" + String_(std::to_string(seed)) +
                         "; expected a nonnegative integer",
                     ScriptError_);
        }

        void ValidateLsmcPolicyRiskMode(const String_& mode) {
            const std::string exact(mode.data(), mode.size());
            REQUIRE2(exact == "Frozen" || exact == "RetrainedBump",
                     "InvalidSetting: InvalidLsmcPolicyRiskMode; simulation.lsmcPolicyRiskMode_=" + mode + "; expected Frozen or RetrainedBump",
                     ScriptError_);
        }

        void ValidateLsmcPolicyBumpRelative(double bump) {
            REQUIRE2(std::isfinite(bump) && bump > 0.0 && bump <= 0.1,
                     "InvalidSetting: InvalidLsmcPolicyBumpRelative; expected a finite number in (0, 0.1]", ScriptError_);
        }

        static void ValidateLsmcSamplingSettings(const MonteCarloSettings_& settings) {
            if (settings.lsmcTrainingPaths_)
                ValidateLsmcTrainingPaths(*settings.lsmcTrainingPaths_);
            if (settings.lsmcValidationPaths_)
                ValidateLsmcValidationPaths(*settings.lsmcValidationPaths_);
            if (settings.lsmcRqmcReplicates_) {
                ValidateLsmcRqmcReplicates(*settings.lsmcRqmcReplicates_);
                REQUIRE2(settings.rsg_ == "sobol", "InvalidSetting: lsmcRqmcReplicates_ requires simulation.rsg_=sobol", ScriptError_);
            } else {
                REQUIRE2(!settings.lsmcTrainingSeed_ && !settings.lsmcPricingSeed_,
                         "InvalidSetting: lsmcTrainingSeed_ and lsmcPricingSeed_ require lsmcRqmcReplicates_", ScriptError_);
            }
            if (settings.lsmcTrainingSeed_)
                ValidateLsmcSeed(*settings.lsmcTrainingSeed_, "lsmcTrainingSeed_");
            if (settings.lsmcPricingSeed_)
                ValidateLsmcSeed(*settings.lsmcPricingSeed_, "lsmcPricingSeed_");
        }

        void ValidateSimulationSettings(const MonteCarloSettings_& settings) {
            ValidateAadEngine(settings.aadEngine_);
            REQUIRE2(!settings.fullHessian_ || !settings.secondOrderInputs_.empty(), "InvalidSecondOrderInput: full Hessian requires selected inputs",
                     ScriptError_);
            REQUIRE2(settings.secondOrderInputs_.empty() || (settings.compiled_.value_or(DEFAULT_COMPILED) && !settings.usePassiveConstants_),
                     "UnsupportedSecondOrder: requires compiled AAD without passive constants", ScriptError_);
            ValidatePassiveConstantSettings(settings);
            REQUIRE2(!settings.lsmcCheckpointBlockEvents_ || *settings.lsmcCheckpointBlockEvents_ > 0,
                     "InvalidSetting: lsmcCheckpointBlockEvents must be positive", ScriptError_);
            REQUIRE2(!settings.lsmcTrainingMemoryMb_ || *settings.lsmcTrainingMemoryMb_ > 0, "InvalidSetting: lsmcTrainingMemoryMb must be positive",
                     ScriptError_);
            REQUIRE2(!settings.lsmcCheckpointBlockEvents_ || settings.lsmcTrainingMemoryMb_,
                     "InvalidSetting: lsmcCheckpointBlockEvents requires lsmcTrainingMemoryMb", ScriptError_);
            ValidateRNG(settings.rsg_);
            ValidateNormalPrecision(settings.normalPrecision_);
            ValidateSmoothing(settings.smooth_);
            ValidateLsmcBasisDegree(settings.lsmcBasisDegree_);
            ValidateLsmcPolicyRiskMode(settings.lsmcPolicyRiskMode_);
            ValidateLsmcPolicyBumpRelative(settings.lsmcPolicyBumpRelative_);
            REQUIRE2(settings.lsmcPolicyRiskMode_ == "Frozen" || settings.enableAad_,
                     "InvalidSetting: lsmcPolicyRiskMode_=RetrainedBump requires enableAad_=true", ScriptError_);
            ValidateLsmcSamplingSettings(settings);
        }
    } // namespace Script
} // namespace Dal
