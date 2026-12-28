#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include <dal/model/factory.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/amc.hpp>
#include <dal/script/detail/fixingpolicy.hpp>
#include <dal/script/detail/jitamc.hpp>
#include <dal/script/detail/lsmcsecondorder.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::Script {
    namespace {
        constexpr size_t BASIS_FEATURES = 3;

        struct Position_ {
            std::optional<size_t> selected_;
            Vector_<AmcExercise_> remaining_;
        };

        Position_ Position(const AmcSource_& source, const ScriptValuationSettings_& valuation) {
            const Date_ today = *valuation.evaluationDate_;
            const auto firstLive = std::upper_bound(source.exercises_.begin(), source.exercises_.end(), today,
                                                    [](const Date_& date, const AmcExercise_& exercise) { return date < exercise.date_; });
            const auto historyThrough = valuation.amcExerciseHistoryThrough_;
            REQUIRE2(!historyThrough || (historyThrough->IsValid() && *historyThrough <= today),
                     "InvalidAmcExerciseHistory: exercise history must end on a valid date no later than valuation", ScriptError_);
            if (!valuation.amcExercisedStream_.empty()) {
                REQUIRE2(historyThrough, "MissingAmcExerciseHistory: an exercised stream requires an exercise history cutoff", ScriptError_);
                const auto selected = std::find_if(source.exercises_.begin(), firstLive, [&](const AmcExercise_& exercise) {
                    return exercise.date_ <= *historyThrough && source.streams_[exercise.stream_].name_ == valuation.amcExercisedStream_;
                });
                REQUIRE2(selected != firstLive,
                         "InvalidAmcExerciseHistory: the exercised stream was not eligible by the history cutoff: " + valuation.amcExercisedStream_,
                         ScriptError_);
                return {selected->stream_, {}};
            }
            REQUIRE2(firstLive == source.exercises_.begin() || (historyThrough && *historyThrough >= (firstLive - 1)->date_),
                     "MissingAmcExerciseHistory: record elections through the last exercise on or before the valuation date", ScriptError_);
            return {std::nullopt, Vector_<AmcExercise_>(firstLive, source.exercises_.end())};
        }

        Vector_<char> ActiveStreams(const AmcSource_& source, const Position_& position) {
            Vector_<char> active(source.streams_.size(), 0);
            if (position.selected_)
                active[*position.selected_] = 1;
            for (const auto& exercise : position.remaining_)
                active[exercise.stream_] = 1;
            return active;
        }

        Vector_<char> OtherQueryRows(const AmcSource_& source, std::optional<size_t> queryRow) {
            Vector_<char> ignoredQueries;
            if (!source.pvs_.empty()) {
                ignoredQueries.Resize(source.dates_.size());
                for (const auto& query : source.pvs_)
                    ignoredQueries[query.loweredRow_] = query.loweredRow_ != queryRow;
            }
            return ignoredQueries;
        }

        void RetainRiskAxes(const AmcSource_& source, const Vector_<Cell_>& dates, Vector_<String_>* events) {
            ScriptProduct_ full(source.dates_, source.events_);
            full.IndexVariables();
            std::optional<size_t> first;
            for (size_t row = 0; row < dates.size(); ++row)
                if (Cell::IsDate(dates[row]) && (!first || Cell::ToDate(dates[row]) < Cell::ToDate(dates[*first])))
                    first = row;
            if (!first)
                return;
            String_ names;
            for (const auto& name : full.ConstVarNames())
                names += "AMC_INTERNAL_RISK = " + name + " ";
            (*events)[*first] = names + (*events)[*first];
        }

        ScriptProductData_ Lower(const ScriptProductData_& data,
                                 const AmcSource_& source,
                                 const Vector_<char>& coupons,
                                 std::optional<size_t> queryRow = std::nullopt,
                                 bool preserveRiskAxes = false) {
            Vector_<Cell_> dates;
            Vector_<String_> events;
            const auto ignoredQueries = OtherQueryRows(source, queryRow);
            for (size_t row = 0; row < source.dates_.size(); ++row) {
                const auto coupon = source.rowCoupons_[row];
                const bool keep = !coupon || coupons[*coupon];
                const bool ignored = !ignoredQueries.empty() && ignoredQueries[row];
                if (!keep || ignored)
                    continue;
                dates.push_back(source.dates_[row]);
                events.push_back(source.events_[row]);
            }
            if (preserveRiskAxes && std::any_of(coupons.begin(), coupons.end(), [](char keep) { return !keep; }))
                RetainRiskAxes(source, dates, &events);
            return ScriptProductData_(data.Name(), dates, events, data.Settings());
        }

        template <class T_> std::unique_ptr<AAD::GSR_<T_>> MakeGsr(const Handle_<ModelData_>& data) {
            if (const auto* legacy = dynamic_cast<const GSRModelData_*>(data.get()))
                return std::make_unique<AAD::GSR_<T_>>(*legacy);
            if (const auto* named = dynamic_cast<const MultiFactorGSRModelData_*>(data.get())) {
                const size_t factors = named->vol_->factorNames_.size();
                REQUIRE2(factors <= 2, "UnsupportedAmcModel: EXERCISE INTO requires one or two GSR factors; got " + String_(std::to_string(factors)),
                         ScriptError_);
                return std::make_unique<AAD::GSR_<T_>>(*named);
            }
            THROW2("UnsupportedAmcModel: EXERCISE INTO requires one- or two-factor GSR; got " + (data ? data->Type() : String_("null")),
                   ScriptError_);
        }

        size_t VariableSlot(const ScriptProduct_& product, const String_& variable) {
            const auto& names = product.VarNames();
            const auto found = std::find(names.begin(), names.end(), variable);
            REQUIRE2(found != names.end(), "InvalidAmcCashflow: unbound cash-flow variable " + variable, ScriptError_);
            return static_cast<size_t>(found - names.begin());
        }

        struct ExercisePlan_ {
            Date_ date_;
            size_t sourceRow_;
            size_t streamSlot_;
            Vector_<size_t> knownSlots_;
        };

        struct CashflowPlan_ {
            size_t factors_;
            Vector_<size_t> stateSamples_;
            Vector_<ExercisePlan_> exercises_;
            std::optional<size_t> selectedSlot_;
        };

        bool StochasticKnown(const AmcCoupon_& coupon, const Date_& valuation, const Date_& observation) {
            if (!coupon.containsFixing_ || coupon.paymentDate_ <= observation)
                return false;
            const bool knownMarketState = std::any_of(coupon.fixings_.begin(), coupon.fixings_.end(), [&](const AmcFixing_& fixing) {
                return fixing.date_ > valuation && fixing.date_ <= observation;
            });
            REQUIRE2(!knownMarketState || std::all_of(coupon.fixings_.begin(), coupon.fixings_.end(),
                                                      [&](const AmcFixing_& fixing) { return fixing.date_ <= observation; }),
                     "UnsupportedAmcCouponState: a coupon uses both retained and future fixings at a decision; source row " +
                         String_(std::to_string(coupon.sourceRow_)),
                     ScriptError_);
            return knownMarketState;
        }

        CashflowPlan_ Plan(const PreparedScript_& prepared, const AmcSource_& source, const Position_& position, size_t factors) {
            CashflowPlan_ ret{factors, {}, {}, std::nullopt};
            if (position.selected_)
                ret.selectedSlot_ = VariableSlot(prepared.Product(), source.streams_[*position.selected_].name_);
            const auto& samples = prepared.Plan().SampleDates();
            for (auto it = position.remaining_.begin(); it != position.remaining_.end(); ++it) {
                const auto& exercise = *it;
                const auto sample = std::lower_bound(samples.begin(), samples.end(), exercise.date_);
                REQUIRE2(sample != samples.end() && *sample == exercise.date_, "InvalidAmcCashflow: exercise event missing from the model grid",
                         ScriptError_);
                ret.stateSamples_.push_back(static_cast<size_t>(sample - samples.begin()));
                ExercisePlan_ day{exercise.date_, exercise.sourceRow_, VariableSlot(prepared.Product(), source.streams_[exercise.stream_].name_), {}};
                for (const auto& coupon : source.coupons_) {
                    if (std::any_of(it, position.remaining_.end(), [&](const AmcExercise_& future) { return future.stream_ == coupon.stream_; }) &&
                        StochasticKnown(coupon, prepared.EvaluationDate(), exercise.date_))
                        day.knownSlots_.push_back(VariableSlot(prepared.Product(), coupon.variable_));
                }
                ret.exercises_.push_back(std::move(day));
            }
            return ret;
        }

        struct PathCounts_ {
            size_t training_;
            size_t validation_;
            size_t replicates_;

            size_t PricingOffset() const { return training_ + validation_; }
        };

        PathCounts_ PathCounts(const MonteCarloSettings_& settings, size_t pricing, bool live) {
            const size_t training = live ? (settings.lsmcTrainingPaths_ ? static_cast<size_t>(*settings.lsmcTrainingPaths_) : pricing) : 0;
            const size_t validation = live ? static_cast<size_t>(settings.lsmcValidationPaths_.value_or(0)) : 0;
            const size_t replicates = static_cast<size_t>(settings.lsmcRqmcReplicates_.value_or(1));
            const size_t limit = std::numeric_limits<uint32_t>::max();
            REQUIRE2(pricing > 0 && training <= limit && validation <= limit - training && pricing <= (limit - training - validation) / replicates,
                     "InvalidPathCount: EXERCISE INTO training, validation and pricing exceed the Sobol sequence", ScriptError_);
            return {training, validation, replicates};
        }

        std::optional<uint64_t> ScrambleKey(const MonteCarloSettings_& settings, bool pricing, size_t replicate = 0) {
            if (!settings.lsmcRqmcReplicates_)
                return std::nullopt;
            const int seed = pricing ? settings.lsmcPricingSeed_.value_or(0) : settings.lsmcTrainingSeed_.value_or(0);
            return (static_cast<uint64_t>(pricing) << 63) | (static_cast<uint64_t>(seed) << 32) | static_cast<uint64_t>(replicate);
        }

        template <class T_> class Paths_ {
            const CashflowPlan_& plan_;
            const AAD::GSR_<T_>& model_;
            std::unique_ptr<Random_> random_;
            Vector_<> gaussians_;

        public:
            Scenario_<T_> path_;
            Vector_<T_> states_;

            Paths_(const PreparedScript_& prepared,
                   const CashflowPlan_& plan,
                   const AAD::GSR_<T_>& model,
                   std::optional<uint64_t> scrambleKey,
                   size_t offset)
                : plan_(plan), model_(model),
                  random_(CreateRNG(
                      prepared.Simulation().rsg_, model, prepared.Simulation().useBb_, scrambleKey, prepared.Simulation().normalPrecision_)),
                  gaussians_(model.SimDim()), states_(plan.stateSamples_.size() * plan.factors_) {
                AllocatePath(prepared.DefLine(), path_);
                if (random_)
                    random_->SkipTo(offset);
            }

            void Generate() {
                if (random_)
                    random_->FillNormal(&gaussians_);
                if (plan_.stateSamples_.empty())
                    model_.GeneratePath(gaussians_, &path_);
                else
                    model_.GenerateAmcPath(gaussians_, &path_, plan_.stateSamples_, &states_);
                ValidateSimulationPath(path_);
            }
        };

        template <class T_, class E_> void Evaluate(const PreparedScript_& prepared, const Scenario_<T_>& path, E_* evaluator, bool fuzzy) {
            if constexpr (std::is_same_v<E_, EvalState_<T_>>)
                prepared.CompiledProgram(fuzzy).Evaluate(path, *evaluator);
            else
                prepared.Evaluate(path, *evaluator);
        }

        template <class T_, class F_> void WithEvaluator(const PreparedScript_& prepared, const F_& work) {
            if (prepared.Simulation().compiled_.value_or(DEFAULT_COMPILED)) {
                auto evaluator = prepared.BuildEvalState<T_>();
                work(&evaluator);
            } else if constexpr (std::is_same_v<T_, double>) {
                auto evaluator = prepared.BuildEvaluator<T_>();
                work(&evaluator);
            } else {
                auto evaluator = prepared.BuildFuzzyEvaluator<T_>(0, prepared.Simulation().smooth_);
                work(&evaluator);
            }
        }

        template <class E_> void SetConstants(const PreparedScript_& prepared, const Vector_<>* constants, E_* evaluator) {
            if (!constants)
                return;
            evaluator->ConstVarVals() = *constants;
            const auto& product = prepared.Product();
            PastEvaluator_<double> past(Vector_<>(product.VarNames().size(), 0.0), *constants, product.VectorCapacities());
            past.SetObservations(&prepared.Plan());
            product.Visit(past, true, false);
            evaluator->SetHistoricalSeed(past.VarVals());
            evaluator->SetHistoricalVectorSeed(past.VectorVals());
        }

        struct TrainingDay_ {
            Vector_<Vector_<>> features_;
            Vector_<> take_;
            Vector_<> numeraire_;

            TrainingDay_(size_t features, size_t paths) : features_(features, Vector_<>(paths)), take_(paths), numeraire_(paths) {}
        };

        using Training_ = Vector_<TrainingDay_>;

        Vector_<Detail::JitAmcExerciseDay_> MakeJitAmcDays(const CashflowPlan_& plan) {
            Vector_<Detail::JitAmcExerciseDay_> days;
            days.reserve(plan.exercises_.size());
            for (size_t k = 0; k < plan.exercises_.size(); ++k)
                days.push_back({plan.stateSamples_[k], plan.exercises_[k].streamSlot_, plan.exercises_[k].knownSlots_});
            return days;
        }

        bool TryJitRecordRows(const PreparedScript_& prepared,
                              const CashflowPlan_& plan,
                              const AAD::GSR_<double>& model,
                              size_t nPaths,
                              size_t offset,
                              std::optional<uint64_t> key,
                              const Vector_<>* constants,
                              Training_* rows) {
            const auto jitDays = MakeJitAmcDays(plan);
            Vector_<Vector_<Vector_<double>>*> featuresOut;
            Vector_<Vector_<double>*> takeOut, numOut;
            for (auto& row : *rows) {
                featuresOut.push_back(&row.features_);
                takeOut.push_back(&row.take_);
                numOut.push_back(&row.numeraire_);
            }
            const Detail::JitAmcRecordRequest_ jitReq{prepared, model,     jitDays,     plan.factors_, nPaths, offset,
                                                      key,      constants, featuresOut, takeOut,       numOut};
            return Detail::TryJitAmcRecord(jitReq);
        }

        Training_ Record(const PreparedScript_& prepared,
                         const CashflowPlan_& plan,
                         const AAD::GSR_<double>& model,
                         size_t nPaths,
                         size_t offset,
                         std::optional<uint64_t> key,
                         const Vector_<>* constants) {
            Training_ rows;
            if (nPaths == 0)
                return rows;
            for (const auto& day : plan.exercises_)
                rows.emplace_back(plan.factors_ + day.knownSlots_.size(), nPaths);
            if (TryJitRecordRows(prepared, plan, model, nPaths, offset, key, constants, &rows))
                return rows;
            Detail::RunSimulationBatches(ThreadPool_::GetInstance(), BatchPlan_(nPaths, 1), nullptr,
                                         [&](size_t, const PathBatch_& batch, std::unique_ptr<Random_>) {
                                             Paths_<double> paths(prepared, plan, model, key, offset + batch.firstPath_);
                                             WithEvaluator<double>(prepared, [&](auto* evaluator) {
                                                 SetConstants(prepared, constants, evaluator);
                                                 for (size_t i = batch.firstPath_; i < batch.firstPath_ + batch.pathCount_; ++i) {
                                                     paths.Generate();
                                                     Evaluate(prepared, paths.path_, evaluator, false);
                                                     const auto& values = evaluator->VarVals();
                                                     for (size_t k = 0; k < rows.size(); ++k) {
                                                         auto& row = rows[k];
                                                         const auto& day = plan.exercises_[k];
                                                         for (size_t factor = 0; factor < plan.factors_; ++factor)
                                                             row.features_[factor][i] = paths.states_[k * plan.factors_ + factor];
                                                         for (size_t j = 0; j < day.knownSlots_.size(); ++j)
                                                             row.features_[plan.factors_ + j][i] = values[day.knownSlots_[j]];
                                                         row.take_[i] = values[day.streamSlot_];
                                                         row.numeraire_[i] = paths.path_[plan.stateSamples_[k]].numeraire_;
                                                     }
                                                 }
                                             });
                                         });
            return rows;
        }

        // Remove deterministic or identical state columns before applying the shared regression budget.
        Vector_<size_t> PathFeatures(const TrainingDay_& row, const ExercisePlan_& day) {
            Vector_<size_t> ret;
            for (size_t j = 0; j < row.features_.size(); ++j) {
                const auto& values = row.features_[j];
                const double first = values.front();
                REQUIRE2(std::all_of(values.begin(), values.end(), [](double x) { return std::isfinite(x); }),
                         "InvalidAmcFeature: non-finite exercise state", ScriptError_);
                if (std::all_of(values.begin(), values.end(), [&](double x) { return x == first; }) ||
                    std::any_of(ret.begin(), ret.end(), [&](size_t prior) { return row.features_[prior] == values; }))
                    continue;
                ret.push_back(j);
            }
            REQUIRE2(ret.size() <= BASIS_FEATURES,
                     "InvalidAmcFeatureBudget: exercise row " + String_(std::to_string(day.sourceRow_)) + " on " + Date::ToString(day.date_) +
                         " has " + String_(std::to_string(ret.size())) + " effective features; maximum is " + String_(std::to_string(BASIS_FEATURES)),
                     ScriptError_);
            return ret;
        }

        struct Policy_ {
            Vector_<size_t> columns_;
            ExerciseRegression_ take_;
            ExerciseRegression_ wait_;
        };

        ExerciseRegression_
        Fit(const TrainingDay_& row, const Vector_<size_t>& columns, const Vector_<>& targets, const Vector_<char>& included, int degree) {
            if (columns.size() <= 1)
                return SolveExerciseRegression(row.features_[columns.empty() ? 0 : columns.front()], targets, included, degree);
            MultivariateRegressionRows_ input;
            input.targets_ = &targets[0];
            input.included_ = &included[0];
            input.n_ = targets.size();
            input.nFeatures_ = columns.size();
            for (size_t i = 0; i < columns.size(); ++i)
                input.features_[i] = &row.features_[columns[i]][0];
            return SolveMultivariateExerciseRegression(input, degree);
        }

        template <class T_, class F_> std::array<T_, BASIS_FEATURES> Features(const Policy_& policy, const F_& get) {
            std::array<T_, BASIS_FEATURES> features{};
            for (size_t j = 0; j < policy.columns_.size(); ++j)
                features[j] = get(policy.columns_[j]);
            return features;
        }

        template <class T_> std::pair<T_, T_> BranchValues(const Policy_& policy, const std::array<T_, BASIS_FEATURES>& features) {
            const T_ take = RegressionPredict(policy.take_, features);
            const T_ wait = RegressionPredict(policy.wait_, features);
            REQUIRE2(std::isfinite(AAD::Value(take)) && std::isfinite(AAD::Value(wait)), "InvalidAmcPayoff: non-finite exercise or continuation PV",
                     ScriptError_);
            return {take, wait};
        }

        bool Exercise(const Policy_& policy, const std::array<double, BASIS_FEATURES>& features) {
            const auto [take, wait] = BranchValues(policy, features);
            return take > 0.0 && take > wait;
        }

        Vector_<> AtExercise(const Vector_<>& normalized, const Vector_<>& numeraire) {
            Vector_<> values(normalized.size());
            std::transform(normalized.begin(), normalized.end(), numeraire.begin(), values.begin(), [](double cash, double unit) {
                const double value = cash * unit;
                REQUIRE2(std::isfinite(value), "InvalidAmcPayoff: non-finite discounted branch value", ScriptError_);
                return value;
            });
            return values;
        }

        std::array<double, BASIS_FEATURES> Features(const Policy_& policy, const TrainingDay_& row, size_t path) {
            return Features<double>(policy, [&](size_t column) { return row.features_[column][path]; });
        }

        Policy_ FitDay(const TrainingDay_& train,
                       const TrainingDay_* validation,
                       const Vector_<>& wait,
                       const Vector_<>& validationWait,
                       const Vector_<char>& included,
                       const Vector_<size_t>& columns,
                       bool last,
                       int maxDegree) {
            const auto take = AtExercise(train.take_, train.numeraire_);
            const auto remain = AtExercise(wait, train.numeraire_);
            const auto candidate = [&](int degree) {
                return Policy_{columns, Fit(train, columns, take, included, degree),
                               last ? ExerciseRegression_() : Fit(train, columns, remain, included, degree)};
            };
            if (!validation)
                return candidate(maxDegree);
            const auto validTake = AtExercise(validation->take_, validation->numeraire_);
            const auto validRemain = AtExercise(validationWait, validation->numeraire_);
            Policy_ best;
            double leastLoss = std::numeric_limits<double>::infinity();
            for (int degree = 1; degree <= maxDegree; ++degree) {
                auto policy = candidate(degree);
                double loss = 0.0;
                for (size_t i = 0; i < validTake.size(); ++i) {
                    const auto features = Features(policy, *validation, i);
                    const double a = validTake[i] - RegressionPredict(policy.take_, features);
                    const double b = validRemain[i] - RegressionPredict(policy.wait_, features);
                    loss += a * a + b * b;
                }
                REQUIRE2(std::isfinite(loss), "InvalidAmcPayoff: non-finite loss in exercise validation", ScriptError_);
                if (loss < leastLoss) {
                    policy.take_.validationMse_ = loss / static_cast<double>(validTake.size());
                    best = std::move(policy);
                    leastLoss = loss;
                }
            }
            return best;
        }

        void RollBack(const TrainingDay_& row, const Policy_& policy, Vector_<>* next) {
            for (size_t i = 0; i < next->size(); ++i)
                if (Exercise(policy, Features(policy, row, i)))
                    (*next)[i] = row.take_[i];
        }

        Vector_<Policy_> Train(const PreparedScript_& prepared,
                               const CashflowPlan_& plan,
                               const AAD::GSR_<double>& model,
                               const PathCounts_& counts,
                               const Vector_<>* constants = nullptr) {
            if (plan.exercises_.empty())
                return {};
            const auto& settings = prepared.Simulation();
            const auto key = ScrambleKey(settings, false);
            const auto training = Record(prepared, plan, model, counts.training_, 0, key, constants);
            const auto validation = Record(prepared, plan, model, counts.validation_, counts.training_, key, constants);
            const Vector_<char> included(counts.training_, 1);
            Vector_<> next(counts.training_, 0.0);
            Vector_<> validationNext(counts.validation_, 0.0);
            Vector_<Policy_> policy(plan.exercises_.size());
            for (size_t k = policy.size(); k-- > 0;) {
                const auto cols = PathFeatures(training[k], plan.exercises_[k]);
                REQUIRE2(cols.size() <= 1 || settings.lsmcBasisDegree_ <= 3,
                         "InvalidLsmcFeatureBudget: multivariate EXERCISE INTO basis degree must be in 1..3", ScriptError_);
                const bool last = k + 1 == policy.size();
                const auto* heldOut = validation.empty() ? nullptr : &validation[k];
                policy[k] = FitDay(training[k], heldOut, next, validationNext, included, cols, last, settings.lsmcBasisDegree_);
                if (k > 0) {
                    RollBack(training[k], policy[k], &next);
                    if (heldOut)
                        RollBack(*heldOut, policy[k], &validationNext);
                }
            }
            return policy;
        }

        template <class T_>
        std::array<T_, BASIS_FEATURES>
        Features(const Policy_& policy, const CashflowPlan_& plan, size_t day, const Vector_<T_>& states, const Vector_<T_>& values) {
            return Features<T_>(policy, [&](size_t column) -> const T_& {
                return column < plan.factors_ ? states[day * plan.factors_ + column]
                                              : values[plan.exercises_[day].knownSlots_[column - plan.factors_]];
            });
        }

        size_t FirstExercise(const CashflowPlan_& plan, const Vector_<Policy_>& policy, const Vector_<>& states, const Vector_<>& values) {
            for (size_t k = 0; k < policy.size(); ++k)
                if (Exercise(policy[k], Features(policy[k], plan, k, states, values)))
                    return k;
            return policy.size();
        }

        double HardValue(
            const CashflowPlan_& plan, const Vector_<Policy_>& policy, const Vector_<>& states, const Vector_<>& values, Vector_<size_t>* exercises) {
            if (plan.selectedSlot_)
                return values[*plan.selectedSlot_];
            const size_t k = FirstExercise(plan, policy, states, values);
            if (k == policy.size())
                return 0.0;
            ++(*exercises)[k];
            return values[plan.exercises_[k].streamSlot_];
        }

        template <class T_>
        T_ SmoothValue(
            const CashflowPlan_& plan, const Vector_<Policy_>& policy, const Vector_<T_>& states, const Vector_<T_>& values, double smoothing) {
            if (plan.selectedSlot_)
                return values[*plan.selectedSlot_];
            T_ value(0.0);
            const double half = 0.5 * smoothing;
            for (size_t k = policy.size(); k-- > 0;) {
                const auto& day = plan.exercises_[k];
                const auto [take, wait] = BranchValues(policy[k], Features(policy[k], plan, k, states, values));
                const double entry = AAD::Value(take);
                const double gap = entry - AAD::Value(wait);
                if (entry <= 0.0 || gap <= -half)
                    continue;
                if (entry >= smoothing && gap >= half)
                    value = values[day.streamSlot_];
                else {
                    const T_ positive = Detail::C2ExerciseRamp(take, 0.0, smoothing, smoothing);
                    const T_ weight = gap >= half ? positive : positive * Detail::C2ExerciseRamp(T_(take - wait), -half, half, smoothing);
                    value += weight * (values[day.streamSlot_] - value);
                }
            }
            return value;
        }

        struct PricingBatch_ {
            double sum_ = 0.0;
            double sumSq_ = 0.0;
            Vector_<size_t> exerciseCounts_;
            Vector_<> risks_;
            Vector_<> curvatures_;

            PricingBatch_(size_t exercises, size_t risks, size_t curvatures = 0)
                : exerciseCounts_(exercises, 0), risks_(risks, 0.0), curvatures_(curvatures, 0.0) {}
        };

        void PriceBatch(const PreparedScript_& prepared,
                        const CashflowPlan_& plan,
                        const Vector_<Policy_>& policy,
                        const AAD::GSR_<double>& model,
                        std::optional<uint64_t> key,
                        size_t offset,
                        size_t count,
                        PricingBatch_* result) {
            Paths_<double> paths(prepared, plan, model, key, offset);
            WithEvaluator<double>(prepared, [&](auto* evaluator) {
                for (size_t i = 0; i < count; ++i) {
                    paths.Generate();
                    Evaluate(prepared, paths.path_, evaluator, false);
                    const double pv = HardValue(plan, policy, paths.states_, evaluator->VarVals(), &result->exerciseCounts_);
                    REQUIRE2(std::isfinite(pv), "InvalidAmcPayoff: non-finite realized branch PV", ScriptError_);
                    result->sum_ += pv;
                    result->sumSq_ += pv * pv;
                }
            });
        }

        void PriceBatchAad(const PreparedScript_& prepared,
                           const CashflowPlan_& plan,
                           const Vector_<Policy_>& policy,
                           const Handle_<ModelData_>& modelData,
                           std::optional<uint64_t> key,
                           size_t offset,
                           size_t count,
                           PricingBatch_* result) {
            using T_ = AAD::Number_;
            AAD::RecordingScope_ recording;
            auto model = MakeGsr<T_>(modelData);
            model->Allocate(prepared.TimeLine(), prepared.DefLine());
            Paths_<T_> paths(prepared, plan, *model, key, offset);
            WithEvaluator<T_>(prepared, [&](auto* evaluator) {
                const auto checkpoint = InitModel4ParallelAAD(prepared, *model, paths.path_, *evaluator, recording);
                recording.FinishRecording();
                for (size_t i = 0; i < count; ++i) {
                    recording.Restore(checkpoint);
                    paths.Generate();
                    Evaluate(prepared, paths.path_, evaluator, true);
                    T_ pv = SmoothValue(plan, policy, paths.states_, evaluator->VarVals(), prepared.Simulation().smooth_);
                    const double value = AAD::Value(pv);
                    REQUIRE2(std::isfinite(value), "InvalidAmcPayoff: non-finite realized branch PV", ScriptError_);
                    recording.FinishRecording();
                    Adjoint(pv) = 1.0;
                    recording.ReverseSuffix(checkpoint);
                    result->sum_ += value;
                }
                recording.ReversePrefix(checkpoint);
                size_t label = 0;
                for (const auto* parameter : model->Parameters())
                    result->risks_[label++] = Adjoint(*parameter);
                for (const auto& parameter : evaluator->ConstVarVals())
                    result->risks_[label++] = Adjoint(parameter);
            });
        }

        struct CurvaturePlan_ {
            Vector_<> point_;
            AAD::ForwardOverReverseRequest_ request_;
            Vector_<size_t> axes_;
            size_t modelParameters_;
        };

        CurvaturePlan_ CurvaturePlan(const PreparedScript_& prepared, const AAD::GSR_<double>& model, const Vector_<String_>& names) {
            CurvaturePlan_ plan{{}, {}, {}, model.Parameters().size()};
            const auto& settings = prepared.Simulation();
            plan.request_.directions_ = Detail::SecondOrderDirections(names, settings.secondOrderInputs_);
            plan.request_.recordingCapacityBudgetBytes_ = settings.lsmcSecondOrderRecordingCapacityBudgetBytes_;
            for (const auto* parameter : model.Parameters())
                plan.point_.push_back(*parameter);
            plan.point_.Append(prepared.Product().ConstVarValues());
            for (const auto& name : settings.secondOrderInputs_)
                plan.axes_.push_back(static_cast<size_t>(std::find(names.begin(), names.end(), name) - names.begin()));
            return plan;
        }

        void PriceBatchSecondOrder(const PreparedScript_& prepared,
                                   const CashflowPlan_& plan,
                                   const Vector_<Policy_>& policy,
                                   const Handle_<ModelData_>& modelData,
                                   const CurvaturePlan_& curvature,
                                   std::optional<uint64_t> key,
                                   size_t offset,
                                   size_t count,
                                   PricingBatch_* result) {
            using T_ = AAD::ForwardOverReverseNumber_;
            const auto value = [&](AAD::RecordingScope_*, const Vector_<T_>& inputs) {
                auto model = MakeGsr<T_>(modelData);
                for (size_t i = 0; i < curvature.modelParameters_; ++i)
                    *model->Parameters()[i] = inputs[i];
                model->Allocate(prepared.TimeLine(), prepared.DefLine());
                model->Init(prepared.TimeLine(), prepared.DefLine());
                Paths_<T_> paths(prepared, plan, *model, key, offset);
                auto state = prepared.BuildEvalState<T_>();
                for (size_t i = curvature.modelParameters_; i < inputs.size(); ++i)
                    state.ConstVarVals()[i - curvature.modelParameters_] = inputs[i];
                prepared.InitializeHistoricalState(&state);
                state.InitRecordingConstants();
                T_ sum(0.0);
                for (size_t i = 0; i < count; ++i) {
                    paths.Generate();
                    Evaluate(prepared, paths.path_, &state, true);
                    const T_ pv = SmoothValue(plan, policy, paths.states_, state.VarVals(), prepared.Simulation().smooth_);
                    REQUIRE2(std::isfinite(AAD::Value(pv)), "InvalidAmcPayoff: non-finite realized branch PV", ScriptError_);
                    sum += pv;
                }
                return sum;
            };
            const auto evaluated = AAD::EvaluateForwardOverReverse(value, curvature.point_, curvature.request_);
            result->sum_ = evaluated.Value();
            result->risks_ = evaluated.Gradient();
            Detail::CollectCurvatures(evaluated.HessianProducts(), curvature.axes_, &result->curvatures_);
        }

        Vector_<Detail::JitAmcPolicyDay_> MakeJitAmcPolicy(const Vector_<Policy_>& policy) {
            Vector_<Detail::JitAmcPolicyDay_> out;
            out.reserve(policy.size());
            for (const auto& day : policy)
                out.push_back({day.columns_, &day.take_, &day.wait_});
            return out;
        }

        double PolicyValueDifference(const PreparedScript_& prepared,
                                     const CashflowPlan_& plan,
                                     const AAD::GSR_<double>& model,
                                     const Vector_<Policy_>& retrained,
                                     const Vector_<Policy_>& frozen,
                                     const PathCounts_& counts,
                                     size_t nPaths,
                                     const Vector_<>* constants) {
            const double smoothing = prepared.Simulation().smooth_;
            double jitDiff = 0.0;
            const auto jitDays = MakeJitAmcDays(plan);
            const auto jitRetrained = MakeJitAmcPolicy(retrained);
            const auto jitFrozen = MakeJitAmcPolicy(frozen);
            const Detail::JitAmcPolicyDiffRequest_ jitReq{prepared,        model,     jitDays,
                                                          jitRetrained,    jitFrozen, plan.selectedSlot_,
                                                          plan.factors_,   nPaths,    counts.PricingOffset(),
                                                          counts.replicates_, smoothing, constants,
                                                          &jitDiff};
            if (Detail::TryJitAmcPolicyDiff(jitReq))
                return jitDiff;
            const BatchPlan_ batches(nPaths, 1);
            double sum = 0.0;
            for (size_t replicate = 0; replicate < counts.replicates_; ++replicate) {
                const size_t offset = counts.PricingOffset() + nPaths * replicate;
                const auto key = ScrambleKey(prepared.Simulation(), true, replicate);
                Vector_<> partials(batches.BatchCount(), 0.0);
                Detail::RunSimulationBatches(
                    ThreadPool_::GetInstance(), batches, nullptr, [&](size_t index, const PathBatch_& batch, std::unique_ptr<Random_>) {
                        Paths_<double> paths(prepared, plan, model, key, offset + batch.firstPath_);
                        WithEvaluator<double>(prepared, [&](auto* evaluator) {
                            SetConstants(prepared, constants, evaluator);
                            for (size_t i = 0; i < batch.pathCount_; ++i) {
                                paths.Generate();
                                Evaluate(prepared, paths.path_, evaluator, false);
                                const auto& values = evaluator->VarVals();
                                const double change = SmoothValue(plan, retrained, paths.states_, values, smoothing) -
                                                      SmoothValue(plan, frozen, paths.states_, values, smoothing);
                                REQUIRE2(std::isfinite(change), "InvalidAmcPayoff: non-finite policy bump PV difference", ScriptError_);
                                partials[index] += change;
                            }
                        });
                    });
                for (double partial : partials)
                    sum += partial;
            }
            return sum / static_cast<double>(counts.replicates_ * nPaths);
        }

        struct PolicyBump_ {
            double lower_, upper_;
        };

        PolicyBump_ Bump(double initial, double relative) {
            const double step = relative * std::max(1.0, std::abs(initial));
            const double upper = initial + step, lower = initial - step;
            REQUIRE2(std::isfinite(upper) && std::isfinite(lower) && upper != initial && lower != initial,
                     "InvalidLsmcPolicyBump: cannot bump EXERCISE INTO input", ScriptError_);
            return {lower, upper};
        }

        PolicyBump_ ModelBump(const AAD::GSR_<double>& model, size_t axis, double initial, double relative) {
            const auto bump = Bump(initial, relative);
            const double lower = model.ValidParameterValue(axis, bump.lower_) ? bump.lower_ : initial;
            const double upper = model.ValidParameterValue(axis, bump.upper_) ? bump.upper_ : initial;
            REQUIRE2(upper > lower, "InvalidLsmcPolicyBump: model input is outside its domain on both sides", ScriptError_);
            return {lower, upper};
        }

        template <class F_> double PolicySecant(double initial, const PolicyBump_& bump, const F_& correction) {
            const double up = bump.upper_ == initial ? 0.0 : correction(bump.upper_);
            const double down = bump.lower_ == initial ? 0.0 : correction(bump.lower_);
            return (up - down) / (bump.upper_ - bump.lower_);
        }

        void AddPolicyRisk(const PreparedScript_& prepared,
                           const CashflowPlan_& plan,
                           const AAD::GSR_<double>& baseModel,
                           const Vector_<Policy_>& frozen,
                           const PathCounts_& counts,
                           size_t nPaths,
                           double relativeBump,
                           Vector_<>* risks) {
            const auto& constants = prepared.Product().ConstVarValues();
            const size_t modelParameters = baseModel.Parameters().size();
            for (size_t axis = 0; axis < modelParameters; ++axis) {
                const double initial = *baseModel.Parameters()[axis];
                (*risks)[axis] += PolicySecant(initial, ModelBump(baseModel, axis, initial, relativeBump), [&](double bumpedValue) {
                    auto model = baseModel.CloneRateKernel();
                    *model->Parameters()[axis] = bumpedValue;
                    model->Init(prepared.TimeLine(), prepared.DefLine());
                    const auto policy = Train(prepared, plan, *model, counts);
                    return PolicyValueDifference(prepared, plan, *model, policy, frozen, counts, nPaths, nullptr);
                });
            }
            for (size_t axis = 0; axis < constants.size(); ++axis) {
                const double initial = constants[axis];
                (*risks)[modelParameters + axis] += PolicySecant(initial, Bump(initial, relativeBump), [&](double bumpedValue) {
                    auto values = constants;
                    values[axis] = bumpedValue;
                    const auto policy = Train(prepared, plan, baseModel, counts, &values);
                    return PolicyValueDifference(prepared, plan, baseModel, policy, frozen, counts, nPaths, &values);
                });
            }
        }

        String_ FeatureName(const PreparedScript_& prepared, const ExercisePlan_& day, const Vector_<String_>& factorNames, size_t column) {
            if (column < factorNames.size())
                return factorNames.size() == 1 ? String_("GSR state") : "GSR state " + factorNames[column];
            return prepared.Product().VarNames()[day.knownSlots_[column - factorNames.size()]];
        }

        ExerciseEventStats_ ExerciseDiagnostics(const PreparedScript_& prepared,
                                                const ExercisePlan_& day,
                                                const Policy_& policy,
                                                const Vector_<String_>& factorNames,
                                                size_t eventIndex,
                                                double exerciseRate) {
            const auto& fit = policy.take_;
            ExerciseEventStats_ event;
            event.eventId_ = eventIndex;
            event.date_ = day.date_;
            event.requestedDegree_ = prepared.Simulation().lsmcBasisDegree_;
            event.basisDegree_ = fit.basisDegree_;
            event.numCondTruePaths_ = fit.numCondTrue_;
            event.coefficients_ = fit.coefficients_;
            event.degenerate_ = fit.degenerate_;
            event.degenerateReason_ = fit.degenerateReason_;
            event.effectiveRank_ = fit.effectiveRank_;
            event.solver_ = fit.solver_;
            event.fallbackReason_ = fit.fallbackReason_;
            event.validationMse_ = fit.validationMse_;
            event.exerciseRate_ = exerciseRate;
            if (factorNames.size() == 2 && !policy.wait_.coefficients_.empty())
                event.continuationFit_ = policy.wait_;
            for (size_t column : policy.columns_)
                event.regressionFeatures_.push_back(FeatureName(prepared, day, factorNames, column));
            event.normalizationMeans_ = fit.means_.empty() && !policy.columns_.empty() ? Vector_<>{fit.mean_} : fit.means_;
            event.normalizationSigmas_ = fit.sigmas_.empty() && !policy.columns_.empty() ? Vector_<>{fit.sigma_} : fit.sigmas_;
            event.basisPowers_ = fit.powers_;
            return event;
        }

        void SetDiagnostics(const PreparedScript_& prepared,
                            const CashflowPlan_& plan,
                            const Vector_<Policy_>& policy,
                            const Vector_<String_>& factorNames,
                            const PathCounts_& counts,
                            size_t nPaths,
                            const PricingBatch_& pricing,
                            const Vector_<>& replicateMeans,
                            LsmcDiagnostics_* out) {
            if (!out)
                return;
            out->trainingPaths_ = counts.training_;
            out->validationPaths_ = counts.validation_;
            out->pricingPathsPerReplicate_ = nPaths;
            out->replicateCount_ = counts.replicates_;
            out->nPaths_ = nPaths * counts.replicates_;
            out->payoffSum_ = pricing.sum_;
            out->payoffSumSq_ = pricing.sumSq_;
            out->replicateMeans_ = replicateMeans;
            if (prepared.Simulation().lsmcRqmcReplicates_) {
                out->trainingSeed_ = prepared.Simulation().lsmcTrainingSeed_.value_or(0);
                out->pricingSeed_ = prepared.Simulation().lsmcPricingSeed_.value_or(0);
                out->scrambleIdentity_ = "sobol-xor-shift-v1";
            }
            for (size_t k = 0; k < policy.size(); ++k)
                out->events_.push_back(ExerciseDiagnostics(prepared, plan.exercises_[k], policy[k], factorNames, k,
                                                           static_cast<double>(pricing.exerciseCounts_[k]) / static_cast<double>(out->nPaths_)));
        }

        struct QueryBatch_ {
            double estimate_ = 0.0;
            double realized_ = 0.0;
            double squaredError_ = 0.0;
        };

        QueryBatch_ SampleQuery(const PreparedScript_& prepared,
                                const CashflowPlan_& plan,
                                const Policy_& fit,
                                const AAD::GSR_<double>& model,
                                const PathCounts_& counts,
                                size_t nPaths) {
            QueryBatch_ total;
            const BatchPlan_ batches(nPaths, 1);
            const auto& day = plan.exercises_.front();
            for (size_t replicate = 0; replicate < counts.replicates_; ++replicate) {
                const auto key = ScrambleKey(prepared.Simulation(), true, replicate);
                const size_t offset = counts.PricingOffset() + replicate * nPaths;
                Vector_<QueryBatch_> partials(batches.BatchCount());
                Detail::RunSimulationBatches(
                    ThreadPool_::GetInstance(), batches, nullptr, [&](size_t index, const PathBatch_& batch, std::unique_ptr<Random_>) {
                        Paths_<double> paths(prepared, plan, model, key, offset + batch.firstPath_);
                        auto& partial = partials[index];
                        WithEvaluator<double>(prepared, [&](auto* evaluator) {
                            for (size_t i = 0; i < batch.pathCount_; ++i) {
                                paths.Generate();
                                Evaluate(prepared, paths.path_, evaluator, false);
                                const auto& values = evaluator->VarVals();
                                const double estimate = RegressionPredict(fit.take_, Features(fit, plan, 0, paths.states_, values));
                                const double actual = values[day.streamSlot_] * paths.path_[plan.stateSamples_.front()].numeraire_;
                                const double error = estimate - actual;
                                REQUIRE2(std::isfinite(estimate) && std::isfinite(actual) && std::isfinite(error * error),
                                         "InvalidAmcPayoff: non-finite stream PV query value", ScriptError_);
                                partial.estimate_ += estimate;
                                partial.realized_ += actual;
                                partial.squaredError_ += error * error;
                            }
                        });
                    });
                for (const auto& partial : partials) {
                    total.estimate_ += partial.estimate_;
                    total.realized_ += partial.realized_;
                    total.squaredError_ += partial.squaredError_;
                }
            }
            return total;
        }

        void PriceQuery(const ScriptProductData_& data,
                        const AmcSource_& source,
                        const AmcPv_& query,
                        AAD::GSR_<double>* model,
                        size_t nPaths,
                        const ScriptValuationSettings_& settings,
                        const MonteCarloSettings_& simulation,
                        const ScriptProductSettings_& contract,
                        AmcPvStats_* report) {
            REQUIRE2(query.date_ >= *settings.evaluationDate_,
                     "InvalidAmcPvDate: PV query date is before valuation at source row " + String_(std::to_string(query.sourceRow_)), ScriptError_);
            const auto counts = PathCounts(simulation, nPaths, true);
            report->nPricingPaths_ = nPaths * counts.replicates_;
            Vector_<char> payable;
            payable.reserve(source.coupons_.size());
            for (const auto& coupon : source.coupons_)
                payable.push_back(coupon.stream_ == query.stream_ && coupon.paymentDate_ > query.date_);
            if (std::none_of(payable.begin(), payable.end(), [](char item) { return item != 0; })) {
                report->fit_.coefficients_.push_back(0.0);
                return;
            }
            const auto prepared = PrepareScript(Lower(data, source, payable, query.loweredRow_), model, settings, simulation, {}, contract);
            const AmcExercise_ observation{query.date_, query.stream_, query.sourceRow_};
            const auto plan = Plan(prepared, source, Position_{std::nullopt, {observation}}, model->NumFactors());
            const auto fit = Train(prepared, plan, *model, counts).front();
            report->fit_ = fit.take_;
            for (size_t column : fit.columns_)
                report->features_.push_back(FeatureName(prepared, plan.exercises_.front(), model->FactorNames(), column));
            const auto total = SampleQuery(prepared, plan, fit, *model, counts, nPaths);
            const double paths = static_cast<double>(report->nPricingPaths_);
            report->estimateMean_ = total.estimate_ / paths;
            report->realizedMean_ = total.realized_ / paths;
            report->rootMeanSquareError_ = std::sqrt(total.squaredError_ / paths);
        }

        void ReportQueries(const ScriptProductData_& data,
                           const AmcSource_& source,
                           AAD::GSR_<double>* model,
                           size_t nPaths,
                           const ScriptValuationSettings_& settings,
                           const MonteCarloSettings_& simulation,
                           const ScriptProductSettings_& contract,
                           Vector_<AmcPvStats_>* out) {
            if (!out)
                return;
            for (const auto& query : source.pvs_) {
                AmcPvStats_ report{query.date_, source.streams_[query.stream_].name_, query.sourceRow_, {}, {}};
                PriceQuery(data, source, query, model, nPaths, settings, simulation, contract, &report);
                out->push_back(std::move(report));
            }
        }

        void ValidateRiskRequest(const MonteCarloSettings_& simulation, bool diagnosticsRequested) {
            REQUIRE2(!simulation.usePassiveConstants_ && !simulation.lsmcTrainingMemoryMb_,
                     "UnsupportedAmcExecution: EXERCISE INTO does not support passive constants or training memory budgets", ScriptError_);
            if (!simulation.enableAad_) {
                REQUIRE2(simulation.secondOrderInputs_.empty(), "UnsupportedSecondOrder: EXERCISE INTO curvature requires compiled AAD",
                         ScriptError_);
                return;
            }
            REQUIRE2(!diagnosticsRequested, "UnsupportedAmcExecution: EXERCISE INTO does not support AAD diagnostics", ScriptError_);
            REQUIRE2(Detail::ValidExerciseWidth(simulation.smooth_),
                     "InvalidAmcSmoothing: EXERCISE INTO AAD requires a finite positive smoothing width", ScriptError_);
            REQUIRE2(simulation.secondOrderInputs_.empty() ||
                         (simulation.lsmcPolicyRiskMode_ == "Frozen" && simulation.compiled_.value_or(DEFAULT_COMPILED)),
                     "UnsupportedSecondOrder: EXERCISE INTO curvature requires compiled AAD with a frozen policy", ScriptError_);
        }

        void ValidateModel(const AAD::GSR_<double>& model, const AmcSource_& source, const ScriptValuationSettings_& settings) {
            REQUIRE2(model.EvaluationDate() == settings.evaluationDate_,
                     "InvalidModelEvaluationDate: model curve date must match script valuation date", ScriptError_);
            for (const auto& stream : source.streams_)
                REQUIRE2(stream.currency_.String() == model.Currency(),
                         "InvalidAmcCurrency: stream " + stream.name_ + " must use the GSR model currency", ScriptError_);
        }

        Vector_<char> EligibleCashflows(const AmcSource_& source, const Position_& position, const Date_& today) {
            const auto active = ActiveStreams(source, position);
            Vector_<char> payable;
            payable.reserve(source.coupons_.size());
            for (const auto& coupon : source.coupons_)
                payable.push_back(active[coupon.stream_] && coupon.paymentDate_ >= today);
            return payable;
        }

        SimResults_ EmptyResult(const AmcSource_& source, const AAD::GSR_<double>& model, const MonteCarloSettings_& simulation) {
            ScriptProduct_ product(source.dates_, source.events_);
            product.IndexVariables();
            const auto names = Vector::Join(model.ParameterLabels(), product.ConstVarNames());
            if (!simulation.secondOrderInputs_.empty())
                static_cast<void>(Detail::SecondOrderDirections(names, simulation.secondOrderInputs_));
            auto result = Detail::MakeSecondOrderResult(names, simulation.secondOrderInputs_, simulation.fullHessian_);
            Detail::FinishHessian(simulation.fullHessian_, &result);
            return result;
        }

        std::optional<PreparedScript_> PrepareHard(const ScriptProductData_& lowered,
                                                   AAD::GSR_<double>* model,
                                                   const ScriptValuationSettings_& settings,
                                                   const MonteCarloSettings_& simulation,
                                                   const ScriptProductSettings_& contract,
                                                   const CashflowPlan_& plan) {
            if (!simulation.enableAad_ || plan.exercises_.empty())
                return std::nullopt;
            auto execution = simulation;
            execution.enableAad_ = false;
            execution.lsmcPolicyRiskMode_ = "Frozen";
            execution.secondOrderInputs_.clear();
            execution.fullHessian_ = false;
            execution.lsmcSecondOrderRecordingCapacityBudgetBytes_.reset();
            return PrepareScript(lowered, model, settings, execution, {}, contract);
        }

        struct PricingRun_ {
            const PreparedScript_& prepared_;
            const CashflowPlan_& plan_;
            const Vector_<Policy_>& policy_;
            const AAD::GSR_<double>& model_;
            const Handle_<ModelData_>& data_;
            const std::optional<CurvaturePlan_>& curvature_;
        };

        void PricePaths(const PricingRun_& run, std::optional<uint64_t> key, const PathBatch_& batch, PricingBatch_* out) {
            if (run.curvature_)
                PriceBatchSecondOrder(run.prepared_, run.plan_, run.policy_, run.data_, *run.curvature_, key, batch.firstPath_, batch.pathCount_,
                                      out);
            else if (run.prepared_.Simulation().enableAad_)
                PriceBatchAad(run.prepared_, run.plan_, run.policy_, run.data_, key, batch.firstPath_, batch.pathCount_, out);
            else
                PriceBatch(run.prepared_, run.plan_, run.policy_, run.model_, key, batch.firstPath_, batch.pathCount_, out);
        }

        double ReduceReplicate(const Vector_<PricingBatch_>& partials, PricingBatch_* total) {
            double sum = 0.0;
            for (const auto& batch : partials) {
                sum += batch.sum_;
                total->sumSq_ += batch.sumSq_;
                for (size_t k = 0; k < total->exerciseCounts_.size(); ++k)
                    total->exerciseCounts_[k] += batch.exerciseCounts_[k];
                total->risks_ += batch.risks_;
                total->curvatures_ += batch.curvatures_;
            }
            total->sum_ += sum;
            return sum;
        }

        bool TryRunPricingJit(const PricingRun_& run,
                              const PathCounts_& counts,
                              size_t nPaths,
                              SimResults_* result,
                              LsmcDiagnostics_* diagnostics) {
            const auto& simulation = run.prepared_.Simulation();
            const auto jitDays = MakeJitAmcDays(run.plan_);
            const auto jitPolicy = MakeJitAmcPolicy(run.policy_);
            if (run.curvature_) {
                result->aad_.engine_ = Detail::SweepEngine();
                if (simulation.aadEngine_ != "JIT") {
                    Detail::ReportJit("AMC.SecondOrder", result->aad_);
                    return false;
                }
                if (simulation.lsmcSecondOrderRecordingCapacityBudgetBytes_.has_value()) {
                    result->aad_.fallback_ = "AMC second-order recording capacity budget";
                    Detail::ReportJit("AMC.SecondOrder", result->aad_);
                    return false;
                }
                const std::vector<size_t> cols(run.curvature_->axes_.begin(), run.curvature_->axes_.end());
                const Detail::JitAmcSecondOrderRequest_ req{run.prepared_,
                                                            run.model_,
                                                            *run.data_,
                                                            jitDays,
                                                            jitPolicy,
                                                            run.plan_.selectedSlot_,
                                                            run.plan_.factors_,
                                                            nPaths,
                                                            counts.PricingOffset(),
                                                            counts.replicates_,
                                                            simulation.smooth_,
                                                            cols,
                                                            result};
                if (!Detail::TryJitAmcSecondOrder(req))
                    return false;
                Detail::FinishHessian(simulation.fullHessian_, result);
                return true;
            }
            if (simulation.enableAad_) {
                const Detail::JitAmcAadRequest_ req{run.prepared_,
                                                    run.model_,
                                                    *run.data_,
                                                    jitDays,
                                                    jitPolicy,
                                                    run.plan_.selectedSlot_,
                                                    run.plan_.factors_,
                                                    nPaths,
                                                    counts.PricingOffset(),
                                                    counts.replicates_,
                                                    simulation.smooth_,
                                                    &result->aggregated_,
                                                    &result->risks_,
                                                    &result->aad_};
                return Detail::TryJitAmcPriceAad(req);
            }
            PricingBatch_ total(run.plan_.exercises_.size(), 0, 0);
            Vector_<> replicateMeans;
            const Detail::JitAmcPriceRequest_ req{
                run.prepared_,          run.model_,         jitDays,     jitPolicy,     run.plan_.selectedSlot_, run.plan_.factors_, nPaths,
                counts.PricingOffset(), counts.replicates_, &total.sum_, &total.sumSq_, &total.exerciseCounts_,  &replicateMeans,    &result->aad_};
            if (!Detail::TryJitAmcPrice(req))
                return false;
            result->aggregated_ = total.sum_ / static_cast<double>(counts.replicates_);
            SetDiagnostics(run.prepared_, run.plan_, run.policy_, run.model_.FactorNames(), counts, nPaths, total, replicateMeans, diagnostics);
            return true;
        }

        void RunPricing(const PricingRun_& run, const PathCounts_& counts, size_t nPaths, SimResults_* result, LsmcDiagnostics_* diagnostics) {
            if (TryRunPricingJit(run, counts, nPaths, result, diagnostics))
                return;
            const auto& simulation = run.prepared_.Simulation();
            const size_t nRisks = simulation.enableAad_ ? result->names_.size() : 0;
            const size_t nCurvatures = result->secondOrderRisks_.size();
            PricingBatch_ total(run.plan_.exercises_.size(), nRisks, nCurvatures);
            const BatchPlan_ batches(nPaths, 1, run.curvature_ ? 64 : BATCH_SIZE);
            Vector_<> replicateMeans;
            for (size_t replicate = 0; replicate < counts.replicates_; ++replicate) {
                const auto key = ScrambleKey(simulation, true, replicate);
                const size_t offset = counts.PricingOffset() + replicate * nPaths;
                Vector_<PricingBatch_> partials(batches.BatchCount(), PricingBatch_(run.plan_.exercises_.size(), nRisks, nCurvatures));
                Detail::RunSimulationBatches(ThreadPool_::GetInstance(), batches, nullptr,
                                             [&](size_t index, const PathBatch_& batch, std::unique_ptr<Random_>) {
                                                 PricePaths(run, key, {offset + batch.firstPath_, batch.pathCount_}, &partials[index]);
                                             });
                const double sum = ReduceReplicate(partials, &total);
                if (counts.replicates_ > 1)
                    replicateMeans.push_back(sum / static_cast<double>(nPaths));
            }
            result->aggregated_ = total.sum_ / static_cast<double>(counts.replicates_);
            const double denominator = static_cast<double>(nPaths * counts.replicates_);
            for (size_t j = 0; j < nRisks; ++j)
                result->risks_[j] = total.risks_[j] / denominator;
            for (size_t j = 0; j < nCurvatures; ++j)
                result->secondOrderRisks_[j] = total.curvatures_[j] / denominator;
            Detail::FinishHessian(simulation.fullHessian_, result);
            SetDiagnostics(run.prepared_, run.plan_, run.policy_, run.model_.FactorNames(), counts, nPaths, total, replicateMeans, diagnostics);
        }

        std::optional<CurvaturePlan_>
        PrepareCurvature(const PreparedScript_& prepared, const AAD::GSR_<double>& model, const Vector_<String_>& names) {
            if (prepared.Simulation().secondOrderInputs_.empty())
                return std::nullopt;
            REQUIRE2(model.HasPositiveGaussianPivots(), "UnsupportedSecondOrder: EXERCISE INTO curvature requires positive Gaussian variance",
                     ScriptError_);
            return CurvaturePlan(prepared, model, names);
        }

        void ValidateTwoFactorFrozenStepRisk(const AAD::GSR_<double>& model) {
            if (const auto singular = model.FirstSingularGaussianStep())
                THROW2("UnsupportedAmcSingularStepRisk: two-factor EXERCISE INTO Frozen AAD includes all g inputs and requires full-rank "
                       "Gaussian steps; singular step " +
                           Date::ToString(singular->first) + " to " + Date::ToString(singular->second),
                       ScriptError_);
            if (const auto illConditioned = model.FirstIllConditionedGaussianStep())
                THROW2("UnsupportedAmcIllConditionedStepRisk: two-factor EXERCISE INTO Frozen AAD cannot resolve the discount direction's "
                       "g sensitivities for step " +
                           Date::ToString(illConditioned->start_) + " to " + Date::ToString(illConditioned->end_) +
                           "; second pivot / second state standard deviation=" + String::FromDouble(illConditioned->relativePivot_) +
                           ", minimum=" + String::FromDouble(model.MinimumDiscountDirectionRelativePivot()),
                       ScriptError_);
        }

        SimResults_ PriceCashflows(const ScriptProductData_& lowered,
                                   const AmcSource_& source,
                                   const Position_& position,
                                   AAD::GSR_<double>* model,
                                   const Handle_<ModelData_>& modelData,
                                   size_t nPaths,
                                   const ScriptValuationSettings_& settings,
                                   const MonteCarloSettings_& simulation,
                                   const ScriptProductSettings_& contract,
                                   LsmcDiagnostics_* diagnostics,
                                   const std::function<void(const PreparedScript_&)>& onPrepared) {
            const auto prepared = PrepareScript(lowered, model, settings, simulation, {}, contract);
            const auto names = Vector::Join(model->ParameterLabels(), prepared.ConstVarNames());
            auto result = Detail::MakeSecondOrderResult(names, simulation.secondOrderInputs_, simulation.fullHessian_);
            if (simulation.enableAad_ && model->NumFactors() == 2)
                ValidateTwoFactorFrozenStepRisk(*model);
            const auto plan = Plan(prepared, source, position, model->NumFactors());
            if (onPrepared)
                onPrepared(prepared);
            if (nPaths == 0)
                return result;
            const auto counts = PathCounts(simulation, nPaths, !position.remaining_.empty());
            const auto hard = PrepareHard(lowered, model, settings, simulation, contract, plan);
            const auto policy = Train(hard ? *hard : prepared, plan, *model, counts);
            const auto curvature = PrepareCurvature(prepared, *model, names);
            RunPricing({prepared, plan, policy, *model, modelData, curvature}, counts, nPaths, &result, diagnostics);
            if (simulation.lsmcPolicyRiskMode_ == "RetrainedBump" && hard)
                AddPolicyRisk(*hard, plan, *model, policy, counts, nPaths, simulation.lsmcPolicyBumpRelative_, &result.risks_);
            return result;
        }

        struct CouponSlot_ {
            size_t row_;
            size_t amount_;
            size_t payment_;
        };

        using StreamSlots_ = Vector_<Vector_<CouponSlot_>>;

        StreamSlots_ CouponSlots(const AmcSource_& source, const Vector_<char>& payable, const PreparedScript_& prepared) {
            const auto& dates = prepared.Plan().SampleDates();
            StreamSlots_ slots(source.streams_.size());
            for (size_t i = 0; i < payable.size(); ++i) {
                if (!payable[i])
                    continue;
                const auto& coupon = source.coupons_[i];
                const auto payment = std::lower_bound(dates.begin(), dates.end(), coupon.paymentDate_);
                REQUIRE2(payment != dates.end() && *payment == coupon.paymentDate_, "InvalidAmcCashflow: missing payment sample", ScriptError_);
                const size_t amount = VariableSlot(prepared.Product(), coupon.variable_);
                slots[coupon.stream_].push_back({i, amount, static_cast<size_t>(payment - dates.begin())});
            }
            return slots;
        }

        String_ Entitlement(bool exercised, bool active) {
            if (exercised)
                return active ? "HELD" : "CANCELLED";
            return active ? "CONDITIONAL" : "LAPSED";
        }

        void DescribeCoupons(const AmcSource_& source,
                             const Position_& position,
                             const ScriptValuationSettings_& settings,
                             const Vector_<char>& payable,
                             CashflowExplanation_* report) {
            const auto active = ActiveStreams(source, position);
            for (const auto& exercise : position.remaining_)
                report->pendingExercises_.push_back({exercise.date_, source.streams_[exercise.stream_].name_, exercise.sourceRow_, 0.0});
            report->rows_.Resize(source.coupons_.size());
            for (size_t i = 0; i < source.coupons_.size(); ++i) {
                const auto& coupon = source.coupons_[i];
                auto& row = report->rows_[i];
                row.stream_ = source.streams_[coupon.stream_].name_;
                row.sourceRow_ = coupon.sourceRow_;
                row.amountDate_ = coupon.amountDate_;
                row.paymentDate_ = coupon.paymentDate_;
                row.paymentState_ = PaymentState(row.paymentDate_, report->valuationDate_);
                row.entitlement_ = Entitlement(position.selected_.has_value(), active[coupon.stream_] != 0);
                for (const auto& fixing : coupon.fixings_) {
                    const bool known = Detail::IsHistorical(fixing.date_, report->valuationDate_, settings);
                    const String_ origin = known ? "FIXING" : "PROJECTED";
                    row.fixings_.push_back({fixing.index_, DateTime_(fixing.date_), payable[i] ? origin : String_("UNUSED")});
                }
                if (payable[i]) {
                    row.deliveryProbability_ = 0.0;
                    row.expectedAmount_ = 0.0;
                    row.pv_ = 0.0;
                }
            }
        }

        void AccumulateCoupons(const Vector_<CouponSlot_>& slots,
                               const Vector_<>& values,
                               const Scenario_<double>& path,
                               CashflowExplanation_* report) {
            for (const auto& slot : slots) {
                auto& row = report->rows_[slot.row_];
                const double amount = values[slot.amount_];
                *row.deliveryProbability_ += 1.0;
                *row.expectedAmount_ += amount;
                *row.pv_ += amount / path[slot.payment_].numeraire_;
            }
        }

        void AverageCashflows(double total, CashflowExplanation_* report) {
            for (auto& exercise : report->pendingExercises_)
                exercise.probability_ /= total;
            for (auto& row : report->rows_) {
                if (!row.pv_)
                    continue;
                *row.deliveryProbability_ /= total;
                *row.expectedAmount_ /= total;
                *row.pv_ /= total;
                REQUIRE2(std::isfinite(*row.expectedAmount_) && std::isfinite(*row.pv_), "InvalidAmcCashflow: nonfinite coupon", ScriptError_);
                *report->pv_ += *row.pv_;
            }
            REQUIRE2(std::isfinite(*report->pv_), "InvalidAmcCashflow: nonfinite total", ScriptError_);
        }

        void ExplainPaths(const PreparedScript_& prepared,
                          const Position_& position,
                          const AAD::GSR_<double>& model,
                          const StreamSlots_& slots,
                          size_t nPaths,
                          const AmcSource_& source,
                          CashflowExplanation_* report) {
            const auto plan = Plan(prepared, source, position, model.NumFactors());
            const auto counts = PathCounts(prepared.Simulation(), nPaths, !position.remaining_.empty());
            const auto policy = Train(prepared, plan, model, counts);
            for (size_t r = 0; r < counts.replicates_; ++r) {
                Paths_<double> paths(prepared, plan, model, ScrambleKey(prepared.Simulation(), true, r), counts.PricingOffset() + r * nPaths);
                WithEvaluator<double>(prepared, [&](auto* evaluator) {
                    for (size_t i = 0; i < nPaths; ++i) {
                        paths.Generate();
                        Evaluate(prepared, paths.path_, evaluator, false);
                        const auto& values = evaluator->VarVals();
                        if (position.selected_) {
                            AccumulateCoupons(slots[*position.selected_], values, paths.path_, report);
                            continue;
                        }
                        const auto k = FirstExercise(plan, policy, paths.states_, values);
                        if (k < policy.size()) {
                            report->pendingExercises_[k].probability_ += 1.0;
                            AccumulateCoupons(slots[position.remaining_[k].stream_], values, paths.path_, report);
                        }
                    }
                });
            }
            AverageCashflows(static_cast<double>(counts.replicates_ * nPaths), report);
        }

        void ValidateAmcRequest(const ScriptProductData_& data,
                                size_t nPaths,
                                const MonteCarloSettings_& simulation,
                                const ScriptProductSettings_& contract,
                                bool diagnosticsRequested,
                                bool preparationOnly) {
            ValidateSimulationSettings(simulation);
            REQUIRE2(simulation.rsg_ == "sobol", "UnsupportedRsgForExercise: EXERCISE INTO requires Sobol", ScriptError_);
            ValidateRiskRequest(simulation, diagnosticsRequested);
            REQUIRE2(data.Settings().regressionFeatures_.empty() && contract.regressionFeatures_.empty(),
                     "UnsupportedAmcFeatures: EXERCISE INTO obtains features from GSR and the cash-flow schedule", ScriptError_);
            REQUIRE2(nPaths || preparationOnly, "InvalidPathCount: EXERCISE INTO requires positive paths", ScriptError_);
        }
    } // namespace

    void ValidateAmcPricingModel(const AmcSource_& source, const Handle_<ModelData_>& model, const Date_& evaluationDate) {
        ScriptValuationSettings_ settings;
        settings.evaluationDate_ = evaluationDate;
        ValidateModel(*MakeGsr<double>(model), source, settings);
    }

    CashflowExplanation_ ExplainCashflows(const ScriptProductData_& data,
                                          const Handle_<ModelData_>& modelData,
                                          size_t nPaths,
                                          const ScriptValuationSettings_& valuation,
                                          const MonteCarloSettings_& simulation) {
        const auto source = ParseAmcSource(data);
        REQUIRE2(source, "InvalidAmcCashflow: expected EXERCISE INTO a stream", ScriptError_);
        const auto settings = ResolveValuationSettings(valuation);
        ValidateAmcRequest(data, nPaths, simulation, {}, true, false);
        auto model = MakeGsr<double>(modelData);
        const auto position = Position(*source, settings);
        ValidateModel(*model, *source, settings);
        const auto today = *settings.evaluationDate_;
        const auto payable = EligibleCashflows(*source, position, today);
        CashflowExplanation_ report{data.Name(), today, Ccy_(model->Currency()), modelData->Name(), {}, 0.0, {}};
        DescribeCoupons(*source, position, settings, payable, &report);
        if (std::any_of(payable.begin(), payable.end(), [](char item) { return item != 0; })) {
            const auto prepared = PrepareScript(Lower(data, *source, payable), model.get(), settings, simulation);
            const auto slots = CouponSlots(*source, payable, prepared);
            ExplainPaths(prepared, position, *model, slots, nPaths, *source, &report);
        }
        return report;
    }

    SimResults_ MCAmericanCashflowSimulation(const ScriptProductData_& data,
                                             const AmcSource_& source,
                                             const Handle_<ModelData_>& modelData,
                                             size_t nPaths,
                                             const ScriptValuationSettings_& valuation,
                                             const MonteCarloSettings_& simulation,
                                             const ScriptProductSettings_& contract,
                                             LsmcDiagnostics_* diagnostics,
                                             Vector_<AmcPvStats_>* pvDiagnostics,
                                             const std::function<void(const PreparedScript_&)>& onPrepared) {
        const auto settings = ResolveValuationSettings(valuation);
        const bool diagnosticsRequested = diagnostics || pvDiagnostics;
        ValidateAmcRequest(data, nPaths, simulation, contract, diagnosticsRequested, onPrepared && !diagnosticsRequested);
        auto model = MakeGsr<double>(modelData);
        if (model->NumFactors() == 2) {
            REQUIRE2(simulation.lsmcPolicyRiskMode_ == "Frozen",
                     "UnsupportedAmcRiskMode: two-factor EXERCISE INTO requires Frozen first-order AAD; lsmcPolicyRiskMode_=RetrainedBump",
                     ScriptError_);
            REQUIRE2(simulation.secondOrderInputs_.empty() && !simulation.lsmcSecondOrderRecordingCapacityBudgetBytes_,
                     "UnsupportedSecondOrder: two-factor EXERCISE INTO supports Frozen first-order AAD; secondOrderInputs_ and "
                     "lsmcSecondOrderRecordingCapacityBudgetBytes_ require one-factor GSR",
                     ScriptError_);
        }
        const auto position = Position(source, settings);
        ValidateModel(*model, source, settings);
        const auto payable = EligibleCashflows(source, position, *settings.evaluationDate_);
        const bool hasPendingCashflows = std::any_of(payable.begin(), payable.end(), [](char item) { return item != 0; });
        const bool preserveRiskAxes = simulation.enableAad_ || static_cast<bool>(onPrepared);
        auto result = hasPendingCashflows ? PriceCashflows(Lower(data, source, payable, std::nullopt, preserveRiskAxes), source, position,
                                                           model.get(), modelData, nPaths, settings, simulation, contract, diagnostics, onPrepared)
                                          : EmptyResult(source, *model, simulation);
        ReportQueries(data, source, model.get(), nPaths, settings, simulation, contract, pvDiagnostics);
        return result;
    }
} // namespace Dal::Script
