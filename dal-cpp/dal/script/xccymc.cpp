#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

#include <dal/calibration/validation_internal.hpp>
#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/xccygaussianmoments.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/script/xccymc_internal.hpp>
#include <dal/storage/json.hpp>

namespace Dal {
    namespace {
        using namespace CalibrationInternal;
        using XccyMcInternal::CouponViews_;
        CouponViews_ CouponViews(const PreparedCalibrationInstrument_& admitted) {
            Check(std::holds_alternative<CalibrationXccy_>(admitted.Descriptor()), "MCCrossCurrencyUnsupported", "/instrument",
                  "complete admitted XCCY source");
            const auto& declaration = admitted.Instrument()->Definition()->Spec().parameters_[1];
            double lo = declaration.lower_.value_or(-std::numeric_limits<double>::max());
            double hi = declaration.upper_.value_or(std::numeric_limits<double>::max());
            if (declaration.lower_ && !declaration.lowerInclusive_)
                lo = std::nextafter(lo, std::numeric_limits<double>::infinity());
            if (declaration.upper_ && !declaration.upperInclusive_)
                hi = std::nextafter(hi, -std::numeric_limits<double>::infinity());
            Check(lo <= hi, "CalibrationNumericalFailure", "/execution/affine_binding_interval", "representable coupon interval");
            double low = std::clamp(0., lo, hi), high = std::clamp(1., lo, hi);
            if (low == high) {
                const double coupon = std::get<CalibrationXccy_>(admitted.Descriptor())->coupon_;
                low = std::clamp(coupon - 1., lo, hi);
                high = std::clamp(coupon + 1., lo, hi);
            }
            if (low == high) {
                low = lo;
                high = hi;
            }
            Check(std::isfinite(high - low) && high > low, "CalibrationNumericalFailure", "/execution/affine_binding_interval",
                  "two distinct finite admissible coupon bindings for affine coefficients");
            return {low, high};
        }
        Handle_<CalibrationInstrument_> Rebind(const Handle_<CalibrationInstrument_>& instrument, double coupon) {
            CalibrationParameterBindings_ bindings;
            bindings.values_.push_back({"K", coupon, CalibrationValueUnit_::Parse("BasisSpread")});
            return BindCalibrationInstrumentParameters(instrument, bindings);
        }
        CalibrationPreparationContext_ Freeze(const PreparedCalibrationInstrument_& admitted, const CalibrationPreparationContext_& context) {
            Check(context.xccy_ && std::holds_alternative<CalibrationXccy_>(admitted.Descriptor()), "MCCrossCurrencyUnsupported", "/instrument",
                  "complete admitted XCCY source and dedicated execution context");
            auto frozen = context;
            auto xccy = *context.xccy_;
            xccy.fixings_ = std::get<CalibrationXccy_>(admitted.Descriptor())->fixings_;
            frozen.xccy_ = std::make_shared<const XccyScriptContext_>(std::move(xccy));
            return frozen;
        }
        CalibrationMcMapping_ Mapping(const AAD::XccyGaussian_<double>& model, int seed) {
            CalibrationMcMapping_ mapping;
            mapping.dimension_ = model.SimDim();
            mapping.seed_ = seed;
            mapping.numeraire_ = "dal.domestic-collateral-bank/1";
            for (size_t i = 0; i < model.Grid().size(); ++i) {
                mapping.timeline_.push_back((model.Grid()[i] - model.Grid().front()) / 365.);
                if (i == 0)
                    continue;
                for (const auto& slot : model.InnovationSlots())
                    mapping.normalCoordinates_.push_back("interval:" + Date::ToString(model.Grid()[i - 1]) + ":" + Date::ToString(model.Grid()[i]) +
                                                         ":innovation:" + slot);
            }
            Check(mapping.normalCoordinates_.size() == mapping.dimension_, "CalibrationContextMismatch", "/sampling/mapping",
                  "five explicit innovation coordinates per advancing interval");
            mapping.identity_ = XccyMcInternal::MappingIdentity(mapping);
            return mapping;
        }
        [[noreturn]] void OwnFailure(const Handle_<CalibrationInstrument_>& instrument,
                                     const String_& measure,
                                     const Handle_<XccyGaussianModelData_>& candidate,
                                     const CalibrationError_& error,
                                     CalibrationStage_ stage) {
            auto diagnostic = error.Failure().diagnostic_;
            diagnostic.instrumentId_ = instrument ? instrument->Id() : "";
            diagnostic.measureId_ = measure;
            diagnostic.stage_ = stage;
            const Handle_<CalibrationReport_> report(new CalibrationReport_(stage, {}, {diagnostic}));
            throw CalibrationError_(
                __FILE__, __LINE__, __func__,
                std::make_shared<const CalibrationFailure_>(CalibrationFailure_{diagnostic, report, Handle_<Storable_>(candidate)}));
        }
        template <class T_> struct PathPrice_ {
            T_ value_{0.};
            double roundingBound_ = 0.;
        };
        template <class T_> PathPrice_<T_> Price(const Script::PreparedXccyScript_& script, const Script::XccyScriptPath_<T_>& path, bool compiled) {
            PathPrice_<T_> result;
            const auto payments = script.EvaluatePayments(path, compiled);
            for (const auto& payment : payments) {
                result.value_ += payment.discountedAmount_;
                result.roundingBound_ += std::abs(Value(payment.discountedAmount_));
            }
            result.roundingBound_ *= (1. + 2. * static_cast<double>(payments.size())) * std::numeric_limits<double>::epsilon();
            return result;
        }
        template <class T_> void RequireResolved(const PathPrice_<T_>& low, const PathPrice_<T_>& high, const CouponViews_& views) {
            const double epsilon = std::numeric_limits<double>::epsilon();
            const double rounding = low.roundingBound_ + high.roundingBound_ + epsilon * (std::abs(Value(low.value_)) + std::abs(Value(high.value_)));
            const double resolution = std::sqrt(epsilon) * std::max(views.high_ - views.low_, std::abs(Value(high.value_) - Value(low.value_)));
            CalibrationDiagnostic_ diagnostic;
            diagnostic.message_ = "Admissible coupon price subtraction cannot resolve affine coefficients above floating-point cancellation";
            Check(std::isfinite(rounding), "CalibrationNumericalFailure", "/execution/affine_coefficients", "finite gross cashflow rounding bound",
                  "nonfinite rounding bound", diagnostic);
            Check(rounding <= resolution, "CalibrationNumericalFailure", "/execution/affine_coefficients",
                  "cashflow rounding bound within sqrt(machine epsilon) coefficient resolution",
                  String_("rounding_bound=" + Jcs(Num(rounding)) + "; resolution=" + Jcs(Num(resolution))), diagnostic);
        }
        template <class T_> std::unique_ptr<AAD::RecordingScope_> Recording() {
            if constexpr (std::is_same_v<T_, AAD::Number_>) {
                Check(!AAD::Tape()->multi_ && AAD::Tape()->numAdj_ == 1, "DerivativeUnavailable", "/derivatives/tape", "scalar native tape");
                try {
                    auto recording = std::make_unique<AAD::RecordingScope_>();
                    recording->StartRecording();
                    return recording;
                } catch (const Exception_& error) {
                    Fail("DerivativeUnavailable", "/derivatives/tape", "available independent scalar recording", String_(error.what()));
                }
            }
            return {};
        }
        template <class T_> class Execution_ {
            std::unique_ptr<AAD::RecordingScope_> recording_;
            Script::XccyScriptPathProvider_<T_> zero_, unit_;
            std::optional<AAD::Checkpoint_> checkpoint_;
            Matrix_<> nativeMap_;
            Vector_<size_t> columns_;

            Vector_<> Gradient(T_* root) {
                Vector_<> values(columns_.size(), 0.);
                if constexpr (std::is_same_v<T_, AAD::Number_>) {
                    recording_->ClearAdjoints();
                    Adjoint(*root) = 1.;
                    recording_->Reverse();
                    for (size_t j = 0; j < columns_.size(); ++j)
                        for (size_t row = 0; row < zero_.Model().Parameters().size(); ++row)
                            values[j] += nativeMap_(static_cast<int>(row), static_cast<int>(columns_[j])) *
                                         (Adjoint(*zero_.Model().Parameters()[row]) + Adjoint(*unit_.Model().Parameters()[row]));
                }
                return values;
            }
            void Finish(CalibrationMcResult_* estimate) {
                if constexpr (std::is_same_v<T_, AAD::Number_>) {
                    recording_->FinishRecording();
                    estimate->peakTapeNodes_ = std::max(estimate->peakTapeNodes_, static_cast<size_t>(AAD::Tape()->nodes_.Size()));
                    estimate->peakTapeBytes_ = std::max(estimate->peakTapeBytes_, AAD::MeasureTape(*AAD::Tape()).capacityBytes_);
                }
            }

        public:
            Execution_(const Script::PreparedXccyScript_& zero,
                       const Script::PreparedXccyScript_& unit,
                       const Handle_<XccyGaussianModelData_>& data,
                       const XccyMcSettings_& settings)
                : recording_(Recording<T_>()), zero_(zero, data), unit_(unit, data) {
                if constexpr (std::is_same_v<T_, AAD::Number_>) {
                    Vector_<String_> labels;
                    nativeMap_ = XccyGaussianMomentNativeMap(*data, &labels);
                    Check(zero_.Model().ParameterLabels() == XccyGaussianMomentInputs(*data).labels_, "CalibrationContextMismatch",
                          "/derivatives/mapping", "runtime and snapshot map have identical ordered axes");
                    columns_ = CalibrationMcParameterColumns(labels, settings.parameterLabels_);
                    checkpoint_ = recording_->MakeCheckpoint();
                    recording_->FinishRecording();
                }
            }
            void RequireMapping(size_t dimension) const {
                Check(zero_.Model().SimDim() == dimension && zero_.Model().Grid() == unit_.Model().Grid(), "CalibrationContextMismatch",
                      "/sampling/mapping", "unchanged prepared grid and five-slot mapping");
            }
            CalibrationAffineCoefficients_ Coefficients(const Script::PreparedXccyScript_& zero,
                                                        const Script::PreparedXccyScript_& unit,
                                                        const Vector_<>& normals,
                                                        const CouponViews_& views,
                                                        bool compiled,
                                                        CalibrationMcResult_* estimate) {
                if constexpr (std::is_same_v<T_, AAD::Number_>)
                    recording_->Restore(*checkpoint_);
                const auto low = Price(zero, zero_.GeneratePath(normals), compiled);
                const auto high = Price(unit, unit_.GeneratePath(normals), compiled);
                T_ aRoot = (high.value_ - low.value_) / (views.high_ - views.low_);
                T_ bRoot = low.value_ - views.low_ * aRoot;
                const double b = Value(bRoot), a = Value(aRoot);
                Check(std::isfinite(a) && std::isfinite(b), "CalibrationNumericalFailure", "/execution/payment", "finite source A/B");
                RequireResolved(low, high, views);
                Finish(estimate);
                const auto db = Gradient(&bRoot), da = Gradient(&aRoot);
                return {a, b, da, db};
            }
        };
    } // namespace

    namespace {
        struct RateFactorSpec_ {
            size_t sampleId_;
            String_ currency_;
            String_ tenor_;
            Date_ start_;
            Date_ end_;
            int stateSlot_;
            double hDelta_;
        };
    } // namespace

    struct XccyMcInternal::CompiledXccyKernel_ {
        AAD::Jit::Kernel_ kernel_;
        size_t nSteps_ = 0;
        size_t nGrid_ = 0;
        size_t nCoeffs_ = 0;
        size_t dim_ = 0;
        size_t workspaceBytes_ = 0;
        double lowRoundFactor_ = 0.0;
        double highRoundFactor_ = 0.0;
        CouponViews_ views_{0.0, 1.0};
        Vector_<RateFactorSpec_> rateSpecs_;
    };

    void XccyMcInternal::CoefficientExecution_::NextBatch(const Vector_<Vector_<>>& normalsBatch,
                                                          CalibrationMcResult_* estimate,
                                                          Vector_<CalibrationAffineCoefficients_>* out,
                                                          size_t* failedIndex) {
        out->clear();
        out->reserve(normalsBatch.size());
        for (size_t k = 0; k < normalsBatch.size(); ++k) {
            if (failedIndex)
                *failedIndex = k;
            out->push_back(Next(normalsBatch[k], estimate));
        }
    }

    void XccyMcInternal::CoefficientExecution_::AccumulateBatch(const Vector_<Vector_<>>& normalsBatch,
                                                                size_t totalBatchPaths,
                                                                CalibrationMcResult_* estimate,
                                                                CalibrationMcBatchValue_* batch,
                                                                size_t* failedIndex) {
        for (size_t k = 0; k < normalsBatch.size(); ++k) {
            if (failedIndex)
                *failedIndex = k;
            Accumulate(Next(normalsBatch[k], estimate), totalBatchPaths, batch);
        }
    }

    namespace {
        struct RecordedPaymentSums_ {
            AAD::Jit::RecordNumber_ value_{0.0};
            AAD::Jit::RecordNumber_ absSum_{0.0};
            double roundFactor_ = 0.0;
            bool empty_ = true;
        };

        RecordedPaymentSums_ SumRecordedPayments(const Vector_<Script::XccyScriptPayment_<AAD::Jit::RecordNumber_>>& payments) {
            RecordedPaymentSums_ out;
            out.empty_ = payments.empty();
            for (const auto& p : payments) {
                out.value_ = out.value_ + p.discountedAmount_;
                out.absSum_ = out.absSum_ + Dal::abs(p.discountedAmount_);
            }
            out.roundFactor_ = (1.0 + 2.0 * static_cast<double>(payments.size())) * std::numeric_limits<double>::epsilon();
            return out;
        }

        using RateKey_ = std::tuple<size_t, String_, String_, Date_, Date_>;

        void CollectScriptRates(const Script::PreparedXccyScript_& script,
                                const AAD::XccyGaussian_<double>& model,
                                std::map<RateKey_, size_t>* keyMap,
                                Vector_<RateFactorSpec_>* specs,
                                Vector_<size_t>* obsToSpec) {
            const auto& reqs = script.Observations().Requests();
            const auto& details = script.Requests();
            const auto& grid = model.Grid();
            *obsToSpec = Vector_<size_t>(reqs.size(), std::numeric_limits<size_t>::max());
            for (size_t id = 0; id < reqs.size(); ++id) {
                if (!reqs[id].modelSlot_ || details[id].kind_ != Script::XccyObservationKind_::Value_::RateFixing)
                    continue;
                const size_t sampleId = reqs[id].modelSlot_->sampleId_;
                const RateKey_ key{sampleId, details[id].currency_, details[id].tenor_, details[id].start_, details[id].end_};
                const auto [it, inserted] = keyMap->emplace(key, specs->size());
                if (inserted) {
                    const double a = model.CurrencyReversion(details[id].currency_);
                    const Date_ t = grid[sampleId];
                    const double hDelta = static_cast<double>(XccyGaussianDetail::H(a, (details[id].end_ - t) / 365.)) -
                                          static_cast<double>(XccyGaussianDetail::H(a, (details[id].start_ - t) / 365.));
                    const int slot = model.IsForeignCurrency(details[id].currency_) ? 1 : 0;
                    specs->push_back({sampleId, details[id].currency_, details[id].tenor_, details[id].start_, details[id].end_, slot, hDelta});
                }
                (*obsToSpec)[id] = it->second;
            }
        }

        template <class T_>
        void ExtractModelCoefficients(const AAD::XccyGaussian_<T_>& model, const Vector_<RateFactorSpec_>& rateSpecs, Vector_<T_>* coeffs) {
            const size_t nSteps = model.StepCount();
            const auto& grid = model.Grid();
            coeffs->clear();
            coeffs->reserve(20 * nSteps + 2 * grid.size() + rateSpecs.size());
            for (size_t s = 0; s < nSteps; ++s) {
                const auto& shift = model.StepShift(s);
                for (int i = 0; i < 5; ++i)
                    coeffs->push_back(shift[i]);
                const auto& lower = model.StepLower(s);
                for (int i = 0; i < 5; ++i)
                    for (int j = 0; j <= i; ++j)
                        coeffs->push_back(lower(i, j));
            }
            for (const auto& date : grid) {
                const AAD::XccyGaussianState_<T_> zero{date};
                coeffs->push_back(model.DomesticNumeraire(zero));
                coeffs->push_back(model.Spot(zero));
            }
            for (const auto& spec : rateSpecs)
                coeffs->push_back(model.ZeroStateForwardFactor(spec.currency_, spec.tenor_, grid[spec.sampleId_], spec.start_, spec.end_));
        }

        Vector_<std::array<AAD::Jit::RecordNumber_, 5>> RecordGaussianStates(const AAD::XccyGaussian_<double>& model,
                                                                             const Vector_<AAD::Jit::RecordNumber_>& coeffs,
                                                                             const Vector_<AAD::Jit::RecordNumber_>& recNormals,
                                                                             size_t* cursor) {
            const size_t nSteps = model.StepCount();
            Vector_<std::array<AAD::Jit::RecordNumber_, 5>> states(nSteps + 1);
            for (auto& v : states[0])
                v = AAD::Jit::RecordNumber_(0.0);
            for (size_t s = 0; s < nSteps; ++s) {
                const auto& flow = model.StepFlow(s);
                auto& next = states[s + 1];
                for (int i = 0; i < 5; ++i)
                    next[i] = coeffs[(*cursor)++];
                for (int i = 0; i < 5; ++i) {
                    for (int j = 0; j < 5; ++j)
                        if (flow(i, j) != 0.0)
                            next[i] = next[i] + flow(i, j) * states[s][j];
                    for (int j = 0; j <= i; ++j)
                        next[i] = next[i] + coeffs[(*cursor)++] * recNormals[5 * s + j];
                }
            }
            return states;
        }

        void PopulateRecordedScenario(const Script::PreparedXccyScript_& script,
                                      const Vector_<AAD::Jit::RecordNumber_>& numeraires,
                                      const Vector_<AAD::Jit::RecordNumber_>& spots,
                                      const Vector_<AAD::Jit::RecordNumber_>& rateFactors,
                                      const Vector_<size_t>& obsToSpec,
                                      AAD::Scenario_<AAD::Jit::RecordNumber_>* samples) {
            AAD::AllocatePath(script.DefLine(), *samples);
            for (size_t g = 0; g < numeraires.size(); ++g) {
                (*samples)[g].numeraire_ = numeraires[g];
                (*samples)[g].spot_ = spots[g];
            }
            const auto& reqs = script.Observations().Requests();
            const auto& details = script.Requests();
            for (size_t id = 0; id < reqs.size(); ++id) {
                if (!reqs[id].modelSlot_)
                    continue;
                const auto slot = *reqs[id].modelSlot_;
                auto& dst = (*samples)[slot.sampleId_].observations_[slot.outputId_];
                if (details[id].kind_ == Script::XccyObservationKind_::Value_::RateFixing)
                    dst = (rateFactors[obsToSpec[id]] - 1.0) / details[id].accrual_;
                else
                    dst = spots[slot.sampleId_];
            }
        }

        void BuildPathPrimitives(const Vector_<std::array<AAD::Jit::RecordNumber_, 5>>& states,
                                 const Vector_<AAD::Jit::RecordNumber_>& coeffs,
                                 const Vector_<RateFactorSpec_>& rateSpecs,
                                 size_t* cursor,
                                 Vector_<AAD::Jit::RecordNumber_>* numeraires,
                                 Vector_<AAD::Jit::RecordNumber_>* spots,
                                 Vector_<AAD::Jit::RecordNumber_>* rateFactors) {
            const size_t nGrid = states.size();
            numeraires->Resize(nGrid);
            spots->Resize(nGrid);
            for (size_t g = 0; g < nGrid; ++g) {
                const auto num0 = coeffs[(*cursor)++];
                const auto spot0 = coeffs[(*cursor)++];
                (*numeraires)[g] = g == 0 ? num0 : num0 * Dal::exp(states[g][2]);
                (*spots)[g] = g == 0 ? spot0 : spot0 * Dal::exp(states[g][2] - states[g][3] + states[g][4]);
            }
            rateFactors->Resize(rateSpecs.size());
            for (size_t k = 0; k < rateSpecs.size(); ++k) {
                const auto rate0 = coeffs[(*cursor)++];
                const auto& r = rateSpecs[k];
                (*rateFactors)[k] = r.sampleId_ == 0 ? rate0 : rate0 * Dal::exp(r.hDelta_ * states[r.sampleId_][r.stateSlot_]);
            }
        }

        void MarkXccyScopeInputs(const Vector_<>& probeCoeffs,
                                 size_t dim,
                                 AAD::Jit::RecordScope_* scope,
                                 Vector_<AAD::Jit::RecordNumber_>* recCoeffs,
                                 Vector_<AAD::Jit::RecordNumber_>* recNormals) {
            recCoeffs->Resize(probeCoeffs.size());
            for (size_t i = 0; i < probeCoeffs.size(); ++i)
                (*recCoeffs)[i] = scope->MarkInput(probeCoeffs[i]);
            recNormals->Resize(dim);
            for (size_t d = 0; d < dim; ++d)
                (*recNormals)[d] = scope->MarkInputNoDiff(0.0);
        }

        std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> BuildCompiledXccyKernel(const Script::PreparedXccyScript_& zero,
                                                                                           const Script::PreparedXccyScript_& unit,
                                                                                           const Handle_<XccyGaussianModelData_>& model,
                                                                                           const CouponViews_& views) {
            const auto start = std::chrono::steady_clock::now();
            const Script::XccyScriptPathProvider_<double> lowProv(zero, model), highProv(unit, model);
            const size_t dim = lowProv.Model().SimDim();
            if (dim == 0 || lowProv.Model().Grid() != highProv.Model().Grid())
                return nullptr;
            std::map<RateKey_, size_t> keyMap;
            Vector_<RateFactorSpec_> rateSpecs;
            Vector_<size_t> lowObsToSpec, highObsToSpec;
            CollectScriptRates(zero, lowProv.Model(), &keyMap, &rateSpecs, &lowObsToSpec);
            CollectScriptRates(unit, highProv.Model(), &keyMap, &rateSpecs, &highObsToSpec);
            Vector_<> probeCoeffs;
            ExtractModelCoefficients(lowProv.Model(), rateSpecs, &probeCoeffs);

            AAD::Jit::RecordScope_ scope;
            Vector_<AAD::Jit::RecordNumber_> recCoeffs, recNormals;
            MarkXccyScopeInputs(probeCoeffs, dim, &scope, &recCoeffs, &recNormals);

            size_t cursor = 0;
            const auto states = RecordGaussianStates(lowProv.Model(), recCoeffs, recNormals, &cursor);
            Vector_<AAD::Jit::RecordNumber_> numeraires, spots, rateFactors;
            BuildPathPrimitives(states, recCoeffs, rateSpecs, &cursor, &numeraires, &spots, &rateFactors);

            AAD::Scenario_<AAD::Jit::RecordNumber_> lowSamples, highSamples;
            PopulateRecordedScenario(zero, numeraires, spots, rateFactors, lowObsToSpec, &lowSamples);
            PopulateRecordedScenario(unit, numeraires, spots, rateFactors, highObsToSpec, &highSamples);
            const auto low = SumRecordedPayments(zero.RecordPayments(lowSamples));
            const auto high = SumRecordedPayments(unit.RecordPayments(highSamples));
            if (low.empty_ && high.empty_)
                return nullptr;
            const auto aRoot = (high.value_ - low.value_) / (views.high_ - views.low_);
            const auto bRoot = low.value_ - views.low_ * aRoot;
            for (const auto& outVal : {aRoot, bRoot, low.value_, high.value_, low.absSum_, high.absSum_})
                scope.MarkOutput(outVal);
            auto kernel = scope.CompileWide();
            if (!kernel.cacheHit_)
                AAD::Jit::CountCompile(kernel.codeBytes_, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            auto out = std::make_shared<XccyMcInternal::CompiledXccyKernel_>();
            out->workspaceBytes_ = kernel.workspacePacks_ * kernel.lanes_ * sizeof(double) + kernel.codeBytes_;
            out->kernel_ = std::move(kernel);
            out->nSteps_ = lowProv.Model().StepCount();
            out->nGrid_ = lowProv.Model().Grid().size();
            out->nCoeffs_ = probeCoeffs.size();
            out->dim_ = dim;
            out->lowRoundFactor_ = low.roundFactor_;
            out->highRoundFactor_ = high.roundFactor_;
            out->views_ = views;
            out->rateSpecs_ = std::move(rateSpecs);
            return out;
        }

        std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> TryCompileXccyKernel(const Script::PreparedXccyScript_& zero,
                                                                                        const Script::PreparedXccyScript_& unit,
                                                                                        const Handle_<XccyGaussianModelData_>& model,
                                                                                        const CouponViews_& views) {
            if (!AAD::CaptureEngine().jit_ || !AAD::Jit::Available())
                return nullptr;
            try {
                return BuildCompiledXccyKernel(zero, unit, model, views);
            } catch (const AAD::Jit::Unsupported_&) {
                return nullptr;
            } catch (const CalibrationError_&) {
                return nullptr;
            } catch (const Exception_&) {
                return nullptr;
            }
        }

        void CheckResolvedScalar(double lowVal, double highVal, double lowBound, double highBound, const CouponViews_& views) {
            const double epsilon = std::numeric_limits<double>::epsilon();
            const double rounding = lowBound + highBound + epsilon * (std::abs(lowVal) + std::abs(highVal));
            const double resolution = std::sqrt(epsilon) * std::max(views.high_ - views.low_, std::abs(highVal - lowVal));
            if (std::isfinite(rounding) && rounding <= resolution)
                return;
            CalibrationDiagnostic_ diagnostic;
            diagnostic.message_ = "Admissible coupon price subtraction cannot resolve affine coefficients above floating-point cancellation";
            Check(std::isfinite(rounding), "CalibrationNumericalFailure", "/execution/affine_coefficients", "finite gross cashflow rounding bound",
                  "nonfinite rounding bound", diagnostic);
            Check(rounding <= resolution, "CalibrationNumericalFailure", "/execution/affine_coefficients",
                  "cashflow rounding bound within sqrt(machine epsilon) coefficient resolution",
                  String_("rounding_bound=" + Jcs(Num(rounding)) + "; resolution=" + Jcs(Num(resolution))), diagnostic);
        }

        template <class PackT_> class JitExecution_ final : public XccyMcInternal::CoefficientExecution_ {
            static constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> compiled_;
            bool aad_;
            std::unique_ptr<AAD::RecordingScope_> stage1Recording_;
            std::unique_ptr<Script::XccyScriptPathProvider_<AAD::Number_>> stage1Provider_;
            Vector_<AAD::Number_> stage1Coeffs_;
            size_t stage1Nodes_ = 0;
            size_t stage1Bytes_ = 0;
            Matrix_<> nativeMap_;
            Vector_<size_t> columns_;
            std::vector<PackT_> space_;
            Vector_<> batchGradA_;
            Vector_<> batchGradB_;
            Vector_<> laneGrad_;

            void RecordStats(CalibrationMcResult_* estimate) const {
                if (!aad_ || !estimate)
                    return;
                estimate->peakTapeNodes_ = std::max(estimate->peakTapeNodes_, stage1Nodes_);
                estimate->peakTapeBytes_ = std::max(estimate->peakTapeBytes_, std::max(stage1Bytes_, compiled_->workspaceBytes_));
            }

            void ValidateNormalsChunk(const Vector_<Vector_<>>& normalsBatch, size_t* failedIndex) const {
                const size_t dim = compiled_->dim_;
                for (size_t k = 0; k < normalsBatch.size(); ++k) {
                    if (failedIndex)
                        *failedIndex = k;
                    if (normalsBatch[k].size() != dim)
                        XccyGaussianDetail::Check(false, "InvalidCalibrationPlan", "/model/innovations",
                                                  "prepared grid and exactly five normals per advancing interval");
                    for (size_t d = 0; d < dim; ++d)
                        if (!std::isfinite(normalsBatch[k][d]))
                            XccyGaussianDetail::NumericalCheck(false, "innovation");
                }
            }

            void PackChunk(const Vector_<Vector_<>>& normalsBatch, size_t* failedIndex) {
                ValidateNormalsChunk(normalsBatch, failedIndex);
                const size_t live = normalsBatch.size();
                const size_t base = compiled_->nCoeffs_;
                for (size_t d = 0; d < compiled_->dim_; ++d) {
                    auto& pack = space_[base + d];
                    for (size_t k = 0; k < live; ++k)
                        pack[k] = normalsBatch[k][d];
                    for (size_t k = live; k < LANES; ++k)
                        pack[k] = 0.0;
                }
            }

            void ValidateOutputs(size_t live, size_t* failedIndex) const {
                const auto& out = compiled_->kernel_.outputs_;
                for (size_t k = 0; k < live; ++k) {
                    if (failedIndex)
                        *failedIndex = k;
                    const double a = space_[out[0]][k], b = space_[out[1]][k];
                    if (!(std::isfinite(a) && std::isfinite(b)))
                        Check(false, "CalibrationNumericalFailure", "/execution/payment", "finite source A/B");
                    CheckResolvedScalar(space_[out[2]][k], space_[out[3]][k], space_[out[4]][k] * compiled_->lowRoundFactor_,
                                        space_[out[5]][k] * compiled_->highRoundFactor_, compiled_->views_);
                }
            }

            void SweepCoeffs(size_t outSlot, size_t firstLane, size_t laneCount, Vector_<>* accum, bool reset) {
                const auto& kernel = compiled_->kernel_;
                kernel.ClearSeeds(space_.data());
                for (size_t k = 0; k < laneCount; ++k)
                    space_[kernel.outputSeeds_[outSlot]][firstLane + k] = 1.0;
                kernel.ClearAdjoints(space_.data());
                kernel.Reverse(space_.data());
                AAD::Jit::CountSweep(true);
                for (size_t c = 0; c < compiled_->nCoeffs_; ++c) {
                    const auto& grad = space_[kernel.primalPacks_ + c];
                    double sum = 0.0;
                    for (size_t k = 0; k < laneCount; ++k)
                        sum += grad[firstLane + k];
                    (*accum)[c] = reset ? sum : ((*accum)[c] + sum);
                }
            }

            void PullbackStage1(const Vector_<>& coeffGrad, double scale, Vector_<>* dst) const {
                stage1Recording_->ClearAdjoints();
                for (size_t c = 0; c < stage1Coeffs_.size(); ++c)
                    if (coeffGrad[c] != 0.0 && !stage1Coeffs_[c].IsPassive())
                        Adjoint(stage1Coeffs_[c]) += coeffGrad[c];
                stage1Recording_->Reverse();
                const auto& params = stage1Provider_->Model().Parameters();
                for (size_t j = 0; j < columns_.size(); ++j) {
                    double acc = 0.0;
                    const int col = static_cast<int>(columns_[j]);
                    for (size_t row = 0; row < params.size(); ++row)
                        acc += nativeMap_(static_cast<int>(row), col) * Adjoint(*params[row]);
                    if (!std::isfinite(acc))
                        Check(false, "CalibrationNumericalFailure", "/derivatives", "finite native partials");
                    (*dst)[j] += acc * scale;
                }
            }

            void InitStage1Aad(const XccyMcInternal::Member_& member, const Handle_<XccyGaussianModelData_>& data, Vector_<>* coeffValues) {
                XccyMcInternal::RequireDerivatives(*data, member.settings_);
                stage1Recording_ = Recording<AAD::Number_>();
                stage1Provider_ = std::make_unique<Script::XccyScriptPathProvider_<AAD::Number_>>(member.zero_, data);
                const Script::XccyScriptPathProvider_<double> highProbe(member.unit_, data);
                Check(stage1Provider_->Model().SimDim() == member.mapping_.dimension_ &&
                          stage1Provider_->Model().Grid() == highProbe.Model().Grid(),
                      "CalibrationContextMismatch", "/sampling/mapping", "unchanged prepared grid and five-slot mapping");
                Vector_<String_> labels;
                nativeMap_ = XccyGaussianMomentNativeMap(*data, &labels);
                Check(stage1Provider_->Model().ParameterLabels() == XccyGaussianMomentInputs(*data).labels_, "CalibrationContextMismatch",
                      "/derivatives/mapping", "runtime and snapshot map have identical ordered axes");
                columns_ = CalibrationMcParameterColumns(labels, member.settings_.parameterLabels_);
                ExtractModelCoefficients(stage1Provider_->Model(), compiled_->rateSpecs_, &stage1Coeffs_);
                stage1Recording_->FinishRecording();
                stage1Nodes_ = std::max<size_t>(1, static_cast<size_t>(AAD::Tape()->nodes_.Size()));
                stage1Bytes_ = AAD::MeasureTape(*AAD::Tape()).capacityBytes_;
                coeffValues->Resize(stage1Coeffs_.size());
                for (size_t i = 0; i < stage1Coeffs_.size(); ++i)
                    (*coeffValues)[i] = Value(stage1Coeffs_[i]);
            }

            void InitStage1Plain(const XccyMcInternal::Member_& member, const Handle_<XccyGaussianModelData_>& data, Vector_<>* coeffValues) const {
                const Script::XccyScriptPathProvider_<double> lowProbe(member.zero_, data), highProbe(member.unit_, data);
                Check(lowProbe.Model().SimDim() == member.mapping_.dimension_ && lowProbe.Model().Grid() == highProbe.Model().Grid(),
                      "CalibrationContextMismatch", "/sampling/mapping", "unchanged prepared grid and five-slot mapping");
                ExtractModelCoefficients(lowProbe.Model(), compiled_->rateSpecs_, coeffValues);
            }

        public:
            JitExecution_(const XccyMcInternal::Member_& member,
                          const Handle_<XccyGaussianModelData_>& data,
                          std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> compiled)
                : compiled_(std::move(compiled)), aad_(member.settings_.aad_), space_(compiled_->kernel_.workspacePacks_),
                  batchGradA_(compiled_->nCoeffs_, 0.0), batchGradB_(compiled_->nCoeffs_, 0.0), laneGrad_(compiled_->nCoeffs_, 0.0) {
                Vector_<> coeffValues;
                if (aad_)
                    InitStage1Aad(member, data, &coeffValues);
                else
                    InitStage1Plain(member, data, &coeffValues);
                Check(coeffValues.size() == compiled_->nCoeffs_, "CalibrationContextMismatch", "/derivatives/mapping",
                      "unchanged prepared path coefficient axis");
                for (size_t i = 0; i < compiled_->nCoeffs_; ++i)
                    space_[i].fill(coeffValues[i]);
                compiled_->kernel_.Prepare(space_.data());
            }

            [[nodiscard]] size_t BatchWidth() const override { return LANES; }

            CalibrationAffineCoefficients_ Next(const Vector_<>& normals, CalibrationMcResult_* estimate) override {
                Vector_<Vector_<>> single{normals};
                Vector_<CalibrationAffineCoefficients_> out;
                size_t failed = 0;
                NextBatch(single, estimate, &out, &failed);
                return std::move(out[0]);
            }

            void NextBatch(const Vector_<Vector_<>>& normalsBatch,
                           CalibrationMcResult_* estimate,
                           Vector_<CalibrationAffineCoefficients_>* out,
                           size_t* failedIndex) override {
                const size_t live = normalsBatch.size();
                PackChunk(normalsBatch, failedIndex);
                compiled_->kernel_.Forward(space_.data());
                ValidateOutputs(live, failedIndex);
                RecordStats(estimate);
                out->clear();
                out->reserve(live);
                const auto& outs = compiled_->kernel_.outputs_;
                for (size_t k = 0; k < live; ++k) {
                    if (failedIndex)
                        *failedIndex = k;
                    Vector_<> da(columns_.size(), 0.0), db(columns_.size(), 0.0);
                    if (aad_) {
                        SweepCoeffs(0, k, 1, &laneGrad_, true);
                        PullbackStage1(laneGrad_, 1.0, &da);
                        SweepCoeffs(1, k, 1, &laneGrad_, true);
                        PullbackStage1(laneGrad_, 1.0, &db);
                    }
                    out->push_back({space_[outs[0]][k], space_[outs[1]][k], std::move(da), std::move(db)});
                }
            }

            void BeginBatchAccumulation() override {
                std::fill(batchGradA_.begin(), batchGradA_.end(), 0.0);
                std::fill(batchGradB_.begin(), batchGradB_.end(), 0.0);
            }

            void AccumulateBatch(const Vector_<Vector_<>>& normalsBatch,
                                 size_t totalBatchPaths,
                                 CalibrationMcResult_* estimate,
                                 CalibrationMcBatchValue_* batch,
                                 size_t* failedIndex) override {
                const size_t live = normalsBatch.size();
                PackChunk(normalsBatch, failedIndex);
                compiled_->kernel_.Forward(space_.data());
                ValidateOutputs(live, failedIndex);
                const double invPaths = 1.0 / static_cast<double>(totalBatchPaths);
                const auto& outs = compiled_->kernel_.outputs_;
                for (size_t k = 0; k < live; ++k) {
                    batch->coefficients_->a_ += space_[outs[0]][k] * invPaths;
                    batch->coefficients_->b_ += space_[outs[1]][k] * invPaths;
                }
                if (aad_) {
                    RecordStats(estimate);
                    SweepCoeffs(0, 0, live, &batchGradA_, false);
                    SweepCoeffs(1, 0, live, &batchGradB_, false);
                }
            }

            void EndBatchAccumulation(size_t totalBatchPaths, CalibrationMcBatchValue_* batch) override {
                if (!aad_)
                    return;
                const double invPaths = 1.0 / static_cast<double>(totalBatchPaths);
                PullbackStage1(batchGradA_, invPaths, &batch->coefficients_->da_);
                PullbackStage1(batchGradB_, invPaths, &batch->coefficients_->db_);
            }
        };

        template <class PackT_> class DirectJitRunner_ final : public XccyMcInternal::PreparedJitRunner_ {
            static constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> compiled_;
            bool aad_;
            std::vector<PackT_> preparedSpace_;

            void WriteDirectLane(size_t k, const Vector_<>& pathBuf, std::vector<PackT_>* space) const {
                const size_t dim = compiled_->dim_;
                const size_t base = compiled_->nCoeffs_;
                for (size_t d = 0; d < dim; ++d) {
                    const double v = pathBuf[d];
                    if (!std::isfinite(v))
                        XccyGaussianDetail::NumericalCheck(false, "innovation");
                    (*space)[base + d][k] = v;
                }
            }

            void FillDirectChunk(PseudoRandom_* rng,
                                 size_t path,
                                 size_t live,
                                 Vector_<>* pathBuf,
                                 std::vector<PackT_>* space,
                                 Vector_<>* firstNormals,
                                 size_t* failedOffset) const {
                const size_t dim = compiled_->dim_;
                const size_t base = compiled_->nCoeffs_;
                if (live < LANES)
                    for (size_t d = 0; d < dim; ++d)
                        (*space)[base + d].fill(0.0);
                for (size_t k = 0; k < live; ++k) {
                    *failedOffset = path + k;
                    if (dim > 0)
                        rng->FillNormal(pathBuf);
                    if (path == 0 && k == 0)
                        *firstNormals = *pathBuf;
                    WriteDirectLane(k, *pathBuf, space);
                }
            }

            void ValidateDirectOutputs(const std::vector<PackT_>& space, size_t path, size_t live, size_t* failedOffset) const {
                const auto& out = compiled_->kernel_.outputs_;
                for (size_t k = 0; k < live; ++k) {
                    *failedOffset = path + k;
                    const double a = space[out[0]][k], b = space[out[1]][k];
                    if (!(std::isfinite(a) && std::isfinite(b)))
                        Check(false, "CalibrationNumericalFailure", "/execution/payment", "finite source A/B");
                    CheckResolvedScalar(space[out[2]][k], space[out[3]][k], space[out[4]][k] * compiled_->lowRoundFactor_,
                                        space[out[5]][k] * compiled_->highRoundFactor_, compiled_->views_);
                }
            }

            void AccumulateSweepPacks(size_t outSlot, size_t live, std::vector<PackT_>* space, std::vector<PackT_>* acc) const {
                const auto& kernel = compiled_->kernel_;
                kernel.ClearSeeds(space->data());
                for (size_t k = 0; k < live; ++k)
                    (*space)[kernel.outputSeeds_[outSlot]][k] = 1.0;
                kernel.ClearAdjoints(space->data());
                kernel.Reverse(space->data());
                AAD::Jit::CountSweep(true);
                for (size_t c = 0; c < compiled_->nCoeffs_; ++c) {
                    const auto& grad = (*space)[kernel.primalPacks_ + c];
                    auto& dst = (*acc)[c];
                    for (size_t k = 0; k < live; ++k)
                        dst[k] += grad[k];
                }
            }

            static void ReducePackGrads(const std::vector<PackT_>& acc, Vector_<>* out) {
                out->Resize(acc.size());
                for (size_t c = 0; c < acc.size(); ++c) {
                    double sum = 0.0;
                    for (size_t k = 0; k < LANES; ++k)
                        sum += acc[c][k];
                    (*out)[c] = sum;
                }
            }

            void StepDirectChunk(size_t path,
                                 size_t live,
                                 double invPaths,
                                 PseudoRandom_* rng,
                                 Vector_<>* pathBuf,
                                 std::vector<PackT_>* space,
                                 std::vector<PackT_>* accA,
                                 std::vector<PackT_>* accB,
                                 XccyMcInternal::DirectBatchOutput_* out) const {
                FillDirectChunk(rng, path, live, pathBuf, space, &out->firstNormals_, &out->failedPathOffset_);
                compiled_->kernel_.Forward(space->data());
                ValidateDirectOutputs(*space, path, live, &out->failedPathOffset_);
                const auto& outs = compiled_->kernel_.outputs_;
                for (size_t k = 0; k < live; ++k) {
                    out->sumA_ += (*space)[outs[0]][k] * invPaths;
                    out->sumB_ += (*space)[outs[1]][k] * invPaths;
                }
                if (aad_) {
                    AccumulateSweepPacks(0, live, space, accA);
                    AccumulateSweepPacks(1, live, space, accB);
                }
            }

            void ExecuteLoop(int seed, size_t firstCoord, size_t paths, bool scalarRng, XccyMcInternal::DirectBatchOutput_* out) const {
                auto space = preparedSpace_;
                std::vector<PackT_> accA, accB;
                if (aad_) {
                    PackT_ zero{};
                    zero.fill(0.0);
                    accA.assign(compiled_->nCoeffs_, zero);
                    accB.assign(compiled_->nCoeffs_, zero);
                }
                const size_t dim = compiled_->dim_;
                auto rng = dim > 0 ? New(RNGType_("MRG32"), seed, scalarRng ? 1 : dim, true) : nullptr;
                if (rng)
                    rng->SkipNormalTo(firstCoord);
                Vector_<> pathBuf(dim, 0.0);
                const double invPaths = paths > 0 ? 1.0 / static_cast<double>(paths) : 0.0;
                for (size_t path = 0; path < paths;) {
                    const size_t live = std::min(LANES, paths - path);
                    StepDirectChunk(path, live, invPaths, rng.get(), &pathBuf, &space, &accA, &accB, out);
                    path += live;
                }
                if (aad_) {
                    ReducePackGrads(accA, &out->gradA_);
                    ReducePackGrads(accB, &out->gradB_);
                }
            }

        public:
            DirectJitRunner_(const XccyMcInternal::Member_& member,
                             const AAD::XccyGaussian_<double>& model,
                             std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> compiled)
                : compiled_(std::move(compiled)), aad_(member.settings_.aad_), preparedSpace_(compiled_->kernel_.workspacePacks_) {
                Vector_<> coeffValues;
                ExtractModelCoefficients(model, compiled_->rateSpecs_, &coeffValues);
                Check(coeffValues.size() == compiled_->nCoeffs_, "CalibrationContextMismatch", "/derivatives/mapping",
                      "unchanged prepared path coefficient axis");
                for (size_t i = 0; i < compiled_->nCoeffs_; ++i)
                    preparedSpace_[i].fill(coeffValues[i]);
                compiled_->kernel_.Prepare(preparedSpace_.data());
            }

            DirectJitRunner_(const XccyMcInternal::Member_& member,
                             const Handle_<XccyGaussianModelData_>& data,
                             std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_> compiled)
                : compiled_(std::move(compiled)), aad_(member.settings_.aad_), preparedSpace_(compiled_->kernel_.workspacePacks_) {
                if (aad_)
                    XccyMcInternal::RequireDerivatives(*data, member.settings_);
                const Script::XccyScriptPathProvider_<double> lowProbe(member.zero_, data), highProbe(member.unit_, data);
                Check(lowProbe.Model().SimDim() == member.mapping_.dimension_ && lowProbe.Model().Grid() == highProbe.Model().Grid(),
                      "CalibrationContextMismatch", "/sampling/mapping", "unchanged prepared grid and five-slot mapping");
                Vector_<> coeffValues;
                ExtractModelCoefficients(lowProbe.Model(), compiled_->rateSpecs_, &coeffValues);
                Check(coeffValues.size() == compiled_->nCoeffs_, "CalibrationContextMismatch", "/derivatives/mapping",
                      "unchanged prepared path coefficient axis");
                for (size_t i = 0; i < compiled_->nCoeffs_; ++i)
                    preparedSpace_[i].fill(coeffValues[i]);
                compiled_->kernel_.Prepare(preparedSpace_.data());
            }

            void RunDirectRange(int seed, size_t firstCoord, size_t paths, bool scalarRng, XccyMcInternal::DirectBatchOutput_* out) const override {
                *out = XccyMcInternal::DirectBatchOutput_{};
                try {
                    ExecuteLoop(seed, firstCoord, paths, scalarRng, out);
                } catch (...) {
                    out->error_ = std::current_exception();
                }
            }
        };

        class Stage1Pullback_ {
            std::unique_ptr<AAD::RecordingScope_> recording_;
            std::unique_ptr<Script::XccyScriptPathProvider_<AAD::Number_>> provider_;
            Vector_<AAD::Number_> coeffs_;
            Matrix_<> nativeMap_;
            Vector_<size_t> columns_;
            size_t nodes_ = 0;
            size_t bytes_ = 0;

        public:
            Stage1Pullback_(const XccyMcInternal::Member_& member,
                            const Handle_<XccyGaussianModelData_>& data,
                            const Vector_<RateFactorSpec_>& rateSpecs) {
                XccyMcInternal::RequireDerivatives(*data, member.settings_);
                recording_ = Recording<AAD::Number_>();
                provider_ = std::make_unique<Script::XccyScriptPathProvider_<AAD::Number_>>(member.zero_, data);
                Vector_<String_> labels;
                nativeMap_ = XccyGaussianMomentNativeMap(*data, &labels);
                Check(provider_->Model().ParameterLabels() == XccyGaussianMomentInputs(*data).labels_, "CalibrationContextMismatch",
                      "/derivatives/mapping", "runtime and snapshot map have identical ordered axes");
                columns_ = CalibrationMcParameterColumns(labels, member.settings_.parameterLabels_);
                ExtractModelCoefficients(provider_->Model(), rateSpecs, &coeffs_);
                recording_->FinishRecording();
                nodes_ = std::max<size_t>(1, static_cast<size_t>(AAD::Tape()->nodes_.Size()));
                bytes_ = AAD::MeasureTape(*AAD::Tape()).capacityBytes_;
            }

            [[nodiscard]] size_t Nodes() const { return nodes_; }
            [[nodiscard]] size_t Bytes() const { return bytes_; }

            [[nodiscard]] Matrix_<> BuildJacobian() const {
                Matrix_<> jac(static_cast<int>(coeffs_.size()), static_cast<int>(columns_.size()), 0.0);
                const auto& params = provider_->Model().Parameters();
                for (size_t c = 0; c < coeffs_.size(); ++c) {
                    if (coeffs_[c].IsPassive())
                        continue;
                    recording_->ClearAdjoints();
                    Adjoint(coeffs_[c]) = 1.0;
                    recording_->Reverse();
                    for (size_t j = 0; j < columns_.size(); ++j) {
                        double acc = 0.0;
                        const int col = static_cast<int>(columns_[j]);
                        for (size_t row = 0; row < params.size(); ++row)
                            acc += nativeMap_(static_cast<int>(row), col) * Adjoint(*params[row]);
                        Check(std::isfinite(acc), "CalibrationNumericalFailure", "/derivatives", "finite native partials");
                        jac(static_cast<int>(c), static_cast<int>(j)) = acc;
                    }
                }
                return jac;
            }

            void Apply(const Vector_<>& coeffGrad, double scale, Vector_<>* dst) const {
                recording_->ClearAdjoints();
                for (size_t c = 0; c < coeffs_.size(); ++c)
                    if (coeffGrad[c] != 0.0 && !coeffs_[c].IsPassive())
                        Adjoint(coeffs_[c]) += coeffGrad[c];
                recording_->Reverse();
                const auto& params = provider_->Model().Parameters();
                for (size_t j = 0; j < columns_.size(); ++j) {
                    double acc = 0.0;
                    const int col = static_cast<int>(columns_[j]);
                    for (size_t row = 0; row < params.size(); ++row)
                        acc += nativeMap_(static_cast<int>(row), col) * Adjoint(*params[row]);
                    if (!std::isfinite(acc))
                        Check(false, "CalibrationNumericalFailure", "/derivatives", "finite native partials");
                    (*dst)[j] += acc * scale;
                }
            }
        };
        void ApplyStage1Jacobian(const Matrix_<>& jac, const Vector_<>& coeffGrad, double scale, Vector_<>* dst) {
            const int rows = jac.Rows();
            const int cols = jac.Cols();
            for (int j = 0; j < cols; ++j) {
                double acc = 0.0;
                for (int c = 0; c < rows; ++c)
                    acc += coeffGrad[c] * jac(c, j);
                Check(std::isfinite(acc), "CalibrationNumericalFailure", "/derivatives", "finite native partials");
                (*dst)[j] += acc * scale;
            }
        }

        void RequireScalarTapeForAad(bool aad) {
            if (!aad)
                return;
            Check(!AAD::Tape()->multi_ && AAD::Tape()->numAdj_ == 1, "DerivativeUnavailable", "/derivatives/tape", "scalar native tape");
            Check(!AAD::HasCallerRecording(), "DerivativeUnavailable", "/derivatives/tape", "available independent scalar recording");
        }

        std::shared_ptr<const XccyMcInternal::PreparedJitRunner_>
        MakeDirectRunnerFromModel(const XccyMcInternal::Member_& member,
                                  const AAD::XccyGaussian_<double>& model,
                                  const std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_>& kernel) {
            if (kernel->kernel_.lanes_ == 8)
                return std::make_shared<DirectJitRunner_<AAD::Jit::Pack512_>>(member, model, kernel);
            return std::make_shared<DirectJitRunner_<AAD::Jit::Pack_>>(member, model, kernel);
        }
    } // namespace

    struct XccyMcInternal::Member_::DefaultDirectCache_ {
        std::shared_ptr<const XccyMcInternal::PreparedJitRunner_> runner_;
        std::once_flag stage1Once_;
        Matrix_<> stage1Jacobian_;
        size_t stage1Nodes_ = 0;
        size_t stage1Bytes_ = 0;
        bool hasStage1_ = false;
    };

    void XccyMcInternal::Accumulate(const CalibrationAffineCoefficients_& c, size_t paths, CalibrationMcBatchValue_* batch) {
        batch->coefficients_->a_ += c.a_ / paths;
        batch->coefficients_->b_ += c.b_ / paths;
        for (size_t j = 0; j < c.da_.size(); ++j) {
            Check(std::isfinite(c.da_[j]) && std::isfinite(c.db_[j]), "CalibrationNumericalFailure", "/derivatives", "finite native partials");
            batch->coefficients_->da_[j] += c.da_[j] / paths;
            batch->coefficients_->db_[j] += c.db_[j] / paths;
        }
    }
    void XccyMcInternal::FinishBatch(double coupon, CalibrationMcBatchValue_* batch) {
        batch->value_ = batch->coefficients_->b_ + coupon * batch->coefficients_->a_;
        for (size_t j = 0; j < batch->coefficients_->db_.size(); ++j)
            batch->derivatives_.push_back(batch->coefficients_->db_[j] + coupon * batch->coefficients_->da_[j]);
    }
    XccyMcInternal::Member_::Member_(const Handle_<CalibrationInstrument_>& instrument,
                                     const String_& measure,
                                     const CalibrationPreparationContext_& context,
                                     const Handle_<XccyGaussianModelData_>& model,
                                     const XccyMcSettings_& settings)
        : admitted_(PrepareCalibrationInstrument(instrument, measure, context)), views_(CouponViews(admitted_)),
          frozenContext_(Freeze(admitted_, context)), zero_(Rebind(instrument, views_.low_), frozenContext_, model),
          unit_(Rebind(instrument, views_.high_), frozenContext_, model), model_(model), settings_(settings),
          coupon_(std::get<CalibrationXccy_>(admitted_.Descriptor())->coupon_) {
        const Script::XccyScriptPathProvider_<> provider(zero_);
        mapping_ = Dal::Mapping(provider.Model(), settings.seed_);
        reservation_ = PrepareXccyMcReservation(settings, mapping_);
        compiledKernel_ = TryCompileXccyKernel(zero_, unit_, model_, views_);
        defaultDirectCache_ = std::make_shared<DefaultDirectCache_>();
        if (compiledKernel_)
            defaultDirectCache_->runner_ = MakeDirectRunnerFromModel(*this, provider.Model(), compiledKernel_);
        identity_ = Fingerprint(Obj({{"admission", Str(admitted_.PlanIdentity())},
                                     {"model", Str(model->Identity())},
                                     {"mapping", Str(mapping_.identity_)},
                                     {"reservation", Str(reservation_.identity_)},
                                     {"compiled", Bool(settings.compiled_)},
                                     {"aad", Bool(settings.aad_)},
                                     {"labels", Array(settings.parameterLabels_, [](const auto& x) { return Str(x); })},
                                     {"rule", Str("dal.xccy-gaussian-script-mc/1")}}));
    }

    namespace {
        template <class T_> class BoundExecution_ final : public XccyMcInternal::CoefficientExecution_ {
            const XccyMcInternal::Member_& member_;
            Execution_<T_> execution_;

        public:
            BoundExecution_(const XccyMcInternal::Member_& member, const Handle_<XccyGaussianModelData_>& data)
                : member_(member), execution_(member.zero_, member.unit_, data, member.settings_) {
                execution_.RequireMapping(member.mapping_.dimension_);
            }
            CalibrationAffineCoefficients_ Next(const Vector_<>& normals, CalibrationMcResult_* estimate) override {
                return execution_.Coefficients(member_.zero_, member_.unit_, normals, member_.views_, member_.settings_.compiled_, estimate);
            }
        };
    } // namespace
    void XccyMcInternal::RequireDerivatives(const XccyGaussianModelData_& model, const XccyMcSettings_& settings) {
        Check(settings.aad_ != settings.parameterLabels_.empty(), "DerivativeUnavailable", "/derivatives",
              "AAD with explicit native labels, or None without labels");
        if (!settings.aad_)
            return;
        const auto inputs = XccyGaussianMomentInputs(model);
        Vector_<String_> labels;
        static_cast<void>(XccyGaussianMomentNativeMap(model, &labels));
        static_cast<void>(CalibrationMcParameterColumns(labels, settings.parameterLabels_));
        for (size_t i = inputs.sigmaOffsets_[0]; i < inputs.values_.size(); ++i)
            Check(inputs.values_[i] > 0., "DerivativeUnavailable", "/derivatives/sigma", "interior nonzero-rank volatility configuration");
    }
    void XccyMcInternal::Member_::Preflight(const Handle_<XccyGaussianModelData_>& data) const {
        model_->RequireSameGeometry(*data);
        RequireDerivatives(*data, settings_);
        const Script::XccyScriptPathProvider_<> low(zero_, data), high(unit_, data);
        const auto mapping = Dal::Mapping(low.Model(), settings_.seed_);
        Check(Bytes(mapping.identity_) == Bytes(mapping_.identity_) && mapping.dimension_ == mapping_.dimension_ &&
                  low.Model().Grid() == high.Model().Grid(),
              "CalibrationContextMismatch", "/sampling/mapping", "unchanged full dated mapping");
        // Each independent recording is destroyed here, before the next member is preflighted.
        static_cast<void>(Execution(data));
    }
    std::unique_ptr<XccyMcInternal::CoefficientExecution_> XccyMcInternal::Member_::Execution(const Handle_<XccyGaussianModelData_>& data) const {
        if (AAD::CaptureEngine().jit_) {
            const auto kernel = compiledKernel_ ? compiledKernel_ : TryCompileXccyKernel(zero_, unit_, data, views_);
            if (kernel) {
                if (kernel->kernel_.lanes_ == 8)
                    return std::make_unique<JitExecution_<AAD::Jit::Pack512_>>(*this, data, kernel);
                return std::make_unique<JitExecution_<AAD::Jit::Pack_>>(*this, data, kernel);
            }
        }
        if (settings_.aad_)
            return std::make_unique<BoundExecution_<AAD::Number_>>(*this, data);
        return std::make_unique<BoundExecution_<double>>(*this, data);
    }
    std::shared_ptr<const XccyMcInternal::PreparedJitRunner_>
    XccyMcInternal::Member_::TryPrepareDirectRunner(const Handle_<XccyGaussianModelData_>& data) const {
        if (!AAD::CaptureEngine().jit_)
            return nullptr;
        if (data.get() == model_.get() && defaultDirectCache_ && defaultDirectCache_->runner_) {
            RequireDerivatives(*data, settings_);
            RequireScalarTapeForAad(settings_.aad_);
            return defaultDirectCache_->runner_;
        }
        const auto kernel = compiledKernel_ ? compiledKernel_ : TryCompileXccyKernel(zero_, unit_, data, views_);
        if (!kernel)
            return nullptr;
        if (kernel->kernel_.lanes_ == 8)
            return std::make_shared<DirectJitRunner_<AAD::Jit::Pack512_>>(*this, data, kernel);
        return std::make_shared<DirectJitRunner_<AAD::Jit::Pack_>>(*this, data, kernel);
    }
    namespace {
        std::shared_ptr<const XccyMcInternal::CompiledXccyKernel_>
        ResolveDirectKernel(const XccyMcInternal::Member_& member, const Handle_<XccyGaussianModelData_>& data) {
            if (!AAD::CaptureEngine().jit_)
                return nullptr;
            return member.compiledKernel_ ? member.compiledKernel_ : TryCompileXccyKernel(member.zero_, member.unit_, data, member.views_);
        }
    } // namespace
    std::shared_ptr<const XccyMcInternal::PreparedJitRunner_>
    XccyMcInternal::Member_::PreflightDirect(const Handle_<XccyGaussianModelData_>& data) const {
        if (data.get() == model_.get() && defaultDirectCache_ && defaultDirectCache_->runner_ && AAD::CaptureEngine().jit_) {
            RequireDerivatives(*data, settings_);
            RequireScalarTapeForAad(settings_.aad_);
            return defaultDirectCache_->runner_;
        }
        model_->RequireSameGeometry(*data);
        RequireDerivatives(*data, settings_);
        RequireScalarTapeForAad(settings_.aad_);
        const Script::XccyScriptPathProvider_<> low(zero_, data), high(unit_, data);
        const auto mapping = Dal::Mapping(low.Model(), settings_.seed_);
        Check(Bytes(mapping.identity_) == Bytes(mapping_.identity_) && mapping.dimension_ == mapping_.dimension_ &&
                  low.Model().Grid() == high.Model().Grid(),
              "CalibrationContextMismatch", "/sampling/mapping", "unchanged full dated mapping");
        if (const auto kernel = ResolveDirectKernel(*this, data))
            return MakeDirectRunnerFromModel(*this, low.Model(), kernel);
        static_cast<void>(Execution(data));
        return nullptr;
    }
    namespace {
        void RecordDirectTapeStats(CalibrationMcResult_* estimate, size_t nodes, size_t stage1Bytes, size_t wsBytes) {
            if (!estimate)
                return;
            estimate->peakTapeNodes_ = std::max(estimate->peakTapeNodes_, nodes);
            estimate->peakTapeBytes_ = std::max(estimate->peakTapeBytes_, std::max(stage1Bytes, wsBytes));
        }

        void PopulateDirectBatchGrads(const XccyMcInternal::DirectBatchOutput_& output,
                                      size_t paths,
                                      const Matrix_<>* cachedJac,
                                      const Stage1Pullback_* stage1,
                                      CalibrationMcBatchValue_* batch) {
            if (paths == 0)
                return;
            const double invPaths = 1.0 / static_cast<double>(paths);
            if (cachedJac) {
                ApplyStage1Jacobian(*cachedJac, output.gradA_, invPaths, &batch->coefficients_->da_);
                ApplyStage1Jacobian(*cachedJac, output.gradB_, invPaths, &batch->coefficients_->db_);
            } else if (stage1) {
                stage1->Apply(output.gradA_, invPaths, &batch->coefficients_->da_);
                stage1->Apply(output.gradB_, invPaths, &batch->coefficients_->db_);
            }
        }
    } // namespace
    void XccyMcInternal::Member_::FinalizeDirectBatches(const Handle_<XccyGaussianModelData_>& data,
                                                        const Vector_<DirectBatchOutput_>& outputs,
                                                        const Vector_<size_t>& batchPaths,
                                                        Vector_<CalibrationMcBatchValue_>* batches,
                                                        CalibrationMcResult_* estimate) const {
        const size_t nLabels = settings_.parameterLabels_.size();
        batches->clear();
        batches->reserve(outputs.size());
        const auto kernel = compiledKernel_ ? compiledKernel_ : TryCompileXccyKernel(zero_, unit_, data, views_);
        const Matrix_<>* cachedJac = nullptr;
        std::unique_ptr<Stage1Pullback_> stage1;
        if (settings_.aad_) {
            RequireScalarTapeForAad(true);
            if (data.get() == model_.get() && defaultDirectCache_) {
                std::call_once(defaultDirectCache_->stage1Once_, [&]() {
                    const Stage1Pullback_ builder(*this, data, kernel->rateSpecs_);
                    defaultDirectCache_->stage1Jacobian_ = builder.BuildJacobian();
                    defaultDirectCache_->stage1Nodes_ = builder.Nodes();
                    defaultDirectCache_->stage1Bytes_ = builder.Bytes();
                    defaultDirectCache_->hasStage1_ = true;
                });
                cachedJac = &defaultDirectCache_->stage1Jacobian_;
                RecordDirectTapeStats(estimate, defaultDirectCache_->stage1Nodes_, defaultDirectCache_->stage1Bytes_, kernel->workspaceBytes_);
            } else {
                stage1 = std::make_unique<Stage1Pullback_>(*this, data, kernel->rateSpecs_);
                RecordDirectTapeStats(estimate, stage1->Nodes(), stage1->Bytes(), kernel->workspaceBytes_);
            }
        }
        for (size_t b = 0; b < outputs.size(); ++b) {
            CalibrationMcBatchValue_ batch;
            batch.coefficients_ =
                CalibrationAffineCoefficients_{outputs[b].sumA_, outputs[b].sumB_, Vector_<>(nLabels, 0.0), Vector_<>(nLabels, 0.0)};
            PopulateDirectBatchGrads(outputs[b], batchPaths[b], cachedJac, stage1.get(), &batch);
            batches->push_back(std::move(batch));
        }
    }

    struct PreparedXccyMc_::Impl_ : XccyMcInternal::Member_ {
        using Member_::Member_;
        void DispatchDirectRanges(const std::shared_ptr<const XccyMcInternal::PreparedJitRunner_>& runner,
                                  const Vector_<size_t>& batchPaths,
                                  size_t totalPaths,
                                  Vector_<XccyMcInternal::DirectBatchOutput_>* outputs) const {
            const size_t nRanges = reservation_.ranges_.size();
            ThreadPool_* pool = ThreadPool_::GetInstance();
            if (nRanges > 1 && totalPaths >= 32 && pool->NumThreads() > 1) {
                std::vector<TaskHandle_> futures;
                futures.reserve(nRanges);
                for (size_t r = 0; r < nRanges; ++r) {
                    const size_t firstPath = reservation_.ranges_[r].firstPath_;
                    const size_t paths = batchPaths[r];
                    futures.push_back(pool->SpawnTask([runner, seed = settings_.seed_, firstPath, paths, dst = &(*outputs)[r]]() {
                        runner->RunDirectRange(seed, firstPath, paths, false, dst);
                        return true;
                    }));
                }
                for (const auto& f : futures)
                    pool->ActiveWait(f);
                return;
            }
            for (size_t r = 0; r < nRanges; ++r)
                runner->RunDirectRange(settings_.seed_, reservation_.ranges_[r].firstPath_, batchPaths[r], false, &(*outputs)[r]);
        }
        void CommitDirectRanges(const Handle_<XccyGaussianModelData_>& data,
                                Vector_<XccyMcInternal::DirectBatchOutput_>* outputs,
                                const Vector_<size_t>& batchPaths,
                                XccyMcResult_* result) const {
            const size_t nRanges = reservation_.ranges_.size();
            for (size_t r = 0; r < nRanges; ++r)
                if ((*outputs)[r].error_)
                    std::rethrow_exception((*outputs)[r].error_);
            Vector_<CalibrationMcBatchValue_> batches;
            FinalizeDirectBatches(data, *outputs, batchPaths, &batches, &result->estimate_);
            for (size_t r = 0; r < nRanges; ++r) {
                XccyMcInternal::FinishBatch(coupon_, &batches[r]);
                result->estimate_.batches_.push_back(std::move(batches[r]));
                result->estimate_.ranges_.push_back({reservation_.ranges_[r].firstPath_, batchPaths[r]});
                result->estimate_.pathsPerView_ += batchPaths[r];
                result->consumedCoordinates_ += batchPaths[r] * mapping_.dimension_;
                if (batchPaths[r] > 0)
                    result->firstNormals_.push_back(std::move((*outputs)[r].firstNormals_));
            }
        }
        bool TryRunDirect(const Handle_<XccyGaussianModelData_>& data, XccyMcResult_* result) const {
            if (settings_.retainPaths_)
                return false;
            const auto runner = TryPrepareDirectRunner(data);
            if (!runner)
                return false;
            const size_t nRanges = reservation_.ranges_.size();
            Vector_<XccyMcInternal::DirectBatchOutput_> outputs(nRanges);
            Vector_<size_t> batchPaths(nRanges);
            size_t totalPaths = 0;
            for (size_t r = 0; r < nRanges; ++r) {
                batchPaths[r] = reservation_.ranges_[r].pathEnd_ - reservation_.ranges_[r].firstPath_;
                totalPaths += batchPaths[r];
            }
            DispatchDirectRanges(runner, batchPaths, totalPaths, &outputs);
            CommitDirectRanges(data, &outputs, batchPaths, result);
            return true;
        }
        [[nodiscard]] XccyMcResult_ Run(const Handle_<XccyGaussianModelData_>& data) const {
            XccyMcResult_ result;
            result.mapping_ = mapping_;
            result.reservation_ = reservation_;
            result.modelIdentity_ = data->Identity();
            auto& estimate = result.estimate_;
            estimate.instrumentIdentity_ = admitted_.Instrument()->InstrumentIdentity();
            estimate.contextIdentity_ = Fingerprint(Obj({{"source_context", Str(admitted_.ContextIdentity())}, {"model", Str(data->Identity())}}));
            estimate.mappingIdentity_ = mapping_.identity_;
            estimate.planIdentity_ = Fingerprint(Obj({{"preparation", Str(identity_)}, {"evaluation", Str(estimate.contextIdentity_)}}));
            estimate.measureId_ = admitted_.Measure().id_;
            estimate.parameterLabels_ = settings_.parameterLabels_;
            estimate.validation_ = settings_.phase_ == XccyMonteCarloPhase_::Value_::Validation;
            estimate.heldOut_ = settings_.phase_ == XccyMonteCarloPhase_::Value_::HeldOut;
            if (!TryRunDirect(data, &result)) {
                auto execution = Execution(data);
                auto rng = New(RNGType_("MRG32"), settings_.seed_, mapping_.dimension_, true);
                const size_t n = settings_.parameterLabels_.size();
                const size_t width = execution->BatchWidth();
                for (const auto& range : reservation_.ranges_) {
                    rng->SkipNormalTo(range.firstPath_);
                    const size_t paths = range.pathEnd_ - range.firstPath_;
                    CalibrationMcBatchValue_ batch;
                    batch.coefficients_ = CalibrationAffineCoefficients_{0., 0., Vector_<>(n, 0.), Vector_<>(n, 0.)};
                    RunRange(paths, width, execution.get(), rng.get(), &batch, &result);
                    XccyMcInternal::FinishBatch(coupon_, &batch);
                    estimate.batches_.push_back(batch);
                    estimate.ranges_.push_back({range.firstPath_, paths});
                    estimate.pathsPerView_ += paths;
                }
            }
            estimate.engineRuns_ = 2 * estimate.batches_.size();
            XccyMcInternal::Summarize(&result, admitted_, coupon_);
            result.report_ = XccyMcInternal::Report(result, admitted_, *data, settings_);
            return result;
        }
        void FillNormalsChunk(size_t path,
                              size_t count,
                              PseudoRandom_* rng,
                              Vector_<Vector_<>>* chunk,
                              XccyMcResult_* result) const {
            chunk->Resize(count);
            for (size_t k = 0; k < count; ++k) {
                (*chunk)[k].Resize(mapping_.dimension_);
                if (mapping_.dimension_ > 0) {
                    rng->FillNormal(&(*chunk)[k]);
                    result->consumedCoordinates_ += mapping_.dimension_;
                }
                if (path + k == 0)
                    result->firstNormals_.push_back((*chunk)[k]);
            }
        }
        void RunRange(size_t paths,
                      size_t width,
                      XccyMcInternal::CoefficientExecution_* execution,
                      PseudoRandom_* rng,
                      CalibrationMcBatchValue_* batch,
                      XccyMcResult_* result) const {
            Vector_<Vector_<>> chunk;
            Vector_<CalibrationAffineCoefficients_> coeffs;
            if (!settings_.retainPaths_)
                execution->BeginBatchAccumulation();
            for (size_t path = 0; path < paths;) {
                const size_t count = std::min(width, paths - path);
                FillNormalsChunk(path, count, rng, &chunk, result);
                size_t failed = 0;
                if (!settings_.retainPaths_) {
                    execution->AccumulateBatch(chunk, paths, &result->estimate_, batch, &failed);
                } else {
                    execution->NextBatch(chunk, &result->estimate_, &coeffs, &failed);
                    for (const auto& c : coeffs) {
                        XccyMcInternal::Accumulate(c, paths, batch);
                        Retain(c, result);
                    }
                }
                path += count;
            }
            if (!settings_.retainPaths_)
                execution->EndBatchAccumulation(paths, batch);
        }
        void Retain(const CalibrationAffineCoefficients_& coefficients, XccyMcResult_* result) const {
            if (!settings_.retainPaths_)
                return;
            result->pathCoefficients_.push_back(coefficients);
            if (admitted_.Measure().kind_ == CalibrationMeasureKind_::Value_::Price)
                result->estimate_.pathValues_.push_back(coefficients.b_ + coupon_ * coefficients.a_);
        }
    };

    PreparedXccyMc_::PreparedXccyMc_(const Handle_<CalibrationInstrument_>& instrument,
                                     const String_& measure,
                                     const CalibrationPreparationContext_& context,
                                     const Handle_<XccyGaussianModelData_>& model,
                                     const XccyMcSettings_& settings) try {
        Check(static_cast<bool>(model), "InvalidCalibrationPlan", "/model", "explicit immutable XCCY model");
        CalibrationMcMapping_ preliminary;
        preliminary.seed_ = settings.seed_;
        preliminary.identity_ = "preflight";
        static_cast<void>(PrepareXccyMcReservation(settings, preliminary));
        XccyMcInternal::RequireDerivatives(*model, settings);
        impl_ = std::make_shared<const Impl_>(instrument, measure, context, model, settings);
    } catch (const CalibrationError_& error) {
        OwnFailure(instrument, measure, model, error, CalibrationStage_::Value_::Prepare);
    }
    const CalibrationMcMapping_& PreparedXccyMc_::Mapping() const { return impl_->mapping_; }
    const XccyMcReservation_& PreparedXccyMc_::Reservation() const { return impl_->reservation_; }
    const String_& PreparedXccyMc_::PlanIdentity() const { return impl_->identity_; }
    XccyMcResult_ PreparedXccyMc_::Evaluate(const Handle_<XccyGaussianModelData_>& candidate) const {
        Handle_<XccyGaussianModelData_> validated;
        try {
            const auto data = candidate ? candidate : impl_->model_;
            impl_->model_->RequireSameGeometry(*data);
            validated = data;
            return impl_->Run(data);
        } catch (const CalibrationError_& error) {
            OwnFailure(impl_->admitted_.Instrument(), impl_->admitted_.Measure().id_, validated, error, CalibrationStage_::Value_::Evaluate);
        }
    }
} // namespace Dal
