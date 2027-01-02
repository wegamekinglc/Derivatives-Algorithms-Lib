#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/factory.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/scriptamcxva.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/script/preparation.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        String_ LowerAsciiScript(const String_& s) {
            std::string out(s.begin(), s.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateScriptGenerator(const String_& rsgName, int seed, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAsciiScript(rsgName);
            if (rsg == "mrg32" || rsg == "irn") {
                auto gen = New(RNGType_(rsg == "mrg32" ? "MRG32" : "IRN"), seed, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(seed), true, false);
            THROW("InvalidScriptExoticSim: unsupported rsg '" + rsgName + "'");
        }

        struct MergedScriptTimeline_ {
            Date_ evalDate_;
            Vector_<Date_> allDates_;
            Vector_<double> timeLine_;
            Vector_<AAD::SampleDef_> defLine_;
            Vector_<size_t> obsToMerged_;
            // Per script: mapping from script's original sample index -> merged sample index.
            Vector_<Vector_<size_t>> scriptSampleToMerged_;
        };

        template <class ElemT_, class EqFn_> void PushUniqueBy(const Vector_<ElemT_>& src, Vector_<ElemT_>* dst, EqFn_ eq) {
            for (const auto& item : src)
                if (std::find_if(dst->begin(), dst->end(), [&](const ElemT_& x) { return eq(x, item); }) == dst->end())
                    dst->push_back(item);
        }

        void MergeSampleDef(const AAD::SampleDef_& src, AAD::SampleDef_* dst) {
            dst->numeraire_ = dst->numeraire_ || src.numeraire_;
            PushUniqueBy(src.indexNames_, &dst->indexNames_, [](const String_& a, const String_& b) { return a == b; });
            PushUniqueBy(src.discountMats_, &dst->discountMats_, [](double a, double b) { return std::abs(a - b) < 1e-12; });
            for (const auto& ld : src.liborDefs_)
                dst->liborDefs_.push_back(ld);
            if (dst->forwardMats_.size() < src.forwardMats_.size())
                dst->forwardMats_.Resize(src.forwardMats_.size());
            for (size_t i = 0; i < src.forwardMats_.size(); ++i)
                for (const double m : src.forwardMats_[i])
                    dst->forwardMats_[i].push_back(m);
        }

        struct PreparedExoticEntry_ {
            Script::PreparedScript_ prepared_;
            Vector_<size_t> stateVarSlots_;
            Vector_<Date_> eventDates_;
            size_t payoffIdx_ = 0;
            double posSign_ = 1.0;
        };

        Vector_<size_t> ResolveStateVarSlots(const Script::PreparedScript_& prep, const Vector_<String_>& requested) {
            Vector_<size_t> slots;
            const auto& names = prep.Product().VarNames();
            for (const auto& req : requested) {
                const auto it = std::find(names.begin(), names.end(), req);
                REQUIRE(it != names.end(), "InvalidScriptExoticFeature: unknown script variable '" + req + "'");
                slots.push_back(static_cast<size_t>(it - names.begin()));
            }
            return slots;
        }

        void MapScriptSamplesIntoTimeline(const std::vector<PreparedExoticEntry_>& entries, MergedScriptTimeline_* out) {
            out->scriptSampleToMerged_.Resize(entries.size());
            for (size_t s = 0; s < entries.size(); ++s) {
                const auto& sd = entries[s].prepared_.Plan().SampleDates();
                const auto& dl = entries[s].prepared_.DefLine();
                out->scriptSampleToMerged_[s].Resize(sd.size());
                for (size_t j = 0; j < sd.size(); ++j) {
                    const size_t mIdx =
                        static_cast<size_t>(std::lower_bound(out->allDates_.begin(), out->allDates_.end(), sd[j]) - out->allDates_.begin());
                    out->scriptSampleToMerged_[s][j] = mIdx;
                    MergeSampleDef(dl[j], &out->defLine_[mIdx]);
                }
            }
        }

        MergedScriptTimeline_ BuildMergedTimeline(const Date_& evalDate,
                                                  const Vector_<Date_>& obsDates,
                                                  const std::vector<PreparedExoticEntry_>& entries,
                                                  bool supportsDiscounts) {
            MergedScriptTimeline_ out;
            out.evalDate_ = evalDate;
            out.allDates_.push_back(evalDate);
            for (const auto& d : obsDates)
                out.allDates_.push_back(d);
            for (const auto& e : entries)
                for (const auto& d : e.prepared_.Plan().SampleDates())
                    out.allDates_.push_back(d);
            std::sort(out.allDates_.begin(), out.allDates_.end());
            out.allDates_.erase(std::unique(out.allDates_.begin(), out.allDates_.end()), out.allDates_.end());

            const size_t nM = out.allDates_.size();
            out.timeLine_.Resize(nM);
            out.defLine_.Resize(nM);
            for (size_t i = 0; i < nM; ++i) {
                out.timeLine_[i] = (out.allDates_[i] - evalDate) / DAYS_PER_YEAR;
                out.defLine_[i].numeraire_ = true;
            }
            const double maxT = out.timeLine_.back();
            out.obsToMerged_.Resize(obsDates.size());
            for (size_t o = 0; o < obsDates.size(); ++o) {
                const size_t mIdx =
                    static_cast<size_t>(std::lower_bound(out.allDates_.begin(), out.allDates_.end(), obsDates[o]) - out.allDates_.begin());
                out.obsToMerged_[o] = mIdx;
                if (supportsDiscounts && out.timeLine_[mIdx] < maxT - 1e-9)
                    out.defLine_[mIdx].discountMats_.push_back(std::min(maxT, out.timeLine_[mIdx] + 1.0));
            }
            MapScriptSamplesIntoTimeline(entries, &out);
            return out;
        }

        void ProjectMergedToScriptScenario(const AAD::Scenario_<double>& merged,
                                           const Vector_<size_t>& sampleMap,
                                           const Vector_<AAD::SampleDef_>& scriptDefs,
                                           const Vector_<AAD::SampleDef_>& mergedDefs,
                                           AAD::Scenario_<double>* scriptScen) {
            for (size_t j = 0; j < sampleMap.size(); ++j) {
                const size_t mIdx = sampleMap[j];
                const auto& src = merged[mIdx];
                auto& dst = (*scriptScen)[j];
                dst.spot_ = src.spot_;
                dst.numeraire_ = src.numeraire_;
                for (size_t k = 0; k < scriptDefs[j].indexNames_.size(); ++k) {
                    const auto it = std::find(mergedDefs[mIdx].indexNames_.begin(), mergedDefs[mIdx].indexNames_.end(), scriptDefs[j].indexNames_[k]);
                    dst.observations_[k] = src.observations_[static_cast<size_t>(it - mergedDefs[mIdx].indexNames_.begin())];
                }
                for (size_t k = 0; k < scriptDefs[j].discountMats_.size(); ++k) {
                    const double target = scriptDefs[j].discountMats_[k];
                    const auto it = std::find_if(mergedDefs[mIdx].discountMats_.begin(), mergedDefs[mIdx].discountMats_.end(),
                                                 [&](double x) { return std::abs(x - target) < 1e-12; });
                    dst.discounts_[k] = src.discounts_[static_cast<size_t>(it - mergedDefs[mIdx].discountMats_.begin())];
                }
                for (size_t k = 0; k < scriptDefs[j].liborDefs_.size() && k < src.libors_.size(); ++k)
                    dst.libors_[k] = src.libors_[k];
            }
        }

        void CaptureStateVarsAtObs(const PreparedExoticEntry_& entry,
                                   const Script::Evaluator_<double>& eval,
                                   size_t o,
                                   Vector_<std::array<double, 2>>* obsStateVars) {
            for (size_t k = 0; k < entry.stateVarSlots_.size() && k < 2; ++k)
                (*obsStateVars)[o][k] = eval.VarVals()[entry.stateVarSlots_[k]];
        }

        void EvaluateScriptEventsWithTrace(const PreparedExoticEntry_& entry,
                                           const AAD::Scenario_<double>& scriptScen,
                                           const Vector_<Date_>& obsDates,
                                           Script::Evaluator_<double>* eval,
                                           Vector_<double>* eventDcf,
                                           Vector_<std::array<double, 2>>* obsStateVars) {
            const size_t nEvt = entry.eventDates_.size(), nObs = obsDates.size();
            eventDcf->Resize(nEvt);
            *obsStateVars = Vector_<std::array<double, 2>>(nObs, {0.0, 0.0});
            eval->SetScenario(&scriptScen);
            eval->SetObservations(&entry.prepared_.Plan());
            eval->Init();
            const auto& evToSample = entry.prepared_.Plan().EventToSample();
            double prevCum = 0.0;
            size_t nextObs = 0;
            for (size_t e = 0; e < nEvt; ++e) {
                while (nextObs < nObs && obsDates[nextObs] < entry.eventDates_[e])
                    CaptureStateVarsAtObs(entry, *eval, nextObs++, obsStateVars);
                eval->SetCurEvt(evToSample[e]);
                for (const auto& stmt : entry.prepared_.Product().Events()[e])
                    stmt->Accept(*eval);
                const double curCum = eval->VarVals()[entry.payoffIdx_];
                (*eventDcf)[e] = curCum - prevCum;
                prevCum = curCum;
                while (nextObs < nObs && obsDates[nextObs] == entry.eventDates_[e])
                    CaptureStateVarsAtObs(entry, *eval, nextObs++, obsStateVars);
            }
            while (nextObs < nObs)
                CaptureStateVarsAtObs(entry, *eval, nextObs++, obsStateVars);
        }

        double ComputeRemainingMtmAtObs(const Vector_<Date_>& eventDates,
                                        const Vector_<double>& eventDcf,
                                        const Date_& obsDate,
                                        double numeraireAtObs,
                                        double posSign,
                                        PaymentBoundary_ boundary) {
            double remDcf = 0.0;
            for (size_t e = 0; e < eventDates.size(); ++e) {
                const bool live = boundary == PaymentBoundary_::Value_::PrePayment ? (eventDates[e] >= obsDate) : (eventDates[e] > obsDate);
                if (live)
                    remDcf += eventDcf[e];
            }
            return posSign * numeraireAtObs * remDcf;
        }

        void PushFeatureIfValid(double v, size_t* count, std::array<double, 3>* out) {
            if (*count < 3 && std::isfinite(v))
                (*out)[(*count)++] = v;
        }

        size_t ExtractObsFeatures(const AAD::Sample_<double>& sample,
                                  const std::array<double, 2>& stateVars,
                                  size_t nStateVars,
                                  std::array<double, 3>* out) {
            size_t count = 0;
            if (std::abs(sample.spot_) > 1e-14)
                PushFeatureIfValid(sample.spot_, &count, out);
            if (!sample.discounts_.empty())
                PushFeatureIfValid(sample.discounts_[0], &count, out);
            else if (!sample.observations_.empty())
                PushFeatureIfValid(sample.observations_[0], &count, out);
            if (count < 2 && std::abs(sample.numeraire_ - 1.0) > 1e-14)
                PushFeatureIfValid(std::log(std::max(1e-15, sample.numeraire_)), &count, out);
            for (size_t k = 0; k < nStateVars; ++k)
                PushFeatureIfValid(stateVars[k], &count, out);
            return count == 0 ? (((*out)[0] = 1.0), size_t(1)) : count;
        }

        struct ScriptAmcPolicy_ {
            double t0Mean_ = 0.0;
            Vector_<Script::ExerciseRegression_> regs_;
            Vector_<size_t> nFeatures_;
        };

        ScriptAmcPolicy_ FitOneScriptPolicy(const Vector_<Vector_<double>>& feat0,
                                            const Vector_<Vector_<double>>& feat1,
                                            const Vector_<Vector_<double>>& feat2,
                                            const Vector_<Vector_<double>>& targets,
                                            const Vector_<size_t>& nFeats,
                                            int degree) {
            const size_t nObs = targets.size();
            ScriptAmcPolicy_ pol;
            pol.regs_.Resize(nObs);
            pol.nFeatures_ = nFeats;
            if (nObs == 0)
                return pol;
            const size_t nTrain = targets[0].size();
            double sum0 = 0.0;
            for (const double v : targets[0])
                sum0 += v;
            pol.t0Mean_ = nTrain > 0 ? (sum0 / static_cast<double>(nTrain)) : 0.0;
            Vector_<char> allIn(nTrain, 1);
            for (size_t o = 1; o < nObs; ++o) {
                if (nFeats[o] <= 1) {
                    pol.regs_[o] = Script::SolveExerciseRegression(feat0[o], targets[o], allIn, degree);
                } else {
                    Script::MultivariateRegressionRows_ rows;
                    rows.features_ = {feat0[o].data(), feat1[o].data(), feat2[o].data()};
                    rows.targets_ = targets[o].data();
                    rows.included_ = allIn.data();
                    rows.n_ = nTrain;
                    rows.nFeatures_ = nFeats[o];
                    pol.regs_[o] = Script::SolveMultivariateExerciseRegression(rows, degree);
                }
            }
            return pol;
        }

        double PredictFromPolicy(const ScriptAmcPolicy_& pol, size_t obsIdx, const std::array<double, 3>& f) {
            if (obsIdx == 0)
                return pol.t0Mean_;
            if (pol.nFeatures_[obsIdx] <= 1)
                return Script::RegressionPredict<double>(pol.regs_[obsIdx], f[0]);
            return Script::RegressionPredict<double>(pol.regs_[obsIdx], f);
        }

        struct TrainingScratch_ {
            AAD::Scenario_<double> mergedScen_;
            std::vector<AAD::Scenario_<double>> scriptScens_;
            std::vector<Script::Evaluator_<double>> evals_;
            Vector_<double> eventDcf_;
            Vector_<std::array<double, 2>> obsState_;
        };

        void InitDoubleHistoricalState(const Script::PreparedScript_& prep, Script::Evaluator_<double>* eval) {
            Script::PastEvaluator_<double> past(Vector_<>(prep.Product().VarNames().size(), 0.0), eval->ConstVarVals(),
                                                prep.Product().VectorCapacities());
            past.SetObservations(&prep.Plan());
            prep.Product().Visit(past, true, false);
            eval->SetHistoricalSeed(past.VarVals());
            eval->SetHistoricalVectorSeed(past.VectorVals());
        }

        TrainingScratch_ MakeTrainingScratch(const MergedScriptTimeline_& tl, const std::vector<PreparedExoticEntry_>& entries) {
            TrainingScratch_ sc;
            AAD::AllocatePath(tl.defLine_, sc.mergedScen_);
            sc.scriptScens_.resize(entries.size());
            sc.evals_.reserve(entries.size());
            for (size_t s = 0; s < entries.size(); ++s) {
                AAD::AllocatePath(entries[s].prepared_.DefLine(), sc.scriptScens_[s]);
                sc.evals_.push_back(entries[s].prepared_.BuildEvaluator<double>());
                InitDoubleHistoricalState(entries[s].prepared_, &sc.evals_.back());
            }
            return sc;
        }

        struct TrainingTables_ {
            std::vector<Vector_<Vector_<double>>> f0_, f1_, f2_, tgt_;
            std::vector<Vector_<size_t>> nFeats_;
        };

        void RecordOneTrainingPath(const MergedScriptTimeline_& tl,
                                   const std::vector<PreparedExoticEntry_>& entries,
                                   const Vector_<Date_>& obsDates,
                                   PaymentBoundary_ bnd,
                                   size_t p,
                                   TrainingScratch_* sc,
                                   TrainingTables_* tbl) {
            for (size_t s = 0; s < entries.size(); ++s) {
                AAD::InitializePath(sc->scriptScens_[s]);
                ProjectMergedToScriptScenario(sc->mergedScen_, tl.scriptSampleToMerged_[s], entries[s].prepared_.DefLine(), tl.defLine_,
                                              &sc->scriptScens_[s]);
                EvaluateScriptEventsWithTrace(entries[s], sc->scriptScens_[s], obsDates, &sc->evals_[s], &sc->eventDcf_, &sc->obsState_);
                for (size_t o = 0; o < obsDates.size(); ++o) {
                    const auto& smp = sc->mergedScen_[tl.obsToMerged_[o]];
                    std::array<double, 3> feat{0.0, 0.0, 0.0};
                    const size_t nf = ExtractObsFeatures(smp, sc->obsState_[o], entries[s].stateVarSlots_.size(), &feat);
                    if (p == 0)
                        tbl->nFeats_[s][o] = nf;
                    tbl->f0_[s][o][p] = feat[0];
                    tbl->f1_[s][o][p] = feat[1];
                    tbl->f2_[s][o][p] = feat[2];
                    tbl->tgt_[s][o][p] = ComputeRemainingMtmAtObs(entries[s].eventDates_, sc->eventDcf_, obsDates[o], smp.numeraire_,
                                                                  entries[s].posSign_, bnd);
                }
            }
        }

        Vector_<ScriptAmcPolicy_> TrainScriptPolicies(const AAD::Model_<double>& baseModel,
                                                      const MergedScriptTimeline_& tl,
                                                      const std::vector<PreparedExoticEntry_>& entries,
                                                      const Vector_<ScriptExoticSpec_>& specs,
                                                      const Vector_<Date_>& obsDates,
                                                      const XvaEvaluationConfig_& cfg) {
            const size_t nScripts = entries.size(), nObs = obsDates.size();
            size_t nTrain = specs[0].trainingPaths_;
            for (const auto& sp : specs)
                nTrain = std::max(nTrain, sp.trainingPaths_);
            const size_t dim = baseModel.SimDim();
            auto gen = dim > 0 ? CreateScriptGenerator(specs[0].trainingRsg_, cfg.simulation_.seed_ + specs[0].trainingSeedOffset_, dim, 0) : nullptr;
            TrainingTables_ tbl{
                std::vector<Vector_<Vector_<double>>>(nScripts, Vector_<Vector_<double>>(nObs, Vector_<double>(nTrain, 0.0))),
                std::vector<Vector_<Vector_<double>>>(nScripts, Vector_<Vector_<double>>(nObs, Vector_<double>(nTrain, 0.0))),
                std::vector<Vector_<Vector_<double>>>(nScripts, Vector_<Vector_<double>>(nObs, Vector_<double>(nTrain, 0.0))),
                std::vector<Vector_<Vector_<double>>>(nScripts, Vector_<Vector_<double>>(nObs, Vector_<double>(nTrain, 0.0))),
                std::vector<Vector_<size_t>>(nScripts, Vector_<size_t>(nObs, 1))};
            auto sc = MakeTrainingScratch(tl, entries);
            Vector_<double> draw(dim);
            for (size_t p = 0; p < nTrain; ++p) {
                if (gen)
                    gen->FillNormal(&draw);
                AAD::InitializePath(sc.mergedScen_);
                baseModel.GeneratePath(draw, &sc.mergedScen_);
                RecordOneTrainingPath(tl, entries, obsDates, cfg.paymentBoundary_, p, &sc, &tbl);
            }
            Vector_<ScriptAmcPolicy_> policies(nScripts);
            for (size_t s = 0; s < nScripts; ++s)
                policies[s] = FitOneScriptPolicy(tbl.f0_[s], tbl.f1_[s], tbl.f2_[s], tbl.tgt_[s], tbl.nFeats_[s], specs[s].basisDegree_);
            return policies;
        }

        struct PricingDiagPart_ {
            Vector_<Vector_<double>> sumPred_, sumReal_, sumSqErr_;
            Vector_<double> sumT0_, sumT0Sq_;
        };

        void ScoreOnePricingPath(const MergedScriptTimeline_& tl,
                                 const std::vector<PreparedExoticEntry_>& entries,
                                 const Vector_<ScriptAmcPolicy_>& policies,
                                 const Vector_<Date_>& obsDates,
                                 PaymentBoundary_ bnd,
                                 size_t p,
                                 TrainingScratch_* sc,
                                 TradeExposureChunk_* expChunk,
                                 PricingDiagPart_* diag) {
            const size_t nObs = obsDates.size(), nScripts = entries.size();
            for (size_t o = 0; o < nObs; ++o)
                expChunk->discountFactors_[p * nObs + o] = 1.0 / std::max(1e-15, sc->mergedScen_[tl.obsToMerged_[o]].numeraire_);
            for (size_t s = 0; s < nScripts; ++s) {
                AAD::InitializePath(sc->scriptScens_[s]);
                ProjectMergedToScriptScenario(sc->mergedScen_, tl.scriptSampleToMerged_[s], entries[s].prepared_.DefLine(), tl.defLine_,
                                              &sc->scriptScens_[s]);
                EvaluateScriptEventsWithTrace(entries[s], sc->scriptScens_[s], obsDates, &sc->evals_[s], &sc->eventDcf_, &sc->obsState_);
                for (size_t o = 0; o < nObs; ++o) {
                    const auto& smp = sc->mergedScen_[tl.obsToMerged_[o]];
                    std::array<double, 3> feat{0.0, 0.0, 0.0};
                    ExtractObsFeatures(smp, sc->obsState_[o], entries[s].stateVarSlots_.size(), &feat);
                    const double pred = PredictFromPolicy(policies[s], o, feat);
                    const double real = ComputeRemainingMtmAtObs(entries[s].eventDates_, sc->eventDcf_, obsDates[o], smp.numeraire_,
                                                                 entries[s].posSign_, bnd);
                    expChunk->mtm_[(p * nObs + o) * nScripts + s] = pred;
                    diag->sumPred_[s][o] += pred;
                    diag->sumReal_[s][o] += real;
                    const double err = pred - real;
                    diag->sumSqErr_[s][o] += err * err;
                    if (o == 0) {
                        diag->sumT0_[s] += real;
                        diag->sumT0Sq_[s] += real * real;
                    }
                }
            }
        }

        std::vector<PreparedExoticEntry_> PrepareExoticEntries(const Handle_<ModelData_>& model,
                                                               const Vector_<ScriptExoticSpec_>& scripts,
                                                               const Date_& evalDate) {
            std::vector<PreparedExoticEntry_> entries;
            entries.reserve(scripts.size());
            for (const auto& sp : scripts) {
                auto mTmp = CreateModel<double>(model);
                Script::ScriptValuationSettings_ vs = sp.valuationSettings_;
                if (!vs.evaluationDate_.has_value())
                    vs.evaluationDate_ = evalDate;
                Script::MonteCarloSettings_ mc;
                mc.enableAad_ = false;
                auto prep = Script::PrepareScript(*sp.product_, mTmp.get(), vs, mc, sp.fixingSnapshot_, sp.contractSettings_);
                const auto slots = ResolveStateVarSlots(prep, sp.stateVariableFeatures_);
                const auto evDates = prep.EventDates();
                const size_t pIdx = prep.PayOffIdx();
                entries.push_back({std::move(prep), slots, evDates, pIdx, sp.isLong_ ? 1.0 : -1.0});
            }
            return entries;
        }

        TradeExposureChunk_ InitScriptExposureChunk(const Handle_<ModelData_>& model,
                                                    const AAD::Model_<double>& simModel,
                                                    const MergedScriptTimeline_& tl,
                                                    const Vector_<ScriptExoticSpec_>& scripts,
                                                    const XvaEvaluationConfig_& cfg) {
            const auto& obsDates = cfg.clockGrid_.observationDates_;
            TradeExposureChunk_ expChunk;
            expChunk.identity_.modelDigest_ =
                String_("ScriptAmc:" + model->Type() + ":" + model->name_ + ":f=") + String_(std::to_string(simModel.NumFactors()));
            expChunk.identity_.numeraireCcy_ = "DOM";
            expChunk.identity_.simGrid_ = tl.allDates_;
            expChunk.identity_.rngSignature_ = LowerAsciiScript(cfg.simulation_.rsg_) + ":seed=" + String_(std::to_string(cfg.simulation_.seed_));
            expChunk.identity_.pathOffset_ = cfg.simulation_.pathOffset_;
            expChunk.identity_.pathCount_ = cfg.simulation_.nPaths_;
            expChunk.identity_.boundary_ = cfg.paymentBoundary_;
            expChunk.observationDates_ = obsDates;
            expChunk.tradeIds_.Resize(scripts.size());
            expChunk.nettingSetIds_.Resize(scripts.size());
            for (size_t s = 0; s < scripts.size(); ++s) {
                expChunk.tradeIds_[s] = scripts[s].tradeId_;
                expChunk.nettingSetIds_[s] = scripts[s].nettingSetId_;
            }
            expChunk.mtm_.Resize(cfg.simulation_.nPaths_ * obsDates.size() * scripts.size());
            expChunk.discountFactors_.Resize(cfg.simulation_.nPaths_ * obsDates.size());
            return expChunk;
        }

        Vector_<ScriptAmcDiagnostics_> FinalizeScriptDiagnostics(const Vector_<ScriptExoticSpec_>& scripts,
                                                                 const Vector_<Date_>& obsDates,
                                                                 const std::vector<PricingDiagPart_>& diagParts,
                                                                 size_t nPaths) {
            const size_t nScripts = scripts.size(), nObs = obsDates.size();
            const double invN = 1.0 / static_cast<double>(nPaths);
            Vector_<ScriptAmcDiagnostics_> out(nScripts);
            for (size_t s = 0; s < nScripts; ++s) {
                auto& d = out[s];
                d.tradeId_ = scripts[s].tradeId_;
                d.trainingPaths_ = scripts[s].trainingPaths_;
                d.pricingPaths_ = nPaths;
                d.observationDates_ = obsDates;
                d.meanPredictedMtm_ = Vector_<>(nObs, 0.0);
                d.meanRealizedMtm_ = Vector_<>(nObs, 0.0);
                d.outOfSampleRmse_ = Vector_<>(nObs, 0.0);
                double sT0 = 0.0, sT0Sq = 0.0;
                for (const auto& pt : diagParts) {
                    sT0 += pt.sumT0_[s];
                    sT0Sq += pt.sumT0Sq_[s];
                    for (size_t o = 0; o < nObs; ++o) {
                        d.meanPredictedMtm_[o] += pt.sumPred_[s][o];
                        d.meanRealizedMtm_[o] += pt.sumReal_[s][o];
                        d.outOfSampleRmse_[o] += pt.sumSqErr_[s][o];
                    }
                }
                d.t0Pv_ = sT0 * invN;
                d.t0PvStdError_ = std::sqrt(std::max(0.0, sT0Sq * invN - d.t0Pv_ * d.t0Pv_) * invN);
                for (size_t o = 0; o < nObs; ++o) {
                    d.meanPredictedMtm_[o] *= invN;
                    d.meanRealizedMtm_[o] *= invN;
                    d.outOfSampleRmse_[o] = std::sqrt(d.outOfSampleRmse_[o] * invN);
                }
            }
            return out;
        }
        void RunScriptPricingTaskRange(const AAD::Model_<double>& simModel,
                                       const MergedScriptTimeline_& tl,
                                       const std::vector<PreparedExoticEntry_>& entries,
                                       const Vector_<ScriptAmcPolicy_>& policies,
                                       const XvaEvaluationConfig_& config,
                                       size_t taskPaths,
                                       size_t begin,
                                       size_t end,
                                       TradeExposureChunk_* expChunk,
                                       std::vector<PricingDiagPart_>* diagParts) {
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nPaths = config.simulation_.nPaths_, dim = simModel.SimDim();
            auto localModel = simModel.Clone();
            auto sc = MakeTrainingScratch(tl, entries);
            Vector_<double> draw(dim);
            for (size_t t = begin; t < end; ++t) {
                const size_t pStart = t * taskPaths;
                if (pStart >= nPaths)
                    continue;
                const size_t pEnd = std::min(nPaths, pStart + taskPaths);
                auto gen = dim > 0 ? CreateScriptGenerator(config.simulation_.rsg_, config.simulation_.seed_, dim,
                                                           config.simulation_.pathOffset_ + pStart)
                                   : nullptr;
                for (size_t p = pStart; p < pEnd; ++p) {
                    if (gen)
                        gen->FillNormal(&draw);
                    AAD::InitializePath(sc.mergedScen_);
                    localModel->GeneratePath(draw, &sc.mergedScen_);
                    ScoreOnePricingPath(tl, entries, policies, obsDates, config.paymentBoundary_, p, &sc, expChunk, &(*diagParts)[t]);
                }
            }
        }
    } // namespace

    void ScriptExoticSpec_::Validate() const {
        REQUIRE(!tradeId_.empty() && !nettingSetId_.empty(), "InvalidScriptExoticSpec: tradeId and nettingSetId are required");
        REQUIRE(bool(product_), "InvalidScriptExoticSpec: product_ handle must be non-null");
        REQUIRE(basisDegree_ >= 0 && basisDegree_ <= 3, "InvalidScriptExoticSpec: basisDegree must be in [0, 3]");
        REQUIRE(trainingPaths_ >= 64, "InvalidScriptExoticSpec: trainingPaths must be >= 64");
    }

    PortfolioWithScriptExoticsResult_ EvaluatePortfolioWithScriptExoticsXva(const Handle_<ModelData_>& model,
                                                                            const Vector_<ScriptExoticSpec_>& scripts,
                                                                            const XvaEvaluationConfig_& config) {
        config.Validate();
        REQUIRE(bool(model) && !scripts.empty(), "InvalidScriptExoticXva: non-null model and non-empty scripts required");
        for (const auto& sp : scripts)
            sp.Validate();

        const auto& obsDates = config.clockGrid_.observationDates_;
        const size_t nScripts = scripts.size(), nObs = obsDates.size(), nPaths = config.simulation_.nPaths_;
        const auto entries = PrepareExoticEntries(model, scripts, config.clockGrid_.valuationDate_);
        auto simModel = CreateModel<double>(model);
        const auto tl = BuildMergedTimeline(config.clockGrid_.valuationDate_, obsDates, entries, simModel->SupportsDiscountFactors());
        simModel->Allocate(tl.timeLine_, tl.defLine_);
        simModel->Init(tl.timeLine_, tl.defLine_);
        const auto policies = TrainScriptPolicies(*simModel, tl, entries, scripts, obsDates, config);
        auto expChunk = InitScriptExposureChunk(model, *simModel, tl, scripts, config);

        const size_t nTasks = std::max<size_t>(1, std::min<size_t>(ThreadPool_::GetInstance()->NumThreads() * 2, std::max<size_t>(1, nPaths / 128)));
        const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
        std::vector<PricingDiagPart_> diagParts(
            nTasks, {Vector_<Vector_<double>>(nScripts, Vector_<double>(nObs, 0.0)), Vector_<Vector_<double>>(nScripts, Vector_<double>(nObs, 0.0)),
                     Vector_<Vector_<double>>(nScripts, Vector_<double>(nObs, 0.0)), Vector_<double>(nScripts, 0.0), Vector_<double>(nScripts, 0.0)});
        const auto runRange = [&](size_t begin, size_t end) {
            RunScriptPricingTaskRange(*simModel, tl, entries, policies, config, taskPaths, begin, end, &expChunk, &diagParts);
        };
        if (ShouldUseXvaParallel(nTasks))
            ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
        else
            runRange(0, nTasks);

        return {AggregatePrecomputedExposures(expChunk, config), FinalizeScriptDiagnostics(scripts, obsDates, diagParts, nPaths)};
    }

    ScriptExoticExposureResult_ EvaluateScriptExoticExposure(const Handle_<ModelData_>& model,
                                                             const ScriptExoticSpec_& spec,
                                                             const XvaEvaluationConfig_& config) {
        auto cfgCopy = config;
        cfgCopy.cubeRetention_ = CubeRetentionPolicy_::Value_::FullTradeCube;
        auto port = EvaluatePortfolioWithScriptExoticsXva(model, {spec}, cfgCopy);
        ScriptExoticExposureResult_ out;
        out.xva_ = port.xva_;
        out.diagnostics_ = port.scriptDiagnostics_[0];
        out.exposure_.identity_ = port.xva_.identity_;
        out.exposure_.observationDates_ = port.xva_.observationDates_;
        out.exposure_.tradeIds_ = {spec.tradeId_};
        out.exposure_.nettingSetIds_ = {spec.nettingSetId_};
        out.exposure_.mtm_ = port.xva_.retainedTradeCube_;
        out.exposure_.discountFactors_ = port.xva_.retainedDiscountFactors_;
        return out;
    }
} // namespace Dal::Xva
