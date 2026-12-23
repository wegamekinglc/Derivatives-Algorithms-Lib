#include <type_traits>
#include <typeinfo>

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/compoundedoisscript_internal.hpp>
#include <dal/indice/detail/fixingobserver.hpp>
#include <dal/indice/detail/snapshoterror.hpp>
#include <dal/indice/index/equity.hpp>
#include <dal/indice/index/fx.hpp>
#include <dal/indice/index/ir.hpp>
#include <dal/indice/index/termrate.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/marketivlocalvolmodel.hpp>
#include <dal/script/detail/autosmoothing.hpp>
#include <dal/script/detail/fixingpolicy.hpp>
#include <dal/script/detail/simulationobserver.hpp>
#include <dal/script/plannedpreparation.hpp>

namespace Dal::Script {
    void Detail::ValidatePassiveConstantModel(const AAD::Model_<double>* model, bool exercise) {
        REQUIRE2(model && typeid(*model) == typeid(AAD::GSR_<double>), "UnsupportedPassiveConstants: requires native GSR", ScriptError_);
        REQUIRE2(model->NumFactors() == 3 && !exercise, "UnsupportedPassiveConstants: requires three-factor non-exercise GSR", ScriptError_);
    }

    namespace {
        ScriptProductSettings_ ResolveContract(const ScriptProductSettings_& product, const ScriptProductSettings_& legacy) {
            if (legacy.defaultIndex_.empty() && legacy.regressionFeatures_.empty())
                return product;
            ScriptProductSettings_ result = product;
            if (result.defaultIndex_.empty())
                result.defaultIndex_ = legacy.defaultIndex_;
            else if (!legacy.defaultIndex_.empty()) {
                const auto original = ParseSettingIndex(product.defaultIndex_, "product.defaultIndex_");
                const auto overrideIndex = ParseSettingIndex(legacy.defaultIndex_, "contract.defaultIndex_");
                REQUIRE2(original->Name() == overrideIndex->Name(),
                         "InvalidSetting: product.defaultIndex_=" + product.defaultIndex_ + "; contract.defaultIndex_=" + legacy.defaultIndex_ +
                             "; expected the same canonical identity",
                         ScriptError_);
            }
            REQUIRE2(legacy.regressionFeatures_.empty() || product.regressionFeatures_.empty() ||
                         legacy.regressionFeatures_ == product.regressionFeatures_,
                     "InvalidSetting: product.regressionFeatures_ and contract.regressionFeatures_ disagree", ScriptError_);
            if (result.regressionFeatures_.empty())
                result.regressionFeatures_ = legacy.regressionFeatures_;
            return result;
        }

        String_ Context(const ObservationRequest_& request) {
            const auto& use = request.uses_[0];
            return ObservationErrorContext(use.indexOriginal_, request.key_.canonicalIndex_, request.key_.fixingTime_, use.source_, use.statementId_,
                                           use.nodeId_);
        }

        void ValidateIndex(const NodeFix_& node, bool historical) {
            REQUIRE2(node.index_, "InvalidIndex: null parsed index; " + node.source_.Describe(), ScriptError_);
            if (historical) {
                const auto& type = typeid(*node.index_);
                REQUIRE2(type == typeid(Index::Equity_) || type == typeid(Index::Fx_) || type == typeid(Index::Libor_) ||
                             type == typeid(Index::TermRate_),
                         "UnsupportedHistoricalIndex: " + node.literal_.raw_ + "; " + node.source_.Describe(), ScriptError_);
            }
        }

        //  A live PAYS ... ON use waiting for its event sample's discount slot
        struct DelayedPaymentUse_ {
            Date_ eventDate_;
            Date_ paymentDate_;
            NodePays_* node_;
        };

        class Collector_ {
            const Date_ evaluationDate_;
            const ScriptValuationSettings_ settings_;
            const AAD::Model_<double>* model_;
            std::map<ObservationKey_, size_t> ids_;
            size_t nodeId_ = 0;
            Handle_<Index_> defaultIndex_;
            String_ defaultOriginal_;
            Vector_<ObservationUse_> unboundSpots_;

            void Add(NodeFix_& node, const Date_& eventDate, const ObservationUse_& use) {
                const Date_ fixingDate = node.fixingDate_.value_or(eventDate);
                REQUIRE2(fixingDate <= eventDate,
                         LookAheadObservationError(node.literal_.raw_, node.index_->Name(), fixingDate, node.source_, use.statementId_, use.nodeId_),
                         ScriptError_);
                const bool historical = Detail::IsHistorical(fixingDate, evaluationDate_, settings_);
                ValidateIndex(node, historical);
                const auto* term = historical ? dynamic_cast<const Index::TermRate_*>(node.index_.get()) : nullptr;
                const ObservationKey_ key{term ? term->index_.FixingKey() : node.index_->Name(), DateTime_(fixingDate, 0.0)};
                auto inserted = ids_.emplace(key, requests_.size());
                if (inserted.second)
                    requests_.push_back({node.index_, key, {}, std::nullopt, std::nullopt, historical});
                requests_[inserted.first->second].uses_.push_back(use);
                node.observationId_ = inserted.first->second;
            }

            void CollectPayment(NodePays_* pays, const Date_& date) {
                if (!pays->paymentDate_)
                    return;
                const Date_ payment = *pays->paymentDate_;
                REQUIRE2(payment >= date,
                         "InvalidPaymentDate: payment " + Date::ToString(payment) + " precedes its event " + Date::ToString(date) + "; " +
                             pays->source_.Describe(),
                         ScriptError_);
                if (payment == date || payment < evaluationDate_) {
                    pays->paymentDate_.reset();
                    return;
                }
                if (date < evaluationDate_)
                    outstanding_ = true;
                if (payment > evaluationDate_)
                    delayed_.push_back({std::max(date, evaluationDate_), payment, pays});
            }

            void Collect(Node_& node, const Date_& date, size_t eventId, size_t statementId) {
                const size_t nodeId = nodeId_++;
                const auto& kind = typeid(node);
                if (kind == typeid(NodeFix_)) {
                    auto& fix = static_cast<NodeFix_&>(node);
                    Add(fix, date, {fix.source_, eventId, statementId, nodeId, fix.literal_.raw_, fix.fixingDate_, false});
                } else if (kind == typeid(NodeSpot_)) {
                    auto& spot = static_cast<NodeSpot_&>(node);
                    if (defaultIndex_) {
                        NodeFix_ fix(IndexLiteral_{defaultOriginal_}, defaultIndex_, {}, spot.source_);
                        Add(fix, date, {spot.source_, eventId, statementId, nodeId, defaultOriginal_, {}, true});
                        spot.observationId_ = fix.observationId_;
                    } else {
                        unboundSpots_.push_back({spot.source_, eventId, statementId, nodeId, "SPOT()", {}, true});
                    }
                } else if (kind == typeid(NodePays_))
                    CollectPayment(static_cast<NodePays_*>(&node), date);
                for (const auto& child : node.arguments_)
                    Collect(*child, date, eventId, statementId);
            }

        public:
            Vector_<ObservationRequest_> requests_;
            Vector_<DelayedPaymentUse_> delayed_;
            bool outstanding_ = false;
            Collector_(const Date_& evaluationDate,
                       const ScriptValuationSettings_& settings,
                       const ScriptProductSettings_& contract,
                       const AAD::Model_<double>* model)
                : evaluationDate_(evaluationDate), settings_(settings), model_(model), defaultOriginal_(contract.defaultIndex_) {
                if (!contract.defaultIndex_.empty()) {
                    defaultIndex_ = ParseSettingIndex(contract.defaultIndex_, "product.defaultIndex_");
                }
            }

            void Collect(const ScriptProduct_& product) {
                for (size_t event = 0; event < product.Events().size(); ++event)
                    for (size_t statement = 0; statement < product.Events()[event].size(); ++statement)
                        Collect(*product.Events()[event][statement], product.EventDates()[event], event, statement);
                for (const auto& use : unboundSpots_) {
                    const String_ context = ": SPOT(); product.defaultIndex_=empty; expected a default index; " + use.source_.Describe() +
                                            "; statement=" + String_(std::to_string(use.statementId_)) + "; node=n" +
                                            String_(std::to_string(use.nodeId_));
                    //  explicit branch, not a macro argument: keeps the guard unconditional
                    if (!use.source_.eventDate_)
                        THROW2("InvalidFixingDate: observation source has no event date" + context, ScriptError_);
                    REQUIRE2(!Detail::IsHistorical(*use.source_.eventDate_, evaluationDate_, settings_), "UnboundHistoricalSpot" + context,
                             ScriptError_);
                    REQUIRE2(!model_ || model_->NumAssets() == 1, "MissingDefaultIndex: ambiguous multi-asset SPOT()" + context, ScriptError_);
                    REQUIRE2(requests_.empty(), "MissingDefaultIndex" + context, ScriptError_);
                }
            }
        };

        Vector_<FixingRequest_> HistoricalRequests(const Vector_<ObservationRequest_>& requests) {
            Vector_<FixingRequest_> result;
            for (const auto& request : requests)
                if (request.historical_)
                    result.push_back({request.key_.canonicalIndex_, request.key_.fixingTime_});
            return result;
        }

        String_
        SnapshotFailureContext(const std::exception& error, const Vector_<ObservationRequest_>& requests, const Vector_<FixingRequest_>& historical) {
            const auto* failure = dynamic_cast<const Dal::Detail::SnapshotFixingError_*>(&error);
            String_ context;
            for (const auto& request : requests) {
                const auto dependencies = HistoricalFixingDependencies({{request.key_.canonicalIndex_, request.key_.fixingTime_}});
                for (const auto& dependency : dependencies) {
                    if (failure && SameFixingRequest(dependency, failure->Request()))
                        return Context(request);
                }
                if (request.key_.canonicalIndex_ == historical[0].indexName_ && request.key_.fixingTime_ == historical[0].fixingTime_)
                    context = Context(request);
            }
            return context;
        }

        double Resolve(const ObservationRequest_& request, const Environment_* environment, const ScriptValuationSettings_& settings) {
            double value;
            try {
                if (auto* observer = Dal::Detail::FixingReadObserver())
                    observer->BeforeFixing(*request.index_, environment, request.key_.fixingTime_);
                value = request.index_->Fixing(environment, request.key_.fixingTime_);
            } catch (const std::exception& error) {
                THROW2("MissingFixing: " + String_(error.what()) + Context(request) + "; source=" + FixingSourceKind(settings) +
                           "; exact historical fixing required; no model fallback",
                       ScriptError_);
            }
            REQUIRE2(std::isfinite(value), "InvalidFixing: expected a finite fixing" + Context(request), ScriptError_);
            if (dynamic_cast<const Index::Fx_*>(request.index_.get())) {
                REQUIRE2(value > 0.0, "InvalidFixing: expected a positive FX fixing" + Context(request), ScriptError_);
            }
            return value;
        }

        Vector_<> ResolveHistory(Vector_<ObservationRequest_>* requests,
                                 const ScriptValuationSettings_& settings,
                                 const Handle_<MarketFixingSnapshot_>& explicitSnapshot) {
            const auto historical = HistoricalRequests(*requests);
            if (historical.empty())
                return {};
            Handle_<MarketFixingSnapshot_> snapshot = explicitSnapshot;
            if (!snapshot) {
                try {
                    snapshot = SnapshotGlobalFixings(historical);
                } catch (const std::exception& error) {
                    THROW2("InvalidFixingSnapshot: " + String_(error.what()) + SnapshotFailureContext(error, *requests, historical), ScriptError_);
                }
            }
            const auto environment = SnapshotFixingEnvironment(*snapshot, historical);
            Vector_<> values;
            for (auto& request : *requests) {
                if (!request.historical_)
                    continue;
                request.historyValueId_ = values.size();
                values.push_back(Resolve(request, environment.get(), settings));
            }
            return values;
        }

        //  First EXERCISE statement on events whose date satisfies `accept`, with the event date
        template <class F_>
        std::pair<const NodeExercise_*, Date_> FindExerciseIn(const Vector_<Event_>& events, const Vector_<Date_>& dates, const F_& accept) {
            for (size_t i = 0; i < events.size(); ++i) {
                if (!accept(dates[i]))
                    continue;
                for (const auto& statement : events[i])
                    if (const auto* exercise = dynamic_cast<const NodeExercise_*>(
                            FindNode(*statement, [](const Node_& visited) { return dynamic_cast<const NodeExercise_*>(&visited) != nullptr; })))
                        return {exercise, dates[i]};
            }
            return {nullptr, Date_()};
        }

        template <class F_> std::pair<const NodeExercise_*, Date_> FindExercise(const ScriptProduct_& product, const F_& accept) {
            if (!product.ContainsExercise())
                return {nullptr, Date_()};
            const auto past = FindExerciseIn(product.PastEvents(), product.PastEventDates(), accept);
            return past.first ? past : FindExerciseIn(product.Events(), product.EventDates(), accept);
        }
    } // namespace

    class PreparedScriptBuilder_ {
        static void CapturePayment(Statement_* statement, ScriptProduct_* product, Event_* payments) {
            auto* pays = dynamic_cast<NodePays_*>(statement->get());
            if (!pays) {
                for (auto& child : (*statement)->arguments_)
                    CapturePayment(&child, product, payments);
                return;
            }
            if (!pays->paymentDate_)
                return;

            // Append a private slot after payoff selection. An untaken branch leaves its slot at zero.
            const auto slot = static_cast<int>(product->variables_.size());
            const auto name = String_("$payment") + String_(std::to_string(slot));
            product->variables_.push_back(name);
            const auto variable = [&]() {
                auto node = std::make_unique<NodeVar_>(name);
                node->index_ = slot;
                return node;
            };
            auto capture = std::make_unique<NodeAssign_>();
            capture->source_ = pays->source_;
            capture->arguments_.push_back(variable());
            capture->arguments_.push_back(std::move(pays->arguments_[1]));
            pays->arguments_[1] = variable();
            if (pays->paymentDate_ == product->evaluationDate_)
                pays->paymentDate_.reset();
            payments->push_back(std::move(*statement));
            *statement = std::move(capture);
        }

        static void CarryOutstandingPayments(ScriptProduct_* product, ObservationPlan_* plan) {
            // Keep the source event ID for each settlement row. All rows share the time-zero sample.
            Vector_<Event_> rows;
            for (size_t i = 0; i < product->pastEvents_.size(); ++i) {
                Event_ payments;
                for (auto& statement : product->pastEvents_[i])
                    CapturePayment(&statement, product, &payments);
                if (!payments.empty()) {
                    plan->liveEventIds_.push_back(i);
                    rows.push_back(std::move(payments));
                }
            }
            Vector_<Date_> dates(rows.size(), *product->evaluationDate_);
            dates.Append(product->eventDates_);
            for (auto& event : product->events_)
                rows.push_back(std::move(event));
            product->eventDates_ = std::move(dates);
            product->events_ = std::move(rows);
        }

        static Vector_<String_> InferBindings(const Vector_<ObservationRequest_>& requests, const AAD::Model_<double>* model) {
            Vector_<String_> result;
            for (const auto& request : requests) {
                if (request.historical_)
                    continue;
                if (std::find(result.begin(), result.end(), request.key_.canonicalIndex_) != result.end())
                    continue;
                REQUIRE2(!model || result.size() < model->MaxObservedIndices(),
                         "MultipleModelIndices: expected no more model-observed indices than the model supports; first=" +
                             (result.empty() ? String_() : result.front()) + Context(request),
                         ScriptError_);
                result.push_back(request.key_.canonicalIndex_);
            }
            return result;
        }

        static void BindModelObservations(ObservationPlan_* plan, const ScriptProduct_& product, const Date_& evaluationDate) {
            const auto sampleId = [&](const Date_& date) {
                return static_cast<size_t>(std::lower_bound(plan->sampleDates_.begin(), plan->sampleDates_.end(), date) - plan->sampleDates_.begin());
            };
            for (const auto& date : product.EventDates()) {
                const auto id = sampleId(date);
                plan->eventToSample_.push_back(id);
                plan->defLine_[id].numeraire_ = true;
            }
            for (size_t event = 0; event < product.ParsedEventDates().size(); ++event)
                if (product.ParsedEventDates()[event] >= evaluationDate)
                    plan->liveEventIds_.push_back(event);
            for (auto& request : plan->requests_) {
                if (request.historical_)
                    continue;
                const auto id = sampleId(request.key_.fixingTime_.Date());
                auto& outputs = plan->defLine_[id].indexNames_;
                request.modelSlot_ = ModelObservation_{id, outputs.size()};
                outputs.push_back(request.key_.canonicalIndex_);
            }
        }

        static void AddRegressionOutputs(ObservationPlan_* plan, const ScriptProduct_& product) {
            if (plan->regressionIndexName_.empty() && plan->regressionFeatures_.empty())
                return;
            plan->regressionOutputBySample_.Resize(plan->defLine_.size());
            for (auto& feature : plan->regressionFeatures_)
                feature.outputBySample_.Resize(plan->defLine_.size());
            for (size_t event = 0; event < product.Events().size(); ++event) {
                bool exercise = false;
                for (const auto& statement : product.Events()[event])
                    exercise |= dynamic_cast<const NodeExercise_*>(statement.get()) != nullptr;
                if (!exercise)
                    continue;
                const size_t sample = plan->eventToSample_[event];
                if (!plan->regressionFeatures_.empty()) {
                    for (auto& feature : plan->regressionFeatures_) {
                        if (feature.variableIndex_ || feature.outputBySample_[sample])
                            continue;
                        auto& outputs = plan->defLine_[sample].indexNames_;
                        const auto found = std::find(outputs.begin(), outputs.end(), feature.name_);
                        feature.outputBySample_[sample] = static_cast<size_t>(found - outputs.begin());
                        if (found == outputs.end())
                            outputs.push_back(feature.name_);
                    }
                    continue;
                }
                if (plan->regressionOutputBySample_[sample])
                    continue;
                auto& outputs = plan->defLine_[sample].indexNames_;
                const auto found = std::find(outputs.begin(), outputs.end(), plan->regressionIndexName_);
                plan->regressionOutputBySample_[sample] = static_cast<size_t>(found - outputs.begin());
                if (found == outputs.end())
                    outputs.push_back(plan->regressionIndexName_);
            }
        }

        static RegressionFeature_
        ResolveRegressionFeature(ObservationPlan_* plan, const ScriptProduct_& product, const AAD::Model_<double>& model, const String_& input) {
            RegressionFeature_ feature;
            if (input.size() > 5 && input.substr(0, 4) == "VAR[" && input.back() == ']') {
                const String_ variable = input.substr(4, input.size() - 5);
                const auto found = std::find(product.VarNames().begin(), product.VarNames().end(), variable);
                REQUIRE2(found != product.VarNames().end(),
                         "UnknownLsmcRegressionVariable: product.regressionFeatures_=" + input + "; expected a scalar script variable", ScriptError_);
                feature.variableIndex_ = static_cast<size_t>(found - product.VarNames().begin());
                feature.name_ = "VAR[" + *found + "]";
            } else {
                const auto index = ParseSettingIndex(input, "product.regressionFeatures_");
                const auto& type = typeid(*index);
                const bool supportedType = type == typeid(Index::Equity_) || type == typeid(Index::Fx_) || type == typeid(Index::DF_) ||
                                           type == typeid(Index::Libor_) || type == typeid(Index::Swap_);
                REQUIRE2(supportedType && model.SupportsIndex(*index),
                         "UnsupportedLsmcRegressionFeature: product.regressionFeatures_=" + input + "; expected a model-supported EQ, FX or IR index",
                         ScriptError_);
                feature.name_ = index->Name();
                if (std::find(plan->modelBindingNames_.begin(), plan->modelBindingNames_.end(), feature.name_) == plan->modelBindingNames_.end())
                    plan->modelBindingNames_.push_back(feature.name_);
            }
            return feature;
        }

        static void ConfigureRegressionFeatures(ObservationPlan_* plan,
                                                const ScriptProduct_& product,
                                                const AAD::Model_<double>& model,
                                                const ScriptProductSettings_& contract) {
            if (!product.ContainsExercise() || contract.regressionFeatures_.empty())
                return;
            REQUIRE2(contract.regressionFeatures_.size() <= 3,
                     "InvalidLsmcFeatureBudget: product.regressionFeatures_ supports at most three features", ScriptError_);
            for (const auto& input : contract.regressionFeatures_) {
                REQUIRE2(!input.empty(), "InvalidLsmcRegressionFeature: product.regressionFeatures_ contains an empty name", ScriptError_);
                auto feature = ResolveRegressionFeature(plan, product, model, input);
                REQUIRE2(std::none_of(plan->regressionFeatures_.begin(), plan->regressionFeatures_.end(),
                                      [&](const RegressionFeature_& existing) { return existing.name_ == feature.name_; }),
                         "DuplicateLsmcRegressionFeature: product.regressionFeatures_=" + input, ScriptError_);
                plan->regressionFeatures_.push_back(std::move(feature));
            }
        }

        static void ModelPlan(ObservationPlan_* plan,
                              const ScriptProduct_& product,
                              const Date_& evaluationDate,
                              const AAD::Model_<double>& model,
                              const ScriptProductSettings_& contract) {
            std::set<Date_> dates(product.EventDates().begin(), product.EventDates().end());
            for (const auto& request : plan->requests_) {
                if (request.historical_)
                    continue;
                REQUIRE2(model.SupportsIndex(*request.index_),
                         "UnsupportedModelObservation: expected a plain EQ supported by the model" + Context(request), ScriptError_);
                dates.insert(request.key_.fixingTime_.Date());
            }
            for (const auto& date : dates) {
                plan->sampleDates_.push_back(date);
                plan->timeLine_.push_back((date - evaluationDate) / DAYS_PER_YEAR);
                AAD::SampleDef_ def;
                def.numeraire_ = false;
                plan->defLine_.push_back(def);
            }
            BindModelObservations(plan, product, evaluationDate);
            ConfigureRegressionFeatures(plan, product, model, contract);
            REQUIRE2(model.NumAssets() != 0 || !product.ContainsExercise() || !plan->regressionFeatures_.empty(),
                     "MissingLsmcRegressionFeature: rate-model exercise requires product.regressionFeatures_", ScriptError_);
            if (model.NumAssets() > 1 && product.ContainsExercise() && plan->regressionFeatures_.empty()) {
                REQUIRE2(!contract.defaultIndex_.empty(), "AmbiguousLsmcRegressor: multi-asset exercise requires product.defaultIndex_",
                         ScriptError_);
                const auto index = ParseSettingIndex(contract.defaultIndex_, "product.defaultIndex_");
                REQUIRE2(model.SupportsIndex(*index),
                         "UnsupportedLsmcRegressor: product.defaultIndex_=" + contract.defaultIndex_ + "; expected a model-supported index",
                         ScriptError_);
                plan->regressionIndexName_ = index->Name();
            }
            AddRegressionOutputs(plan, product);
        }

        static void MarkLiveObservations(const Node_& node, Vector_<char>* live) {
            const std::optional<size_t>* id = nullptr;
            if (const auto* spot = dynamic_cast<const NodeSpot_*>(&node))
                id = &spot->observationId_;
            else if (const auto* fix = dynamic_cast<const NodeFix_*>(&node))
                id = &fix->observationId_;
            if (id && *id) {
                REQUIRE2(**id < live->size(), "ObservationIdOutOfRange", ScriptError_);
                (*live)[**id] = 1;
            }
            for (const auto& child : node.arguments_)
                MarkLiveObservations(*child, live);
        }

        static Vector_<char> LiveModelObservations(const ObservationPlan_& plan, const ScriptProduct_& product) {
            Vector_<char> live(plan.requests_.size(), 0);
            for (const auto& event : product.Events())
                for (const auto& statement : event)
                    MarkLiveObservations(*statement, &live);
            return live;
        }

        static bool HasDeadModelObservations(const ObservationPlan_& plan, const Vector_<char>& live) {
            for (size_t id = 0; id < live.size(); ++id)
                if (plan.requests_[id].modelSlot_ && !live[id])
                    return true;
            return false;
        }

        static void CompactModelOutputs(ObservationPlan_* plan, const Vector_<char>& live) {
            for (auto& def : plan->defLine_)
                def.indexNames_.clear();
            plan->regressionOutputBySample_.clear();
            for (auto& feature : plan->regressionFeatures_)
                feature.outputBySample_.clear();
            for (size_t id = 0; id < live.size(); ++id) {
                auto& request = plan->requests_[id];
                if (!request.modelSlot_)
                    continue;
                if (!live[id]) {
                    request.modelSlot_.reset();
                    continue;
                }
                auto& outputs = plan->defLine_[request.modelSlot_->sampleId_].indexNames_;
                request.modelSlot_->outputId_ = outputs.size();
                outputs.push_back(request.key_.canonicalIndex_);
            }
        }

        //  Keep the timeline and all event/sample IDs intact: removing dates
        //  would change Sobol dimensions and path-dependent model evolution.
        //  Historical requests were resolved before this pass.
        static bool PruneDeadModelObservations(ObservationPlan_* plan, const ScriptProduct_& product) {
            const auto live = LiveModelObservations(*plan, product);
            if (!HasDeadModelObservations(*plan, live))
                return false;
            CompactModelOutputs(plan, live);
            AddRegressionOutputs(plan, product);
            return true;
        }

        //  Bind every live delayed payment to its event sample's discount-factor slot: the
        //  payment date itself adds no sample (the DF is observed on the paying event), and
        //  maturity requests are deduplicated per sample in first-use order.
        static void BindDelayedPayments(ObservationPlan_* plan,
                                        const Vector_<DelayedPaymentUse_>& uses,
                                        const Date_& evaluationDate,
                                        const AAD::Model_<double>& model) {
            if (uses.empty())
                return;
            REQUIRE2(model.SupportsDiscountFactors(), "UnsupportedDelayedPayment: the model does not provide discount factors for PAYS ... ON",
                     ScriptError_);
            const auto sampleId = [&](const Date_& date) {
                return static_cast<size_t>(std::lower_bound(plan->sampleDates_.begin(), plan->sampleDates_.end(), date) - plan->sampleDates_.begin());
            };
            for (const auto& use : uses) {
                const size_t sample = sampleId(use.eventDate_);
                REQUIRE2(sample < plan->sampleDates_.size() && plan->sampleDates_[sample] == use.eventDate_,
                         "InvalidPaymentDate: delayed payment event is missing from the timeline", ScriptError_);
                auto& maturities = plan->defLine_[sample].discountMats_;
                const double maturity = (use.paymentDate_ - evaluationDate) / DAYS_PER_YEAR;
                const size_t slot = static_cast<size_t>(std::find(maturities.begin(), maturities.end(), maturity) - maturities.begin());
                if (slot == maturities.size())
                    maturities.push_back(maturity);
                use.node_->discountId_ = slot;
            }
        }

        static FORCE_INLINE void Complete(PreparedScript_* result,
                                          ScriptProduct_* writable,
                                          AAD::Model_<double>* model,
                                          const Handle_<MarketFixingSnapshot_>& snapshot,
                                          bool compileExpiredHistory = false) {
            if (result->AllExpired() && !compileExpiredHistory)
                return;
            result->plan_->knownValues_ = ResolveHistory(&result->plan_->requests_, result->Settings(), snapshot);
            if (!model)
                return;
            writable->InitializePastObservations(result->Plan());
            ConstProcessor_ constants(writable->VarNames().size(), result->plan_.get(), true);
            writable->Visit(constants, true, false);
            if (result->Simulation().enableAad_ && result->Simulation().autoSmoothing_)
                Detail::PrepareAutoSmoothing(&writable->pastEvents_, &writable->events_, writable->VarNames().size(), result->Simulation().smooth_);
            result->maxNestedIfs_ = writable->IFProcess();
            constants.StartFuture();
            writable->Visit(constants, false, true);
            if (writable->ContainsExercise()) {
                writable->OptimizeLsmc(result->plan_->RegressionVariableIndices());
                result->maxNestedIfs_ = writable->IFProcess();
                if (PruneDeadModelObservations(result->plan_.get(), *writable)) {
                    model->Allocate(result->TimeLine(), result->DefLine());
                    model->Init(result->TimeLine(), result->DefLine());
                }
            }
            if (result->Simulation().compiled_.value_or(DEFAULT_COMPILED)) {
                if (auto* observer = Detail::SimulationObserver())
                    observer->BeforeCompilation();
                result->pastCompiled_ = ScriptCompiled_::Build(writable->PastEvents(), false, result->plan_, true);
                result->compiled_ =
                    ScriptCompiled_::Build(writable->Events(), result->Simulation().enableAad_, result->plan_, false, writable->ContainsExercise());
            }
            result->modelType_ = typeid(*model);
            result->executable_ = true;
        }

    public:
        struct NoAdmission_ {};
        struct FrozenFixings_ {};
        struct CompiledHistory_ {
            void operator()(const PreparedScript_&) const {}
        };
        struct DeferredHistory_ {
            std::unique_ptr<AAD::Model_<double>>* model_;
            bool sharedPath_ = false;
        };

        template <class F_> static void ValidatePlanningCapability(const ScriptProduct_&, const F_&) {}

        static void ValidatePlanningCapability(const ScriptProduct_& product, const DeferredHistory_& admission) {
            REQUIRE2((admission.sharedPath_ || !product.EventDates().empty()) && !product.ContainsExercise(),
                     "UnsupportedPortfolioRisk: exercise and fully expired trades are unsupported", ScriptError_);
        }

        static Detail::PlannedScript_ ExportPlan(PreparedScript_&& result, ScriptProduct_* product, const DeferredHistory_& admission) {
            return Detail::PlannedScript_(std::move(result), product, std::move(*admission.model_));
        }

        static void AdmitBeforeHistory(PreparedScript_*, ScriptProduct_*, const NoAdmission_&) {}
        static void AdmitBeforeHistory(PreparedScript_*, ScriptProduct_*, const FrozenFixings_&) {}

        static void AdmitBeforeHistory(PreparedScript_* result, ScriptProduct_* product, const DeferredHistory_&) {
            result->maxNestedIfs_ = product->IFProcess();
        }

        template <class F_> static void AdmitBeforeHistory(PreparedScript_* result, ScriptProduct_* product, const F_& beforeHistory) {
            result->maxNestedIfs_ = product->IFProcess();
            beforeHistory(*result);
        }

        template <class F_>
        static FORCE_INLINE void PlanBeforeHistory(PreparedScript_* result,
                                                   ScriptProduct_* product,
                                                   AAD::Model_<double>* model,
                                                   const Vector_<DelayedPaymentUse_>& delayed,
                                                   const ScriptProductSettings_& contract,
                                                   const F_& beforeHistory) {
            if (result->AllExpired())
                return;
            REQUIRE2(model || delayed.empty(), "UnsupportedDelayedPayment: PAYS ... ON requires model-aware preparation", ScriptError_);
            if (model) {
                ModelPlan(result->plan_.get(), result->Product(), result->EvaluationDate(), *model, contract);
                BindDelayedPayments(result->plan_.get(), delayed, result->EvaluationDate(), *model);
                REQUIRE2(result->plan_->RegressionFeatureCount() == 1 || result->Simulation().lsmcBasisDegree_ <= 3,
                         "InvalidLsmcFeatureBudget: multivariate LSMC basis degree must be in 1..3", ScriptError_);
                bool prepareModel = true;
                if constexpr (std::is_same_v<F_, DeferredHistory_>)
                    prepareModel = !beforeHistory.sharedPath_;
                if (prepareModel) {
                    model->Allocate(result->TimeLine(), result->DefLine());
                    model->Init(result->TimeLine(), result->DefLine());
                }
            }
            AdmitBeforeHistory(result, product, beforeHistory);
        }

        static void ValidateExerciseSecondOrderSettings(const ScriptProduct_& product, const MonteCarloSettings_& simulation) {
            if (simulation.secondOrderInputs_.empty() || !product.ContainsExercise())
                return;
            REQUIRE2(simulation.lsmcPolicyRiskMode_ == "Frozen", "UnsupportedSecondOrder: live EXERCISE requires lsmcPolicyRiskMode=Frozen",
                     ScriptError_);
            REQUIRE2(Detail::ValidExerciseWidth(simulation.smooth_), "UnsupportedSecondOrder: live EXERCISE requires a finite positive smooth width",
                     ScriptError_);
        }

        template <class P_, class F_>
        static auto Prepare(P_&& data,
                            const ScriptValuationSettings_& valuation,
                            const Handle_<MarketFixingSnapshot_>& snapshot,
                            AAD::Model_<double>* model,
                            const MonteCarloSettings_& requestedSimulation,
                            const ScriptProductSettings_& legacyContract,
                            const F_& beforeHistory) {
            //  Snapshot: observer callbacks during history resolution can mutate the caller's settings object
            const auto simulation = requestedSimulation;
            const auto settings = ResolveValuationSettings(valuation, snapshot);
            const Date_ evaluationDate = *settings.evaluationDate_;
            auto* market = dynamic_cast<AAD::MarketIvLocalVolModel_*>(model);
            if (market)
                market->ValidateRequest(simulation.enableAad_, false, settings.evaluationDate_, simulation.rsg_,
                                        ThreadPool_::GetInstance()->NumThreads());
            if (model && model->EvaluationDate()) {
                REQUIRE2(*model->EvaluationDate() == evaluationDate, "InvalidModelEvaluationDate: model curve date must match script valuation date",
                         ScriptError_);
            }
            const auto contract = ResolveContract(data.Settings(), legacyContract);
            auto product = std::make_unique<ScriptProduct_>(data.Product());
            if (market && product->ContainsExercise())
                market->ValidateRequest(false, true, settings.evaluationDate_, simulation.rsg_);
            REQUIRE2(!CompoundedOisInternal::ContainsOvernight(*product),
                     "UnsupportedCompoundedOisExecution: ON requires controlled deterministic table preparation", ScriptError_);
            REQUIRE2(!product->Events().empty(), "InvalidScriptStructure: script has no dated events", ScriptError_);
            Collector_ collector(evaluationDate, settings, contract, model);
            collector.Collect(*product);
            REQUIRE2(product->HasPayoff(), "InvalidScriptStructure: dates/events has no PAYS payoff", ScriptError_);
            product->PartitionEvents(evaluationDate);
            ValidateExerciseSecondOrderSettings(*product, simulation);
            ValidateSimulationSettings(simulation);
            if (simulation.usePassiveConstants_) {
                Detail::ValidatePassiveConstantModel(model, product->ContainsExercise());
            }
            // Sobol's exact seek keeps training and pricing batches disjoint.
            const auto expired = FindExercise(*product, [&](const Date_& date) { return date <= evaluationDate; });
            REQUIRE2(!expired.first,
                     "UnsupportedExerciseDate: event=" + Date::ToString(expired.second) +
                         "; expected an exercise date strictly after the evaluation date " + Date::ToString(evaluationDate) + "; " +
                         expired.first->source_.Describe(),
                     ScriptError_);
            const auto exercise = FindExercise(*product, [](const Date_&) { return true; });
            if (exercise.first) {
                REQUIRE2(simulation.rsg_ == "sobol",
                         "UnsupportedRsgForExercise: rsg=" + simulation.rsg_ + "; use method='sobol'; " + exercise.first->source_.Describe(),
                         ScriptError_);
                REQUIRE2(model, "UnsupportedExecutionMode: history-only preparation cannot value EXERCISE; " + exercise.first->source_.Describe(),
                         ScriptError_);
            }
            product->IndexVariables();
            const auto boundIndices = InferBindings(collector.requests_, model);
            ObservationPlan_ plan(std::move(collector.requests_), {});
            if (collector.outstanding_)
                CarryOutstandingPayments(product.get(), &plan);
            plan.modelBindingNames_ = boundIndices;
            auto* writable = product.get();
            PreparedScript_ result(std::move(product), evaluationDate, settings, std::move(plan));
            result.simulation_ = simulation;
            ValidatePlanningCapability(*writable, beforeHistory);
            PlanBeforeHistory(&result, writable, model, collector.delayed_, contract, beforeHistory);
            if constexpr (std::is_same_v<F_, DeferredHistory_>)
                return ExportPlan(std::move(result), writable, beforeHistory);
            else {
                if constexpr (std::is_same_v<F_, FrozenFixings_>) {
                    if (!result.settings_.fixings_)
                        result.settings_.fixings_ =
                            SnapshotGlobalFixings(result.AllExpired() ? Vector_<FixingRequest_>{} : HistoricalRequests(result.Plan().Requests()));
                }
                Complete(&result, writable, model, result.Settings().fixings_, std::is_same_v<F_, CompiledHistory_>);
                return result;
            }
        }

        static Detail::PlannedScript_ Plan(const ScriptProductData_& product,
                                           std::unique_ptr<AAD::Model_<double>> model,
                                           const ScriptValuationSettings_& valuation,
                                           const MonteCarloSettings_& simulation,
                                           bool sharedPath = false) {
            REQUIRE2(model, "InvalidPreparationPlan: planning model must not be null", ScriptError_);
            return Prepare(product, valuation, {}, model.get(), simulation, {}, DeferredHistory_{&model, sharedPath});
        }

        static PreparedScript_ Complete(Detail::PlannedScript_ planned, const Handle_<MarketFixingSnapshot_>& snapshot) {
            REQUIRE2(planned.model_, "InvalidPreparationPlan: planning model has been consumed", ScriptError_);
            REQUIRE2(snapshot, "InvalidPreparationSnapshot: completion requires a frozen fixing snapshot", ScriptError_);
            const auto& settings = planned.prepared_.Settings();
            REQUIRE2(!settings.fixings_ || settings.fixings_ == snapshot, "InvalidPreparationSnapshot: explicit valuation snapshot must be preserved",
                     ScriptError_);
            Complete(&planned.prepared_, planned.product_, planned.model_.get(), snapshot);
            return std::move(planned.prepared_);
        }
    };

    PreparedScript_
    PrepareScript(const ScriptProductData_& data, const ScriptValuationSettings_& settings, const Handle_<MarketFixingSnapshot_>& snapshot) {
        return PreparedScriptBuilder_::Prepare(data, settings, snapshot, nullptr, {}, {}, PreparedScriptBuilder_::NoAdmission_{});
    }

    PreparedScript_ PrepareScript(const ScriptProductData_& data,
                                  AAD::Model_<double>* model,
                                  const ScriptValuationSettings_& settings,
                                  const MonteCarloSettings_& simulation,
                                  const Handle_<MarketFixingSnapshot_>& snapshot,
                                  const ScriptProductSettings_& contract) {
        REQUIRE2(model, "InvalidModel: preparation requires a model", ScriptError_);
        return PreparedScriptBuilder_::Prepare(data, settings, snapshot, model, simulation, contract, PreparedScriptBuilder_::NoAdmission_{});
    }

    namespace Detail {
        PreparedScript_ PrepareBoundScript(std::unique_ptr<ScriptProduct_> product,
                                           AAD::Model_<double>* model,
                                           const ScriptValuationSettings_& settings,
                                           const MonteCarloSettings_& simulation,
                                           const ScriptProductSettings_& contract) {
            REQUIRE2(product && model, "InvalidPreparationPlan: bound product and model are required", ScriptError_);
            struct BoundInput_ {
                std::unique_ptr<ScriptProduct_> product_;
                ScriptProductSettings_ settings_;
                const ScriptProductSettings_& Settings() const { return settings_; }
                ScriptProduct_ Product() { return std::move(*product_); }
            };
            return PreparedScriptBuilder_::Prepare(BoundInput_{std::move(product), contract}, settings, {}, model, simulation, {},
                                                   PreparedScriptBuilder_::NoAdmission_{});
        }

        PreparedScript_ PrepareScriptForSegmentation(const ScriptProductData_& data,
                                                     AAD::Model_<double>* model,
                                                     const ScriptValuationSettings_& settings,
                                                     const MonteCarloSettings_& simulation,
                                                     const Handle_<MarketFixingSnapshot_>& snapshot,
                                                     const ScriptProductSettings_& contract) {
            REQUIRE2(model, "InvalidModel: segmentation preparation requires a model", ScriptError_);
            REQUIRE2(simulation.enableAad_ && simulation.compiled_.value_or(DEFAULT_COMPILED),
                     "UnsupportedExecutionMode: segmentation preparation requires native compiled AAD", ScriptError_);
            return PreparedScriptBuilder_::Prepare(data, settings, snapshot, model, simulation, contract, PreparedScriptBuilder_::CompiledHistory_{});
        }

        PlannedScript_ PlanScript(const ScriptProductData_& product,
                                  std::unique_ptr<AAD::Model_<double>> model,
                                  const ScriptValuationSettings_& valuation,
                                  const MonteCarloSettings_& simulation) {
            return PreparedScriptBuilder_::Plan(product, std::move(model), valuation, simulation);
        }

        PlannedScript_ PlanPassiveScriptForSharedPath(const ScriptProductData_& product,
                                                     std::unique_ptr<AAD::Model_<double>> model,
                                                     const ScriptValuationSettings_& valuation,
                                                     const MonteCarloSettings_& simulation) {
            REQUIRE2(!simulation.enableAad_ && simulation.secondOrderInputs_.empty(),
                     "UnsupportedExecutionMode: shared-path preparation requires passive pricing", ScriptError_);
            return PreparedScriptBuilder_::Plan(product, std::move(model), valuation, simulation, true);
        }

        PreparedScript_ CompleteScriptPreparation(PlannedScript_&& planned, const Handle_<MarketFixingSnapshot_>& snapshot) {
            return PreparedScriptBuilder_::Complete(std::move(planned), snapshot);
        }

        PreparedScript_ PrepareWithFrozenFixings(const ScriptProductData_& product,
                                                 AAD::Model_<double>* model,
                                                 const ScriptValuationSettings_& valuation,
                                                 const MonteCarloSettings_& simulation) {
            REQUIRE2(model, "InvalidModel: preparation requires a model", ScriptError_);
            return PreparedScriptBuilder_::Prepare(product, valuation, {}, model, simulation, {}, PreparedScriptBuilder_::FrozenFixings_{});
        }

        PreparedScript_ PrepareScriptWithAdmission(const ScriptProductData_& data,
                                                   AAD::Model_<double>* model,
                                                   const ScriptValuationSettings_& settings,
                                                   const MonteCarloSettings_& simulation,
                                                   const std::function<void(const PreparedScript_&)>& beforeHistory) {
            REQUIRE2(model && beforeHistory, "InvalidPreparationAdmission: model and admission callback are required", ScriptError_);
            return PreparedScriptBuilder_::Prepare(data, settings, {}, model, simulation, {}, beforeHistory);
        }
    } // namespace Detail
} // namespace Dal::Script
