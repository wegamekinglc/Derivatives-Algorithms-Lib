#include <dal/platform/platform.hpp>

#include <map>
#include <mutex>
#include <set>

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/compoundedois_internal.hpp>
#include <dal/curve/compoundedoisscript_internal.hpp>
#include <dal/curve/curveinstrumentcalibration.hpp>
#include <dal/curve/curveinstrumentcontext_internal.hpp>
#include <dal/curve/curveinstrumentevaluation_internal.hpp>
#include <dal/curve/curvenativepartials_internal.hpp>
#include <dal/storage/json.hpp>
#include <dal/storage/legacyidentity_internal.hpp>

namespace Dal {
    using namespace CalibrationInternal;
    namespace CurveInstrumentInternal {
        CurveCalibrationSpec_ NativeGeometry(const CurveInstrumentCalibrationSpec_& spec) {
            const auto& g = spec.geometry_;
            CurveCalibrationSpec_ result;
            result.today_ = g.today_;
            result.ccy_ = g.ccy_;
            result.curveName_ = g.curveName_;
            result.knotDates_ = g.knotDates_;
            result.parameterization_ = g.parameterization_;
            result.logDfScheme_ = g.logDfScheme_;
            result.baseCurve_ = g.baseCurve_;
            result.targetCollateral_ = g.targetCollateral_;
            result.targetTenor_ = g.targetTenor_;
            result.calibrateDiscountCurve_ = g.calibrateDiscountCurve_;
            result.liborBasis_ = g.liborBasis_;
            result.discountCurves_ = spec.market_.discountCurves_;
            result.forwardCurves_ = spec.market_.forwardCurves_;
            result.initialGuess_ = spec.solver_.initialGuess_;
            result.initialGuessPerNode_ = spec.solver_.initialGuessPerNode_;
            return result;
        }
    } // namespace CurveInstrumentInternal
    namespace {
        using CurveInstrumentInternal::NativeGeometry;
        CurveDefinition_ Definition(const CurveInstrumentCalibrationSpec_& spec) {
            const auto& g = spec.geometry_;
            return MakeCurveDefinition(g.curveName_, g.ccy_, g.parameterization_, g.logDfScheme_, g.knotDates_, g.today_, g.liborBasis_);
        }
        CurveInstrumentCalibrationSpec_ ResolveKnots(CurveInstrumentCalibrationSpec_ spec) {
            auto& g = spec.geometry_;
            Token(g.knotPolicy_, "InvalidCalibrationPlan", "/geometry/knot_policy");
            if (g.parameterization_ == CurveParameterization_::Value_::LOG_DISCOUNT)
                Check(!g.knotDates_.empty() && g.knotDates_.front() == g.today_, "InvalidCalibrationPlan", "/geometry/knot_dates/0",
                      "explicit LOG_DISCOUNT anchor equal to today");
            if (g.knotPolicy_ != CurveKnotPolicy_::Value_::INPUT) {
                std::set<Date_> dates;
                if (g.knotPolicy_ == CurveKnotPolicy_::Value_::AUGMENTED)
                    dates.insert(g.knotDates_.begin(), g.knotDates_.end());
                if (g.parameterization_ == CurveParameterization_::Value_::LOG_DISCOUNT)
                    dates.insert(g.today_);
                for (const auto& observation : spec.observations_) {
                    const auto& pillar = observation->Instrument()->Pillar();
                    Check(pillar && *pillar > g.today_, "InvalidCalibrationPlan", "/instrument/pillar", "future pillar for observation knot policy");
                    dates.insert(*pillar);
                }
                g.knotDates_ = Vector_<Date_>(dates.begin(), dates.end());
            }
            g.knotPolicy_ = CurveKnotPolicy_::Value_::INPUT;
            return spec;
        }
        CalibrationDiagnostic_ RowDiagnostic(const CalibrationObservation_& row, CalibrationStage_ stage, CalibrationDiagnostic_ d = {}) {
            d.stage_ = stage;
            d.observationId_ = row.Id();
            d.instrumentId_ = row.Instrument()->Id();
            d.quoteId_ = row.Quote()->Id();
            d.measureId_ = row.MeasureId();
            return d;
        }
        void
        ValidateNativeJacobian(const Matrix_<>& jacobian, const CurveInstrumentCalibrationSpec_& spec, const Vector_<CurveFreeParameter_>& labels) {
            Check(jacobian.Rows() == static_cast<int>(spec.observations_.size()) && jacobian.Cols() == static_cast<int>(labels.size()),
                  "CalibrationNumericalFailure", "/quote_jacobian", "raw measure rows by fixed native parameter columns");
            for (int i = 0; i < jacobian.Rows(); ++i)
                for (int j = 0; j < jacobian.Cols(); ++j)
                    if (!std::isfinite(jacobian(i, j))) {
                        auto d = RowDiagnostic(*spec.observations_[i], CalibrationStage_::Value_::Evaluate);
                        d.parameterKey_ = String_(labels[j].component_.String()) + ":" + Date::ToString(labels[j].date_);
                        Fail("CalibrationNumericalFailure", "/quote_jacobian/" + OrdinalText(i) + "/" + OrdinalText(j),
                             "finite raw model-measure partial", NumberText(jacobian(i, j)), d);
                    }
        }
        std::optional<double> ReportNumber(const Vector_<>& values, size_t i) {
            return i < values.size() && std::isfinite(values[i]) ? std::optional<double>(values[i]) : std::nullopt;
        }
        std::optional<double> ReportNumber(const std::optional<double>& value) { return value && std::isfinite(*value) ? value : std::nullopt; }
        Vector_<> ReportValues(const Vector_<>& values) {
            return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); }) ? values : Vector_<>();
        }
        void ReportParameters(const CurveInstrumentCalibrationResult_& result, CalibrationReportSnapshot_* data) {
            data->parameters_.clear();
            for (size_t i = 0; i < result.freeParameters_.size(); ++i) {
                const auto& p = result.freeParameters_[i];
                CalibrationReportParameter_ row;
                row.id_ = String_(p.component_.String()) + ":" + Date::ToString(p.date_);
                row.unit_ = p.component_ == CurveFreeParameterComponent_::Value_::LOG_DISCOUNT_FACTOR ? "Dimensionless" : "Rate";
                row.initial_ = ReportNumber(result.initialParameters_, i);
                row.value_ = ReportNumber(result.parameters_, i);
                row.scale_ = ReportNumber(result.parameterScales_, i);
                data->parameters_.push_back(row);
            }
        }
        CalibrationReportObservation_ ReportObservation(const CurveInstrumentCalibrationResult_& result, size_t i) {
            const auto& observation = *result.axes_.observations_[i];
            CalibrationReportObservation_ row;
            row.instrument_ = observation.Instrument();
            row.observationId_ = observation.Id();
            row.quoteId_ = observation.Quote()->Id();
            row.quoteIndex_ = result.axes_.quoteIndex_[i];
            row.measureId_ = observation.MeasureId();
            row.unit_ = observation.Quote()->Unit().Token();
            row.representation_ = observation.Quote()->Unit().kind_ == CalibrationUnitKind_::Value_::Price ? "Price" : "Scalar";
            row.target_ = observation.Quote()->Value();
            row.errorScale_ = observation.ErrorScale();
            row.modelValue_ = ReportNumber(result.modelMeasures_, i);
            row.rawResidual_ = ReportNumber(result.rawResiduals_, i);
            row.scaledResidual_ = ReportNumber(result.scaledResiduals_, i);
            if (row.scaledResidual_)
                row.fitRowPassed_ = std::abs(*row.scaledResidual_) <= 1.;
            if (i < result.capabilities_.size())
                row.backend_ = result.capabilities_[i].backend_.String();
            row.derivativeMethod_ = result.derivativeMethod_.String();
            row.planIdentity_ = result.planIdentity_;
            return row;
        }
        void ReportPlans(const Vector_<PreparedCalibrationInstrument_>& plans, CalibrationReportSnapshot_* data) {
            data->plans_.clear();
            for (size_t i = 0; i < plans.size(); ++i) {
                const auto& plan = plans[i];
                CalibrationReportPlan_ row;
                row.observationId_ = data->observations_[i].observationId_;
                row.measureId_ = plan.Measure().id_;
                row.ruleId_ = plan.Capability().ruleId_;
                row.backend_ = plan.Capability().backend_.String();
                row.derivativeMethod_ = data->observations_[i].derivativeMethod_;
                row.sourceIdentity_ = plan.Instrument()->Definition()->SourceIdentity();
                row.definitionIdentity_ = plan.Instrument()->Definition()->DefinitionIdentity();
                row.bindingIdentity_ = plan.Instrument()->BindingIdentity();
                row.compilerIdentity_ = plan.CompilerIdentity();
                row.contextIdentity_ = plan.ContextIdentity();
                row.planIdentity_ = plan.PlanIdentity();
                data->observations_[i].planIdentity_ = plan.PlanIdentity();
                data->plans_.push_back(std::move(row));
            }
        }
        void ReportFitSummary(const CurveInstrumentCalibrationResult_& result, CalibrationReportSnapshot_* data) {
            auto& summary = data->summary_;
            summary.domain_ = "Curve";
            summary.mode_ = result.solveMode_.String();
            summary.terminationReason_ = result.termination_.empty() ? std::nullopt : std::optional<String_>(result.termination_);
            summary.evaluations_ = result.evaluations_;
            summary.jacobianEvaluations_ = result.gradients_;
            summary.fitWeight_ = ReportNumber(result.fitWeight_);
            summary.fitNormTolerance_ = ReportNumber(result.fitNormTolerance_);
            if (result.modelMeasures_.empty())
                return;
            summary.fitWithinTolerance_ = result.fitWithinTolerance_;
            summary.scaledL2_ = ReportNumber(result.scaledNorm_);
            summary.scaledInfinity_ = ReportNumber(result.maxAbsScaledResidual_);
            const auto& first = result.axes_.observations_.front()->Quote()->Unit();
            const bool homogeneous = std::all_of(result.axes_.observations_.begin(), result.axes_.observations_.end(),
                                                 [&](const auto& row) { return row->Quote()->Unit() == first; });
            if (homogeneous && std::isfinite(result.rawNorm_))
                summary.rawL2_ = result.rawNorm_;
        }
        void ReportObjective(const CurveInstrumentCalibrationResult_& result, CalibrationReportSnapshot_* data) {
            data->objective_.theta0_ = ReportValues(result.initialParameters_);
            data->objective_.parameterScales_ = ReportValues(result.parameterScales_);
            data->objective_.nativeLayout_.clear();
            for (const auto& p : data->parameters_)
                data->objective_.nativeLayout_.push_back(p.id_);
            if (result.nativeWeights_.Rows() > 0)
                data->objective_.weightMatrix_ = result.nativeWeights_;
            data->objective_.lambda_ = ReportNumber(result.fitWeight_);
            data->objective_.eta_ = ReportNumber(result.fitNormTolerance_);
            data->objective_.weightProvenance_ = result.nativeWeights_.Rows() > 0 ? "NativeCurveSmoothingMetric" : "";
        }
        std::optional<String_> CommonPlanIdentity(const Vector_<CalibrationReportPlan_>& plans,
                                                  std::optional<String_> CalibrationReportPlan_::* member) {
            if (plans.empty())
                return std::nullopt;
            const auto& identity = plans.front().*member;
            return std::all_of(plans.begin(), plans.end(), [&](const auto& plan) { return plan.*member == identity; }) ? identity : std::nullopt;
        }
        CalibrationReportSnapshot_ CurveReportData(const CurveInstrumentCalibrationResult_& result,
                                                   const String_& status,
                                                   const Vector_<PreparedCalibrationInstrument_>* plans = nullptr) {
            auto data = result.report_ ? result.report_->Data() : CalibrationReportSnapshot_();
            data.summary_.status_ = status;
            ReportFitSummary(result, &data);
            data.observations_.clear();
            for (size_t i = 0; i < result.axes_.observations_.size(); ++i)
                data.observations_.push_back(ReportObservation(result, i));
            ReportParameters(result, &data);
            if (plans)
                ReportPlans(*plans, &data);
            for (size_t i = 0; i < data.plans_.size(); ++i) {
                data.plans_[i].derivativeMethod_ = result.derivativeMethod_.String();
                data.observations_[i].planIdentity_ = data.plans_[i].planIdentity_.value_or("");
            }
            data.summary_.compilerIdentity_ = CommonPlanIdentity(data.plans_, &CalibrationReportPlan_::compilerIdentity_);
            data.summary_.contextIdentity_ = CommonPlanIdentity(data.plans_, &CalibrationReportPlan_::contextIdentity_);
            if (result.quoteJacobian_.Rows() > 0)
                data.quoteJacobian_ = result.quoteJacobian_;
            ReportObjective(result, &data);
            if (result.resolvedSpec_) {
                data.execution_.valuationDate_ = result.resolvedSpec_->valuation_.evaluationDate_;
                data.execution_.todayFixingPolicy_ = result.resolvedSpec_->valuation_.todayFixingPolicy_.String();
            }
            return data;
        }
        [[noreturn]] void CurveFailure(CurveInstrumentCalibrationResult_ result, CalibrationDiagnostic_ diagnostic) {
            if (!result.axes_.observations_.empty()) {
                const auto& row = *result.axes_.observations_.front();
                diagnostic.observationId_ = diagnostic.observationId_.value_or(row.Id());
                diagnostic.instrumentId_ = diagnostic.instrumentId_.value_or(row.Instrument()->Id());
                diagnostic.quoteId_ = diagnostic.quoteId_.value_or(row.Quote()->Id());
                diagnostic.measureId_ = diagnostic.measureId_.value_or(row.MeasureId());
            }
            const String_ prefix = diagnostic.code_ + ": ";
            if (Bytes(diagnostic.message_).compare(0, prefix.size(), Bytes(prefix)) != 0)
                diagnostic.message_ = prefix + diagnostic.field_.value_or("/solver") + "; " + diagnostic.message_;
            auto failure = std::make_shared<CalibrationFailure_>();
            failure->diagnostic_ = diagnostic;
            result.termination_ = diagnostic.code_;
            failure->report_.reset(new CalibrationReport_(diagnostic.stage_, result.axes_, {diagnostic}, CurveReportData(result, "Failed")));
            result.report_ = failure->report_;
            failure->candidate_.reset(new CurveInstrumentCalibrationCandidate_(std::move(result)));
            throw CalibrationError_(__FILE__, __LINE__, __func__, failure);
        }
        void PreparationSettings(const CurveInstrumentCalibrationSpec_& spec, const CurveInstrumentCalibrationOptions_& options) {
            Check(spec.valuation_.evaluationDate_ && *spec.valuation_.evaluationDate_ == spec.geometry_.today_ && spec.valuation_.fixings_,
                  "CalibrationContextMismatch", "/valuation", "matching explicit valuation date and frozen fixing snapshot");
            Token(spec.valuation_.todayFixingPolicy_, "InvalidCalibrationFixingPolicy", "/valuation/today_fixing_policy");
            Token(options.evaluation_, "UnsupportedFastEvaluator", "/options/evaluation");
            Check(options.evaluation_ != CalibrationEvaluation_::Value_::ScriptMC, "UnsupportedFastEvaluator", "/options/evaluation",
                  "deterministic curve execution; MC revaluation is separate");
            const auto derivative = options.jacobianMode_;
            Check(derivative == CalibrationDerivative_::Value_::FiniteDifference || derivative == CalibrationDerivative_::Value_::AAD ||
                      derivative == CalibrationDerivative_::Value_::Auto,
                  "DerivativeUnavailable", "/options/jacobian_mode", "qualified curve FD or AAD");
            Check(std::isfinite(options.differenceStep_) && options.differenceStep_ > 0., "InvalidCalibrationPlan", "/options/difference_step",
                  "finite positive FD step");
        }
        struct RowContext_ {
            CalibrationPreparationContext_ script_;
            CandidateCurveProvider_<double> curves_;
        };
        const CurveScriptRoute_& DiscountRoute(const CurveInstrumentCalibrationSpec_& spec,
                                               const CalibrationInstrument_& instrument,
                                               const CalibrationDiagnostic_& diagnostic) {
            const auto& header = instrument.Definition()->Spec().header_;
            const auto route = std::find_if(spec.market_.routes_.begin(), spec.market_.routes_.end(),
                                            [&](const auto& entry) { return Bytes(entry.id_) == Bytes(header.discountRoute_); });
            if (route == spec.market_.routes_.end())
                Fail("CalibrationContextMismatch", "/routes/" + header.discountRoute_, "bound discount route", "", diagnostic);
            if (route->projection_ || route->collateral_ != header.collateralType_)
                Fail("CalibrationContextMismatch", "/routes/" + header.discountRoute_, "discount route with contract collateral", "", diagnostic);
            return *route;
        }
        Handle_<GSRCurveData_> StructuralCurve(const CurveInstrumentCalibrationSpec_& spec,
                                               const CandidateCurveProvider_<double>& provider,
                                               const CurveScriptRoute_& route) {
            const auto& g = spec.geometry_;
            Vector_<Date_> dates = {g.today_};
            for (const auto& date : Definition(spec).nodeDates_)
                if (date > g.today_)
                    dates.push_back(date);
            Vector_<> logDf;
            for (const auto& date : dates)
                logDf.push_back(std::log(provider.Discount(route, g.today_, date)));
            return Handle_<GSRCurveData_>(new GSRCurveData_("curve-structural-admission", g.today_, g.ccy_, dates, logDf, {}, {}));
        }
        RowContext_ StructuralContext(const CurveInstrumentCalibrationSpec_& spec,
                                      const CalibrationInstrument_& instrument,
                                      const CalibrationDiagnostic_& diagnostic,
                                      std::shared_ptr<const CandidateCurveGeometry_> candidateGeometry = {}) {
            const auto& g = spec.geometry_;
            const auto& route = DiscountRoute(spec, instrument, diagnostic);
            const auto geometry = NativeGeometry(spec);
            const auto initial = ResolveCurveCalibrationInitialGuess(geometry);
            if (!candidateGeometry)
                candidateGeometry = std::make_shared<const CandidateCurveGeometry_>(spec);
            CandidateCurveProvider_<double> provider(candidateGeometry, initial);
            CalibrationPreparationContext_ context;
            context.valuation_ = spec.valuation_;
            context.currency_ = Ccy_(g.ccy_);
            context.discountRoute_ = route.id_;
            context.candidateCurves_ = candidateGeometry;
            if (candidateGeometry->HasTermContext())
                context.conventionState_ = "dal.term-rates/1";
            if (!candidateGeometry->HasExplicitDomains())
                context.curve_ = StructuralCurve(spec, provider, route);
            return {std::move(context), std::move(provider)};
        }
    } // namespace
    namespace CurveInstrumentInternal {
        struct PreparedCurvePriceContext_::Data_ {
            std::shared_ptr<const CurveInstrumentCalibrationSpec_> spec_;
            std::shared_ptr<const CurveInstrumentCalibrationOptions_> options_;
            std::shared_ptr<const CandidateCurveGeometry_> geometry_;
            RowContext_ structural_;
            std::shared_ptr<const std::map<std::string, String_>> identities_;
            std::shared_ptr<const std::map<std::string, PreparedCalibrationInstrument_>> compoundedPrices_;
        };
    } // namespace CurveInstrumentInternal
    namespace {
        void AdmittedObservation(const CalibrationCurveObservation_& observation,
                                 const CurveInstrumentCalibrationSpec_& spec,
                                 const std::optional<Date_>& pillar,
                                 const CandidateCurveProvider_<double>& provider) {
            if (observation.known_)
                return;
            const auto route = std::find_if(spec.market_.routes_.begin(), spec.market_.routes_.end(),
                                            [&](const auto& r) { return Bytes(r.id_) == Bytes(observation.route_); });
            if (route == spec.market_.routes_.end() || route->projection_ != observation.projection_)
                Fail("CalibrationContextMismatch", "/routes/" + observation.route_, "explicit matching observation route", observation.index_,
                     observation.source_);
            if (observation.projection_ &&
                (route->overnight_ != observation.overnight_ || (!observation.overnight_ && route->tenor_ != observation.tenor_)))
                Fail("CalibrationContextMismatch", "/routes/" + observation.route_, "projection tenor matching authoritative index",
                     observation.index_, observation.source_);
            if (observation.projection_)
                static_cast<void>(CurveScriptInternal::Observe(observation, provider));
            if (pillar && *pillar < observation.end_)
                Fail("InvalidCalibrationPlan", "/instrument/pillar", "pillar covers every observation dependency", observation.index_,
                     observation.source_);
        }
        bool CoveredCashflow(const CalibrationCashflow_& flow, const CurveInstrumentCalibrationSpec_& spec, bool family) {
            return (family || (flow.amount_ && flow.observationIndex_.empty())) && flow.eventDate_ >= spec.geometry_.today_ &&
                   flow.eventDate_ <= spec.geometry_.knotDates_.back();
        }
        void AdmittedCashflows(const PreparedCalibrationInstrument_& plan,
                               const CurveInstrumentCalibrationSpec_& spec,
                               const CandidateCurveProvider_<double>& provider) {
            CalibrationDiagnostic_ d;
            d.instrumentId_ = plan.Instrument()->Id();
            d.measureId_ = plan.Measure().id_;
            if (!plan.Capability().affine_)
                Fail("UnsupportedFastEvaluator", "/instrument", "deterministic shared cashflows", "", d);
            const auto* family = std::get_if<CalibrationCurveFamily_>(&plan.Descriptor());
            if (family)
                for (const auto& observation : (*family)->observations_)
                    AdmittedObservation(observation, spec, plan.Instrument()->Pillar(), provider);
            for (const auto& flow : plan.Cashflows())
                if (!CoveredCashflow(flow, spec, family != nullptr))
                    Fail("InvalidCalibrationPlan", "/instrument/cashflows", "live fixed cashflows covered by native curve nodes", "", d);
            if (!plan.Cashflows().empty() && plan.Instrument()->Pillar() &&
                (*plan.Instrument()->Pillar() < plan.Cashflows().back().eventDate_ ||
                 *plan.Instrument()->Pillar() > spec.geometry_.knotDates_.back()))
                Fail("InvalidCalibrationPlan", "/instrument/pillar", "pillar covers cashflow dependency within curve layout", "", d);
        }
        PreparedCalibrationInstrument_ PrepareInstrument(const Handle_<CalibrationInstrument_>& instrument,
                                                         const String_& measureId,
                                                         const CurveInstrumentCalibrationSpec_& spec,
                                                         const RowContext_& structural,
                                                         const CurveInstrumentCalibrationOptions_& options,
                                                         std::map<std::string, String_>* contextIdentities,
                                                         const CalibrationDiagnostic_& diagnostic,
                                                         const std::map<std::string, String_>* frozenIdentities = nullptr) {
            CalibrationEvaluationOptions_ preparation;
            preparation.evaluation_ = options.evaluation_;
            preparation.derivativeMethod_ = CalibrationDerivative_::Value_::None;
            auto context = structural.script_;
            context.discountRoute_ = DiscountRoute(spec, *instrument, diagnostic).id_;
            for (const auto& tables : spec.compoundedOis_) {
                Check(bool(tables), "InvalidCompoundedOis", "/compounded_ois", "nonnull frozen OIS tables");
                if (Bytes(tables->Spec().instrumentId_) == Bytes(instrument->Id())) {
                    Check(!context.compoundedOis_, "InvalidCompoundedOis", "/compounded_ois", "unique frozen tables per instrument");
                    const auto& route = structural.curves_.Route(tables->Spec().projectionRoute_, true);
                    Check(route.overnight_ && route.collateral_ == tables->Spec().collateralType_, "CalibrationContextMismatch",
                          "/routes/" + route.id_, "explicit ON route with contract collateral", "", diagnostic);
                    context.compoundedOis_ = tables;
                }
            }
            const auto key = Bytes(context.discountRoute_) + (context.compoundedOis_ ? Bytes(context.compoundedOis_->PreparationIdentity()) : "");
            String_ computed;
            const String_* identity = nullptr;
            if (frozenIdentities) {
                const auto cached = frozenIdentities->find(key);
                if (cached == frozenIdentities->end()) {
                    computed = CalibrationInternal::PreparationContextIdentity(context, diagnostic);
                    identity = &computed;
                } else
                    identity = &cached->second;
            } else {
                auto [cached, inserted] = contextIdentities->try_emplace(key);
                if (inserted)
                    cached->second = CalibrationInternal::PreparationContextIdentity(context, diagnostic);
                identity = &cached->second;
            }
            auto plan = CalibrationInternal::PrepareCalibrationInstrumentAtContext(instrument, measureId, context, *identity, preparation,
                                                                                   options.preparationCache_);
            AdmittedCashflows(plan, spec, structural.curves_);
            return plan;
        }
        PreparedCalibrationInstrument_ PrepareObservation(const CalibrationObservation_& observation,
                                                          const CurveInstrumentCalibrationSpec_& spec,
                                                          const RowContext_& structural,
                                                          const CurveInstrumentCalibrationOptions_& options,
                                                          std::map<std::string, String_>* contextIdentities) try {
            return PrepareInstrument(observation.Instrument(), observation.MeasureId(), spec, structural, options, contextIdentities,
                                     RowDiagnostic(observation, CalibrationStage_::Value_::Prepare));
        } catch (const CalibrationError_& error) {
            CurveFailure({}, RowDiagnostic(observation, CalibrationStage_::Value_::Prepare, error.Failure().diagnostic_));
        }
        Handle_<CalibrationInstrument_> RegisteredInstrument(const Handle_<PreparedCompoundedOis_>& tables,
                                                             const Vector_<PreparedCalibrationInstrument_>& plans,
                                                             const std::shared_ptr<CalibrationPreparationCache_>& cache) {
            Handle_<CalibrationInstrument_> result;
            for (const auto& plan : plans)
                if (Bytes(plan.Instrument()->Id()) == Bytes(tables->Spec().instrumentId_)) {
                    Check(!result || Bytes(result->InstrumentIdentity()) == Bytes(plan.Instrument()->InstrumentIdentity()),
                          "CompoundedOisSourceMismatch", "/compounded_ois/instrument", "one complete source/binding identity per registered ID");
                    result = plan.Instrument();
                }
            if (result)
                return result;
            return cache ? cache->CompoundedPriceSource(tables) : CompoundedOisInternal::BuildSource(tables).instrument_;
        }
        std::map<std::string, PreparedCalibrationInstrument_> PrepareCompoundedPrices(const CurveInstrumentCalibrationSpec_& spec,
                                                                                      const RowContext_& structural,
                                                                                      const CurveInstrumentCalibrationOptions_& options,
                                                                                      const Vector_<PreparedCalibrationInstrument_>& plans,
                                                                                      std::map<std::string, String_>* identities) {
            std::map<std::string, PreparedCalibrationInstrument_> result;
            if (spec.compoundedOis_.empty())
                return result;
            CurveInstrumentInternal::ValidateCompoundedRegistration(spec);
            for (const auto& tables : spec.compoundedOis_) {
                const auto instrument = RegisteredInstrument(tables, plans, options.preparationCache_);
                const auto existing = std::find_if(plans.begin(), plans.end(), [&](const auto& plan) {
                    return Bytes(plan.Instrument()->InstrumentIdentity()) == Bytes(instrument->InstrumentIdentity()) &&
                           Bytes(plan.Measure().id_) == "Price";
                });
                auto price = existing != plans.end() ? *existing
                                                     : PrepareInstrument(instrument, "Price", spec, structural, options, identities,
                                                                         CurveInstrumentInternal::Diagnostic(*instrument, "Price"));
                result.emplace(Bytes(instrument->Id()), std::move(price));
            }
            return result;
        }
        template <class T_>
        T_ EvaluateMeasureSlot(const CurveInstrumentCalibrationSpec_& spec,
                               const PreparedCalibrationInstrument_& plan,
                               size_t index,
                               const CandidateCurveProvider_<T_>& provider,
                               const std::optional<CurveScriptInternal::Affine_<T_>>& coefficients,
                               CurveScriptInternal::EvaluationScratch_<T_>* scratch,
                               Vector_<T_>* annuitiesOut) try {
            T_ annuity(0.);
            T_ value = coefficients ? (annuity = coefficients->a_, CurveScriptInternal::Measure(plan, *coefficients))
                                    : CurveInstrumentInternal::CashflowMeasure(plan, provider, spec.geometry_.today_, scratch, &annuity);
            if (annuitiesOut)
                annuitiesOut->push_back(annuity);
            Check(std::isfinite(Dal::Value(value)), "CalibrationNumericalFailure", "/measure", "finite raw measure");
            return value;
        } catch (const CalibrationError_& error) {
            CurveFailure({}, RowDiagnostic(*spec.observations_[index], CalibrationStage_::Value_::Evaluate, error.Failure().diagnostic_));
        }

        template <class T_>
        Vector_<T_> Measures(const CurveInstrumentCalibrationSpec_& spec,
                             const Vector_<PreparedCalibrationInstrument_>& plans,
                             const CandidateCurveProvider_<T_>& provider,
                             Vector_<T_>* annuitiesOut = nullptr) {
            Vector_<T_> result;
            result.reserve(plans.size());
            if (annuitiesOut)
                annuitiesOut->clear();
            CurveScriptInternal::EvaluationScratch_<T_> scratch;
            for (size_t i = 0; i < plans.size();) {
                std::optional<CurveScriptInternal::Affine_<T_>> coefficients;
                const bool shared = i + 1 < plans.size() && CurveScriptInternal::CanShareCoefficients(plans[i], plans[i + 1]);
                if (shared) {
                    try {
                        coefficients = CurveScriptInternal::Coefficients(plans[i], provider, spec.geometry_.today_, &scratch);
                    } catch (const CalibrationError_& error) {
                        CurveFailure({}, RowDiagnostic(*spec.observations_[i], CalibrationStage_::Value_::Evaluate, error.Failure().diagnostic_));
                    }
                }
                const size_t end = i + (shared ? 2 : 1);
                for (; i < end; ++i)
                    result.push_back(EvaluateMeasureSlot(spec, plans[i], i, provider, coefficients, &scratch, annuitiesOut));
            }
            return result;
        }
        template <class T_>
        Vector_<T_> Measures(const CurveInstrumentCalibrationSpec_& spec,
                             const Vector_<PreparedCalibrationInstrument_>& plans,
                             const Vector_<T_>& parameters,
                             const std::shared_ptr<const CandidateCurveGeometry_>& geometry,
                             Vector_<T_>* annuitiesOut = nullptr) {
            const CandidateCurveProvider_<T_> provider(geometry, parameters);
            return Measures(spec, plans, provider, annuitiesOut);
        }

        struct CurveAnnuityGuard_ {
            size_t planIndex_ = 0;
            int sign_ = 0;
            double minAbs_ = 0.0;
        };

        std::vector<CurveAnnuityGuard_> BuildCurveAnnuityGuards(const Vector_<PreparedCalibrationInstrument_>& plans) {
            std::vector<CurveAnnuityGuard_> guards;
            for (size_t i = 0; i < plans.size(); ++i) {
                if (const auto* family = std::get_if<CalibrationCurveFamily_>(&plans[i].Descriptor())) {
                    if ((*family)->compounded_ && !(*family)->payments_.empty())
                        guards.push_back({i, (*family)->annuitySign_, (*family)->minAbsAnnuity_});
                }
                const auto& measure = plans[i].Measure();
                if (measure.kind_ != CalibrationMeasureKind_::Value_::Price && measure.annuitySign_ && measure.minAbsAnnuity_)
                    guards.push_back({i, *measure.annuitySign_, *measure.minAbsAnnuity_});
            }
            return guards;
        }

        bool CheckCurveAnnuityGuards(const Vector_<>& extras, const std::vector<CurveAnnuityGuard_>& guards) {
            if (extras.size() != guards.size())
                return false;
            for (size_t k = 0; k < guards.size(); ++k)
                if (!(std::isfinite(extras[k]) && extras[k] * guards[k].sign_ >= guards[k].minAbs_))
                    return false;
            return true;
        }
        double L2(const Vector_<>& values) {
            double result = 0.;
            for (double value : values)
                result = std::hypot(result, value);
            return result;
        }
        CurveInstrumentCalibrationResult_ LayoutResult(const CurveDefinition_& definition, const CalibrationObservationAxes_& axes) {
            CurveInstrumentCalibrationResult_ result;
            result.axes_ = axes;
            result.definition_ = definition;
            result.freeParameters_ = DescribeCurveFreeParameters(definition);
            return result;
        }
        Json_ FrozenMarket(const CurveInstrumentMarket_& market) {
            for (const auto& [collateral, curve] : market.discountCurves_) {
                Check(static_cast<bool>(curve), "InvalidCalibrationPlan", "/market/discounts", "nonnull frozen background curve");
            }
            for (const auto& [tenor, curve] : market.forwardCurves_) {
                Check(static_cast<bool>(curve), "InvalidCalibrationPlan", "/market/projections", "nonnull frozen background curve");
            }
            auto result = CurveInstrumentInternal::MarketJson(market);
            result.object_["projections"] = result.object_.at("forwards");
            result.object_.erase("forwards");
            for (size_t i = 0; i < market.routes_.size(); ++i)
                if (!market.routes_[i].projection_)
                    result.object_["routes"].array_[i].object_["tenor"] = Json_();
            return result;
        }
        String_ CurvePlanIdentity(const CurveInstrumentCalibrationSpec_& spec,
                                  const Vector_<PreparedCalibrationInstrument_>& plans,
                                  const CurveInstrumentCalibrationOptions_& options,
                                  const CandidateCurveProvider_<double>& provider,
                                  const std::map<std::string, PreparedCalibrationInstrument_>& compoundedPrices) {
            auto result = Obj(
                {{"adapter", Str("dal.native-curve-instruments/1")},
                 {"curve", Parse(LegacyIdentity::ObjectJson(*provider.Target()))},
                 {"discount_target", Bool(spec.geometry_.calibrateDiscountCurve_)},
                 {"collateral", Str(spec.geometry_.targetCollateral_.String())},
                 {"tenor", !spec.geometry_.calibrateDiscountCurve_ && spec.geometry_.targetTenor_.String() ? Str(spec.geometry_.targetTenor_.String())
                                                                                                           : Json_()},
                 {"market", FrozenMarket(spec.market_)},
                 {"plans", Array(plans, [](const auto& plan) { return Str(plan.PlanIdentity()); })},
                 {"observations",
                  Array(spec.observations_,
                        [](const auto& row) {
                            return Obj({{"id", Str(row->Id())}, {"quote", Str(row->Quote()->Fingerprint())}, {"scale", Num(row->ErrorScale())}});
                        })},
                 {"derivative", Str(options.jacobianMode_.String())},
                 {"difference_step", Num(options.differenceStep_)}});
            if (!spec.geometry_.targetOvernightRoute_.empty())
                result.object_["overnight_target"] = Str(spec.geometry_.targetOvernightRoute_);
            if (!compoundedPrices.empty()) {
                auto registered = Json_::Array();
                for (const auto& entry : compoundedPrices)
                    registered.array_.push_back(
                        Obj({{"instrument", Str(entry.second.Instrument()->InstrumentIdentity())}, {"plan", Str(entry.second.PlanIdentity())}}));
                result.object_["compounded_prices"] = std::move(registered);
            }
            return Fingerprint(result);
        }
        String_ CandidateIdentity(const String_& plan, const Vector_<>& parameters) {
            return Fingerprint(Obj({{"plan", Str(plan)}, {"parameters", Array(parameters, [](double value) { return Num(value); })}}));
        }
        struct ResidualValues_ {
            Vector_<> raw_, scaled_;
            double rawNorm_ = 0., scaledNorm_ = 0., maxAbsScaled_ = 0.;
        };
        ResidualValues_ CalculateResiduals(const CalibrationObservationAxes_& axes, const Vector_<>& measures) {
            ResidualValues_ result;
            for (size_t i = 0; i < measures.size(); ++i) {
                const auto& row = axes.observations_[i];
                const double raw = measures[i] - row->Quote()->Value(), scaled = raw / row->ErrorScale();
                Check(std::isfinite(raw) && std::isfinite(scaled), "CalibrationNumericalFailure", "/residuals", "finite raw and scaled residuals", "",
                      RowDiagnostic(*row, CalibrationStage_::Value_::Evaluate));
                result.raw_.push_back(raw);
                result.scaled_.push_back(scaled);
                result.maxAbsScaled_ = std::max(result.maxAbsScaled_, std::abs(scaled));
            }
            result.rawNorm_ = L2(result.raw_);
            result.scaledNorm_ = L2(result.scaled_);
            Check(std::isfinite(result.rawNorm_) && std::isfinite(result.scaledNorm_), "CalibrationNumericalFailure", "/residual_norms",
                  "representable raw and scaled L2 norms", "", RowDiagnostic(*axes.observations_.front(), CalibrationStage_::Value_::Evaluate));
            return result;
        }
        void ApplyResiduals(CurveInstrumentCalibrationResult_* result) {
            auto values = CalculateResiduals(result->axes_, result->modelMeasures_);
            result->rawResiduals_ = std::move(values.raw_);
            result->scaledResiduals_ = std::move(values.scaled_);
            result->rawNorm_ = values.rawNorm_;
            result->scaledNorm_ = values.scaledNorm_;
            result->maxAbsScaledResidual_ = values.maxAbsScaled_;
        }
    } // namespace

    using CurveInstrumentInternal::DifferencePoints;
    using CurveInstrumentInternal::NativeDifferenceJacobian;

    CurveInstrumentInternal::PreparedCurvePrice_ CurveInstrumentInternal::PrepareCurvePrice(const CurveInstrumentCalibrationSpec_& spec,
                                                                                            const Handle_<CalibrationInstrument_>& instrument,
                                                                                            const String_& measureId,
                                                                                            const CurveInstrumentCalibrationOptions_& options) {
        Check(bool(instrument), "InvalidCalibrationPlan", "/instrument", "nonnull instrument");
        PreparationSettings(spec, options);
        const auto diagnostic = Diagnostic(*instrument, measureId);
        const auto structural = StructuralContext(spec, *instrument, diagnostic);
        std::map<std::string, String_> identities;
        return {PrepareInstrument(instrument, measureId, spec, structural, options, &identities, diagnostic), structural.script_.candidateCurves_};
    }
    CurveInstrumentInternal::PreparedCurvePriceContext_ CurveInstrumentInternal::PrepareCurvePriceContext(const PreparedCurveInstruments_& prepared) {
        const auto& spec = *prepared.frozenSpec_;
        const auto& observation = *spec.observations_.front();
        const auto diagnostic = RowDiagnostic(observation, CalibrationStage_::Value_::Prepare);
        auto data = std::make_shared<PreparedCurvePriceContext_::Data_>(
            PreparedCurvePriceContext_::Data_{prepared.frozenSpec_, std::make_shared<const CurveInstrumentCalibrationOptions_>(), prepared.geometry_,
                                              StructuralContext(spec, *observation.Instrument(), diagnostic, prepared.geometry_),
                                              prepared.contextIdentities_, prepared.compoundedPrices_});
        return {std::move(data)};
    }
    const std::shared_ptr<const CandidateCurveGeometry_>& CurveInstrumentInternal::PreparedCurvePriceContext_::Geometry() const {
        return data_->geometry_;
    }
    void CurveInstrumentInternal::RequireCurvePriceContext(const PreparedCurvePriceContext_& context, const CurveInstrumentCalibrationSpec_& spec) {
        Check(bool(context.data_), "CalibrationContextMismatch", "/context", "owning frozen price context");
        Check(Fingerprint(ContextJson(spec)) == Fingerprint(ContextJson(*context.data_->spec_)), "CalibrationContextMismatch", "/context",
              "complete frozen market, calendar, valuation, source, quote and solver identity");
    }
    CurveInstrumentInternal::PreparedCurvePrice_ CurveInstrumentInternal::PrepareCurvePrice(const PreparedCurvePriceContext_& context,
                                                                                            const Handle_<CalibrationInstrument_>& instrument,
                                                                                            const String_& measureId) {
        Check(bool(instrument), "InvalidCalibrationPlan", "/instrument", "nonnull instrument");
        Check(bool(context.data_), "CalibrationContextMismatch", "/context", "owning frozen price context");
        const auto& data = *context.data_;
        const auto registered = data.compoundedPrices_->find(Bytes(instrument->Id()));
        if (registered != data.compoundedPrices_->end()) {
            Check(Bytes(registered->second.Instrument()->InstrumentIdentity()) == Bytes(instrument->InstrumentIdentity()),
                  "CompoundedOisSourceMismatch", "/instrument", "registered instrument/source/binding/table identity");
            if (Bytes(measureId) == "Price")
                return {registered->second, data.geometry_};
        } else if (!data.compoundedPrices_->empty())
            Check(!CompoundedOisInternal::ContainsOvernight(*instrument), "CompoundedOisUnregisteredInstrument", "/instrument",
                  "OIS PV registered before calibration");
        PreparationSettings(*data.spec_, *data.options_);
        const auto& source = registered != data.compoundedPrices_->end() ? registered->second.Instrument() : instrument;
        const auto diagnostic = Diagnostic(*source, measureId);
        return {PrepareInstrument(source, measureId, *data.spec_, data.structural_, *data.options_, nullptr, diagnostic, data.identities_.get()),
                data.geometry_};
    }
    PreparedCalibrationInstrument_ CurveInstrumentInternal::PrepareCompoundedOisParRate(const PreparedCurvePriceContext_& context,
                                                                                        const Handle_<CalibrationInstrument_>& instrument,
                                                                                        const PreparedCompoundedOis_& tables) {
        Check(bool(instrument) && bool(context.data_), "InvalidCalibrationPlan", "/instrument", "bound instrument and frozen OIS context");
        const auto& registry = context.data_->spec_->compoundedOis_;
        const auto id = Bytes(instrument->Id());
        const auto registered =
            std::find_if(registry.begin(), registry.end(), [&](const auto& entry) { return Bytes(entry->Spec().instrumentId_) == id; });
        Check(registered != registry.end(), "CompoundedOisUnregisteredInstrument", "/instrument", "OIS registered before calibration",
              instrument->Id());
        // Distinct frozen schedules can emit identical payment scripts.
        Check((*registered)->PreparationIdentity() == tables.PreparationIdentity(), "CompoundedOisSourceMismatch",
              "/instrument/tables/preparation_identity", (*registered)->PreparationIdentity(), tables.PreparationIdentity());
        auto prepared = PrepareCurvePrice(context, instrument, "ParRate");
        Check(prepared.plan_.Measure().kind_ == CalibrationMeasureKind_::Value_::ParAffineRate, "ScriptCurveQuoteRiskUnsupportedMeasure",
              "/instrument/measure", "ParAffineRate");
        return std::move(prepared.plan_);
    }

    struct PreparedCurveInstruments_::CompiledKernelCache_ {
        std::once_flag once_;
        std::optional<CompiledResidualKernel_> kernel_;
        std::vector<CurveAnnuityGuard_> guards_;

        const CompiledResidualKernel_* Ensure(const CurveInstrumentCalibrationSpec_& spec,
                                              const Vector_<PreparedCalibrationInstrument_>& plans,
                                              const std::shared_ptr<const CandidateCurveGeometry_>& geometry,
                                              const Vector_<>& probe) {
            if (!AAD::CaptureEngine().jit_ || !AAD::Jit::Available() ||
                !std::all_of(probe.begin(), probe.end(), [](double v) { return std::isfinite(v) && std::abs(v) <= 300.0; }))
                return nullptr;
            std::call_once(once_, [&]() {
                guards_ = BuildCurveAnnuityGuards(plans);
                kernel_ = CompiledResidualKernel_::TryCompileWithExtras(probe, plans.size(), [&](const Vector_<AAD::Jit::RecordNumber_>& active) {
                    Vector_<AAD::Jit::RecordNumber_> annuities;
                    auto outputs = Measures<AAD::Jit::RecordNumber_>(spec, plans, active, geometry, &annuities);
                    for (const auto& guard : guards_)
                        outputs.push_back(annuities[guard.planIndex_]);
                    return outputs;
                });
            });
            return kernel_ ? &*kernel_ : nullptr;
        }
    };

    PreparedCurveInstruments_::PreparedCurveInstruments_(const CurveInstrumentCalibrationSpec_& spec,
                                                         const CurveInstrumentCalibrationOptions_& options)
        : spec_(spec), options_(options), axes_(BuildCalibrationObservationAxes(spec.observations_)),
          compiledKernel_(std::make_shared<CompiledKernelCache_>()) {
        try {
            Check(!spec.observations_.empty(), "InvalidCalibrationObservation", "/observations", "nonempty ordered observations");
            PreparationSettings(spec, options);
            spec_ = CurveInstrumentInternal::FreezeMarketContext(spec_);
            axes_ = BuildCalibrationObservationAxes(spec_.observations_);
            spec_ = ResolveKnots(spec_);
            definition_ = Dal::Definition(spec_);
            geometry_ = std::make_shared<const CandidateCurveGeometry_>(spec_);
            const auto structural = StructuralContext(spec_, *spec_.observations_.front()->Instrument(),
                                                      RowDiagnostic(*spec_.observations_.front(), CalibrationStage_::Value_::Prepare), geometry_);
            std::map<std::string, String_> contextIdentities;
            for (const auto& observation : spec_.observations_) {
                auto plan = PrepareObservation(*observation, spec_, structural, options, &contextIdentities);
                auto capability = plan.Capability();
                capability.derivativeMethod_ = options_.jacobianMode_ == CalibrationDerivative_::Value_::AAD
                                                   ? CalibrationDerivative_::Value_::AAD
                                                   : CalibrationDerivative_::Value_::FiniteDifference;
                capabilities_.push_back(capability);
                plans_.push_back(std::move(plan));
            }
            compoundedPrices_ = std::make_shared<const std::map<std::string, PreparedCalibrationInstrument_>>(
                PrepareCompoundedPrices(spec_, structural, options_, plans_, &contextIdentities));
            planIdentity_ = CurvePlanIdentity(spec_, plans_, options_, structural.curves_, *compoundedPrices_);
            evidence_.reset(new CurveInstrumentCalibrationEvidence_(CurveInstrumentInternal::ConfigurationIdentity(spec_, options_), planIdentity_));
            frozenSpec_ = std::make_shared<const CurveInstrumentCalibrationSpec_>(spec_);
            contextIdentities_ = std::make_shared<const std::map<std::string, String_>>(std::move(contextIdentities));
            auto frozenOptions = options_;
            frozenOptions.preparationCache_.reset();
            frozenOptions_ = std::make_shared<const CurveInstrumentCalibrationOptions_>(std::move(frozenOptions));
        } catch (const CalibrationError_& error) {
            auto d = error.Failure().diagnostic_;
            d.stage_ = CalibrationStage_::Value_::Prepare;
            CurveInstrumentCalibrationResult_ result;
            result.axes_ = axes_;
            CurveFailure(std::move(result), d);
        } catch (const std::exception& error) {
            CalibrationDiagnostic_ d;
            d.code_ = "InvalidCalibrationPlan";
            d.stage_ = CalibrationStage_::Value_::Prepare;
            d.field_ = "/geometry";
            d.message_ = String_(error.what());
            CurveInstrumentCalibrationResult_ result;
            result.axes_ = axes_;
            CurveFailure(std::move(result), d);
        }
    }
    std::unique_ptr<Underdetermined::Jacobian_> PreparedCurveInstruments_::AadJacobian(const Vector_<>& parameters) const try {
        if (!AAD::HasCallerRecording()) {
            if (const auto* kernel = compiledKernel_->Ensure(spec_, plans_, geometry_, parameters)) {
                Matrix_<> jac;
                Vector_<> extras;
                if (kernel->TryEvalJacobianMatrix(parameters, &jac, &extras) && CheckCurveAnnuityGuards(extras, compiledKernel_->guards_)) {
                    ValidateNativeJacobian(jac, spec_, DescribeCurveFreeParameters(definition_));
                    return std::make_unique<XCurveJacobian_>(std::move(jac));
                }
            }
        }
        auto result =
            TapeResidualJacobian(parameters, [&](const Vector_<AAD::Number_>& active) { return Measures(spec_, plans_, active, geometry_); });
        ValidateNativeJacobian(static_cast<const XCurveJacobian_&>(*result).j_, spec_, DescribeCurveFreeParameters(definition_));
        return result;
    } catch (const CalibrationError_& error) {
        auto d = error.Failure().diagnostic_;
        d.stage_ = CalibrationStage_::Value_::Evaluate;
        CurveFailure(Describe(), d);
    } catch (const std::exception& error) {
        auto d = RowDiagnostic(*axes_.observations_.front(), CalibrationStage_::Value_::Evaluate);
        d.code_ = "CalibrationNumericalFailure";
        d.field_ = "/quote_jacobian";
        d.message_ = String_(error.what());
        CurveFailure(Describe(), d);
    }
    std::unique_ptr<Underdetermined::Jacobian_> PreparedCurveInstruments_::Jacobian(const Vector_<>& parameters) const {
        return options_.jacobianMode_ == CalibrationDerivative_::Value_::AAD ? AadJacobian(parameters) : nullptr;
    }
    std::unique_ptr<Underdetermined::Jacobian_> CurveInstrumentInternal::NativeAadJacobian(const PreparedCurveInstruments_& prepared,
                                                                                           const Vector_<>& parameters) {
        return prepared.AadJacobian(parameters);
    }
    CurveInstrumentCalibrationResult_ PreparedCurveInstruments_::Describe() const {
        auto result = LayoutResult(definition_, axes_);
        result.resolvedSpec_ = frozenSpec_;
        result.resolvedOptions_ = frozenOptions_;
        result.evidence_ = evidence_;
        result.capabilities_ = capabilities_;
        result.planIdentity_ = planIdentity_;
        return result;
    }
    Vector_<> PreparedCurveInstruments_::Residuals(const Vector_<>& parameters) const try {
        if (options_.jacobianMode_ == CalibrationDerivative_::Value_::AAD) {
            if (const auto* kernel = compiledKernel_->Ensure(spec_, plans_, geometry_, parameters)) {
                Vector_<> measures, extras;
                if (kernel->TryEvalResiduals(parameters, &measures, &extras) && CheckCurveAnnuityGuards(extras, compiledKernel_->guards_))
                    return CalculateResiduals(axes_, measures).raw_;
            }
        }
        return CalculateResiduals(axes_, Measures(spec_, plans_, parameters, geometry_)).raw_;
    } catch (const CalibrationError_& error) {
        auto d = error.Failure().diagnostic_;
        d.stage_ = CalibrationStage_::Value_::Evaluate;
        CurveFailure(Describe(), d);
    } catch (const std::exception& error) {
        auto d = RowDiagnostic(*axes_.observations_.front(), CalibrationStage_::Value_::Evaluate);
        d.code_ = "CalibrationNumericalFailure";
        d.message_ = String_(error.what());
        CurveFailure(Describe(), d);
    }
    CurveInstrumentCalibrationResult_ PreparedCurveInstruments_::Evaluate(const Vector_<>& parameters, bool derivatives) const try {
        auto result = Describe();
        result.parameters_ = parameters;
        const CandidateCurveProvider_<double> provider(geometry_, parameters);
        bool compiledMeasures = false;
        if (options_.jacobianMode_ == CalibrationDerivative_::Value_::AAD) {
            if (const auto* kernel = compiledKernel_->Ensure(spec_, plans_, geometry_, parameters)) {
                Vector_<> extras;
                compiledMeasures = kernel->TryEvalResiduals(parameters, &result.modelMeasures_, &extras) &&
                                   CheckCurveAnnuityGuards(extras, compiledKernel_->guards_);
            }
        }
        if (!compiledMeasures)
            result.modelMeasures_ = Measures(spec_, plans_, provider);
        result.candidateIdentity_ = CandidateIdentity(planIdentity_, parameters);
        result.curve_ = Handle_<DiscountCurve_>(provider.Target());
        ApplyResiduals(&result);
        if (derivatives) {
            result.derivativeMethod_ = options_.jacobianMode_ == CalibrationDerivative_::Value_::AAD
                                           ? CalibrationDerivative_::Value_::AAD
                                           : CalibrationDerivative_::Value_::FiniteDifference;
            if (auto jacobian = Jacobian(parameters)) {
                result.quoteJacobian_ = static_cast<XCurveJacobian_&>(*jacobian).j_;
            } else {
                result.quoteJacobian_ =
                    NativeDifferenceJacobian(parameters, static_cast<int>(plans_.size()), options_.differenceStep_, result.freeParameters_,
                                             RowDiagnostic(*spec_.observations_.front(), CalibrationStage_::Value_::Evaluate),
                                             [&](const auto& x) { return Measures(spec_, plans_, x, geometry_); });
                ValidateNativeJacobian(result.quoteJacobian_, spec_, result.freeParameters_);
            }
        }
        result.report_.reset(new CalibrationReport_(CalibrationStage_::Value_::Evaluate, axes_, {}, CurveReportData(result, "Evaluated", &plans_)));
        return result;
    } catch (const CalibrationError_& error) {
        auto d = error.Failure().diagnostic_;
        d.stage_ = CalibrationStage_::Value_::Evaluate;
        CurveFailure(Describe(), d);
    } catch (const std::exception& error) {
        auto d = RowDiagnostic(*axes_.observations_.front(), CalibrationStage_::Value_::Evaluate);
        d.code_ = "CalibrationNumericalFailure";
        d.message_ = String_(error.what());
        CurveFailure(Describe(), d);
    }
    CurveInstrumentCalibrationCandidate_::CurveInstrumentCalibrationCandidate_(CurveInstrumentCalibrationResult_ result)
        : Storable_("CurveInstrumentCalibrationCandidate", "candidate"), result_(std::move(result)) {}
    void CurveInstrumentCalibrationCandidate_::Write(Archive::Store_&) const {
        Fail("CalibrationPersistenceUnsupported", "/candidate", "session-owned result; instrument serialization is separate");
    }

    namespace {
        Vector_<> NativeParameters(const Vector_<>& coordinates, const Vector_<>& initial, const Vector_<>& scales) {
            Check(coordinates.size() == initial.size() && scales.size() == initial.size(), "InvalidCalibrationPlan", "/coordinates",
                  "fixed native coordinate layout");
            auto result = initial;
            for (size_t j = 0; j < result.size(); ++j)
                result[j] += scales[j] * coordinates[j];
            return result;
        }
        class CurveFitFunction_ final : public Underdetermined::Function_ {
            const PreparedCurveInstruments_& plan_;
            const Vector_<>& initial_;
            const Vector_<>& scales_;
            CurveSolverTrack_* track_;
            double differenceStep_;

        public:
            CurveFitFunction_(const PreparedCurveInstruments_& plan,
                              const Vector_<>& initial,
                              const Vector_<>& scales,
                              double differenceStep,
                              CurveSolverTrack_* track)
                : plan_(plan), initial_(initial), scales_(scales), track_(track), differenceStep_(differenceStep) {}
            [[nodiscard]] double BumpSize() const override { return differenceStep_; }
            Vector_<> F(const Vector_<>& coordinates) const override {
                ++track_->evaluations_;
                auto raw = plan_.Residuals(NativeParameters(coordinates, initial_, scales_));
                track_->coordinates_ = coordinates;
                track_->rawResiduals_ = raw;
                return raw;
            }
            std::unique_ptr<Underdetermined::Jacobian_> Gradient(const Vector_<>& coordinates, const Vector_<>&) const override {
                ++track_->gradients_;
                auto result = plan_.Jacobian(NativeParameters(coordinates, initial_, scales_));
                if (result) {
                    auto& j = static_cast<XCurveJacobian_&>(*result).j_;
                    for (int i = 0; i < j.Rows(); ++i)
                        for (int k = 0; k < j.Cols(); ++k)
                            j(i, k) *= scales_[k];
                }
                return result;
            }
            void Gradient(const Vector_<>& coordinates, const Vector_<>&, Matrix_<>* jacobian) const override {
                const auto layout = plan_.Describe();
                jacobian->Resize(static_cast<int>(plan_.Axes().observations_.size()), static_cast<int>(coordinates.size()));
                auto up = coordinates, down = coordinates;
                for (int j = 0; j < jacobian->Cols(); ++j) {
                    const auto [lower, upper] =
                        DifferencePoints(coordinates[j], differenceStep_, layout.freeParameters_[j],
                                         RowDiagnostic(*plan_.Spec().observations_.front(), CalibrationStage_::Value_::Evaluate));
                    up[j] = upper;
                    down[j] = lower;
                    const auto plus = F(up), minus = F(down);
                    for (int i = 0; i < jacobian->Rows(); ++i)
                        (*jacobian)(i, j) = (plus[i] - minus[i]) / (upper - lower);
                    up[j] = down[j] = coordinates[j];
                }
                ValidateNativeJacobian(*jacobian, plan_.Spec(), layout.freeParameters_);
            }
        };
        void ApproximateSettings(const CurveInstrumentSolver_& solver) {
            if (solver.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE) {
                Check(solver.fitWeight_ && std::isfinite(*solver.fitWeight_) && *solver.fitWeight_ > 0., "InvalidCalibrationObjective",
                      "/solver/fit_weight", "explicit finite positive dimensionless lambda");
                Check(solver.fitNormTolerance_ && std::isfinite(*solver.fitNormTolerance_) && *solver.fitNormTolerance_ > 0.,
                      "InvalidCalibrationObjective", "/solver/fit_norm_tolerance", "explicit finite positive scaled L2 eta");
            }
        }
        void SolverSettings(const CurveInstrumentSolver_& solver, CurveInstrumentCalibrationResult_* result) {
            Token(solver.solveMode_, "InvalidCalibrationObjective", "/solver/mode");
            Check(solver.maxEvaluations_ > 0 && solver.maxRestarts_ > 0, "InvalidCalibrationObjective", "/solver/budget", "positive budgets");
            Check(std::isfinite(solver.smoothingWeight_) && solver.smoothingWeight_ > 0., "InvalidCalibrationObjective", "/solver/smoothing_weight",
                  "finite positive native smoothing metric");
            result->solveMode_ = solver.solveMode_;
            result->fitWeight_ = solver.fitWeight_;
            result->fitNormTolerance_ = solver.fitNormTolerance_;
            ApproximateSettings(solver);
            result->parameterScales_ = solver.parameterScales_.empty() ? Vector_<>(result->initialParameters_.size(), 1.) : solver.parameterScales_;
            Check(result->parameterScales_.size() == result->initialParameters_.size(), "InvalidCalibrationObjective", "/solver/parameter_scales",
                  "one parameter scale per free native coordinate");
            for (double scale : result->parameterScales_)
                Check(std::isfinite(scale) && scale > 0., "InvalidCalibrationObjective", "/solver/parameter_scales", "finite positive scales");
        }
        std::unique_ptr<Sparse::TriDiagonal_> FitWeights(const CurveInstrumentSolver_& solver, CurveInstrumentCalibrationResult_* result) {
            Vector_<Date_> dates;
            for (const auto& parameter : result->freeParameters_)
                dates.push_back(parameter.date_);
            auto weights = BuildCurveCalibrationWeights(dates, 1, solver.smoothingWeight_);
            const int n = weights->Size();
            result->nativeWeights_.Resize(n, n);
            result->weights_.Resize(n, n);
            for (int i = 0; i < n; ++i)
                for (int j = 0; j <= i; ++j) {
                    const double native = (*weights)(i, j);
                    const double value = native * result->parameterScales_[i] * result->parameterScales_[j];
                    Check(std::isfinite(value), "InvalidCalibrationObjective", "/solver/weights", "representable S'W_theta*S");
                    Check(native == 0. || value != 0., "InvalidCalibrationObjective", "/solver/weights",
                          "nonzero metric entries remain representable");
                    result->nativeWeights_(i, j) = result->nativeWeights_(j, i) = native;
                    result->weights_(i, j) = result->weights_(j, i) = value;
                    if (i - j <= 1) {
                        weights->Set(i, j, value);
                        weights->Set(j, i, value);
                    }
                }
            result->objectiveIdentity_ = CurveInstrumentInternal::ObjectiveIdentity(*result, solver);
            return weights;
        }
        void FitState(const PreparedCurveInstruments_& plan,
                      const Underdetermined::FitResult_& solved,
                      const CurveInstrumentCalibrationOptions_& options,
                      CurveInstrumentCalibrationResult_* result) {
            result->evaluations_ = solved.evaluations_;
            result->gradients_ = solved.gradients_;
            result->termination_ = solved.termination_;
            result->fitWithinTolerance_ = solved.fitWithinTolerance_;
            if (solved.parameters_.empty())
                return;
            result->coordinates_ = solved.parameters_;
            result->parameters_ = NativeParameters(solved.parameters_, result->initialParameters_, result->parameterScales_);
            result->candidateIdentity_ = CandidateIdentity(result->planIdentity_, result->parameters_);
            ++result->diagnosticEvaluations_;
            const auto values = plan.Evaluate(result->parameters_, false);
            result->report_ = values.report_;
            result->curve_ = values.curve_;
            result->modelMeasures_ = values.modelMeasures_;
            result->rawResiduals_ = solved.rawResiduals_;
            result->scaledResiduals_ = solved.scaledResiduals_;
            result->rawNorm_ = L2(solved.rawResiduals_);
            result->scaledNorm_ = L2(solved.scaledResiduals_);
            for (double value : solved.scaledResiduals_)
                result->maxAbsScaledResidual_ = std::max(result->maxAbsScaledResidual_, std::abs(value));
            if (solved.gradients_ > 0)
                result->derivativeMethod_ = options.jacobianMode_ == CalibrationDerivative_::Value_::AAD
                                                ? CalibrationDerivative_::Value_::AAD
                                                : CalibrationDerivative_::Value_::FiniteDifference;
        }
        void DiagnosticJacobian(const PreparedCurveInstruments_& plan,
                                const CurveInstrumentCalibrationOptions_& options,
                                CurveInstrumentCalibrationResult_* result) {
            if (!options.computeQuoteJacobian_ || !result->fitWithinTolerance_)
                return;
            result->diagnosticEvaluations_ +=
                options.jacobianMode_ == CalibrationDerivative_::Value_::AAD ? 1 : 1 + 2 * static_cast<int>(result->parameters_.size());
            result->diagnosticGradients_ = 1;
            const auto values = plan.Evaluate(result->parameters_);
            result->quoteJacobian_ = values.quoteJacobian_;
            result->report_ = values.report_;
            result->derivativeMethod_ = options.jacobianMode_ == CalibrationDerivative_::Value_::AAD
                                            ? CalibrationDerivative_::Value_::AAD
                                            : CalibrationDerivative_::Value_::FiniteDifference;
        }
        void ValidateStageContexts(const MultiCurveInstrumentCalibrationSpec_& spec) {
            Check(!spec.stages_.empty(), "InvalidCalibrationPlan", "/stages", "nonempty ordered curve stages");
            for (const auto& stage : spec.stages_) {
                Check(!stage.market_.term_, "InvalidCalibrationPlan", "/stages", "named term targets require an explicit binding per fit");
                Check(!CurveInstrumentInternal::HasOvernightContext(stage), "UnsupportedCompoundedOisExecution", "/stages",
                      "single-context ON calibration; legacy tenor staging is not admitted");
            }
            const auto& first = spec.stages_.front().geometry_;
            for (size_t i = 1; i < spec.stages_.size(); ++i) {
                const auto& geometry = spec.stages_[i].geometry_;
                Check(geometry.ccy_ == first.ccy_ && geometry.today_ == first.today_, "CalibrationContextMismatch",
                      "/stages/" + OrdinalText(i) + "/geometry", "same currency and valuation across ordered curve stages");
            }
        }
        [[noreturn]] void UnsuccessfulFit(const Underdetermined::FitResult_& solved, const CurveInstrumentCalibrationResult_& result) {
            auto d = RowDiagnostic(*result.axes_.observations_.front(), CalibrationStage_::Value_::Solve);
            d.code_ = solved.termination_;
            d.field_ = "/solver";
            d.expected_ = result.solveMode_ == CurveSolveMode_::Value_::EXACT ? "finite scaled infinity norm <=1" : "finite scaled L2 norm <=eta";
            d.actual_ = "raw norm=" + NumberText(result.rawNorm_) + "; scaled L2=" + NumberText(result.scaledNorm_) +
                        "; evaluations=" + OrdinalText(result.evaluations_) + "; gradients=" + OrdinalText(result.gradients_);
            if (solved.cause_)
                try {
                    std::rethrow_exception(solved.cause_);
                } catch (const CalibrationError_& error) {
                    d = error.Failure().diagnostic_;
                    d.stage_ = CalibrationStage_::Value_::Solve;
                } catch (const std::exception& error) {
                    d.message_ = String_(error.what());
                }
            CurveFailure(result, d);
        }
    } // namespace
    CurveInstrumentCalibrationResult_ CalibrateCurveInstruments(const CurveInstrumentCalibrationSpec_& spec,
                                                                const CurveInstrumentCalibrationOptions_& options) {
        RecordCurveCalibrationInvocation();
        CurveInstrumentCalibrationResult_ result;
        try {
            result.axes_ = BuildCalibrationObservationAxes(spec.observations_);
            const PreparedCurveInstruments_ plan(spec, options);
            result = plan.Describe();
            result.initialParameters_ = ResolveCurveCalibrationInitialGuess(NativeGeometry(plan.Spec()));
            SolverSettings(spec.solver_, &result);
            const auto weights = FitWeights(spec.solver_, &result);
            const auto metricIdentity = CurveInstrumentInternal::MetricIdentity(result.nativeWeights_);
            CurveSolverTrack_ track;
            const CurveFitFunction_ function(plan, result.initialParameters_, result.parameterScales_, options.differenceStep_, &track);
            const auto solved = RunTrackedCurveCalibration(function, result.initialParameters_.size(), result.axes_, spec.solver_, *weights, track);
            FitState(plan, solved, options, &result);
            if (!solved.fitWithinTolerance_)
                UnsuccessfulFit(solved, result);
            DiagnosticJacobian(plan, options, &result);
            auto data = CurveReportData(result, "Succeeded");
            data.summary_.converged_ = result.fitWithinTolerance_;
            result.report_.reset(new CalibrationReport_(CalibrationStage_::Value_::Solve, result.axes_, {}, data));
            result.evidence_.reset(new CurveInstrumentCalibrationEvidence_(result.evidence_->ConfigurationIdentity(), result.planIdentity_,
                                                                           result.candidateIdentity_, result.objectiveIdentity_, metricIdentity));
            return result;
        } catch (const CalibrationError_& error) {
            CurveFailure(std::move(result), error.Failure().diagnostic_);
        } catch (const std::exception& error) {
            CalibrationDiagnostic_ d;
            d.code_ = "CalibrationNumericalFailure";
            d.stage_ = result.initialParameters_.empty() ? CalibrationStage_(CalibrationStage_::Value_::Prepare)
                                                         : CalibrationStage_(CalibrationStage_::Value_::Solve);
            d.message_ = String_(error.what());
            CurveFailure(std::move(result), d);
        }
    }
    MultiCurveInstrumentCalibrationResult_ CalibrateCurveInstruments(const MultiCurveInstrumentCalibrationSpec_& spec,
                                                                     const CurveInstrumentCalibrationOptions_& options) {
        ValidateStageContexts(spec);
        MultiCurveInstrumentCalibrationResult_ result;
        for (auto stage : spec.stages_) {
            for (const auto& entry : result.discountCurves_)
                stage.market_.discountCurves_.insert(entry);
            for (const auto& entry : result.forwardCurves_)
                stage.market_.forwardCurves_.insert(entry);
            if (!stage.geometry_.calibrateDiscountCurve_ && !stage.geometry_.baseCurve_) {
                const auto found = stage.market_.discountCurves_.find(stage.geometry_.targetCollateral_);
                Check(found != stage.market_.discountCurves_.end(), "CalibrationContextMismatch", "/stages/base",
                      "previously calibrated or explicit discount base");
                stage.geometry_.baseCurve_ = found->second;
            }
            auto calibrated = CalibrateCurveInstruments(stage, options);
            if (stage.geometry_.calibrateDiscountCurve_)
                result.discountCurves_[stage.geometry_.targetCollateral_] = calibrated.curve_;
            else
                result.forwardCurves_[stage.geometry_.targetTenor_] = calibrated.curve_;
            result.stages_.push_back(std::move(calibrated));
        }
        return result;
    }
    LegacyCurveObjectiveMapping_ ImportLegacyCurveObjective(const CurveCalibrationSpec_& spec, const CurveCalibrationOptions_& options) {
        ValidateCurveCalibrationSpec(spec);
        LegacyCurveObjectiveMapping_ result;
        result.nativeSpec_ = spec;
        result.nativeOptions_ = options;
        result.rows_ = static_cast<int>(spec.instruments_.size());
        result.legacyTau_ = spec.tolerance_;
        result.legacyFitTolerance_ = spec.fitTolerance_;
        const double ratio = spec.tolerance_ / spec.fitTolerance_;
        const double weight = static_cast<double>(result.rows_) * ratio * ratio;
        if (std::isfinite(weight) && weight > 0.)
            result.fitWeight_ = weight;
        result.fitNormTolerance_ = spec.fitTolerance_;
        return result;
    }
    CurveCalibrationResult_ CalibrateLegacyCurve(const LegacyCurveObjectiveMapping_& imported) {
        return CalibrateYieldCurve(imported.nativeSpec_, imported.nativeOptions_);
    }
} // namespace Dal
