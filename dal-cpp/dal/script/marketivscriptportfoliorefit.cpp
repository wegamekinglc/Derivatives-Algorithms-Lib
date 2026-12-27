#include <algorithm>
#include <cmath>
#include <set>

#include <dal/model/marketivlocalvolinternal.hpp>
#include <dal/model/marketivlocalvolmodel.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/batchstatistics_internal.hpp>
#include <dal/script/marketivscriptrefitinternal.hpp>
#include <dal/script/plannedpreparation.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::Script {
    namespace {
        using namespace MarketIvScriptRefitInternal;

        constexpr MarketIvLocalVolDetail::BudgetField_ WORKSPACE{"Preflight", "/budget/workspace_bytes"};
        constexpr MarketIvLocalVolDetail::BudgetField_ PRODUCT_EVALUATIONS{"Preflight", "/budget/max_product_evaluations"};

        void ValidatePortfolioRequest(const MarketIvScriptPortfolioRefitRequest_& request) {
            REQUIRE2(!request.trades_.empty(), "InvalidMarketIvPortfolioRefit: /trades requires at least one trade", ScriptError_);
            MarketIvLocalVolDetail::CheckLimit(request.trades_.size(), request.budget_.maxTrades_, "/budget/max_trades", "Preflight");
            REQUIRE2(!request.simulation_.enableAad_ && request.simulation_.secondOrderInputs_.empty(),
                     "InvalidMarketIvPortfolioRefit: /simulation requires passive pricing without second_order_inputs", ScriptError_);
            REQUIRE2(request.simulation_.rsg_ == "mrg32" && request.simulation_.normalPrecision_ == "Precise",
                     "InvalidMarketIvPortfolioRefit: /simulation requires MRG32 Precise", ScriptError_);
            std::set<String_> ids;
            for (const auto& trade : request.trades_) {
                REQUIRE2(!trade.id_.empty() && trade.id_.find('\0') == String_::npos && ids.insert(trade.id_).second,
                         "InvalidMarketIvPortfolioRefit: /trades requires nonempty unique trade IDs; trade=" + trade.id_, ScriptError_);
                REQUIRE2(trade.product_ && std::isfinite(trade.weight_),
                         "InvalidMarketIvPortfolioRefit: /trades requires a product and a finite weight; trade=" + trade.id_, ScriptError_);
            }
        }

        MarketIvScriptRefitRequest_ RefitInputs(const MarketIvScriptPortfolioRefitRequest_& request) {
            return {request.snapshot_,
                    request.grid_,
                    request.model_,
                    {},
                    ResolveValuationSettings(request.valuation_),
                    request.simulation_,
                    request.blocks_,
                    request.pathsPerBlock_,
                    request.quoteIds_,
                    request.steps_,
                    request.budget_};
        }

        template <class F_> auto WithTradeContext(const String_& id, const F_& operation) {
            try {
                return operation();
            } catch (const Exception_& error) {
                THROW2("InvalidMarketIvPortfolioRefit: preparation failed; trade=" + id + "; cause=" + String_(error.what()), ScriptError_);
            }
        }

        struct SampleProjection_ {
            Vector_<size_t> indices_, discounts_;
        };

        struct PreparedTrade_ {
            size_t position_;
            PreparedScript_ script_;
            Vector_<SampleProjection_> projection_;
        };

        struct SharedPath_ {
            Vector_<> times_;
            Vector_<AAD::SampleDef_> definitions_;
            Vector_<PreparedTrade_> trades_;
        };

        void CheckSampleDates(const Vector_<Date_>& expected, const Vector_<Date_>& actual, const String_& id) {
            const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin(), actual.end());
            if (mismatch.first == expected.end() && mismatch.second == actual.end())
                return;
            const auto date = [](auto current, auto end) -> String_ { return current == end ? "<end>" : Date::ToString(*current); };
            const auto position = static_cast<size_t>(mismatch.first - expected.begin());
            THROW2("MarketIvPortfolioCoordinateMismatch: trade=" + id + "; /simulation/sample_dates/" + String_(std::to_string(position)) +
                       "; expected=" + date(mismatch.first, expected.end()) + "; actual=" + date(mismatch.second, actual.end()),
                   ScriptError_);
        }

        template <class T_> void IncludeSlots(const Vector_<T_>& inputs, Vector_<T_>* common) {
            for (const auto& value : inputs)
                if (std::find(common->begin(), common->end(), value) == common->end())
                    common->push_back(value);
        }

        template <class T_> Vector_<size_t> MapSlots(const Vector_<T_>& inputs, const Vector_<T_>& common) {
            Vector_<size_t> indices;
            indices.reserve(inputs.size());
            for (const auto& value : inputs)
                indices.push_back(static_cast<size_t>(std::find(common.begin(), common.end(), value) - common.begin()));
            return indices;
        }

        void AddTradeLayout(const PreparedScript_& script, Vector_<AAD::SampleDef_>* definitions, const String_& id) {
            for (size_t i = 0; i < definitions->size(); ++i) {
                const auto& trade = script.DefLine()[i];
                REQUIRE2(trade.liborDefs_.empty() && trade.forwardMats_.empty(),
                         "InvalidMarketIvPortfolioRefit: expected EQ and domestic DF observations; trade=" + id, ScriptError_);
                auto& common = (*definitions)[i];
                common.numeraire_ = common.numeraire_ || trade.numeraire_;
                IncludeSlots(trade.indexNames_, &common.indexNames_);
                IncludeSlots(trade.discountMats_, &common.discountMats_);
            }
        }

        Vector_<SampleProjection_> TradeProjection(const Vector_<AAD::SampleDef_>& definitions, const PreparedScript_& script) {
            const auto sameSlots = [](const auto& common, const auto& trade) {
                return common.indexNames_ == trade.indexNames_ && common.discountMats_ == trade.discountMats_;
            };
            if (std::equal(definitions.begin(), definitions.end(), script.DefLine().begin(), sameSlots))
                return {};
            Vector_<SampleProjection_> projection;
            projection.reserve(definitions.size());
            for (size_t i = 0; i < definitions.size(); ++i) {
                const auto& common = definitions[i];
                const auto& trade = script.DefLine()[i];
                projection.push_back({MapSlots(trade.indexNames_, common.indexNames_), MapSlots(trade.discountMats_, common.discountMats_)});
            }
            return projection;
        }

        using TradePlans_ = Vector_<std::pair<size_t, Detail::PlannedScript_>>;

        TradePlans_ PlanActiveTrades(const MarketIvScriptPortfolioRefitRequest_& request,
                                     const MarketIvScriptRefitRequest_& refit,
                                     const MarketIvLocalVolModelData_& base) {
            TradePlans_ plans;
            plans.reserve(request.trades_.size());
            for (size_t position = 0; position < request.trades_.size(); ++position) {
                const auto& trade = request.trades_[position];
                if (trade.weight_ == 0.)
                    continue;
                auto plan = WithTradeContext(trade.id_, [&] {
                    return Detail::PlanPassiveScriptForSharedPath(*trade.product_, std::make_unique<AAD::MarketIvLocalVolModel_>(base),
                                                                  refit.valuation_, refit.simulation_);
                });
                if (!plan.View().AllExpired())
                    plans.emplace_back(position, std::move(plan));
            }
            return plans;
        }

        SharedPath_ BuildSharedPath(const TradePlans_& plans, const Vector_<MarketIvScriptPortfolioRefitTrade_>& trades) {
            if (plans.empty())
                return {};
            const auto& first = plans.front().second.View();
            SharedPath_ shared{first.TimeLine(), first.DefLine(), {}};
            for (const auto& [position, plan] : plans) {
                const auto& script = plan.View();
                CheckSampleDates(first.Plan().SampleDates(), script.Plan().SampleDates(), trades[position].id_);
                AddTradeLayout(script, &shared.definitions_, trades[position].id_);
            }
            return shared;
        }

        Handle_<MarketFixingSnapshot_> CapturePortfolioFixings(const TradePlans_& plans, const ScriptValuationSettings_& valuation) {
            if (valuation.fixings_)
                return valuation.fixings_;
            Vector_<FixingRequest_> history;
            for (const auto& trade : plans)
                for (const auto& observation : trade.second.View().Plan().Requests())
                    if (observation.historical_)
                        history.push_back({observation.key_.canonicalIndex_, observation.key_.fixingTime_});
            return SnapshotGlobalFixings(history);
        }

        SharedPath_ PrepareSharedPath(const MarketIvScriptPortfolioRefitRequest_& request,
                                      const MarketIvScriptRefitRequest_& refit,
                                      const MarketIvLocalVolModelData_& base) {
            auto plans = PlanActiveTrades(request, refit, base);
            auto shared = BuildSharedPath(plans, request.trades_);
            const auto snapshot = CapturePortfolioFixings(plans, refit.valuation_);
            shared.trades_.reserve(plans.size());
            for (auto& [position, plan] : plans) {
                auto script =
                    WithTradeContext(request.trades_[position].id_, [&] { return Detail::CompleteScriptPreparation(std::move(plan), snapshot); });
                auto projection = TradeProjection(shared.definitions_, script);
                shared.trades_.push_back({position, std::move(script), std::move(projection)});
            }
            return shared;
        }

        void CopySlots(const Vector_<>& common, const Vector_<size_t>& slots, Vector_<>* projected) {
            for (size_t i = 0; i < slots.size(); ++i)
                (*projected)[i] = common[slots[i]];
        }

        const AAD::Scenario_<>& ProjectPath(const AAD::Scenario_<>& path, const Vector_<SampleProjection_>& projection, AAD::Scenario_<>* projected) {
            if (projection.empty())
                return path;
            for (size_t i = 0; i < path.size(); ++i) {
                const auto& common = path[i];
                auto& output = (*projected)[i];
                output.spot_ = common.spot_;
                output.numeraire_ = common.numeraire_;
                CopySlots(common.observations_, projection[i].indices_, &output.observations_);
                CopySlots(common.discounts_, projection[i].discounts_, &output.discounts_);
            }
            return *projected;
        }

        template <class E_> struct TradeState_ {
            E_ evaluator_;
            AAD::Scenario_<> projected_;

            TradeState_(E_ evaluator, const PreparedTrade_& trade) : evaluator_(std::move(evaluator)) {
                if (!trade.projection_.empty())
                    AAD::AllocatePath(trade.script_.DefLine(), projected_);
            }
        };

        template <class F_, class G_>
        MarketIvScriptBlockPvs_ SampleBlocks(const MarketIvScriptPortfolioRefitRequest_& request,
                                             const SharedPath_& shared,
                                             const AAD::MarketIvLocalVolModel_& model,
                                             MarketIvScriptPortfolioRefitExecution_* execution,
                                             String_* failedTradeId,
                                             const F_& build,
                                             const G_& evaluate) {
            using E_ = decltype(build(shared.trades_.front().script_));
            Vector_<TradeState_<E_>> states;
            states.reserve(shared.trades_.size());
            for (const auto& trade : shared.trades_)
                states.emplace_back(build(trade.script_), trade);
            auto random = CreateRNG(request.simulation_.rsg_, model, request.simulation_.useBb_, std::nullopt, request.simulation_.normalPrecision_);
            Vector_<> normals(model.SimDim());
            AAD::Scenario_<> path;
            AAD::AllocatePath(shared.definitions_, path);
            AAD::InitializePath(path);

            const auto payoff = [&](size_t index) {
                const auto& trade = shared.trades_[index];
                const auto& input = request.trades_[trade.position_];
                auto& state = states[index];
                ++execution->productEvaluations_;
                try {
                    const auto& tradePath = ProjectPath(path, trade.projection_, &state.projected_);
                    evaluate(trade.script_, tradePath, &state.evaluator_);
                    const double value = input.weight_ * state.evaluator_.VarVals()[trade.script_.PayOffIdx()];
                    REQUIRE2(std::isfinite(value), "InvalidPayoff: non-finite weighted path value", ScriptError_);
                    return value;
                } catch (const Exception_&) {
                    *failedTradeId = input.id_;
                    throw;
                }
            };

            MarketIvScriptBlockPvs_ prices{Vector_<>(request.blocks_)};
            PayoffMean_ overall;
            for (size_t b = 0; b < request.blocks_; ++b) {
                if (random)
                    random->SkipNormalTo(b * request.pathsPerBlock_);
                PayoffMean_ block;
                for (size_t p = 0; p < request.pathsPerBlock_; ++p) {
                    if (random)
                        random->FillNormal(&normals);
                    model.GeneratePath(normals, &path);
                    ++execution->totalPaths_;
                    ValidateSimulationPath(path);
                    PayoffMean_ weighted;
                    for (size_t i = 0; i < shared.trades_.size(); ++i)
                        weighted += payoff(i);
                    const double total = weighted.Sum();
                    REQUIRE2(std::isfinite(total), "InvalidPayoff: non-finite portfolio path value", ScriptError_);
                    block += total;
                }
                prices.blockMeans_[b] = block.Mean();
                overall += prices.blockMeans_[b];
            }
            prices.mean_ = overall.Mean();
            return prices;
        }

        MarketIvScriptBlockPvs_ SamplePortfolio(const MarketIvScriptPortfolioRefitRequest_& request,
                                                const SharedPath_& shared,
                                                const AAD::MarketIvLocalVolModel_& model,
                                                MarketIvScriptPortfolioRefitExecution_* execution,
                                                String_* failedTradeId) {
            if (request.simulation_.compiled_.value_or(DEFAULT_COMPILED)) {
                if (request.simulation_.aadEngine_ == "JIT" &&
                    std::all_of(shared.trades_.begin(), shared.trades_.end(), [](const auto& trade) { return trade.projection_.empty(); })) {
                    std::vector<Detail::MarketBlockTrade_> trades;
                    for (const auto& trade : shared.trades_)
                        trades.push_back({trade.script_, request.trades_[trade.position_].weight_});
                    MarketIvScriptBlockPvs_ prices{Vector_<>(request.blocks_)};
                    if (Detail::TryJitMarketBlocks(model, trades, request.pathsPerBlock_, &prices)) {
                        execution->totalPaths_ += request.blocks_ * request.pathsPerBlock_;
                        execution->productEvaluations_ += request.blocks_ * request.pathsPerBlock_ * trades.size();
                        return prices;
                    }
                }
                return SampleBlocks(
                    request, shared, model, execution, failedTradeId, [](const auto& script) { return script.template BuildEvalState<double>(); },
                    [](const auto& script, const auto& path, auto* evaluator) { script.CompiledProgram().Evaluate(path, *evaluator); });
            }
            return SampleBlocks(
                request, shared, model, execution, failedTradeId, [](const auto& script) { return script.template BuildEvaluator<double>(); },
                [](const auto& script, const auto& path, auto* evaluator) { script.Evaluate(path, *evaluator); });
        }

        struct ScenarioSampling_ {
            const MarketIvScriptPortfolioRefitRequest_& request_;
            const SharedPath_& shared_;
            BufferCapacityBudget_* workspace_;
            MarketIvScriptPortfolioRefitRiskResult_* output_;

            MarketIvScriptBlockPvs_ Sample(const MarketIvLocalVolModelData_& data, const String_& field, String_* failedTradeId) const {
                auto& work = output_->execution_;
                AAD::MarketIvLocalVolModel_ model(data);
                model.ValidateFrozenMarket(request_.snapshot_.Request().market_, field + "/market");
                model.ValidateRequest(false, false, request_.valuation_.evaluationDate_, request_.simulation_.rsg_);
                model.ValidatePaths(request_.blocks_ * request_.pathsPerBlock_, request_.simulation_.rsg_);
                ++work.scenarios_;
                if (shared_.trades_.empty())
                    return {Vector_<>(request_.blocks_, 0.)};
                {
                    Dal::Detail::BufferCapacitySuspension_ delegated;
                    model.Allocate(shared_.times_, shared_.definitions_);
                    model.Init(shared_.times_, shared_.definitions_);
                }
                {
                    const auto peak = BufferCapacityScope_::ForWorker(workspace_, model.PreparationPeakBytes());
                }
                const auto retained = BufferCapacityScope_::ForWorker(workspace_, model.Execution().sharedNumericBytes_);
                if (output_->simulationTimes_.empty())
                    output_->simulationTimes_ = model.SimulationTimes();
                else
                    CheckSamplingTimes(output_->simulationTimes_, model.SimulationTimes(), field);
                return SamplePortfolio(request_, shared_, model, &work, failedTradeId);
            }

            MarketIvScriptBlockPvs_
            SampleSide(const MarketIvScriptRefitSide_& source, const String_& field, MarketIvScriptRiskSide_* side, String_* failedTradeId) const {
                if (!source.model_)
                    return {};
                try {
                    auto prices = Sample(*source.model_, field, failedTradeId);
                    side->pv_ = prices.mean_;
                    return prices;
                } catch (const Exception_& error) {
                    side->failureStage_ = "SAMPLE";
                    side->failure_ = error.what();
                    return {};
                }
            }
        };

        void
        SetPairedStatistics(const MarketIvScriptBlockPvs_& plus, const MarketIvScriptBlockPvs_& minus, MarketIvScriptPortfolioRefitRiskRow_* output) {
            auto& row = output->risk_;
            if (!row.plus_.pv_ || !row.minus_.pv_) {
                row.status_ = "SIDE_FAILED";
                return;
            }
            const size_t blocks = plus.blockMeans_.size();
            const double span = 2. * row.quote_.step_;
            const auto slope = [&](size_t b) {
                const double p = plus.blockMeans_[b], m = minus.blockMeans_[b];
                const double difference = p - m;
                return std::isfinite(difference) ? difference / span : p / span - m / span;
            };
            double mean = 0.;
            for (size_t b = 0; b < blocks; ++b)
                mean += slope(b) / blocks;
            const double error = BatchStatisticsInternal::StandardError(blocks, [&](size_t b) { return slope(b) - mean; });
            if (std::isfinite(mean) && std::isfinite(error)) {
                row.slope_ = mean;
                row.standardError_ = error;
            } else {
                row.status_ = "STATISTICS_FAILED";
                output->pairedStatisticsFailure_ = "InvalidPayoff: non-finite paired slope or standard error";
            }
        }

        MarketIvScriptPortfolioRefitRiskRow_ PriceQuote(const MarketIvScriptRefitRequest_& refit,
                                                        const MarketIvScriptRefitRow_& quote,
                                                        const Handle_<MarketIvLocalVolModelData_>& base,
                                                        const ScenarioSampling_& sampler) {
            const auto pair = [&] {
                Dal::Detail::BufferCapacitySuspension_ separateModelLedger;
                return BuildPair(refit, quote);
            }();
            const auto payload =
                BufferCapacityScope_::ForWorker(sampler.workspace_, AdditionalModelBytes({pair.plus_.model_, pair.minus_.model_}, base));
            auto& result = *sampler.output_;
            auto& work = result.execution_;
            MarketIvScriptPortfolioRefitRiskRow_ row{
                {quote, result.currency_, pair.Status(), result.basePv_, RiskSide(pair.plus_, &work), RiskSide(pair.minus_, &work), {}, {}},
                {},
                {},
                {}};
            const String_ field = "/models/" + quote.id_;
            const auto plus = sampler.SampleSide(pair.plus_, field + "/plus", &row.risk_.plus_, &row.plusFailureTradeId_);
            const auto minus = sampler.SampleSide(pair.minus_, field + "/minus", &row.risk_.minus_, &row.minusFailureTradeId_);
            SetPairedStatistics(plus, minus, &row);
            return row;
        }

        MarketIvScriptBlockPvs_ PriceBase(const MarketIvLocalVolModelData_& base, const ScenarioSampling_& sampler) {
            String_ failedTradeId;
            try {
                return sampler.Sample(base, "/models/base", &failedTradeId);
            } catch (const Exception_& error) {
                THROW2("InvalidMarketIvPortfolioRefit: base scenario failed; trade=" + failedTradeId + "; cause=" + String_(error.what()),
                       ScriptError_);
            }
        }
    } // namespace

    MarketIvScriptPortfolioRefitRiskResult_ EvaluateMarketIvScriptPortfolioRefitRisk(const MarketIvScriptPortfolioRefitRequest_& input) {
        ValidatePortfolioRequest(input);
        BufferCapacityBudget_ workspace(input.budget_.workspaceBudgetBytes_);
        const BufferCapacityScope_ tracking(&workspace);
        auto request = input;
        const auto refit = RefitInputs(request);
        request.valuation_ = refit.valuation_;
        const auto admitted = RefitWork(refit);
        const auto quotes = RefitRows(refit);
        WORKSPACE.Check(WORKSPACE.Add(workspace.CapacityBytes(), admitted.reservedWorkspaceBytes_), workspace.LimitBytes());
        const auto base = [&] {
            Dal::Detail::BufferCapacitySuspension_ separateModelLedger;
            const auto grid = CalibrateMarketIvDupire(refit.snapshot_, refit.grid_);
            return BuildMarketIvLocalVolModelData("refit-base", grid, refit.model_);
        }();
        const auto baseBytes = base->ConstructionExecution().numericPayloadBytes_;
        const auto baseStorage = BufferCapacityScope_::ForWorker(&workspace, baseBytes);
        const auto shared = PrepareSharedPath(request, refit, *base);
        const size_t plannedEvaluations = PRODUCT_EVALUATIONS.Multiply(admitted.totalPaths_, shared.trades_.size());
        PRODUCT_EVALUATIONS.Check(plannedEvaluations, request.budget_.maxProductEvaluations_);
        WORKSPACE.Check(WORKSPACE.Add(workspace.CapacityBytes() - baseBytes, admitted.reservedWorkspaceBytes_), workspace.LimitBytes());

        MarketIvScriptPortfolioRefitRiskResult_ result;
        result.currency_ = base->Configuration().currency_;
        result.rows_.reserve(quotes.size());
        auto& work = result.execution_;
        work.blocks_ = request.blocks_;
        work.pathsPerBlock_ = request.pathsPerBlock_;
        work.grids_ = 1;
        work.activeTrades_ = shared.trades_.size();
        work.plannedRefits_ = admitted.refits_;
        work.plannedScenarios_ = admitted.scenarios_;
        work.plannedPaths_ = admitted.totalPaths_;
        work.plannedProductEvaluations_ = plannedEvaluations;
        ScenarioSampling_ sampler{request, shared, &workspace, &result};
        auto basePrices = PriceBase(*base, sampler);
        result.basePv_ = basePrices.mean_;
        result.baseBlockMeans_ = std::move(basePrices.blockMeans_);
        for (const auto& quote : quotes)
            result.rows_.push_back(PriceQuote(refit, quote, base, sampler));
        work.samplingPeakWorkspaceBytes_ = workspace.PeakCapacityBytes();
        return result;
    }
} // namespace Dal::Script
