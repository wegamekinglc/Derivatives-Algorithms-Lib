#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <rapidjson/document.h>

#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/jointcalibration_internal.hpp>
#include <dal/curve/quoteriskmapping.hpp>
#include <dal/curve/quoteriskprovenance.hpp>
#include <dal/curve/quoteriskprovenance_internal.hpp>
#include <dal/curve/ratecashflowpricing.hpp>
#include <dal/curve/ratecashflowpricing_internal.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/curve/ycpwlf.hpp>
#include <dal/curve/yczerorate.hpp>
#include <dal/storage/canonicaljson_internal.hpp>
#include <dal/storage/json.hpp>
#include <dal/time/datetime.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        std::atomic<size_t> stagedFactorizationCount{0};

        CheckedLinearSolve_ FactorStageJacobian(const SquareMatrix_<>& jacobian) {
            stagedFactorizationCount.fetch_add(1, std::memory_order_relaxed);
            try {
                return CheckedLinearSolve_(jacobian, Matrix_<>(jacobian.Rows(), 1, 0.), {0., 1.e-12});
            } catch (const Exception_& e) {
                THROW(String_("Cannot certify a full-rank staged residual Jacobian: ") + e.what());
            }
        }

        bool AdmitsStagedCount(const StagedMultiCurveCalibrationRecord_& record) {
            return record.stages_.size() == 2 || (record.mode_ == StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT && record.stages_.size() > 2);
        }

        CheckedLinearSolveAdjoints_ SolveStagedBlock(
            const StagedQuoteRiskBlock_& block, const Matrix_<>& gradient, size_t stage, size_t offset, StagedQuoteRiskResponse_* result) {
            auto solution = block.factor_.ReverseRhs(gradient);
            for (const int row : block.residualRowByInput_)
                result->sensitivities_[offset++] = solution.adjoints_.rhs_(row, 0);
            result->transposeBackwardErrors_[stage] = solution.transposeBackwardErrors_[0];
            return solution;
        }
    } // namespace

    size_t StagedQuoteRiskFactorizationCount() { return stagedFactorizationCount.load(std::memory_order_relaxed); }

    StagedQuoteRiskBlock_::StagedQuoteRiskBlock_(const SquareMatrix_<>& jacobian, Matrix_<> baseJacobian, const Vector_<int>& residualRowByInput)
        : factor_(FactorStageJacobian(jacobian)), baseJacobian_(std::move(baseJacobian)), residualRowByInput_(residualRowByInput) {
        REQUIRE(baseJacobian_.Rows() == jacobian.Rows() && residualRowByInput_.size() == static_cast<size_t>(jacobian.Rows()),
                "Staged quote risk requires one residual row per quote");
        Vector_<int> seen(jacobian.Rows(), 0);
        for (int row : residualRowByInput_) {
            REQUIRE(row >= 0 && row < jacobian.Rows() && !seen[row], "Staged quote risk requires a permutation of residual rows");
            seen[row] = 1;
        }
        for (double entry : baseJacobian_)
            REQUIRE(std::isfinite(entry), "Staged quote risk base Jacobian must be finite");
    }

    StagedQuoteRiskResponse_ MapStagedQuoteRisk(const StagedMultiCurveCalibrationRecord_& record, const Vector_<>& gradient) {
        if (!record.unavailableReason_.empty())
            return {{}, {}, record.unavailableStage_ + " " + record.unavailableReason_};
        String_ stageName;
        try {
            REQUIRE(AdmitsStagedCount(record), "Staged quote risk record has an invalid stage count");
            if (record.capture_ || std::any_of(record.stages_.begin(), record.stages_.end(), [](const auto& stage) { return bool(stage.curve_); }))
                record.RequireMatchingCapture();
            stageName = record.stages_.front().spec_.curveName_;
            REQUIRE(record.stages_.front().quoteRiskBlock_, "Staged quote risk requires a factor for each stage");
            const auto& discount = *record.stages_[0].quoteRiskBlock_;
            const int nx = discount.factor_.Solution().Rows();
            REQUIRE(discount.baseJacobian_.Cols() == 0, "Staged quote risk base Jacobian width mismatch");
            REQUIRE(static_cast<size_t>(nx) <= gradient.size(), "Staged quote risk gradient width mismatch");
            StagedQuoteRiskResponse_ result{Vector_<>(gradient.size()), Vector_<>(record.stages_.size()), {}};
            Matrix_<> gx(nx, 1);
            std::copy_n(gradient.begin(), nx, gx.Data());
            size_t offset = nx;
            for (size_t s = 1; s < record.stages_.size(); ++s) {
                const auto& stage = record.stages_[s];
                stageName = stage.spec_.curveName_;
                REQUIRE(stage.quoteRiskBlock_, "Staged quote risk requires a factor for each stage");
                const auto& forward = *stage.quoteRiskBlock_;
                const int ny = forward.factor_.Solution().Rows();
                REQUIRE(forward.baseJacobian_.Cols() == nx, "Staged quote risk base Jacobian width mismatch");
                REQUIRE(static_cast<size_t>(ny) <= gradient.size() - offset, "Staged quote risk gradient width mismatch");
                Matrix_<> gy(ny, 1);
                std::copy_n(gradient.begin() + offset, ny, gy.Data());
                const auto v = SolveStagedBlock(forward, gy, s, offset, &result);
                for (int row = 0; row < ny; ++row)
                    for (int col = 0; col < nx; ++col)
                        gx(col, 0) = std::fma(-forward.baseJacobian_(row, col), v.adjoints_.rhs_(row, 0), gx(col, 0));
                offset += ny;
            }
            REQUIRE(offset == gradient.size(), "Staged quote risk gradient width mismatch");
            stageName = record.stages_.front().spec_.curveName_;
            SolveStagedBlock(discount, gx, 0, 0, &result);
            return result;
        } catch (const Exception_& error) {
            return {{}, {}, stageName + " " + error.what()};
        }
    }

    namespace {
        const String_ JOINT_AXIS_SCHEME("dal.quote-risk-axis/2+jcs+sha256");
        const String_ BASE_STATE_SCHEME("dal.quote-risk-state/3+jcs+sha256");
        const String_ JOINT_STATE_SCHEME("dal.quote-risk-state/4+jcs+sha256");
        using CanonicalJson::Fingerprint;
        using CanonicalJson::FingerprintCanonical;
        using CanonicalJson::FromRapidJson;
        using CanonicalJson::Jcs;
        using CanonicalJson::Json_;

        bool ExactText(const String_& lhs, const String_& rhs) { return lhs.size() == rhs.size() && std::equal(lhs.begin(), lhs.end(), rhs.begin()); }

        const String_& LiveStateScheme(const String_& kind) {
            if (ExactText(kind, "JOINT_MULTI_CURVE") || ExactText(kind, "STAGED_MULTI_CURVE"))
                return JOINT_STATE_SCHEME;
            for (const char* supported : {"SINGLE_CURVE", "JOINT_XCCY", "STAGED_XCCY_BASIS"})
                if (ExactText(kind, supported))
                    return BASE_STATE_SCHEME;
            static const String_ unsupported("UNSUPPORTED_KIND");
            return unsupported;
        }

        std::string ArchiveTag(const rapidjson::Value& value) {
            const auto tag = value.FindMember("$tag");
            if (tag == value.MemberEnd())
                return std::string();
            if (!tag->value.IsString())
                return std::string();
            return std::string(tag->value.GetString(), tag->value.GetString() + tag->value.GetStringLength());
        }

        bool RecordArchiveTag(const std::string& ownTag,
                              const std::string& parentTag,
                              bool definition,
                              std::map<std::string, std::set<std::string>>* edges,
                              std::set<std::string>* definitions) {
            if (ownTag.empty())
                return false;
            if (!parentTag.empty())
                (*edges)[parentTag].insert(ownTag);
            if (!definition)
                return true;
            definitions->insert(ownTag);
            return false;
        }

        void CollectArchiveGraph(const rapidjson::Value& value,
                                 const std::string& parentTag,
                                 std::map<std::string, std::set<std::string>>* edges,
                                 std::set<std::string>* definitions);

        void CollectArchiveArray(const rapidjson::Value& value,
                                 const std::string& parentTag,
                                 std::map<std::string, std::set<std::string>>* edges,
                                 std::set<std::string>* definitions) {
            for (const auto& child : value.GetArray())
                CollectArchiveGraph(child, parentTag, edges, definitions);
        }

        void CollectArchiveObject(const rapidjson::Value& value,
                                  const std::string& parentTag,
                                  std::map<std::string, std::set<std::string>>* edges,
                                  std::set<std::string>* definitions) {
            const std::string ownTag = ArchiveTag(value);
            const bool definition = !ownTag.empty() && value.MemberCount() > 1;
            if (RecordArchiveTag(ownTag, parentTag, definition, edges, definitions))
                return;

            const std::string current = definition ? ownTag : parentTag;
            for (auto member = value.MemberBegin(); member != value.MemberEnd(); ++member) {
                if (std::strcmp(member->name.GetString(), "$tag") != 0)
                    CollectArchiveGraph(member->value, current, edges, definitions);
            }
        }

        void CollectArchiveGraph(const rapidjson::Value& value,
                                 const std::string& parentTag,
                                 std::map<std::string, std::set<std::string>>* edges,
                                 std::set<std::string>* definitions) {
            if (value.IsArray()) {
                CollectArchiveArray(value, parentTag, edges, definitions);
                return;
            }
            if (value.IsObject())
                CollectArchiveObject(value, parentTag, edges, definitions);
        }

        bool HasArchiveCycle(const std::string& tag,
                             const std::map<std::string, std::set<std::string>>& edges,
                             std::set<std::string>* active,
                             std::set<std::string>* complete) {
            if (active->find(tag) != active->end())
                return true;
            if (complete->find(tag) != complete->end())
                return false;
            active->insert(tag);
            const auto children = edges.find(tag);
            if (children != edges.end()) {
                for (const auto& child : children->second)
                    if (HasArchiveCycle(child, edges, active, complete))
                        return true;
            }
            active->erase(tag);
            complete->insert(tag);
            return false;
        }

        Json_ StorableJson(const Storable_& value) {
            const String_ archive = JSON::WriteString(value);
            rapidjson::Document document;
            document.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseFullPrecisionFlag>(archive.data(), archive.size());
            REQUIRE(!document.HasParseError(), "QUOTE_RISK_ARCHIVE_CANONICALIZATION_FAILED");
            std::map<std::string, std::set<std::string>> edges;
            std::set<std::string> definitions;
            CollectArchiveGraph(document, std::string(), &edges, &definitions);
            std::set<std::string> active;
            std::set<std::string> complete;
            for (const auto& tag : definitions)
                REQUIRE(!HasArchiveCycle(tag, edges, &active, &complete), "QUOTE_RISK_CYCLIC_BASE_GRAPH");
            return FromRapidJson(document);
        }

        Json_ DateJson(const Date_& value) { return Json_::String(Date::ToString(value)); }
        Json_ DateTimeJson(const DateTime_& value) {
            REQUIRE(value.IsValid(), "QUOTE_RISK_DATETIME_INVALID");
            Json_ result = Json_::Object();
            result.object_["date"] = DateJson(value.Date());
            result.object_["fraction"] = Json_::Number(value.Frac());
            return result;
        }

        Json_ DoubleVectorJson(const Vector_<>& values) {
            Json_ result = Json_::Array();
            for (const double value : values)
                result.array_.push_back(Json_::Number(value));
            return result;
        }

        Json_ DateVectorJson(const Vector_<Date_>& values) {
            Json_ result = Json_::Array();
            for (const auto& value : values)
                result.array_.push_back(DateJson(value));
            return result;
        }

        Json_ StringVectorJson(const Vector_<String_>& values) {
            Json_ result = Json_::Array();
            for (const auto& value : values)
                result.array_.push_back(Json_::String(value));
            return result;
        }

        Json_ MatrixJson(const Matrix_<>& values) {
            Json_ result = Json_::Array();
            for (int row = 0; row < values.Rows(); ++row) {
                Json_ rowValue = Json_::Array();
                for (int column = 0; column < values.Cols(); ++column)
                    rowValue.array_.push_back(Json_::Number(values(row, column)));
                result.array_.push_back(std::move(rowValue));
            }
            return result;
        }

        Json_ RateIndexJson(const RateIndexConvention_& value) {
            Json_ result = Json_::Object();
            result.object_["accrualHolidays"] = Json_::String(value.accrualHolidays_.String());
            result.object_["businessDayConvention"] = Json_::String(value.businessDayConvention_.String());
            result.object_["collateral"] = Json_::String(value.collateral_.String());
            result.object_["dayBasis"] = Json_::String(value.dayBasis_.String());
            result.object_["endOfMonth"] = Json_::Boolean(value.endOfMonth_);
            result.object_["fixingHolidays"] = Json_::String(value.fixingHolidays_.String());
            result.object_["fixingLag"] = Json_::Number(value.fixingLag_);
            result.object_["forecastTenor"] = Json_::String(value.forecastTenor_.String());
            result.object_["spotLag"] = Json_::Number(value.spotLag_);
            result.object_["useProjectionCurve"] = Json_::Boolean(value.useProjectionCurve_);
            return result;
        }

        Json_ RateLegJson(const RateLegConvention_& value) {
            Json_ result = Json_::Object();
            result.object_["accrualHolidays"] = Json_::String(value.accrualHolidays_.String());
            result.object_["businessDayConvention"] = Json_::String(value.businessDayConvention_.String());
            result.object_["dayBasis"] = Json_::String(value.dayBasis_.String());
            result.object_["endOfMonth"] = Json_::Boolean(value.endOfMonth_);
            result.object_["paymentConvention"] = Json_::String(value.paymentConvention_.String());
            result.object_["paymentFrequency"] = Json_::String(value.paymentFrequency_.String());
            result.object_["paymentHolidays"] = Json_::String(value.paymentHolidays_.String());
            result.object_["paymentLag"] = Json_::Number(value.paymentLag_);
            return result;
        }

        Json_ CalibrationInstrumentJson(const YCInstrument_& value) {
            Json_ result = Json_::Object();
            result.object_["displayName"] = Json_::String(value.Name());
            result.object_["marketRate"] = Json_::Number(value.MarketRate());
            result.object_["tradeDate"] = DateJson(value.TradeDate());
            const auto span = value.TimeSpan();
            result.object_["startDate"] = DateJson(span.first);
            result.object_["maturityDate"] = DateJson(span.second);

            if (const auto* future = dynamic_cast<const Future_*>(&value)) {
                result.object_["convexityAdjustment"] = Json_::Number(future->ConvexityAdjustment());
                result.object_["index"] = RateIndexJson(future->FloatConvention());
            } else if (const auto* deposit = dynamic_cast<const Deposit_*>(&value)) {
                result.object_["index"] = RateIndexJson(deposit->FloatConvention());
            } else if (const auto* fra = dynamic_cast<const FRA_*>(&value)) {
                result.object_["index"] = RateIndexJson(fra->FloatConvention());
            } else if (const auto* swap = dynamic_cast<const Swap_*>(&value)) {
                result.object_["fixedLeg"] = RateLegJson(swap->FixedLegConvention());
                result.object_["floatIndex"] = RateIndexJson(swap->FloatConvention());
                result.object_["floatLeg"] = RateLegJson(swap->FloatLegConvention());
            } else if (const auto* basis = dynamic_cast<const BasisSwap_*>(&value)) {
                result.object_["referenceIndex"] = RateIndexJson(basis->ReferenceIndexConvention());
                result.object_["referenceLeg"] = RateLegJson(basis->ReferenceLegConvention());
                result.object_["spreadIndex"] = RateIndexJson(basis->SpreadIndexConvention());
                result.object_["spreadLeg"] = RateLegJson(basis->SpreadLegConvention());
            } else {
                REQUIRE(false, "QUOTE_RISK_UNSUPPORTED_CALIBRATION_INSTRUMENT");
            }
            return result;
        }

        Json_ CalibrationInstrumentsJson(const Vector_<Handle_<YCInstrument_>>& values) {
            Json_ result = Json_::Array();
            for (int i = 0; i < static_cast<int>(values.size()); ++i) {
                REQUIRE(values[i], "QUOTE_RISK_EMPTY_CALIBRATION_INSTRUMENT");
                Json_ instrument = CalibrationInstrumentJson(*values[i]);
                instrument.object_["ordinal"] = Json_::Number(i);
                result.array_.push_back(std::move(instrument));
            }
            return result;
        }

        Json_ FixingsJson(const Handle_<MarketFixingSnapshot_>& fixings) {
            Json_ result = Json_::Array();
            if (!fixings)
                return result;
            for (const auto& history : fixings->Values()) {
                for (const auto& fixing : history.second) {
                    Json_ entry = Json_::Object();
                    entry.object_["fixingTime"] = DateTimeJson(fixing.first);
                    entry.object_["indexName"] = Json_::String(history.first);
                    entry.object_["value"] = Json_::Number(fixing.second);
                    result.array_.push_back(std::move(entry));
                }
            }
            return result;
        }

        Json_ CurveBlockJson(const CurveBlock_& block) {
            Json_ result = Json_::Object();
            if (block.StrictRouting())
                result.object_["strictRouting"] = Json_::Boolean(true);
            Json_ discounts = Json_::Object();
            for (const auto& curve : block.DiscountCurves()) {
                REQUIRE(curve.second, "QUOTE_RISK_CURVE_BLOCK_CURVE_EMPTY");
                discounts.object_[std::string(curve.first.String())] = StorableJson(*curve.second);
            }
            if (discounts.object_.empty())
                discounts.object_["ROUTED_DEFAULT"] = StorableJson(block.Discount(CollateralType_(CollateralType_::Value_::OIS)));
            result.object_["discountCurves"] = std::move(discounts);
            Json_ forwards = Json_::Object();
            for (const auto& curve : block.ForwardCurves()) {
                REQUIRE(curve.second, "QUOTE_RISK_CURVE_BLOCK_CURVE_EMPTY");
                forwards.object_[std::string(curve.first.String())] = StorableJson(*curve.second);
            }
            result.object_["forwardCurves"] = std::move(forwards);
            result.object_["liborBasis"] = Json_::String(block.LiborBasis().String());
            return result;
        }

        Json_ XccyMarketJson(const RatePricingMarket_& market) {
            if (market.xccyMarket_) {
                Json_ xccy = Json_::Object();
                xccy.object_["basisCurve"] = market.xccyMarket_->BasisCurve() ? StorableJson(*market.xccyMarket_->BasisCurve()) : Json_();
                xccy.object_["collateralCurrency"] = Json_::String(market.xccyMarket_->CollateralCurrency().String());
                xccy.object_["domesticBlock"] = CurveBlockJson(market.xccyMarket_->DomesticBlock());
                xccy.object_["domesticCurrency"] = Json_::String(market.xccyMarket_->DomesticCcy().String());
                xccy.object_["fixings"] = FixingsJson(market.xccyMarket_->Fixings());
                xccy.object_["foreignBlock"] = CurveBlockJson(market.xccyMarket_->ForeignBlock());
                xccy.object_["foreignCurrency"] = Json_::String(market.xccyMarket_->ForeignCcy().String());
                xccy.object_["fxSpot"] = Json_::Number(market.xccyMarket_->FxSpot());
                xccy.object_["valuationTime"] = DateTimeJson(market.xccyMarket_->ValuationTime());
                return xccy;
            }
            return Json_();
        }

        Json_ MarketJson(const RatePricingMarket_& market, const std::map<String_, String_>& bindings) {
            REQUIRE(market.valuationTime_.IsValid(), "QUOTE_RISK_BOUND_MARKET_VALUATION_TIME_INVALID");
            Json_ result = Json_::Object();
            Json_ components = Json_::Object();
            for (const auto& binding : bindings) {
                const auto component = market.curveComponents_.find(binding.second);
                REQUIRE(component != market.curveComponents_.end() && component->second, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISSING");
                components.object_[std::string(component->first.data(), component->first.size())] = StorableJson(*component->second);
            }
            result.object_["curveComponents"] = std::move(components);
            result.object_["fixings"] = FixingsJson(market.fixings_);
            result.object_["resultCurrency"] = Json_::String(market.resultCurrency_.String());
            result.object_["valuationTime"] = DateTimeJson(market.valuationTime_);
            result.object_["xccy"] = XccyMarketJson(market);
            return result;
        }

        Json_ SingleSpecJson(const CurveCalibrationSpec_& spec) {
            Json_ result = Json_::Object();
            result.object_["baseCurve"] = spec.baseCurve_ ? StorableJson(*spec.baseCurve_) : Json_();
            result.object_["calibrateDiscountCurve"] = Json_::Boolean(spec.calibrateDiscountCurve_);
            result.object_["currency"] = Json_::String(spec.ccy_);
            result.object_["curveName"] = Json_::String(spec.curveName_);
            Json_ discountCurves = Json_::Object();
            for (const auto& curve : spec.discountCurves_) {
                REQUIRE(curve.second, "QUOTE_RISK_SPEC_CURVE_EMPTY");
                discountCurves.object_[std::string(curve.first.String())] = StorableJson(*curve.second);
            }
            result.object_["discountCurves"] = std::move(discountCurves);
            result.object_["fitTolerance"] = Json_::Number(spec.fitTolerance_);
            Json_ forwardCurves = Json_::Object();
            for (const auto& curve : spec.forwardCurves_) {
                REQUIRE(curve.second, "QUOTE_RISK_SPEC_CURVE_EMPTY");
                forwardCurves.object_[std::string(curve.first.String())] = StorableJson(*curve.second);
            }
            result.object_["forwardCurves"] = std::move(forwardCurves);
            result.object_["initialGuess"] = Json_::Number(spec.initialGuess_);
            result.object_["initialGuessPerNode"] = DoubleVectorJson(spec.initialGuessPerNode_);
            result.object_["instruments"] = CalibrationInstrumentsJson(spec.instruments_);
            result.object_["knotDates"] = DateVectorJson(spec.knotDates_);
            result.object_["knotPolicy"] = Json_::String(spec.knotPolicy_.String());
            result.object_["liborBasis"] = Json_::String(spec.liborBasis_.String());
            result.object_["logDfScheme"] = Json_::String(spec.logDfScheme_.String());
            result.object_["maxEvaluations"] = Json_::Number(spec.maxEvaluations_);
            result.object_["maxRestarts"] = Json_::Number(spec.maxRestarts_);
            result.object_["parameterization"] = Json_::String(spec.parameterization_.String());
            result.object_["smoothingWeight"] = Json_::Number(spec.smoothingWeight_);
            result.object_["solveMode"] = Json_::String(spec.solveMode_.String());
            result.object_["targetCollateral"] = Json_::String(spec.targetCollateral_.String());
            result.object_["targetTenor"] = Json_::String(spec.targetTenor_.String());
            result.object_["today"] = DateJson(spec.today_);
            result.object_["tolerance"] = Json_::Number(spec.tolerance_);
            return result;
        }

        Json_ SingleOptionsJson(const CurveCalibrationOptions_& options) {
            Json_ result = Json_::Object();
            result.object_["computeEffJacobianInverse"] = Json_::Boolean(options.computeEffJacobianInverse_);
            result.object_["computeForwardJacobian"] = Json_::Boolean(options.computeForwardJacobian_);
            result.object_["jacobianMode"] = Json_::String(options.jacobianMode_.String());
            return result;
        }

        Json_ SingleResultJson(const CurveCalibrationResult_& result) {
            REQUIRE(result.curve_, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            Json_ value = Json_::Object();
            value.object_["curve"] = StorableJson(*result.curve_);
            Json_ diagnostics = Json_::Object();
            diagnostics.object_["curveName"] = Json_::String(result.diagnostics_.curveName_);
            diagnostics.object_["effectiveInverse"] = MatrixJson(result.diagnostics_.effJacobianInverse_);
            diagnostics.object_["instrumentNames"] = StringVectorJson(result.diagnostics_.instrumentNames_);
            diagnostics.object_["marketRates"] = DoubleVectorJson(result.diagnostics_.marketRates_);
            diagnostics.object_["maxAbsResidual"] = Json_::Number(result.diagnostics_.maxAbsResidual_);
            diagnostics.object_["modelRates"] = DoubleVectorJson(result.diagnostics_.modelRates_);
            diagnostics.object_["residuals"] = DoubleVectorJson(result.diagnostics_.residuals_);
            diagnostics.object_["rmsResidual"] = Json_::Number(result.diagnostics_.rmsResidual_);
            diagnostics.object_["usedApproximateFit"] = Json_::Boolean(result.diagnostics_.usedApproximateFit_);
            value.object_["diagnostics"] = std::move(diagnostics);
            return value;
        }

        Json_ CurrencyPairJson(const CurrencyPair_& pair) {
            Json_ result = Json_::Object();
            result.object_["domestic"] = Json_::String(pair.domestic_.String());
            result.object_["foreign"] = Json_::String(pair.foreign_.String());
            return result;
        }

        Json_ FixingIdentityJson(const FixingIdentity_& fixing) {
            Json_ result = Json_::Object();
            result.object_["fixingHour"] = Json_::Number(fixing.fixingHour_);
            result.object_["fixingMinute"] = Json_::Number(fixing.fixingMinute_);
            result.object_["indexName"] = Json_::String(fixing.indexName_);
            return result;
        }

        Json_ XccyConfigJson(const CrossCurrencySwapConfig_& config) {
            Json_ result = Json_::Object();
            result.object_["domesticNotional"] = Json_::Number(config.domesticNotional_);
            result.object_["domesticRateFixing"] = FixingIdentityJson(config.domesticRateFixing_);
            result.object_["finalNotionalExchange"] = Json_::Boolean(config.convention_.finalNotionalExchange_);
            result.object_["foreignNotional"] = Json_::Number(config.foreignNotional_);
            result.object_["foreignRateFixing"] = FixingIdentityJson(config.foreignRateFixing_);
            Json_ reset = Json_::Object();
            reset.object_["fixingConvention"] = Json_::String(config.fxReset_.fixingConvention_.String());
            reset.object_["fixingHolidays"] = Json_::String(config.fxReset_.fixingHolidays_.String());
            reset.object_["fixingHour"] = Json_::Number(config.fxReset_.fixingHour_);
            reset.object_["fixingLag"] = Json_::Number(config.fxReset_.fixingLag_);
            reset.object_["fixingMinute"] = Json_::Number(config.fxReset_.fixingMinute_);
            result.object_["fxReset"] = std::move(reset);
            result.object_["initialNotionalExchange"] = Json_::Boolean(config.convention_.initialNotionalExchange_);
            result.object_["notionalMode"] = Json_::String(config.notionalMode_.String());
            result.object_["pair"] = CurrencyPairJson(config.pair_);
            result.object_["spreadOnForeignLeg"] = Json_::Boolean(config.convention_.spreadOnForeignLeg_);
            result.object_["domesticIndex"] = RateIndexJson(config.convention_.domesticIndex_);
            result.object_["domesticLeg"] = RateLegJson(config.convention_.domesticLeg_);
            result.object_["foreignIndex"] = RateIndexJson(config.convention_.foreignIndex_);
            result.object_["foreignLeg"] = RateLegJson(config.convention_.foreignLeg_);
            return result;
        }

        Json_ XccyInstrumentJson(const CrossCurrencySwap_& instrument) {
            Json_ result = Json_::Object();
            result.object_["config"] = XccyConfigJson(instrument.Config());
            result.object_["displayName"] = Json_::String(instrument.Name());
            result.object_["marketRate"] = Json_::Number(instrument.MarketRate());
            const auto span = instrument.TimeSpan();
            result.object_["maturityDate"] = DateJson(span.second);
            result.object_["startDate"] = DateJson(span.first);
            result.object_["tradeDate"] = DateJson(instrument.TradeDate());
            return result;
        }

        Json_ XccyInstrumentsJson(const Vector_<Handle_<CrossCurrencySwap_>>& instruments) {
            Json_ result = Json_::Array();
            for (int i = 0; i < static_cast<int>(instruments.size()); ++i) {
                REQUIRE(instruments[i], "QUOTE_RISK_EMPTY_XCCY_CALIBRATION_INSTRUMENT");
                Json_ instrument = XccyInstrumentJson(*instruments[i]);
                instrument.object_["ordinal"] = Json_::Number(i);
                result.array_.push_back(std::move(instrument));
            }
            return result;
        }

        Json_ JointDeclarationJson(const JointCurveDeclaration_& declaration) {
            Json_ result = Json_::Object();
            result.object_["baseLayeredOverDiscount"] = Json_::Boolean(declaration.baseLayeredOverDiscount_);
            result.object_["calibrateDiscountCurve"] = Json_::Boolean(declaration.calibrateDiscountCurve_);
            result.object_["curveName"] = Json_::String(declaration.curveName_);
            result.object_["initialGuessPerNode"] = DoubleVectorJson(declaration.initialGuessPerNode_);
            result.object_["instruments"] = CalibrationInstrumentsJson(declaration.instruments_);
            result.object_["knotDates"] = DateVectorJson(declaration.knotDates_);
            result.object_["logDfScheme"] = Json_::String(declaration.logDfScheme_.String());
            result.object_["parameterization"] = Json_::String(declaration.parameterization_.String());
            result.object_["smoothingWeight"] = Json_::Number(declaration.smoothingWeight_);
            result.object_["targetCollateral"] = Json_::String(declaration.targetCollateral_.String());
            result.object_["targetTenor"] = Json_::String(declaration.targetTenor_.String());
            return result;
        }

        Json_ JointCurrencyJson(const JointCurrencyCurveSpec_& currency) {
            Json_ result = Json_::Object();
            result.object_["currency"] = Json_::String(currency.ccy_.String());
            result.object_["liborBasis"] = Json_::String(currency.liborBasis_.String());
            Json_ curves = Json_::Array();
            for (const auto& declaration : currency.curves_)
                curves.array_.push_back(JointDeclarationJson(declaration));
            result.object_["curves"] = std::move(curves);
            return result;
        }

        Json_ JointSpecJson(const JointXccyCalibrationSpec_& spec) {
            Json_ result = Json_::Object();
            Json_ basis = Json_::Object();
            basis.object_["curveName"] = Json_::String(spec.basis_.curveName_);
            basis.object_["initialGuessPerNode"] = DoubleVectorJson(spec.basis_.initialGuessPerNode_);
            basis.object_["instruments"] = XccyInstrumentsJson(spec.basis_.instruments_);
            basis.object_["knotDates"] = DateVectorJson(spec.basis_.knotDates_);
            basis.object_["logDfScheme"] = Json_::String(spec.basis_.logDfScheme_.String());
            basis.object_["parameterization"] = Json_::String(spec.basis_.parameterization_.String());
            basis.object_["smoothingWeight"] = Json_::Number(spec.basis_.smoothingWeight_);
            result.object_["basis"] = std::move(basis);
            result.object_["collateralCurrency"] = Json_::String(spec.collateralCurrency_.String());
            result.object_["domestic"] = JointCurrencyJson(spec.domestic_);
            result.object_["fitTolerance"] = Json_::Number(spec.fitTolerance_);
            result.object_["fixings"] = FixingsJson(spec.fixings_);
            result.object_["foreign"] = JointCurrencyJson(spec.foreign_);
            result.object_["fxSpot"] = Json_::Number(spec.fxSpot_);
            result.object_["initialGuess"] = Json_::Number(spec.initialGuess_);
            result.object_["maxEvaluations"] = Json_::Number(spec.maxEvaluations_);
            result.object_["maxRestarts"] = Json_::Number(spec.maxRestarts_);
            result.object_["pair"] = CurrencyPairJson(spec.pair_);
            result.object_["solveMode"] = Json_::String(spec.solveMode_.String());
            result.object_["tolerance"] = Json_::Number(spec.tolerance_);
            result.object_["valuationTime"] = DateTimeJson(spec.valuationTime_);
            return result;
        }

        Json_ JointOptionsJson(const JointXccyCalibrationOptions_& options) {
            Json_ result = Json_::Object();
            result.object_["computeEffJacobianInverse"] = Json_::Boolean(options.computeEffJacobianInverse_);
            result.object_["computeForwardJacobian"] = Json_::Boolean(options.computeForwardJacobian_);
            result.object_["jacobianMode"] = Json_::String(options.jacobianMode_.String());
            return result;
        }

        Json_ CalibrationRangesJson(const Vector_<CalibrationBlockRange_>& ranges) {
            Json_ result = Json_::Array();
            for (const auto& range : ranges) {
                Json_ entry = Json_::Object();
                entry.object_["name"] = Json_::String(range.name_);
                entry.object_["offset"] = Json_::Number(range.offset_);
                entry.object_["size"] = Json_::Number(range.size_);
                result.array_.push_back(std::move(entry));
            }
            return result;
        }

        Json_ FxForwardJson(const CrossCurrencyFxForwardCurve_& curve) {
            Json_ result = Json_::Object();
            result.object_["dates"] = DateVectorJson(curve.dates_);
            result.object_["forwards"] = DoubleVectorJson(curve.forwards_);
            result.object_["pair"] = CurrencyPairJson(curve.pair_);
            return result;
        }

        Json_ JointDiagnosticsJson(const JointCurveCalibrationDiagnostics_& diagnostics) {
            Json_ result = Json_::Object();
            result.object_["curveIndex"] = Json_::Number(diagnostics.curveIndex_);
            result.object_["curveName"] = Json_::String(diagnostics.curveName_);
            result.object_["instrumentNames"] = StringVectorJson(diagnostics.instrumentNames_);
            result.object_["marketRates"] = DoubleVectorJson(diagnostics.marketRates_);
            result.object_["maxAbsResidual"] = Json_::Number(diagnostics.maxAbsResidual_);
            result.object_["modelRates"] = DoubleVectorJson(diagnostics.modelRates_);
            result.object_["residuals"] = DoubleVectorJson(diagnostics.residuals_);
            result.object_["rmsResidual"] = Json_::Number(diagnostics.rmsResidual_);
            result.object_["usedApproximateFit"] = Json_::Boolean(diagnostics.usedApproximateFit_);
            return result;
        }

        Json_ XccyDiagnosticsJson(const CrossCurrencyCalibrationDiagnostics_& diagnostics) {
            Json_ result = Json_::Object();
            result.object_["effectiveInverse"] = MatrixJson(diagnostics.effJacobianInverse_);
            result.object_["effectiveInverseAvailability"] = Json_::String(diagnostics.effJacobianInverseAvailability_);
            result.object_["effectiveInverseScaling"] = Json_::String(diagnostics.effJacobianInverseScaling_);
            result.object_["instrumentNames"] = StringVectorJson(diagnostics.instrumentNames_);
            result.object_["jacobian"] = MatrixJson(diagnostics.jacobian_);
            result.object_["jacobianAvailability"] = Json_::String(diagnostics.jacobianAvailability_);
            result.object_["jacobianScaling"] = Json_::String(diagnostics.jacobianScaling_);
            result.object_["marketRates"] = DoubleVectorJson(diagnostics.marketRates_);
            result.object_["maxAbsResidual"] = Json_::Number(diagnostics.maxAbsResidual_);
            result.object_["modelRates"] = DoubleVectorJson(diagnostics.modelRates_);
            result.object_["parameterKnotDates"] = DateVectorJson(diagnostics.parameterKnotDates_);
            result.object_["residuals"] = DoubleVectorJson(diagnostics.residuals_);
            result.object_["residualTolerance"] = Json_::Number(diagnostics.residualTolerance_);
            result.object_["rmsResidual"] = Json_::Number(diagnostics.rmsResidual_);
            result.object_["usedApproximateFit"] = Json_::Boolean(diagnostics.usedApproximateFit_);
            return result;
        }

        Json_ JointResultJson(const JointXccyCalibrationResult_& result) {
            REQUIRE(result.domesticCurveBlock_ && result.foreignCurveBlock_ && result.basisCurve_, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            Json_ value = Json_::Object();
            value.object_["basisCurve"] = StorableJson(*result.basisCurve_);
            value.object_["converged"] = Json_::Boolean(result.converged_);
            Json_ domestic = Json_::Array();
            for (const auto& diagnostics : result.domesticDiagnostics_)
                domestic.array_.push_back(JointDiagnosticsJson(diagnostics));
            value.object_["domesticBlock"] = CurveBlockJson(*result.domesticCurveBlock_);
            value.object_["domesticDiagnostics"] = std::move(domestic);
            value.object_["effectiveInverse"] = MatrixJson(result.effJacobianInverse_);
            Json_ foreign = Json_::Array();
            for (const auto& diagnostics : result.foreignDiagnostics_)
                foreign.array_.push_back(JointDiagnosticsJson(diagnostics));
            value.object_["foreignBlock"] = CurveBlockJson(*result.foreignCurveBlock_);
            value.object_["foreignDiagnostics"] = std::move(foreign);
            value.object_["fixings"] = FixingsJson(result.fixings_);
            value.object_["forwardJacobian"] = MatrixJson(result.jacobianAtSolution_);
            value.object_["fxForwardCurve"] = FxForwardJson(result.fxForwardCurve_);
            value.object_["jointMaxAbsResidual"] = Json_::Number(result.jointMaxAbsResidual_);
            value.object_["jointRmsResidual"] = Json_::Number(result.jointRmsResidual_);
            value.object_["marketRates"] = DoubleVectorJson(result.marketRates_);
            value.object_["modelRates"] = DoubleVectorJson(result.modelRates_);
            value.object_["parameterRanges"] = CalibrationRangesJson(result.parameterRanges_);
            value.object_["residualRanges"] = CalibrationRangesJson(result.residualRanges_);
            value.object_["residuals"] = DoubleVectorJson(result.residuals_);
            value.object_["solverEvaluations"] = Json_::Number(result.solverEvaluations_);
            value.object_["usedApproximateFit"] = Json_::Boolean(result.usedApproximateFit_);
            value.object_["xccyDiagnostics"] = XccyDiagnosticsJson(result.xccyDiagnostics_);
            return value;
        }

        DateTime_ StagedValuationTime(const CrossCurrencyCalibrationSpec_& spec) {
            return spec.valuationTime_.IsValid() ? spec.valuationTime_ : DateTime_(spec.today_);
        }

        Ccy_ StagedCollateralCurrency(const CrossCurrencyCalibrationSpec_& spec) {
            return spec.collateralCurrency_.Switch() == Ccy_::Value_::_NOT_SET ? spec.basisPair_.domestic_ : spec.collateralCurrency_;
        }

        Json_ StagedSpecJson(const CrossCurrencyCalibrationSpec_& spec) {
            Json_ result = Json_::Object();
            result.object_["basisPair"] = CurrencyPairJson(spec.basisPair_);
            result.object_["collateralCurrency"] = Json_::String(StagedCollateralCurrency(spec).String());
            REQUIRE(spec.domesticCurveBlock_ && spec.foreignCurveBlock_, "QUOTE_RISK_SPEC_CURVE_EMPTY");
            result.object_["domesticBlock"] = CurveBlockJson(*spec.domesticCurveBlock_);
            result.object_["fitTolerance"] = Json_::Number(spec.fitTolerance_);
            result.object_["fixings"] = FixingsJson(spec.fixings_);
            result.object_["foreignBlock"] = CurveBlockJson(*spec.foreignCurveBlock_);
            result.object_["fxForwardCollateral"] = Json_::String(spec.fxForwardCollateral_.String());
            result.object_["fxSpot"] = Json_::Number(spec.fxSpot_);
            result.object_["initialGuess"] = Json_::Number(spec.initialGuess_);
            result.object_["initialGuessPerNode"] = DoubleVectorJson(spec.initialGuessPerNode_);
            result.object_["instruments"] = XccyInstrumentsJson(spec.instruments_);
            result.object_["knotDates"] = DateVectorJson(spec.knotDates_);
            result.object_["maxEvaluations"] = Json_::Number(spec.maxEvaluations_);
            result.object_["maxRestarts"] = Json_::Number(spec.maxRestarts_);
            result.object_["smoothingWeight"] = Json_::Number(spec.smoothingWeight_);
            result.object_["solveMode"] = Json_::String(spec.solveMode_.String());
            result.object_["today"] = DateJson(StagedValuationTime(spec).Date());
            result.object_["tolerance"] = Json_::Number(spec.tolerance_);
            result.object_["valuationTime"] = DateTimeJson(StagedValuationTime(spec));
            return result;
        }

        Json_ StagedOptionsJson(const CrossCurrencyCalibrationOptions_& options) {
            Json_ result = Json_::Object();
            result.object_["computeEffJacobianInverse"] = Json_::Boolean(options.computeEffJacobianInverse_);
            result.object_["computeForwardJacobian"] = Json_::Boolean(options.computeForwardJacobian_);
            result.object_["jacobianMode"] = Json_::String(options.jacobianMode_.String());
            return result;
        }

        Json_ StagedResultJson(const CrossCurrencyCalibrationResult_& result) {
            Json_ value = Json_::Object();
            Json_ basisCurves = Json_::Array();
            for (const auto& curve : result.basisCurves_) {
                REQUIRE(curve.second, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
                Json_ entry = Json_::Object();
                entry.object_["curve"] = StorableJson(*curve.second);
                entry.object_["pair"] = CurrencyPairJson(curve.first);
                basisCurves.array_.push_back(std::move(entry));
            }
            value.object_["basisCurves"] = std::move(basisCurves);
            value.object_["diagnostics"] = XccyDiagnosticsJson(result.diagnostics_);
            Json_ market = Json_::Object();
            market.object_["basisCurve"] = result.market_.BasisCurve() ? StorableJson(*result.market_.BasisCurve()) : Json_();
            market.object_["collateralCurrency"] = Json_::String(result.market_.CollateralCurrency().String());
            market.object_["domesticBlock"] = CurveBlockJson(result.market_.DomesticBlock());
            market.object_["domesticCurrency"] = Json_::String(result.market_.DomesticCcy().String());
            market.object_["fixings"] = FixingsJson(result.market_.Fixings());
            market.object_["foreignBlock"] = CurveBlockJson(result.market_.ForeignBlock());
            market.object_["foreignCurrency"] = Json_::String(result.market_.ForeignCcy().String());
            market.object_["fxSpot"] = Json_::Number(result.market_.FxSpot());
            market.object_["valuationTime"] = DateTimeJson(result.market_.ValuationTime());
            value.object_["market"] = std::move(market);
            value.object_["fxForwardCurve"] = FxForwardJson(result.fxForwardCurve_);
            return value;
        }

        Json_ RangesJson(const Vector_<RateQuoteRiskRange_>& ranges) {
            Json_ result = Json_::Array();
            for (const auto& range : ranges) {
                Json_ entry = Json_::Object();
                entry.object_["blockKey"] = Json_::String(range.blockKey_);
                entry.object_["offset"] = Json_::Number(range.offset_);
                entry.object_["size"] = Json_::Number(range.size_);
                result.array_.push_back(std::move(entry));
            }
            return result;
        }

        Json_ AxisJson(const String_& kind, const RateQuoteRiskAxis_& axis) {
            Json_ result = Json_::Object();
            result.object_["kind"] = Json_::String(kind);
            Json_ parameters = Json_::Array();
            for (const auto& parameter : axis.parameters_) {
                Json_ entry = Json_::Object();
                entry.object_["blockKey"] = Json_::String(parameter.blockKey_);
                entry.object_["blockOrdinal"] = Json_::Number(parameter.blockOrdinal_);
                entry.object_["component"] = Json_::String(parameter.component_.String());
                entry.object_["date"] = DateJson(parameter.date_);
                entry.object_["globalOrdinal"] = Json_::Number(parameter.globalOrdinal_);
                parameters.array_.push_back(std::move(entry));
            }
            result.object_["parameterCoordinates"] = std::move(parameters);
            result.object_["parameterRanges"] = RangesJson(axis.parameterRanges_);
            Json_ quotes = Json_::Array();
            for (const auto& quote : axis.quotes_) {
                Json_ entry = Json_::Object();
                entry.object_["blockKey"] = Json_::String(quote.blockKey_);
                entry.object_["blockOrdinal"] = Json_::Number(quote.blockOrdinal_);
                entry.object_["displayName"] = Json_::String(quote.displayName_);
                entry.object_["globalOrdinal"] = Json_::Number(quote.globalOrdinal_);
                entry.object_["unit"] = Json_::String(quote.unit_);
                quotes.array_.push_back(std::move(entry));
            }
            result.object_["quoteCoordinates"] = std::move(quotes);
            result.object_["residualRanges"] = RangesJson(axis.residualRanges_);
            result.object_["scheme"] = Json_::String(axis.scheme_);
            return result;
        }

        void ValidateFiniteMatrix(const Matrix_<>& value, const String_& context) {
            for (int row = 0; row < value.Rows(); ++row)
                for (int column = 0; column < value.Cols(); ++column)
                    REQUIRE(std::isfinite(value(row, column)), context + " contains a non-finite value");
        }

        void ValidateFiniteVector(const Vector_<>& value, const String_& context) {
            for (const double entry : value)
                REQUIRE(std::isfinite(entry), context + " contains a non-finite value");
        }

        int ValidateRangePartition(const Vector_<CalibrationBlockRange_>& ranges, const String_& context) {
            REQUIRE(!ranges.empty(), context + " ranges are empty");
            int offset = 0;
            std::set<String_> names;
            for (const auto& range : ranges) {
                REQUIRE(!range.name_.empty() && range.size_ > 0 && range.offset_ == offset, context + " ranges do not form a complete partition");
                REQUIRE(names.insert(range.name_).second, context + " ranges contain a duplicate block");
                REQUIRE(range.offset_ <= std::numeric_limits<int>::max() - range.size_, context + " range overflows");
                offset += range.size_;
            }
            return offset;
        }

        CurveDefinition_ JointDefinition(const JointCurveDeclaration_& declaration, const JointCurrencyCurveSpec_& currency, const Date_& anchor) {
            return MakeCurveDefinition(declaration.curveName_, currency.ccy_.String(), declaration.parameterization_, declaration.logDfScheme_,
                                       declaration.knotDates_, anchor, currency.liborBasis_);
        }

        void ValidateBase(const Handle_<DiscountCurve_>& actual, const Handle_<DiscountCurve_>& expected) {
            REQUIRE(static_cast<bool>(actual) == static_cast<bool>(expected), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            if (actual)
                REQUIRE(Jcs(StorableJson(*actual)) == Jcs(StorableJson(*expected)), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        template <class Curve_> void ValidateExpectedBase(const Curve_& curve, const Handle_<DiscountCurve_>* expectedBase) {
            if (expectedBase)
                ValidateBase(curve.Base(), *expectedBase);
        }

        void ValidateSolvedPwc(const DiscountCurve_& curve, const CurveDefinition_& definition, const Handle_<DiscountCurve_>* expectedBase) {
            const auto* typed = dynamic_cast<const Tape::DiscountPWC_<double>*>(&curve);
            REQUIRE(typed, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->KnotDates() == definition.nodeDates_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateExpectedBase(*typed, expectedBase);
        }

        void ValidateSolvedPwlf(const DiscountCurve_& curve, const CurveDefinition_& definition, const Handle_<DiscountCurve_>* expectedBase) {
            const auto* typed = dynamic_cast<const Tape::DiscountPWLF_<double>*>(&curve);
            REQUIRE(typed, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->KnotDates() == definition.nodeDates_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateExpectedBase(*typed, expectedBase);
        }

        void ValidateSolvedLogDf(const DiscountCurve_& curve, const CurveDefinition_& definition, const Handle_<DiscountCurve_>* expectedBase) {
            const auto* typed = dynamic_cast<const Tape::DiscountLogDF_<double>*>(&curve);
            REQUIRE(typed, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->NodeDates() == definition.nodeDates_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->Scheme() == definition.logDfScheme_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->DayCount() == definition.dayCount_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateExpectedBase(*typed, expectedBase);
        }

        void ValidateSolvedZeroRate(const DiscountCurve_& curve, const CurveDefinition_& definition, const Handle_<DiscountCurve_>* expectedBase) {
            const auto* typed = dynamic_cast<const Tape::DiscountZeroRate_<double>*>(&curve);
            REQUIRE(typed, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->AnchorDate() == definition.anchorDate_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(!definition.nodeDates_.empty() && definition.nodeDates_.front() == definition.anchorDate_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            const Vector_<Date_> futureNodes(definition.nodeDates_.begin() + 1, definition.nodeDates_.end());
            REQUIRE(typed->NodeDates() == futureNodes, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->Scheme() == definition.logDfScheme_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(typed->DayCount() == definition.dayCount_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateExpectedBase(*typed, expectedBase);
        }

        void ValidateSolvedCurveDefinition(const DiscountCurve_& curve,
                                           const CurveDefinition_& definition,
                                           const Handle_<DiscountCurve_>* expectedBase = nullptr) {
            REQUIRE(curve.Name() == definition.name_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(curve.ccy_.String() == definition.ccy_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            switch (definition.parameterization_.Switch()) {
            case CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD:
                ValidateSolvedPwc(curve, definition, expectedBase);
                return;
            case CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD:
                ValidateSolvedPwlf(curve, definition, expectedBase);
                return;
            case CurveParameterization_::Value_::LOG_DISCOUNT:
                ValidateSolvedLogDf(curve, definition, expectedBase);
                return;
            case CurveParameterization_::Value_::ZERO_RATE:
                ValidateSolvedZeroRate(curve, definition, expectedBase);
                return;
            default:
                REQUIRE(false, "QUOTE_RISK_UNSUPPORTED_CURVE_PARAMETERIZATION");
            }
        }

        CurveDefinition_ JointBasisDefinition(const JointXccyCalibrationSpec_& spec) {
            return MakeCurveDefinition(spec.basis_.curveName_, spec.pair_.domestic_.String(), spec.basis_.parameterization_, spec.basis_.logDfScheme_,
                                       spec.basis_.knotDates_, spec.valuationTime_.Date(), DayBasis::Act365F());
        }

        void ValidateUnlayeredSolvedCurve(const DiscountCurve_& curve, const CurveDefinition_& definition) {
            const Handle_<DiscountCurve_> noBase;
            ValidateSolvedCurveDefinition(curve, definition, &noBase);
        }

        struct JointCurveSlots_ {
            std::set<CollateralType_> discounts_;
            std::set<PeriodLength_> forwards_;
        };

        JointCurveSlots_ ExpectedJointCurveSlots(const JointCurrencyCurveSpec_& currency) {
            JointCurveSlots_ result;
            for (const auto& declaration : currency.curves_) {
                if (declaration.calibrateDiscountCurve_) {
                    REQUIRE(!declaration.baseLayeredOverDiscount_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                    REQUIRE(result.discounts_.insert(declaration.targetCollateral_).second, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                } else {
                    REQUIRE(result.forwards_.insert(declaration.targetTenor_).second, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                }
            }
            return result;
        }

        template <class Key_> void ValidateExactCurveSlots(const std::map<Key_, Handle_<DiscountCurve_>>& actual, const std::set<Key_>& expected) {
            REQUIRE(actual.size() == expected.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            for (const auto& key : expected)
                REQUIRE(actual.find(key) != actual.end(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        const DiscountCurve_& JointSlotCurve(const JointCurveDeclaration_& declaration, const CurveBlock_& block) {
            if (declaration.calibrateDiscountCurve_) {
                const auto found = block.DiscountCurves().find(declaration.targetCollateral_);
                REQUIRE(found != block.DiscountCurves().end(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                return *found->second;
            }
            const auto found = block.ForwardCurves().find(declaration.targetTenor_);
            REQUIRE(found != block.ForwardCurves().end(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            return *found->second;
        }

        Handle_<DiscountCurve_> ExpectedJointSlotBase(const JointCurveDeclaration_& declaration, const CurveBlock_& block) {
            if (declaration.calibrateDiscountCurve_ || !declaration.baseLayeredOverDiscount_)
                return Handle_<DiscountCurve_>();
            const auto found = block.DiscountCurves().find(declaration.targetCollateral_);
            REQUIRE(found != block.DiscountCurves().end(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            return found->second;
        }

        void ValidateJointCurveBlockTopology(const JointCurrencyCurveSpec_& currency, const CurveBlock_& block, const Date_& anchor) {
            const JointCurveSlots_ expected = ExpectedJointCurveSlots(currency);
            REQUIRE(block.ccy_ == currency.ccy_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(block.LiborBasis() == currency.liborBasis_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateExactCurveSlots(block.DiscountCurves(), expected.discounts_);
            ValidateExactCurveSlots(block.ForwardCurves(), expected.forwards_);
            for (const auto& declaration : currency.curves_) {
                const Handle_<DiscountCurve_> expectedBase = ExpectedJointSlotBase(declaration, block);
                ValidateSolvedCurveDefinition(JointSlotCurve(declaration, block), JointDefinition(declaration, currency, anchor), &expectedBase);
            }
        }

        void ValidateJointResultTopology(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result) {
            const Date_ anchor = spec.valuationTime_.Date();
            ValidateJointCurveBlockTopology(spec.domestic_, *result.domesticCurveBlock_, anchor);
            ValidateJointCurveBlockTopology(spec.foreign_, *result.foreignCurveBlock_, anchor);
            ValidateUnlayeredSolvedCurve(*result.basisCurve_, JointBasisDefinition(spec));
        }

        const DiscountCurve_& JointCurveForParameterBlock(const String_& block,
                                                          const JointXccyCalibrationSpec_& spec,
                                                          const CurveBlock_& domestic,
                                                          const CurveBlock_& foreign,
                                                          const DiscountCurve_& basis) {
            auto find = [&](const String_& group, const JointCurrencyCurveSpec_& currency, const CurveBlock_& curveBlock) -> const DiscountCurve_* {
                for (const auto& declaration : currency.curves_) {
                    if (block != group + ":" + declaration.curveName_)
                        continue;
                    return declaration.calibrateDiscountCurve_ ? &curveBlock.Discount(declaration.targetCollateral_)
                                                               : &curveBlock.Forward(declaration.targetTenor_, declaration.targetCollateral_);
                }
                return nullptr;
            };
            if (const auto* curve = find("domestic", spec.domestic_, domestic))
                return *curve;
            if (const auto* curve = find("foreign", spec.foreign_, foreign))
                return *curve;
            REQUIRE(block == String_("basis:") + spec.basis_.curveName_, "QUOTE_RISK_PARAMETER_RANGE_SPEC_MISMATCH");
            return basis;
        }

        void ValidateJointAxisCurveRanges(const String_& block,
                                          const JointCurveDeclaration_& declaration,
                                          const Vector_<CurveFreeParameter_>& parameters,
                                          const CalibrationBlockRange_& parameterRange,
                                          const CalibrationBlockRange_& residualRange) {
            REQUIRE(parameterRange.name_ == block, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(residualRange.name_ == block, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(parameterRange.size_ == static_cast<int>(parameters.size()), "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(residualRange.size_ == static_cast<int>(declaration.instruments_.size()), "QUOTE_RISK_RANGE_SPEC_MISMATCH");
        }

        void ValidateJointAxisCurveDiagnostics(const JointCurveDeclaration_& declaration, const JointCurveCalibrationDiagnostics_& diagnostics) {
            REQUIRE(diagnostics.curveName_ == declaration.curveName_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(diagnostics.instrumentNames_.size() == declaration.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(diagnostics.marketRates_.size() == declaration.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(diagnostics.modelRates_.size() == declaration.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(diagnostics.residuals_.size() == declaration.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateOrderedInstrumentPairing(const Vector_<Handle_<YCInstrument_>>& instruments,
                                              const Vector_<String_>& instrumentNames,
                                              const Vector_<>& marketRates) {
            for (int i = 0; i < static_cast<int>(instruments.size()); ++i) {
                REQUIRE(instruments[i], "QUOTE_RISK_EMPTY_CALIBRATION_INSTRUMENT");
                REQUIRE(instrumentNames[i] == instruments[i]->Name(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                REQUIRE(marketRates[i] == instruments[i]->MarketRate(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            }
        }

        void AppendAxisParameters(const String_& block, int offset, const Vector_<CurveFreeParameter_>& parameters, RateQuoteRiskAxis_* axis) {
            for (int i = 0; i < static_cast<int>(parameters.size()); ++i)
                axis->parameters_.push_back({block, i, offset + i, parameters[i].date_, parameters[i].component_});
        }

        void AppendAxisQuotes(const String_& block, int offset, const Vector_<String_>& instrumentNames, RateQuoteRiskAxis_* axis) {
            for (int i = 0; i < static_cast<int>(instrumentNames.size()); ++i)
                axis->quotes_.push_back({block, i, offset + i, instrumentNames[i], "DECIMAL_QUOTE"});
        }

        void AppendJointAxisCurve(const String_& group,
                                  const JointCurrencyCurveSpec_& currency,
                                  const JointCurveDeclaration_& declaration,
                                  const JointCurveCalibrationDiagnostics_& diagnostics,
                                  const CalibrationBlockRange_& parameterRange,
                                  const CalibrationBlockRange_& residualRange,
                                  const Date_& anchor,
                                  RateQuoteRiskAxis_* axis) {
            const String_ block = group + ":" + declaration.curveName_;
            const auto parameters = DescribeCurveFreeParameters(JointDefinition(declaration, currency, anchor));
            ValidateJointAxisCurveRanges(block, declaration, parameters, parameterRange, residualRange);
            ValidateJointAxisCurveDiagnostics(declaration, diagnostics);
            const auto instruments = OrderInstruments(declaration.instruments_);
            ValidateOrderedInstrumentPairing(instruments, diagnostics.instrumentNames_, diagnostics.marketRates_);
            axis->parameterRanges_.push_back({block, parameterRange.offset_, parameterRange.size_});
            axis->residualRanges_.push_back({block, residualRange.offset_, residualRange.size_});
            AppendAxisParameters(block, parameterRange.offset_, parameters, axis);
            AppendAxisQuotes(block, residualRange.offset_, diagnostics.instrumentNames_, axis);
        }

        void ValidateJointAxisShape(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result, int residualCount) {
            const std::size_t currencyRangeCount = spec.domestic_.curves_.size() + spec.foreign_.curves_.size();
            REQUIRE(result.parameterRanges_.size() == currencyRangeCount + 1, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(result.residualRanges_.size() == currencyRangeCount + 1, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(result.domesticDiagnostics_.size() == spec.domestic_.curves_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.foreignDiagnostics_.size() == spec.foreign_.curves_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.marketRates_.size()) == residualCount, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.modelRates_.size()) == residualCount, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.residuals_.size()) == residualCount, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateJointRates(const JointXccyCalibrationResult_& result,
                                const JointCurveCalibrationDiagnostics_& diagnostics,
                                const CalibrationBlockRange_& range) {
            for (int i = 0; i < range.size_; ++i) {
                REQUIRE(result.marketRates_[range.offset_ + i] == diagnostics.marketRates_[i], "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                REQUIRE(result.modelRates_[range.offset_ + i] == diagnostics.modelRates_[i], "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                REQUIRE(result.residuals_[range.offset_ + i] == diagnostics.residuals_[i], "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            }
        }

        int AppendJointCurrencyAxis(const String_& group,
                                    const JointCurrencyCurveSpec_& currency,
                                    const Vector_<JointCurveCalibrationDiagnostics_>& diagnostics,
                                    const JointXccyCalibrationResult_& result,
                                    int range,
                                    const Date_& anchor,
                                    RateQuoteRiskAxis_* axis) {
            for (int i = 0; i < static_cast<int>(currency.curves_.size()); ++i, ++range) {
                AppendJointAxisCurve(group, currency, currency.curves_[i], diagnostics[i], result.parameterRanges_[range],
                                     result.residualRanges_[range], anchor, axis);
                ValidateJointRates(result, diagnostics[i], result.residualRanges_[range]);
            }
            return range;
        }

        void ValidateJointBasisShape(const JointXccyCalibrationSpec_& spec,
                                     const JointXccyCalibrationResult_& result,
                                     const Vector_<CurveFreeParameter_>& parameters,
                                     const String_& parameterBlock,
                                     const String_& residualBlock,
                                     const CalibrationBlockRange_& parameterRange,
                                     const CalibrationBlockRange_& residualRange) {
            REQUIRE(parameterRange.name_ == parameterBlock, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(residualRange.name_ == residualBlock, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(parameterRange.size_ == static_cast<int>(parameters.size()), "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(residualRange.size_ == static_cast<int>(spec.basis_.instruments_.size()), "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(result.xccyDiagnostics_.instrumentNames_.size() == spec.basis_.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.xccyDiagnostics_.marketRates_.size() == spec.basis_.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.xccyDiagnostics_.modelRates_.size() == spec.basis_.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.xccyDiagnostics_.residuals_.size() == spec.basis_.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateJointBasisInstrument(const JointXccyCalibrationSpec_& spec,
                                          const JointXccyCalibrationResult_& result,
                                          const CalibrationBlockRange_& residualRange,
                                          int index) {
            REQUIRE(spec.basis_.instruments_[index], "QUOTE_RISK_EMPTY_XCCY_CALIBRATION_INSTRUMENT");
            REQUIRE(result.xccyDiagnostics_.instrumentNames_[index] == spec.basis_.instruments_[index]->Name(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.xccyDiagnostics_.marketRates_[index] == spec.basis_.instruments_[index]->MarketRate(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.marketRates_[residualRange.offset_ + index] == result.xccyDiagnostics_.marketRates_[index],
                    "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.modelRates_[residualRange.offset_ + index] == result.xccyDiagnostics_.modelRates_[index],
                    "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.residuals_[residualRange.offset_ + index] == result.xccyDiagnostics_.residuals_[index], "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void
        AppendJointBasisAxis(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result, int range, RateQuoteRiskAxis_* axis) {
            const auto parameters = DescribeCurveFreeParameters(JointBasisDefinition(spec));
            const String_ parameterBlock = String_("basis:") + spec.basis_.curveName_;
            const String_ residualBlock = String_("xccy:") + spec.basis_.curveName_;
            const auto& parameterRange = result.parameterRanges_[range];
            const auto& residualRange = result.residualRanges_[range];
            ValidateJointBasisShape(spec, result, parameters, parameterBlock, residualBlock, parameterRange, residualRange);
            axis->parameterRanges_.push_back({parameterBlock, parameterRange.offset_, parameterRange.size_});
            axis->residualRanges_.push_back({residualBlock, residualRange.offset_, residualRange.size_});
            AppendAxisParameters(parameterBlock, parameterRange.offset_, parameters, axis);
            for (int i = 0; i < static_cast<int>(spec.basis_.instruments_.size()); ++i)
                ValidateJointBasisInstrument(spec, result, residualRange, i);
            AppendAxisQuotes(residualBlock, residualRange.offset_, result.xccyDiagnostics_.instrumentNames_, axis);
        }

        RateQuoteRiskAxis_ JointAxis(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result) {
            const int parameterCount = ValidateRangePartition(result.parameterRanges_, "QUOTE_RISK_PARAMETER");
            const int residualCount = ValidateRangePartition(result.residualRanges_, "QUOTE_RISK_RESIDUAL");
            ValidateJointAxisShape(spec, result, residualCount);

            RateQuoteRiskAxis_ axis;
            axis.scheme_ = RateQuoteRiskAxisFingerprintScheme();
            int range = 0;
            range =
                AppendJointCurrencyAxis("domestic", spec.domestic_, result.domesticDiagnostics_, result, range, spec.valuationTime_.Date(), &axis);
            range = AppendJointCurrencyAxis("foreign", spec.foreign_, result.foreignDiagnostics_, result, range, spec.valuationTime_.Date(), &axis);
            AppendJointBasisAxis(spec, result, range, &axis);
            REQUIRE(static_cast<int>(axis.parameters_.size()) == parameterCount, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            REQUIRE(static_cast<int>(axis.quotes_.size()) == residualCount, "QUOTE_RISK_RANGE_SPEC_MISMATCH");
            axis.fingerprint_ = Fingerprint(AxisJson("JOINT_XCCY", axis));
            return axis;
        }

        CurveDefinition_ StagedBasisDefinition(const CrossCurrencyCalibrationSpec_& spec) {
            const Date_ anchor = StagedValuationTime(spec).Date();
            return MakeCurveDefinition(String_("xccy_basis_") + spec.basisPair_.domestic_.String(), spec.basisPair_.domestic_.String(),
                                       CurveParameterization_(CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD),
                                       LogDfScheme_(LogDfScheme_::Value_::LOG_LINEAR), spec.knotDates_, anchor, DayBasis::Act365F());
        }

        void ValidateStagedAxisDiagnostics(const CrossCurrencyCalibrationSpec_& spec, const CrossCurrencyCalibrationResult_& result) {
            REQUIRE(result.diagnostics_.parameterKnotDates_ == spec.knotDates_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.diagnostics_.instrumentNames_.size() == spec.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.diagnostics_.marketRates_.size() == spec.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.diagnostics_.modelRates_.size() == spec.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.diagnostics_.residuals_.size() == spec.instruments_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateStagedAxisInstruments(const CrossCurrencyCalibrationSpec_& spec, const CrossCurrencyCalibrationResult_& result) {
            for (int i = 0; i < static_cast<int>(spec.instruments_.size()); ++i) {
                REQUIRE(spec.instruments_[i], "QUOTE_RISK_EMPTY_XCCY_CALIBRATION_INSTRUMENT");
                REQUIRE(result.diagnostics_.instrumentNames_[i] == spec.instruments_[i]->Name(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                REQUIRE(result.diagnostics_.marketRates_[i] == spec.instruments_[i]->MarketRate(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            }
        }

        RateQuoteRiskAxis_ StagedAxis(const CrossCurrencyCalibrationSpec_& spec, const CrossCurrencyCalibrationResult_& result) {
            const auto parameters = DescribeCurveFreeParameters(StagedBasisDefinition(spec));
            ValidateStagedAxisDiagnostics(spec, result);
            ValidateStagedAxisInstruments(spec, result);
            const String_ curveName = String_("xccy_basis_") + spec.basisPair_.domestic_.String();
            const String_ parameterBlock = String_("basis:") + curveName;
            const String_ residualBlock = String_("xccy:") + curveName;
            RateQuoteRiskAxis_ axis;
            axis.scheme_ = RateQuoteRiskAxisFingerprintScheme();
            axis.parameterRanges_.push_back({parameterBlock, 0, static_cast<int>(parameters.size())});
            axis.residualRanges_.push_back({residualBlock, 0, static_cast<int>(spec.instruments_.size())});
            AppendAxisParameters(parameterBlock, 0, parameters, &axis);
            AppendAxisQuotes(residualBlock, 0, result.diagnostics_.instrumentNames_, &axis);
            axis.fingerprint_ = Fingerprint(AxisJson("STAGED_XCCY_BASIS", axis));
            return axis;
        }

        void ValidateEffectiveInverse(const Matrix_<>& inverse, bool mustBeEmpty, int parameters, int residuals) {
            if (mustBeEmpty) {
                REQUIRE(inverse.Empty(), "QUOTE_RISK_OPTIONS_RESULT_MISMATCH");
                return;
            }
            if (inverse.Empty())
                return;
            REQUIRE(inverse.Rows() == parameters, "QUOTE_RISK_EFFECTIVE_INVERSE_SHAPE_INVALID");
            REQUIRE(inverse.Cols() == residuals, "QUOTE_RISK_EFFECTIVE_INVERSE_SHAPE_INVALID");
            ValidateFiniteMatrix(inverse, "QUOTE_RISK_EFFECTIVE_INVERSE");
        }

        void ValidateSingleDiagnosticsShape(const CurveCalibrationSpec_& spec, const CurveCalibrationResult_& result) {
            const int instruments = static_cast<int>(spec.instruments_.size());
            REQUIRE(result.diagnostics_.curveName_ == spec.curveName_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.diagnostics_.instrumentNames_.size()) == instruments, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.diagnostics_.marketRates_.size()) == instruments, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.diagnostics_.modelRates_.size()) == instruments, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.diagnostics_.residuals_.size()) == instruments, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateSingleInstruments(const CurveCalibrationSpec_& spec, const CurveCalibrationResult_& result) {
            for (int i = 0; i < static_cast<int>(spec.instruments_.size()); ++i) {
                REQUIRE(spec.instruments_[i], "QUOTE_RISK_EMPTY_CALIBRATION_INSTRUMENT");
                REQUIRE(result.diagnostics_.instrumentNames_[i] == spec.instruments_[i]->Name(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                REQUIRE(result.diagnostics_.marketRates_[i] == spec.instruments_[i]->MarketRate(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            }
        }

        void ValidateSinglePairing(const CurveCalibrationSpec_& spec,
                                   const CurveCalibrationResult_& result,
                                   const CurveCalibrationOptions_& options,
                                   int parameterCount) {
            REQUIRE(result.curve_, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            const CurveDefinition_ definition = MakeCurveDefinition(spec.curveName_, spec.ccy_, spec.Parameterization(), spec.LogDfScheme(),
                                                                    spec.KnotDates(), spec.Today(), spec.liborBasis_);
            ValidateSolvedCurveDefinition(*result.curve_, definition, &spec.baseCurve_);
            ValidateSingleDiagnosticsShape(spec, result);
            ValidateSingleInstruments(spec, result);
            const bool approximate = spec.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE;
            REQUIRE(result.diagnostics_.usedApproximateFit_ == approximate, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateEffectiveInverse(result.diagnostics_.effJacobianInverse_, !options.computeEffJacobianInverse_ || approximate, parameterCount,
                                     static_cast<int>(spec.instruments_.size()));
        }

        void ValidateConfig(const RateQuoteRiskProvenanceConfig_& config, const Vector_<RateQuoteRiskRange_>& parameterRanges) {
            REQUIRE(!config.calibrationId_.empty(), "QUOTE_RISK_CALIBRATION_ID_EMPTY");
            REQUIRE(config.componentKeyByParameterBlock_.size() == parameterRanges.size(), "QUOTE_RISK_PARAMETER_BLOCK_BINDINGS_INCOMPLETE");
            std::set<String_> components;
            for (const auto& range : parameterRanges) {
                const auto binding = config.componentKeyByParameterBlock_.find(range.blockKey_);
                REQUIRE(binding != config.componentKeyByParameterBlock_.end() && !binding->second.empty(),
                        "QUOTE_RISK_PARAMETER_BLOCK_BINDINGS_INCOMPLETE");
                REQUIRE(components.insert(binding->second).second, "QUOTE_RISK_PARAMETER_BLOCK_BINDING_DUPLICATE");
            }
        }

        String_ AvailabilityReason(const CurveSolveMode_& solveMode, bool inverseRequested, const Matrix_<>& inverse) {
            if (!inverseRequested)
                return "QUOTE_RISK_INVERSE_NOT_REQUESTED";
            if (solveMode != CurveSolveMode_::Value_::EXACT)
                return "QUOTE_RISK_NOT_AVAILABLE_FOR_SOLVE_MODE";
            if (inverse.Empty())
                return "QUOTE_RISK_EFFECTIVE_INVERSE_UNAVAILABLE";
            return String_();
        }

        CurveCalibrationSpec_ NormalizeSingleSpec(const CurveCalibrationSpec_& spec) {
            CurveCalibrationSpec_ result = spec;
            result.instruments_ = OrderInstruments(spec.instruments_);
            result.knotDates_ = BuildCurveCalibrationKnots(spec.today_, result.instruments_, spec.knotDates_, spec.knotPolicy_);
            result.knotPolicy_ = CurveKnotPolicy_::Value_::INPUT;
            return result;
        }

        void ValidateJointResultShape(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result, int residuals) {
            REQUIRE(std::isfinite(spec.tolerance_) && spec.tolerance_ > 0.0, "QUOTE_RISK_TOLERANCE_INVALID");
            REQUIRE(result.domesticCurveBlock_, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            REQUIRE(result.foreignCurveBlock_, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            REQUIRE(result.basisCurve_, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            REQUIRE(result.converged_, "QUOTE_RISK_CALIBRATION_RESULT_NOT_CONVERGED");
            REQUIRE(static_cast<int>(result.marketRates_.size()) == residuals, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.modelRates_.size()) == residuals, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(static_cast<int>(result.residuals_.size()) == residuals, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateFiniteVector(result.marketRates_, "QUOTE_RISK_MARKET_RATES");
            ValidateFiniteVector(result.modelRates_, "QUOTE_RISK_MODEL_RATES");
            ValidateFiniteVector(result.residuals_, "QUOTE_RISK_RESIDUALS");
        }

        void ValidateJointApproximateFlags(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result) {
            const bool approximate = spec.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE;
            REQUIRE(result.usedApproximateFit_ == approximate, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.xccyDiagnostics_.usedApproximateFit_ == approximate, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            for (const auto& diagnostics : result.domesticDiagnostics_)
                REQUIRE(diagnostics.usedApproximateFit_ == approximate, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            for (const auto& diagnostics : result.foreignDiagnostics_)
                REQUIRE(diagnostics.usedApproximateFit_ == approximate, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateJointFxForwardCurve(const JointXccyCalibrationSpec_& spec, const JointXccyCalibrationResult_& result) {
            REQUIRE(result.fxForwardCurve_.pair_ == spec.pair_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.fxForwardCurve_.dates_ == spec.basis_.knotDates_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.fxForwardCurve_.forwards_.size() == spec.basis_.knotDates_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateFiniteVector(result.fxForwardCurve_.forwards_, "QUOTE_RISK_FX_FORWARDS");
            if (spec.fixings_)
                REQUIRE(Jcs(FixingsJson(result.fixings_)) == Jcs(FixingsJson(spec.fixings_)), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateXccyMarketHeader(const CrossCurrencyMarket_& xccy,
                                      const DateTime_& valuationTime,
                                      const CurrencyPair_& pair,
                                      const Ccy_& collateralCurrency,
                                      double fxSpot,
                                      const char* error) {
            REQUIRE(xccy.ValuationTime() == valuationTime, error);
            REQUIRE(xccy.DomesticCcy() == pair.domestic_, error);
            REQUIRE(xccy.ForeignCcy() == pair.foreign_, error);
            REQUIRE(xccy.CollateralCurrency() == collateralCurrency, error);
            REQUIRE(xccy.FxSpot() == fxSpot, error);
            REQUIRE(xccy.BasisCurve(), error);
        }

        void ValidateJointBoundMarket(const JointXccyCalibrationResult_& result, const CrossCurrencyMarket_& xccy) {
            REQUIRE(Jcs(CurveBlockJson(xccy.DomesticBlock())) == Jcs(CurveBlockJson(*result.domesticCurveBlock_)),
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(CurveBlockJson(xccy.ForeignBlock())) == Jcs(CurveBlockJson(*result.foreignCurveBlock_)),
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(StorableJson(*xccy.BasisCurve())) == Jcs(StorableJson(*result.basisCurve_)), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(FixingsJson(xccy.Fixings())) == Jcs(FixingsJson(result.fixings_)), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
        }

        void ValidateJointBoundComponents(const JointXccyCalibrationSpec_& spec,
                                          const JointXccyCalibrationResult_& result,
                                          const RateQuoteRiskAxis_& axis,
                                          const RatePricingMarket_& market,
                                          const CrossCurrencyMarket_& xccy,
                                          const RateQuoteRiskProvenanceConfig_& config) {
            for (const auto& range : axis.parameterRanges_) {
                const DiscountCurve_& solvedCurve =
                    JointCurveForParameterBlock(range.blockKey_, spec, *result.domesticCurveBlock_, *result.foreignCurveBlock_, *result.basisCurve_);
                const DiscountCurve_& routedCurve =
                    JointCurveForParameterBlock(range.blockKey_, spec, xccy.DomesticBlock(), xccy.ForeignBlock(), *xccy.BasisCurve());
                const String_& component = config.componentKeyByParameterBlock_.at(range.blockKey_);
                const auto found = market.curveComponents_.find(component);
                REQUIRE(found != market.curveComponents_.end(), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISSING");
                REQUIRE(found->second, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISSING");
                REQUIRE(Jcs(StorableJson(*found->second)) == Jcs(StorableJson(solvedCurve)), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
                REQUIRE(found->second.get() == &routedCurve, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            }
        }

        void ValidateJointPairing(const JointXccyCalibrationSpec_& spec,
                                  const JointXccyCalibrationResult_& result,
                                  const JointXccyCalibrationOptions_& options,
                                  const RateQuoteRiskAxis_& axis,
                                  const RatePricingMarket_& market,
                                  const RateQuoteRiskProvenanceConfig_& config) {
            const int parameters = static_cast<int>(axis.parameters_.size());
            const int residuals = static_cast<int>(axis.quotes_.size());
            ValidateJointResultShape(spec, result, residuals);
            ValidateJointResultTopology(spec, result);
            ValidateJointApproximateFlags(spec, result);
            const bool approximate = spec.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE;
            ValidateEffectiveInverse(result.effJacobianInverse_, !options.computeEffJacobianInverse_ || approximate, parameters, residuals);
            ValidateJointFxForwardCurve(spec, result);

            ValidateConfig(config, axis.parameterRanges_);
            REQUIRE(market.valuationTime_ == spec.valuationTime_, "QUOTE_RISK_SPEC_MARKET_MISMATCH");
            REQUIRE(market.xccyMarket_, "QUOTE_RISK_SPEC_MARKET_MISMATCH");
            const auto& xccy = *market.xccyMarket_;
            ValidateXccyMarketHeader(xccy, spec.valuationTime_, spec.pair_, spec.collateralCurrency_, spec.fxSpot_,
                                     "QUOTE_RISK_SPEC_MARKET_MISMATCH");
            ValidateJointBoundMarket(result, xccy);
            ValidateJointBoundComponents(spec, result, axis, market, xccy, config);
        }

        const DiscountCurve_& StagedBasisCurve(const CrossCurrencyCalibrationSpec_& spec, const CrossCurrencyCalibrationResult_& result) {
            const auto found = result.basisCurves_.find(spec.basisPair_);
            REQUIRE(found != result.basisCurves_.end() && found->second, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
            REQUIRE(result.basisCurves_.size() == 1, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            return *found->second;
        }

        String_ ExpectedStagedInverseAvailability(const CrossCurrencyCalibrationOptions_& options, bool approximate, const Matrix_<>& inverse) {
            if (!options.computeEffJacobianInverse_)
                return "not_requested";
            if (approximate)
                return "not_available_for_mode";
            return inverse.Empty() ? "not_available_for_mapping" : "available";
        }

        void ValidateStagedInverseMetadata(const CrossCurrencyCalibrationDiagnostics_& diagnostics,
                                           const CrossCurrencyCalibrationOptions_& options,
                                           bool approximate) {
            const String_ expected = ExpectedStagedInverseAvailability(options, approximate, diagnostics.effJacobianInverse_);
            REQUIRE(diagnostics.effJacobianInverseAvailability_ == expected, "QUOTE_RISK_EFFECTIVE_INVERSE_AVAILABILITY_MISMATCH");
            REQUIRE(diagnostics.effJacobianInverseScaling_ == "solver_scaled", "QUOTE_RISK_EFFECTIVE_INVERSE_SCALING_MISMATCH");
            REQUIRE((expected == "available") == !diagnostics.effJacobianInverse_.Empty(), "QUOTE_RISK_EFFECTIVE_INVERSE_AVAILABILITY_MISMATCH");
        }

        void ValidateStagedDiagnostics(const CrossCurrencyCalibrationSpec_& spec,
                                       const CrossCurrencyCalibrationResult_& result,
                                       const CrossCurrencyCalibrationOptions_& options,
                                       const RateQuoteRiskAxis_& axis) {
            const bool approximate = spec.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE;
            REQUIRE(result.diagnostics_.usedApproximateFit_ == approximate, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.diagnostics_.residualTolerance_ == spec.tolerance_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateFiniteVector(result.diagnostics_.marketRates_, "QUOTE_RISK_MARKET_RATES");
            ValidateFiniteVector(result.diagnostics_.modelRates_, "QUOTE_RISK_MODEL_RATES");
            ValidateFiniteVector(result.diagnostics_.residuals_, "QUOTE_RISK_RESIDUALS");
            ValidateStagedInverseMetadata(result.diagnostics_, options, approximate);
            ValidateEffectiveInverse(result.diagnostics_.effJacobianInverse_, !options.computeEffJacobianInverse_ || approximate,
                                     static_cast<int>(axis.parameters_.size()), static_cast<int>(axis.quotes_.size()));
        }

        void ValidateStagedFxForwardCurve(const CrossCurrencyCalibrationSpec_& spec, const CrossCurrencyCalibrationResult_& result) {
            REQUIRE(result.fxForwardCurve_.pair_ == spec.basisPair_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.fxForwardCurve_.dates_ == spec.knotDates_, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(result.fxForwardCurve_.forwards_.size() == spec.knotDates_.size(), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            ValidateFiniteVector(result.fxForwardCurve_.forwards_, "QUOTE_RISK_FX_FORWARDS");
        }

        void ValidateStagedResultMarket(const CrossCurrencyCalibrationSpec_& spec,
                                        const CrossCurrencyCalibrationResult_& result,
                                        const DiscountCurve_& basis,
                                        const DateTime_& valuationTime,
                                        const Ccy_& collateralCurrency) {
            ValidateXccyMarketHeader(result.market_, valuationTime, spec.basisPair_, collateralCurrency, spec.fxSpot_,
                                     "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(Jcs(CurveBlockJson(result.market_.DomesticBlock())) == Jcs(CurveBlockJson(*spec.domesticCurveBlock_)),
                    "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(Jcs(CurveBlockJson(result.market_.ForeignBlock())) == Jcs(CurveBlockJson(*spec.foreignCurveBlock_)),
                    "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            REQUIRE(Jcs(StorableJson(*result.market_.BasisCurve())) == Jcs(StorableJson(basis)), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            if (spec.fixings_)
                REQUIRE(Jcs(FixingsJson(result.market_.Fixings())) == Jcs(FixingsJson(spec.fixings_)), "QUOTE_RISK_SPEC_RESULT_MISMATCH");
        }

        void ValidateStagedBoundMarket(const CrossCurrencyCalibrationSpec_& spec,
                                       const CrossCurrencyCalibrationResult_& result,
                                       const DiscountCurve_& basis,
                                       const DateTime_& valuationTime,
                                       const Ccy_& collateralCurrency,
                                       const CrossCurrencyMarket_& xccy) {
            ValidateXccyMarketHeader(xccy, valuationTime, spec.basisPair_, collateralCurrency, spec.fxSpot_,
                                     "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(CurveBlockJson(xccy.DomesticBlock())) == Jcs(CurveBlockJson(*spec.domesticCurveBlock_)),
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(CurveBlockJson(xccy.ForeignBlock())) == Jcs(CurveBlockJson(*spec.foreignCurveBlock_)),
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(StorableJson(*xccy.BasisCurve())) == Jcs(StorableJson(basis)), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(Jcs(FixingsJson(xccy.Fixings())) == Jcs(FixingsJson(result.market_.Fixings())), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
        }

        void ValidateStagedBoundComponent(const RateQuoteRiskAxis_& axis,
                                          const RatePricingMarket_& market,
                                          const RateQuoteRiskProvenanceConfig_& config,
                                          const DiscountCurve_& basis) {
            const String_& component = config.componentKeyByParameterBlock_.at(axis.parameterRanges_.front().blockKey_);
            const auto found = market.curveComponents_.find(component);
            REQUIRE(found != market.curveComponents_.end(), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISSING");
            REQUIRE(found->second, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISSING");
            REQUIRE(Jcs(StorableJson(*found->second)) == Jcs(StorableJson(basis)), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            REQUIRE(found->second.get() == market.xccyMarket_->BasisCurve(), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
        }

        void ValidateStagedPairing(const CrossCurrencyCalibrationSpec_& spec,
                                   const CrossCurrencyCalibrationResult_& result,
                                   const CrossCurrencyCalibrationOptions_& options,
                                   const RateQuoteRiskAxis_& axis,
                                   const RatePricingMarket_& market,
                                   const RateQuoteRiskProvenanceConfig_& config) {
            REQUIRE(std::isfinite(spec.tolerance_) && spec.tolerance_ > 0.0, "QUOTE_RISK_TOLERANCE_INVALID");
            REQUIRE(spec.domesticCurveBlock_, "QUOTE_RISK_SPEC_CURVE_EMPTY");
            REQUIRE(spec.foreignCurveBlock_, "QUOTE_RISK_SPEC_CURVE_EMPTY");
            const DiscountCurve_& basis = StagedBasisCurve(spec, result);
            ValidateUnlayeredSolvedCurve(basis, StagedBasisDefinition(spec));
            const DateTime_ valuationTime = StagedValuationTime(spec);
            const Ccy_ collateralCurrency = StagedCollateralCurrency(spec);
            ValidateStagedDiagnostics(spec, result, options, axis);
            ValidateStagedFxForwardCurve(spec, result);
            ValidateStagedResultMarket(spec, result, basis, valuationTime, collateralCurrency);

            ValidateConfig(config, axis.parameterRanges_);
            REQUIRE(market.valuationTime_ == valuationTime, "QUOTE_RISK_SPEC_MARKET_MISMATCH");
            REQUIRE(market.xccyMarket_, "QUOTE_RISK_SPEC_MARKET_MISMATCH");
            const auto& xccy = *market.xccyMarket_;
            ValidateStagedBoundMarket(spec, result, basis, valuationTime, collateralCurrency, xccy);
            ValidateStagedBoundComponent(axis, market, config, basis);
        }

        RateQuoteRiskAxis_ SingleAxis(const CurveCalibrationSpec_& spec, const CurveCalibrationResult_& result) {
            const ExecutionSingleKnotIdentity_ identity = InspectCurveCalibrationExecutionIdentity(spec);
            RateQuoteRiskAxis_ axis;
            axis.scheme_ = RateQuoteRiskAxisFingerprintScheme();
            axis.parameterRanges_.push_back({spec.curveName_, 0, static_cast<int>(identity.freeParameters_.size())});
            axis.residualRanges_.push_back({spec.curveName_, 0, static_cast<int>(spec.instruments_.size())});
            for (int i = 0; i < static_cast<int>(identity.freeParameters_.size()); ++i) {
                const auto& parameter = identity.freeParameters_[i];
                axis.parameters_.push_back({spec.curveName_, i, i, parameter.date_, parameter.component_});
            }
            for (int i = 0; i < static_cast<int>(result.diagnostics_.instrumentNames_.size()); ++i)
                axis.quotes_.push_back({spec.curveName_, i, i, result.diagnostics_.instrumentNames_[i], "DECIMAL_QUOTE"});
            axis.fingerprint_ = Fingerprint(AxisJson("SINGLE_CURVE", axis));
            return axis;
        }

        Json_ BindingsJson(const std::map<String_, String_>& bindings) {
            Json_ result = Json_::Array();
            for (const auto& binding : bindings) {
                Json_ entry = Json_::Object();
                entry.object_["componentKey"] = Json_::String(binding.second);
                entry.object_["parameterBlock"] = Json_::String(binding.first);
                result.array_.push_back(std::move(entry));
            }
            return result;
        }

        Json_ StateRecord(const String_& kind,
                          const RateQuoteRiskAxis_& axis,
                          const std::map<String_, String_>& bindings,
                          const RatePricingMarket_& market,
                          Json_ options,
                          Json_ calibrationResult,
                          const String_& reason,
                          Json_ spec,
                          const Matrix_<>& effectiveInverse,
                          double tolerance,
                          const String_& scheme) {
            Json_ state = Json_::Object();
            state.object_["axisFingerprint"] = Json_::String(axis.fingerprint_);
            state.object_["bindings"] = BindingsJson(bindings);
            state.object_["effectiveInverse"] = MatrixJson(effectiveInverse);
            state.object_["effectiveInverseScaling"] = Json_::String("solver_scaled");
            state.object_["kind"] = Json_::String(kind);
            state.object_["market"] = MarketJson(market, bindings);
            state.object_["options"] = std::move(options);
            state.object_["parameterRanges"] = RangesJson(axis.parameterRanges_);
            state.object_["reason"] = Json_::String(reason);
            state.object_["residualRanges"] = RangesJson(axis.residualRanges_);
            state.object_["result"] = std::move(calibrationResult);
            state.object_["scheme"] = Json_::String(scheme);
            state.object_["spec"] = std::move(spec);
            state.object_["tolerance"] = Json_::Number(tolerance);
            return state;
        }

        JointCalibrationInternal::CurveCollectionSpec_ GenericCollection(const JointMultiCurveCalibrationSpec_& spec) {
            JointCalibrationInternal::CurveCollectionSpec_ result;
            result.today_ = spec.today_;
            result.ccy_ = spec.ccy_;
            result.liborBasis_ = spec.liborBasis_;
            result.curves_ = &spec.curves_;
            return result;
        }

        void ValidateGenericRange(const JointCurveCalibrationRange_& range, int block, int offset, int size) {
            REQUIRE(range.curveIndex_ == block && range.offset_ == offset && range.size_ == size, "QUOTE_RISK_PARAMETER_RANGE_SPEC_MISMATCH");
        }

        void ValidateGenericResidualOrdinals(const JointCurveDeclaration_& declaration,
                                             const JointCurveCalibrationDiagnostics_& diagnostics,
                                             const JointCalibrationInternal::CurveSlot_& slot,
                                             const Vector_<int>& ordinals) {
            std::set<int> covered;
            for (int ordinal = 0; ordinal < slot.nInstruments_; ++ordinal) {
                const int original = ordinals[slot.residualOffset_ + ordinal];
                REQUIRE(original >= 0 && original < slot.nInstruments_ && covered.insert(original).second, "QUOTE_RISK_RESIDUAL_ORDINAL_INVALID");
                const auto& instrument = declaration.instruments_[original];
                REQUIRE(instrument == slot.instruments_[ordinal], "QUOTE_RISK_RESIDUAL_ORDINAL_INVALID");
                REQUIRE(diagnostics.instrumentNames_[ordinal] == instrument->Name() && diagnostics.marketRates_[ordinal] == instrument->MarketRate(),
                        "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            }
        }

        RateQuoteRiskAxis_ GenericJointAxis(const JointMultiCurveCalibrationSpec_& spec, const JointMultiCurveCalibrationResult_& result) {
            const auto slots = JointCalibrationInternal::ValidateAndBuildSlots(GenericCollection(spec));
            REQUIRE(result.diagnostics_.size() == slots.size() && result.parameterRanges_.size() == slots.size() &&
                        result.residualRanges_.size() == slots.size(),
                    "QUOTE_RISK_SPEC_RESULT_MISMATCH");
            const int residualCount = slots.back().residualOffset_ + slots.back().nInstruments_;
            REQUIRE(static_cast<int>(result.residualInstrumentOrdinals_.size()) == residualCount, "QUOTE_RISK_RESIDUAL_ORDINAL_INVALID");
            RateQuoteRiskAxis_ axis;
            axis.scheme_ = JOINT_AXIS_SCHEME;
            for (const auto& slot : slots) {
                const int index = slot.curveIndex_;
                const auto& declaration = spec.curves_[index];
                const auto& diagnostics = result.diagnostics_[index];
                ValidateGenericRange(result.parameterRanges_[index], index, slot.paramOffset_, slot.nParams_);
                ValidateGenericRange(result.residualRanges_[index], index, slot.residualOffset_, slot.nInstruments_);
                ValidateJointAxisCurveDiagnostics(declaration, diagnostics);
                REQUIRE(diagnostics.curveIndex_ == index, "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                REQUIRE(diagnostics.usedApproximateFit_ == (spec.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE),
                        "QUOTE_RISK_SPEC_RESULT_MISMATCH");
                ValidateGenericResidualOrdinals(declaration, diagnostics, slot, result.residualInstrumentOrdinals_);
                const String_ key = "curve:" + String::FromInt(index);
                axis.parameterRanges_.push_back({key, slot.paramOffset_, slot.nParams_});
                axis.residualRanges_.push_back({key, slot.residualOffset_, slot.nInstruments_});
                AppendAxisParameters(key, slot.paramOffset_, DescribeCurveFreeParameters(slot.definition_), &axis);
                AppendAxisQuotes(key, slot.residualOffset_, diagnostics.instrumentNames_, &axis);
            }
            Json_ record = AxisJson("JOINT_MULTI_CURVE", axis);
            Json_ ordinals = Json_::Array();
            for (int ordinal : result.residualInstrumentOrdinals_)
                ordinals.array_.push_back(Json_::Number(ordinal));
            record.object_["originalInstrumentOrdinals"] = std::move(ordinals);
            axis.fingerprint_ = Fingerprint(record);
            return axis;
        }

        Json_ GenericJointSpecJson(const JointMultiCurveCalibrationSpec_& spec) {
            Json_ result = Json_::Object();
            result.object_["today"] = DateJson(spec.today_);
            result.object_["currency"] = Json_::String(spec.ccy_);
            result.object_["liborBasis"] = Json_::String(spec.liborBasis_.String());
            result.object_["tolerance"] = Json_::Number(spec.tolerance_);
            result.object_["fitTolerance"] = Json_::Number(spec.fitTolerance_);
            result.object_["smoothingWeight"] = Json_::Number(spec.smoothingWeight_);
            result.object_["initialGuess"] = Json_::Number(spec.initialGuess_);
            result.object_["maxEvaluations"] = Json_::Number(spec.maxEvaluations_);
            result.object_["maxRestarts"] = Json_::Number(spec.maxRestarts_);
            result.object_["solveMode"] = Json_::String(spec.solveMode_.String());
            Json_ declarations = Json_::Array();
            for (const auto& declaration : spec.curves_)
                declarations.array_.push_back(JointDeclarationJson(declaration));
            result.object_["curves"] = std::move(declarations);
            return result;
        }

        Json_ GenericJointOptionsJson(const JointMultiCurveCalibrationOptions_& options) {
            Json_ result = Json_::Object();
            result.object_["jacobianMode"] = Json_::String(options.jacobianMode_.String());
            result.object_["computeJacobianAtSolution"] = Json_::Boolean(options.computeJacobianAtSolution_);
            result.object_["computeEffJacobianInverse"] = Json_::Boolean(options.computeEffJacobianInverse_);
            return result;
        }

        Json_ GenericJointResultJson(const JointMultiCurveCalibrationSpec_& spec, const JointMultiCurveCalibrationResult_& result) {
            Json_ record = Json_::Object();
            const CurveBlock_ block("joint", spec.ccy_, result.discountCurves_, result.forwardCurves_, spec.liborBasis_);
            record.object_["curves"] = CurveBlockJson(block);
            record.object_["jacobian"] = MatrixJson(result.jacobianAtSolution_);
            record.object_["effectiveInverse"] = MatrixJson(result.effJacobianInverse_);
            record.object_["effectiveInverseScaling"] = Json_::String(result.effJacobianInverseScaling_);
            record.object_["effectiveInverseAvailability"] = Json_::String(result.effJacobianInverseAvailability_);
            record.object_["jacobianModeUsed"] = Json_::String(result.jacobianModeUsed_);
            record.object_["effectiveInverseMapping"] = Json_::String(result.effJacobianInverseMapping_);
            record.object_["converged"] = Json_::Boolean(result.converged_);
            record.object_["maxAbsResidual"] = Json_::Number(result.jointMaxAbsResidual_);
            record.object_["rmsResidual"] = Json_::Number(result.jointRmsResidual_);
            record.object_["solverEvaluations"] = Json_::Number(result.solverEvaluations_);
            Json_ diagnostics = Json_::Array();
            for (const auto& item : result.diagnostics_)
                diagnostics.array_.push_back(JointDiagnosticsJson(item));
            record.object_["diagnostics"] = std::move(diagnostics);
            return record;
        }

        void ValidateGenericForwardJacobian(const JointMultiCurveCalibrationSpec_& spec,
                                            const JointMultiCurveCalibrationResult_& result,
                                            const JointMultiCurveCalibrationOptions_& options,
                                            const RateQuoteRiskAxis_& axis) {
            const bool expected =
                options.computeJacobianAtSolution_ && spec.solveMode_ == CurveSolveMode_::Value_::EXACT && result.jacobianModeUsed_ == "ANALYTIC";
            REQUIRE(expected ? result.jacobianAtSolution_.Rows() == static_cast<int>(axis.quotes_.size()) &&
                                   result.jacobianAtSolution_.Cols() == static_cast<int>(axis.parameters_.size())
                             : result.jacobianAtSolution_.Empty(),
                    "QUOTE_RISK_OPTIONS_RESULT_MISMATCH");
        }

        String_ GenericInverseAvailability(const JointMultiCurveCalibrationSpec_& spec,
                                           const JointMultiCurveCalibrationResult_& result,
                                           const JointMultiCurveCalibrationOptions_& options) {
            if (!options.computeEffJacobianInverse_)
                return "not_requested";
            if (spec.solveMode_ != CurveSolveMode_::Value_::EXACT)
                return "not_available_for_mode";
            return result.effJacobianInverse_.Empty() ? "not_available_for_mapping" : "available";
        }

        void ValidateGenericInverse(const JointMultiCurveCalibrationSpec_& spec,
                                    const JointMultiCurveCalibrationResult_& result,
                                    const JointMultiCurveCalibrationOptions_& options,
                                    const RateQuoteRiskAxis_& axis) {
            REQUIRE(result.converged_, "QUOTE_RISK_CALIBRATION_NOT_CONVERGED");
            REQUIRE(std::isfinite(spec.tolerance_) && spec.tolerance_ > 0.0, "QUOTE_RISK_TOLERANCE_INVALID");
            REQUIRE(result.effJacobianInverseScaling_ == "solver_scaled", "QUOTE_RISK_EFFECTIVE_INVERSE_SCALING_INVALID");
            REQUIRE(result.jacobianModeUsed_ == "ANALYTIC" || result.jacobianModeUsed_ == "BUMPED", "QUOTE_RISK_OPTIONS_RESULT_MISMATCH");
            if (options.jacobianMode_ == CurveJacobianMode_::Value_::BUMPED)
                REQUIRE(result.jacobianModeUsed_ == "BUMPED", "QUOTE_RISK_OPTIONS_RESULT_MISMATCH");
            ValidateGenericForwardJacobian(spec, result, options, axis);
            const bool chart = options.computeEffJacobianInverse_ && spec.solveMode_ == CurveSolveMode_::Value_::EXACT &&
                               axis.parameters_.size() > axis.quotes_.size();
            REQUIRE(result.effJacobianInverseMapping_ == (chart ? "initial_jacobian_chart" : "local_weighted"),
                    "QUOTE_RISK_EFFECTIVE_INVERSE_MAPPING_INVALID");
            const String_ expected = GenericInverseAvailability(spec, result, options);
            REQUIRE(result.effJacobianInverseAvailability_ == expected, "QUOTE_RISK_OPTIONS_RESULT_MISMATCH");
            ValidateEffectiveInverse(result.effJacobianInverse_, expected != "available", static_cast<int>(axis.parameters_.size()),
                                     static_cast<int>(axis.quotes_.size()));
        }

        void ValidateJointBaseChain(const DiscountCurve_* curve) {
            std::set<const DiscountCurve_*> visited;
            while (curve) {
                REQUIRE(visited.insert(curve).second, "QUOTE_RISK_CYCLIC_BASE_GRAPH");
                curve = RateCashflowPricingInternal::NodeSensitivityBase(*curve);
            }
        }

        template <class Key_>
        void ValidateGenericRoutedSlots(const std::map<Key_, Handle_<DiscountCurve_>>& solved,
                                        const std::map<Key_, Handle_<DiscountCurve_>>& routed) {
            for (const auto& [key, curve] : routed) {
                const auto expected = solved.find(key);
                if (expected != solved.end())
                    REQUIRE(curve.get() == expected->second.get(), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            }
        }

        void ValidateGenericXccyRouting(const JointMultiCurveCalibrationSpec_& spec,
                                        const JointMultiCurveCalibrationResult_& result,
                                        const RatePricingMarket_& market) {
            if (!market.xccyMarket_)
                return;
            for (const auto* block : {&market.xccyMarket_->DomesticBlock(), &market.xccyMarket_->ForeignBlock()})
                if (block->ccy_ == Ccy_(spec.ccy_)) {
                    ValidateGenericRoutedSlots(result.discountCurves_, block->DiscountCurves());
                    ValidateGenericRoutedSlots(result.forwardCurves_, block->ForwardCurves());
                }
        }

        void ValidateGenericBindings(const JointMultiCurveCalibrationSpec_& spec,
                                     const JointMultiCurveCalibrationResult_& result,
                                     const RatePricingMarket_& market,
                                     const RateQuoteRiskProvenanceConfig_& config,
                                     const RateQuoteRiskAxis_& axis) {
            ValidateConfig(config, axis.parameterRanges_);
            REQUIRE(market.valuationTime_.IsValid() && market.valuationTime_.Date() == spec.today_, "QUOTE_RISK_VALUATION_TIME_MISMATCH");
            for (const auto& [key, handle] : result.discountCurves_) {
                REQUIRE(handle, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
                ValidateJointBaseChain(handle.get());
            }
            for (const auto& [key, handle] : result.forwardCurves_) {
                REQUIRE(handle, "QUOTE_RISK_CALIBRATION_RESULT_CURVE_EMPTY");
                ValidateJointBaseChain(handle.get());
            }
            const CurveBlock_ block("joint", spec.ccy_, result.discountCurves_, result.forwardCurves_, spec.liborBasis_);
            const JointCurrencyCurveSpec_ currency{Ccy_(spec.ccy_), spec.liborBasis_, spec.curves_};
            ValidateJointCurveBlockTopology(currency, block, spec.today_);
            ValidateGenericXccyRouting(spec, result, market);
            for (int index = 0; index < static_cast<int>(spec.curves_.size()); ++index) {
                const auto& declaration = spec.curves_[index];
                const auto& curve = JointSlotCurve(declaration, block);
                const auto found = market.curveComponents_.find(config.componentKeyByParameterBlock_.at(axis.parameterRanges_[index].blockKey_));
                REQUIRE(found != market.curveComponents_.end() && found->second.get() == &curve, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");
            }
        }

        const DiscountCurve_* PassiveBase(const DiscountCurve_& curve) { return RateCashflowPricingInternal::NodeSensitivityBase(curve); }

        Json_ RegisteredCurveKeys(const DiscountCurve_* curve, const RatePricingMarket_& market) {
            Json_ result = Json_::Array();
            for (const auto& [key, handle] : market.curveComponents_)
                if (curve && handle.get() == curve)
                    result.array_.push_back(Json_::String(key));
            return result;
        }

        bool CurveReaches(const DiscountCurve_* curve, const DiscountCurve_* target) {
            std::set<const DiscountCurve_*> visited;
            while (curve) {
                if (curve == target)
                    return true;
                REQUIRE(visited.insert(curve).second, "QUOTE_RISK_CYCLIC_CURVE_GRAPH");
                curve = PassiveBase(*curve);
            }
            return false;
        }

        Json_ JointBlockRoutingJson(const CurveBlock_& block, const DiscountCurve_* target, const RatePricingMarket_& market) {
            Json_ routed = Json_::Object();
            for (const auto& [collateral, handle] : block.DiscountCurves())
                if (CurveReaches(handle.get(), target))
                    routed.object_["discount:" + std::string(collateral.String())] = RegisteredCurveKeys(handle.get(), market);
            for (const auto& [tenor, handle] : block.ForwardCurves())
                if (CurveReaches(handle.get(), target))
                    routed.object_["forward:" + std::string(tenor.String())] = RegisteredCurveKeys(handle.get(), market);
            return routed;
        }

        Json_ JointComponentRoutingJson(const String_& componentKey, const RatePricingMarket_& market) {
            Json_ result = Json_::Object();
            const auto* target = market.curveComponents_.at(componentKey).get();
            for (const auto& [key, curve] : market.curveComponents_)
                if (curve && CurveReaches(curve.get(), target))
                    result.object_[std::string(key.data(), key.size())] = RegisteredCurveKeys(PassiveBase(*curve), market);
            if (market.xccyMarket_) {
                result.object_["xccyDomestic"] = JointBlockRoutingJson(market.xccyMarket_->DomesticBlock(), target, market);
                result.object_["xccyForeign"] = JointBlockRoutingJson(market.xccyMarket_->ForeignBlock(), target, market);
            }
            return result;
        }

        Json_ JointRoutingJson(const RatePricingMarket_& market, const std::map<String_, String_>& bindings) {
            Json_ result = Json_::Object();
            for (const auto& [block, key] : bindings)
                result.object_[std::string(key.data(), key.size())] = JointComponentRoutingJson(key, market);
            return result;
        }

        RateQuoteRiskComponentState_
        ComponentState(const String_& componentKey, const DiscountCurve_& curve, const RatePricingMarket_& market, const String_& scheme) {
            if (ExactText(scheme, JOINT_STATE_SCHEME))
                ValidateJointBaseChain(&curve);
            Json_ record = Json_::Object();
            record.object_["componentKey"] = Json_::String(componentKey);
            record.object_["curve"] = StorableJson(curve);
            record.object_["fixings"] = FixingsJson(market.fixings_);
            record.object_["resultCurrency"] = Json_::String(market.resultCurrency_.String());
            record.object_["scheme"] = Json_::String(scheme);
            if (ExactText(scheme, JOINT_STATE_SCHEME))
                record.object_["jointRouting"] = JointComponentRoutingJson(componentKey, market);
            record.object_["valuationTime"] = DateTimeJson(market.valuationTime_);
            record.object_["xccyMarket"] = XccyMarketJson(market);
            return {componentKey, Fingerprint(record)};
        }
    } // namespace

    struct RateQuoteRiskProvenance_::Data_ {
        String_ kind_;
        bool available_ = false;
        String_ reason_;
        String_ calibrationId_;
        std::map<String_, String_> bindings_;
        RateQuoteRiskAxis_ axis_;
        RateQuoteRiskState_ state_;
        Matrix_<> effectiveInverse_;
        std::unique_ptr<const StagedMultiCurveCalibrationRecord_> stagedMapping_;
        double tolerance_ = 0.0;
        std::unique_ptr<const std::string> calibrationRecord_;
    };

    namespace {
        void FreezeStateRecord(const Json_& record, bool retain, RateQuoteRiskProvenance_::Data_* data) {
            auto canonical = Jcs(record);
            data->state_.fingerprint_ = FingerprintCanonical(canonical);
            if (retain)
                data->calibrationRecord_ = std::make_unique<const std::string>(std::move(canonical));
        }
    } // namespace

    RateQuoteRiskProvenance_::RateQuoteRiskProvenance_(const std::shared_ptr<const Data_>& data) : data_(data) {
        REQUIRE(data_, "QUOTE_RISK_PROVENANCE_DATA_EMPTY");
    }

    const String_& RateQuoteRiskProvenance_::Kind() const { return data_->kind_; }
    bool RateQuoteRiskProvenance_::Available() const { return data_->available_; }
    const String_& RateQuoteRiskProvenance_::Reason() const { return data_->reason_; }
    const String_& RateQuoteRiskProvenance_::CalibrationId() const { return data_->calibrationId_; }
    const std::map<String_, String_>& RateQuoteRiskProvenance_::ComponentKeyByParameterBlock() const { return data_->bindings_; }
    const RateQuoteRiskAxis_& RateQuoteRiskProvenance_::Axis() const { return data_->axis_; }
    const RateQuoteRiskState_& RateQuoteRiskProvenance_::State() const { return data_->state_; }
    const StagedMultiCurveCalibrationRecord_* RateQuoteRiskProvenance_::StagedMapping() const { return data_->stagedMapping_.get(); }
    const Matrix_<>& RateQuoteRiskProvenance_::EffectiveInverse() const {
        REQUIRE(!StagedMapping(), "QUOTE_RISK_DENSE_MAPPING_REQUIRED");
        return data_->effectiveInverse_;
    }
    double RateQuoteRiskProvenance_::Tolerance() const {
        REQUIRE(!StagedMapping(), "QUOTE_RISK_SINGLE_TOLERANCE_REQUIRED");
        return data_->tolerance_;
    }
    const std::string& RateQuoteRiskProvenance_::CalibrationRecord() const {
        static const std::string empty;
        return data_->calibrationRecord_ ? *data_->calibrationRecord_ : empty;
    }

    const String_& RateQuoteRiskAxisFingerprintScheme() {
        static const String_ result("dal.quote-risk-axis/1+jcs+sha256");
        return result;
    }

    const String_& RateQuoteRiskStateFingerprintScheme() {
        static const String_ result("dal.quote-risk-state/1+jcs+sha256");
        return result;
    }

    bool SupportsLiveQuoteRiskState(const RateQuoteRiskProvenance_& provenance) {
        const auto& expected = LiveStateScheme(provenance.Kind());
        return !ExactText(expected, "UNSUPPORTED_KIND") && ExactText(provenance.State().scheme_, expected);
    }

    void RequireLiveQuoteRiskState(const RateQuoteRiskProvenance_& provenance, const char* field) {
        REQUIRE(SupportsLiveQuoteRiskState(provenance), String_("QUOTE_RISK_STATE_SCHEME_NOT_SUPPORTED: field=") + field + "; expected=" +
                                                            LiveStateScheme(provenance.Kind()) + "; actual=" + provenance.State().scheme_);
    }

    RateQuoteRiskComponentState_ CurrentRateQuoteRiskComponentState(const String_& componentKey, const RatePricingMarket_& market) {
        return CurrentRateQuoteRiskComponentState(componentKey, market, BASE_STATE_SCHEME);
    }

    RateQuoteRiskComponentState_
    CurrentRateQuoteRiskComponentState(const String_& componentKey, const RatePricingMarket_& market, const String_& scheme) {
        REQUIRE(ExactText(scheme, BASE_STATE_SCHEME) || ExactText(scheme, JOINT_STATE_SCHEME),
                "QUOTE_RISK_STATE_SCHEME_NOT_SUPPORTED: field=current.scheme; expected=state/3 or state/4; actual=" + scheme);
        const auto found = market.curveComponents_.find(componentKey);
        if (found == market.curveComponents_.end() || !found->second)
            return {componentKey, String_()};
        if (ExactText(scheme, BASE_STATE_SCHEME))
            return ComponentState(componentKey, *found->second, market, scheme);
        try {
            return ComponentState(componentKey, *found->second, market, scheme);
        } catch (const std::exception&) {
            // Invalid live sources fail before a price or sweep, independently per provenance.
            return {componentKey, String_("INVALID")};
        }
    }

    namespace {
        void ValidateStagedAxisShape(const CurveCalibrationStageRecord_& stage, int baseWidth, int size) {
            const auto& block = stage.quoteRiskBlock_;
            REQUIRE(block && size > 0 && size == block->factor_.Solution().Rows() &&
                        stage.spec_.instruments_.size() == stage.freeParameters_.size() && stage.residualRowByInput_ == block->residualRowByInput_ &&
                        block->baseJacobian_.Cols() == baseWidth,
                    "QUOTE_RISK_PROVENANCE_AXIS_INVALID");
        }

        RateQuoteRiskAxis_ StagedMultiCurveAxis(const StagedMultiCurveCalibrationRecord_& record) {
            RateQuoteRiskAxis_ axis;
            axis.scheme_ = JOINT_AXIS_SCHEME;
            Json_ rows = Json_::Array();
            for (int s = 0; s < static_cast<int>(record.stages_.size()); ++s) {
                const auto& stage = record.stages_[s];
                const auto key = "stage:" + String::FromInt(s);
                const int offset = static_cast<int>(axis.parameters_.size());
                const int size = static_cast<int>(stage.freeParameters_.size());
                const int baseWidth = s == 0 ? 0 : axis.parameterRanges_.front().size_;
                ValidateStagedAxisShape(stage, baseWidth, size);
                axis.parameterRanges_.push_back({key, offset, size});
                axis.residualRanges_.push_back({key, offset, size});
                AppendAxisParameters(key, offset, stage.freeParameters_, &axis);
                Vector_<String_> names;
                for (const auto& instrument : stage.spec_.instruments_) {
                    REQUIRE(instrument, "QUOTE_RISK_EMPTY_CALIBRATION_INSTRUMENT");
                    names.push_back(instrument->Name());
                }
                AppendAxisQuotes(key, offset, names, &axis);
                for (int row : stage.quoteRiskBlock_->residualRowByInput_)
                    rows.array_.push_back(Json_::Number(row));
            }
            auto identity = AxisJson("STAGED_MULTI_CURVE", axis);
            identity.object_["residualRowsByInput"] = std::move(rows);
            if (record.mode_ == StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT)
                identity.object_["stagedMappingVersion"] = Json_::Number(2);
            axis.fingerprint_ = Fingerprint(identity);
            return axis;
        }

        void ValidateStagedBase(const CurveCalibrationStageRecord_& stage, const String_& key, const Handle_<DiscountCurve_>& expectedBase) {
            const auto& spec = stage.spec_;
            REQUIRE(spec.calibrateDiscountCurve_ == !expectedBase && spec.baseCurve_ == expectedBase &&
                        PassiveBase(*stage.curve_) == expectedBase.get(),
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH: " + key);
            if (expectedBase) {
                const auto route = spec.discountCurves_.find(spec.targetCollateral_);
                REQUIRE(route != spec.discountCurves_.end() && route->second == expectedBase && spec.ccy_ == expectedBase->ccy_.String(),
                        "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH: " + key);
            }
        }

        void ValidateStagedMarket(const CurveCalibrationStageRecord_& stage,
                                  const RatePricingMarket_& market,
                                  const String_& key,
                                  const Handle_<DiscountCurve_>& expectedBase) {
            const auto& spec = stage.spec_;
            const auto bound = market.curveComponents_.find(key);
            REQUIRE(stage.curve_ && bound != market.curveComponents_.end() && bound->second == stage.curve_,
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH: " + key);
            REQUIRE(market.valuationTime_.IsValid() && market.valuationTime_.Date() == spec.today_, "QUOTE_RISK_VALUATION_TIME_MISMATCH");
            ValidateStagedBase(stage, key, expectedBase);
            const auto definition = MakeCurveDefinition(spec.curveName_, spec.ccy_, spec.parameterization_, spec.logDfScheme_, spec.knotDates_,
                                                        spec.today_, spec.liborBasis_);
            ValidateSolvedCurveDefinition(*stage.curve_, definition);
            const auto parameters = DescribeCurveFreeParameters(definition);
            REQUIRE(InspectCurveParameters(*stage.curve_, spec.today_).passiveParameters_ == stage.solution_ &&
                        parameters.size() == stage.freeParameters_.size(),
                    "QUOTE_RISK_SPEC_RESULT_MISMATCH: " + key);
            for (size_t i = 0; i < parameters.size(); ++i)
                REQUIRE(parameters[i].date_ == stage.freeParameters_[i].date_ && parameters[i].component_ == stage.freeParameters_[i].component_,
                        "QUOTE_RISK_SPEC_RESULT_MISMATCH: " + key);
        }

        Json_ StagedMappingJson(const CurveCalibrationStageRecord_& stage) {
            Json_ entry = Json_::Object();
            entry.object_["spec"] = SingleSpecJson(stage.spec_);
            entry.object_["solution"] = DoubleVectorJson(stage.solution_);
            entry.object_["ownJacobianTranspose"] = MatrixJson(stage.quoteRiskBlock_->factor_.TransposedMatrix());
            entry.object_["baseJacobian"] = MatrixJson(stage.quoteRiskBlock_->baseJacobian_);
            return entry;
        }
    } // namespace

    RateQuoteRiskProvenance_ BuildStagedMultiCurveQuoteRiskProvenance(const StagedMultiCurveCalibrationRecord_& record,
                                                                      const RatePricingMarket_& boundMarket,
                                                                      const RateQuoteRiskProvenanceConfig_& config) {
        REQUIRE(!config.calibrationId_.empty(), "QUOTE_RISK_CALIBRATION_ID_EMPTY");
        auto data = std::make_shared<RateQuoteRiskProvenance_::Data_>();
        data->kind_ = "STAGED_MULTI_CURVE";
        data->state_.scheme_ = JOINT_STATE_SCHEME;
        data->calibrationId_ = config.calibrationId_;
        data->bindings_ = config.componentKeyByParameterBlock_;
        data->stagedMapping_ = std::make_unique<const StagedMultiCurveCalibrationRecord_>(record);
        Json_ state = Json_::Object();
        state.object_["kind"] = Json_::String(data->kind_);
        state.object_["scheme"] = Json_::String(data->state_.scheme_);
        if (record.mode_ == StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT)
            state.object_["stagedMappingVersion"] = Json_::Number(2);
        if (!record.unavailableReason_.empty()) {
            data->reason_ = record.unavailableStage_ + " " + record.unavailableReason_;
            state.object_["reason"] = Json_::String(data->reason_);
        } else {
            REQUIRE(AdmitsStagedCount(record), record.mode_ == StagedQuoteRiskMode_::Value_::TWO_STAGE
                                                   ? "QUOTE_RISK_STAGED_MAPPING_REQUIRES_TWO_STAGES"
                                                   : "QUOTE_RISK_STAGED_MAPPING_INVALID_STAGE_COUNT");
            record.RequireMatchingCapture();
            data->axis_ = StagedMultiCurveAxis(record);
            ValidateConfig(config, data->axis_.parameterRanges_);
            Json_ stages = Json_::Array();
            for (size_t i = 0; i < record.stages_.size(); ++i) {
                const auto& stage = record.stages_[i];
                const auto& key = data->bindings_.at(data->axis_.parameterRanges_[i].blockKey_);
                ValidateStagedMarket(stage, boundMarket, key, i == 0 ? Handle_<DiscountCurve_>() : record.stages_[0].curve_);
                data->state_.components_.push_back(ComponentState(key, *stage.curve_, boundMarket, data->state_.scheme_));
                stages.array_.push_back(StagedMappingJson(stage));
            }
            state.object_["axisFingerprint"] = Json_::String(data->axis_.fingerprint_);
            state.object_["bindings"] = BindingsJson(data->bindings_);
            state.object_["market"] = MarketJson(boundMarket, data->bindings_);
            state.object_["jointRouting"] = JointRoutingJson(boundMarket, data->bindings_);
            state.object_["stages"] = std::move(stages);
            data->available_ = true;
        }
        FreezeStateRecord(state, config.retainCalibrationRecord_, data.get());
        return RateQuoteRiskProvenance_(data);
    }

    RateQuoteRiskProvenance_ BuildJointMultiCurveQuoteRiskProvenance(const JointMultiCurveCalibrationSpec_& spec,
                                                                     const JointMultiCurveCalibrationResult_& result,
                                                                     const JointMultiCurveCalibrationOptions_& options,
                                                                     const RatePricingMarket_& boundMarket,
                                                                     const RateQuoteRiskProvenanceConfig_& config) {
        const Json_ specRecord = GenericJointSpecJson(spec);
        const auto axis = GenericJointAxis(spec, result);
        ValidateGenericInverse(spec, result, options, axis);
        ValidateGenericBindings(spec, result, boundMarket, config, axis);
        const CurveBlock_ block("joint", spec.ccy_, result.discountCurves_, result.forwardCurves_, spec.liborBasis_);
        for (const auto& declaration : spec.curves_)
            REQUIRE(PassiveBase(JointSlotCurve(declaration, block)) == ExpectedJointSlotBase(declaration, block).get(),
                    "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");

        auto data = std::make_shared<RateQuoteRiskProvenance_::Data_>();
        data->kind_ = "JOINT_MULTI_CURVE";
        data->reason_ = AvailabilityReason(spec.solveMode_, options.computeEffJacobianInverse_, result.effJacobianInverse_);
        if (options.computeEffJacobianInverse_ && result.effJacobianInverseAvailability_ == "not_available_for_mapping")
            data->reason_ = "QUOTE_RISK_EFFECTIVE_MAPPING_INVALID";
        data->available_ = data->reason_.empty();
        data->calibrationId_ = config.calibrationId_;
        data->bindings_ = config.componentKeyByParameterBlock_;
        data->axis_ = axis;
        data->state_.scheme_ = JOINT_STATE_SCHEME;
        for (const auto& range : axis.parameterRanges_) {
            const auto& key = data->bindings_.at(range.blockKey_);
            data->state_.components_.push_back(ComponentState(key, *boundMarket.curveComponents_.at(key), boundMarket, data->state_.scheme_));
        }
        data->tolerance_ = spec.tolerance_;
        if (data->available_)
            data->effectiveInverse_ = result.effJacobianInverse_;
        Json_ state =
            StateRecord(data->kind_, axis, data->bindings_, boundMarket, GenericJointOptionsJson(options), GenericJointResultJson(spec, result),
                        data->reason_, specRecord, result.effJacobianInverse_, data->tolerance_, data->state_.scheme_);
        state.object_["jointRouting"] = JointRoutingJson(boundMarket, data->bindings_);
        FreezeStateRecord(state, config.retainCalibrationRecord_, data.get());
        return RateQuoteRiskProvenance_(data);
    }

    RateQuoteRiskProvenance_ BuildSingleCurveQuoteRiskProvenance(const CurveCalibrationSpec_& spec,
                                                                 const CurveCalibrationResult_& result,
                                                                 const CurveCalibrationOptions_& options,
                                                                 const RatePricingMarket_& boundMarket,
                                                                 const RateQuoteRiskProvenanceConfig_& config) {
        const CurveCalibrationSpec_ normalizedSpec = NormalizeSingleSpec(spec);
        REQUIRE(std::isfinite(normalizedSpec.tolerance_) && normalizedSpec.tolerance_ > 0.0, "QUOTE_RISK_TOLERANCE_INVALID");
        const RateQuoteRiskAxis_ axis = SingleAxis(normalizedSpec, result);
        ValidateConfig(config, axis.parameterRanges_);
        ValidateSinglePairing(normalizedSpec, result, options, static_cast<int>(axis.parameters_.size()));
        REQUIRE(boundMarket.valuationTime_.Date() == normalizedSpec.today_, "QUOTE_RISK_SPEC_MARKET_MISMATCH");

        const String_ componentKey = config.componentKeyByParameterBlock_.at(normalizedSpec.curveName_);
        const auto bound = boundMarket.curveComponents_.find(componentKey);
        REQUIRE(bound != boundMarket.curveComponents_.end() && bound->second, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISSING");
        REQUIRE(Jcs(StorableJson(*bound->second)) == Jcs(StorableJson(*result.curve_)), "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH");

        auto data = std::make_shared<RateQuoteRiskProvenance_::Data_>();
        data->kind_ = "SINGLE_CURVE";
        data->reason_ = AvailabilityReason(normalizedSpec.solveMode_, options.computeEffJacobianInverse_, result.diagnostics_.effJacobianInverse_);
        data->available_ = data->reason_.empty();
        data->calibrationId_ = config.calibrationId_;
        data->bindings_ = config.componentKeyByParameterBlock_;
        data->axis_ = axis;
        data->state_.scheme_ = BASE_STATE_SCHEME;
        data->state_.components_.push_back(ComponentState(componentKey, *bound->second, boundMarket, data->state_.scheme_));
        data->tolerance_ = normalizedSpec.tolerance_;
        if (data->available_)
            data->effectiveInverse_ = result.diagnostics_.effJacobianInverse_;

        FreezeStateRecord(StateRecord(data->kind_, data->axis_, data->bindings_, boundMarket, SingleOptionsJson(options), SingleResultJson(result),
                                      data->reason_, SingleSpecJson(normalizedSpec), result.diagnostics_.effJacobianInverse_, data->tolerance_,
                                      data->state_.scheme_),
                          config.retainCalibrationRecord_, data.get());
        return RateQuoteRiskProvenance_(data);
    }

    RateQuoteRiskProvenance_ BuildJointXccyQuoteRiskProvenance(const JointXccyCalibrationSpec_& spec,
                                                               const JointXccyCalibrationResult_& result,
                                                               const JointXccyCalibrationOptions_& options,
                                                               const RatePricingMarket_& boundMarket,
                                                               const RateQuoteRiskProvenanceConfig_& config) {
        const RateQuoteRiskAxis_ axis = JointAxis(spec, result);
        ValidateJointPairing(spec, result, options, axis, boundMarket, config);

        auto data = std::make_shared<RateQuoteRiskProvenance_::Data_>();
        data->kind_ = "JOINT_XCCY";
        data->reason_ = AvailabilityReason(spec.solveMode_, options.computeEffJacobianInverse_, result.effJacobianInverse_);
        data->available_ = data->reason_.empty();
        data->calibrationId_ = config.calibrationId_;
        data->bindings_ = config.componentKeyByParameterBlock_;
        data->axis_ = axis;
        data->state_.scheme_ = BASE_STATE_SCHEME;
        for (const auto& range : axis.parameterRanges_) {
            const String_& component = data->bindings_.at(range.blockKey_);
            data->state_.components_.push_back(
                ComponentState(component, *boundMarket.curveComponents_.at(component), boundMarket, data->state_.scheme_));
        }
        data->tolerance_ = spec.tolerance_;
        if (data->available_)
            data->effectiveInverse_ = result.effJacobianInverse_;

        FreezeStateRecord(StateRecord(data->kind_, data->axis_, data->bindings_, boundMarket, JointOptionsJson(options), JointResultJson(result),
                                      data->reason_, JointSpecJson(spec), result.effJacobianInverse_, data->tolerance_, data->state_.scheme_),
                          config.retainCalibrationRecord_, data.get());
        return RateQuoteRiskProvenance_(data);
    }

    RateQuoteRiskProvenance_ BuildStagedXccyBasisQuoteRiskProvenance(const CrossCurrencyCalibrationSpec_& spec,
                                                                     const CrossCurrencyCalibrationResult_& result,
                                                                     const CrossCurrencyCalibrationOptions_& options,
                                                                     const RatePricingMarket_& boundMarket,
                                                                     const RateQuoteRiskProvenanceConfig_& config) {
        const RateQuoteRiskAxis_ axis = StagedAxis(spec, result);
        ValidateStagedPairing(spec, result, options, axis, boundMarket, config);

        auto data = std::make_shared<RateQuoteRiskProvenance_::Data_>();
        data->kind_ = "STAGED_XCCY_BASIS";
        data->reason_ = AvailabilityReason(spec.solveMode_, options.computeEffJacobianInverse_, result.diagnostics_.effJacobianInverse_);
        data->available_ = data->reason_.empty();
        data->calibrationId_ = config.calibrationId_;
        data->bindings_ = config.componentKeyByParameterBlock_;
        data->axis_ = axis;
        data->state_.scheme_ = BASE_STATE_SCHEME;
        const String_& component = data->bindings_.at(axis.parameterRanges_.front().blockKey_);
        data->state_.components_.push_back(ComponentState(component, *boundMarket.curveComponents_.at(component), boundMarket, data->state_.scheme_));
        data->tolerance_ = spec.tolerance_;
        if (data->available_)
            data->effectiveInverse_ = result.diagnostics_.effJacobianInverse_;

        FreezeStateRecord(StateRecord(data->kind_, data->axis_, data->bindings_, boundMarket, StagedOptionsJson(options), StagedResultJson(result),
                                      data->reason_, StagedSpecJson(spec), result.diagnostics_.effJacobianInverse_, data->tolerance_,
                                      data->state_.scheme_),
                          config.retainCalibrationRecord_, data.get());
        return RateQuoteRiskProvenance_(data);
    }
} // namespace Dal
