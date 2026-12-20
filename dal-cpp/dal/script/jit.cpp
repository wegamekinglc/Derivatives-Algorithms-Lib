#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/model/correlatedblackscholes.hpp>
#include <dal/model/gsr.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::AAD {
    struct GsrJitAccess_ {
        using Model = GSR_<double>;
        using Discount_ = Model::DiscountObservation_;
        using Libor_ = Model::LiborObservation_;
        using Swap_ = Model::SwapObservation_;

        // The passive path and the active pullback must enumerate coefficients in exactly the same order.
        template <class T_, class F_> static void Visit(const GSR_<T_>& model, const F_& bind) {
            const size_t n = model.NumFactors();
            for (size_t i = 0; i < model.steps_.size(); ++i) {
                const auto& step = model.steps_[i];
                if (step.advances_) {
                    bind(step.a_);
                    for (size_t k = 0; k < n; ++k) {
                        bind(step.loading_[k]);
                        bind(step.discountNormals_[k]);
                    }
                    for (size_t k = 0; k < n; ++k)
                        for (size_t j = 0; j <= k; ++j)
                            bind(step.lower_(k, j));
                }
                for (const auto& bond : model.bonds_[i]) {
                    bind(bond.intercept_);
                    for (const auto& loading : bond.loading_)
                        bind(loading);
                }
                for (const auto& request : model.observations_[i]) {
                    if (const auto* f = std::get_if<typename GSR_<T_>::LiborObservation_>(&request))
                        bind(f->scale_);
                    else if (const auto* swap = std::get_if<typename GSR_<T_>::SwapObservation_>(&request))
                        for (const auto& coupon : swap->floating_)
                            bind(coupon.fixing_.scale_);
                }
            }
        }

        static const auto& Steps(const Model& m) { return m.steps_; }
        static const auto& Bonds(const Model& m, size_t i) { return m.bonds_[i]; }
        static const auto& Observations(const Model& m, size_t i) { return m.observations_[i]; }
        static const auto& Discounts(const Model& m, size_t i) { return m.discountBonds_[i]; }
    };
} // namespace Dal::AAD

namespace Dal::Script {
    bool JitAvailable() { return AAD::Jit::Available(); }

    namespace Detail {
        namespace {
            using namespace AAD::Jit;
            using Values_ = std::vector<Scalar_>;

            struct State_ {
                Values_ vars_, stack_;
                std::vector<Values_> vectors_;
                Scalar_ Pop() {
                    Admit(!stack_.empty(), "Missing script operand");
                    const auto value = stack_.back();
                    stack_.pop_back();
                    return value;
                }
            };

            struct Sample_ {
                Values_ spots_;
                Scalar_ numeraire_;
                Values_ observations_, discounts_;
            };

            // ActiveWait can run unrelated AAD tasks. Open the tape only after joining the workers.
            void PullbackRates(const PreparedScript_& prepared,
                               const ModelData_& data,
                               const AADBatchSettings_& settings,
                               const Vector_<>& seeds,
                               Vector_<>* risks) {
                using Model = AAD::GSR_<AAD::Number_>;
                AAD::RecordingScope_ recording;
                ConfigurePassiveConstants(prepared, settings, &recording);
                std::unique_ptr<Model> model;
                if (const auto* basis = dynamic_cast<const GSRBasisModelData_*>(&data))
                    model = std::make_unique<Model>(*basis);
                else if (const auto* multi = dynamic_cast<const MultiFactorGSRModelData_*>(&data))
                    model = std::make_unique<Model>(*multi);
                else if (const auto* single = dynamic_cast<const GSRModelData_*>(&data))
                    model = std::make_unique<Model>(*single);
                else
                    throw Unsupported_{"Unsupported GSR data"};
                model->Allocate(prepared.TimeLine(), prepared.DefLine());
                Admit(model->Parameters().size() == settings.nParams_, "Inconsistent GSR parameters");
                AAD::Rewind(*AAD::Tape());
                for (auto* p : model->Parameters())
                    AAD::PutOnTape(*p);
                recording.StartRecording();
                model->Init(prepared.TimeLine(), prepared.DefLine());
                recording.FinishRecording();
                size_t bound = 0;
                const auto count = seeds.size() - settings.nConstVars_;
                AAD::GsrJitAccess_::Visit(*model, [&](AAD::Number_ coefficient) {
                    Admit(bound < count, "Unexpected GSR coefficient");
                    if (!coefficient.IsPassive())
                        AAD::NativeOperations_::AddSeed(coefficient, seeds[bound]);
                    ++bound;
                });
                Admit(bound == count, "Missing GSR coefficient");
                recording.Reverse();
                size_t index = 0;
                for (const auto* parameter : model->Parameters()) {
                    const double risk = AAD::NativeOperations_::ReadAdjoint(*parameter);
                    Admit(std::isfinite(risk), "Non-finite GSR sensitivity");
                    (*risks)[index++] = risk;
                }
                std::copy(seeds.begin() + bound, seeds.end(), risks->begin() + index);
                recording.Close();
            }

            struct Path_ {
                Graph_ graph_;
                std::vector<Sample_> samples_;

                void BuildRates(const AAD::GSR_<double>& model, const Vector_<>& coefficients, size_t constants) {
                    using Access_ = AAD::GsrJitAccess_;
                    const size_t n = model.NumFactors();
                    graph_.active_ = coefficients.size() + constants;
                    Admit(graph_.Inputs() <= MAX_SLOTS, "GSR coefficient limit");
                    size_t bound = 0;
                    const auto bind = [&](double value) {
                        Admit(bound < coefficients.size() && coefficients[bound] == value, "Inconsistent GSR coefficient order");
                        return graph_.Input(bound++);
                    };
                    const auto zero = graph_.Literal(0.0);
                    Values_ state(n, zero);
                    Scalar_ logNumeraire = zero;
                    size_t random = graph_.active_;
                    const auto& steps = Access_::Steps(model);
                    for (size_t i = 0; i < steps.size(); ++i) {
                        const auto& step = steps[i];
                        if (step.advances_) {
                            auto logDiscount = bind(step.a_);
                            for (size_t k = 0; k < n; ++k) {
                                const auto loading = bind(step.loading_[k]);
                                const auto normal = bind(step.discountNormals_[k]);
                                logDiscount = logDiscount - (loading * state[k] + normal * graph_.Input(random + k));
                            }
                            logNumeraire = logNumeraire - logDiscount;
                            for (size_t k = 0; k < n; ++k)
                                for (size_t j = 0; j <= k; ++j)
                                    state[k] = state[k] + bind(step.lower_(k, j)) * graph_.Input(random + j);
                            random += n;
                        }
                        Sample_ sample{{zero}, AAD::Jit::Exp(logNumeraire), {}, {}};
                        graph_.guards_.denominators_.push_back(sample.numeraire_.slot_);
                        Values_ prices;
                        for (const auto& bond : Access_::Bonds(model, i)) {
                            auto exponent = bind(bond.intercept_);
                            for (size_t j = 0; j < n; ++j)
                                exponent = exponent - bind(bond.loading_[j]) * state[j];
                            prices.push_back(AAD::Jit::Exp(exponent));
                            graph_.guards_.denominators_.push_back(prices.back().slot_);
                        }
                        const auto price = [&](const auto& bond) { return prices.at(bond.index_); };
                        const auto libor = [&](const Access_::Libor_& f) {
                            return (bind(f.scale_) * price(f.start_) / price(f.end_) - 1.0) / f.accrual_;
                        };
                        for (const auto& request : Access_::Observations(model, i)) {
                            if (const auto* df = std::get_if<Access_::Discount_>(&request))
                                sample.observations_.push_back(price(df->end_) / price(df->start_));
                            else if (const auto* f = std::get_if<Access_::Libor_>(&request))
                                sample.observations_.push_back(libor(*f));
                            else {
                                const auto& swap = std::get<Access_::Swap_>(request);
                                auto annuity = zero, floating = zero;
                                for (const auto& c : swap.fixed_)
                                    annuity = annuity + price(c.payment_) * c.accrual_;
                                graph_.guards_.denominators_.push_back(annuity.slot_);
                                for (const auto& c : swap.floating_)
                                    floating = floating + libor(c.fixing_) * c.accrual_ * price(c.payment_);
                                sample.observations_.push_back(floating / annuity);
                            }
                        }
                        for (const auto& bond : Access_::Discounts(model, i))
                            sample.discounts_.push_back(price(bond));
                        samples_.push_back(std::move(sample));
                    }
                    Admit(random == graph_.Inputs() && bound == coefficients.size(), "Inconsistent GSR path dimension");
                }

                Path_(const AADBatchSettings_& settings,
                      const AAD::Model_<double>& model,
                      const ModelData_& data,
                      const Vector_<>& times,
                      const AAD::GSR_<double>* rates,
                      const Vector_<>& inputs)
                    : graph_{settings.nParams_ + settings.nConstVars_, model.SimDim()} {
                    if (rates) {
                        BuildRates(*rates, inputs, settings.nConstVars_);
                        return;
                    }
                    const auto* pair = dynamic_cast<const CorrelatedBSModelData_*>(&data);
                    const bool single = typeid(model) == typeid(AAD::BlackScholes_<double>);
                    Admit(single || (pair && pair->indices_.size() == 2 && typeid(model) == typeid(AAD::CorrelatedBlackScholes_<double>)),
                          "Unsupported JIT model");
                    Admit(settings.nParams_ == (single ? 4U : 7U) && graph_.Inputs() <= MAX_SLOTS && times.size() <= 512,
                          "Unsupported JIT dimensions");
                    const auto rate = graph_.Input(single ? 2 : 6);
                    Values_ initial, logs, vols, drifts;
                    for (size_t i = 0; i < (single ? 1U : 2U); ++i) {
                        initial.push_back(graph_.Input(i * 3));
                        logs.push_back(AAD::Jit::Log(initial.back()));
                        const auto vol = graph_.Input(i * 3 + 1);
                        vols.push_back(vol);
                        drifts.push_back((rate - graph_.Input(single ? 3 : i * 3 + 2)) - vol * 0.5 * vol);
                    }
                    double l00 = 1.0, l10 = 0.0, l11 = 1.0;
                    if (!single) {
                        l00 = std::sqrt(pair->correlations_(0, 0));
                        l10 = pair->correlations_(1, 0) / l00;
                        l11 = std::sqrt(pair->correlations_(1, 1) - l10 * l10);
                    }
                    double previous = 0.0;
                    size_t random = graph_.active_;
                    for (double t : times) {
                        const double dt = t - previous;
                        Admit(dt > 0.0 || (samples_.empty() && t == 0.0), "Unsupported JIT timeline");
                        Sample_ sample{initial, AAD::Jit::Exp(rate * t), {}, {}};
                        if (dt > 0.0) {
                            const auto z = graph_.Input(random++);
                            for (size_t i = 0; i < initial.size(); ++i) {
                                const auto shock = single ? z : i == 0 ? z * l00 : z * l10 + graph_.Input(random++) * l11;
                                logs[i] = logs[i] + (drifts[i] * dt + (vols[i] * std::sqrt(dt)) * shock);
                                sample.spots_[i] = AAD::Jit::Exp(logs[i]);
                                graph_.guards_.spots_.push_back(sample.spots_[i].slot_);
                            }
                        }
                        samples_.push_back(std::move(sample));
                        previous = t;
                    }
                    Admit(random == graph_.Inputs(), "Inconsistent JIT path dimension");
                }
            };

            struct EventProgram_ {
                const PreparedScript_* prepared_;
                const CorrelatedBSModelData_* pair_;
                const AADBatchSettings_& settings_;
                const Vector_<int>& ops_;
                const Vector_<>& constants_;
                Path_* path_;
                const Sample_& sample_;
                Scalar_ zero_, one_;
                Scalar_ payment_, intrinsic_;
                bool exercise_;

                Scalar_ Observation(size_t id) const {
                    Admit(prepared_ != nullptr, "Unbound JIT observation");
                    const auto& request = prepared_->Plan().Request(id);
                    Admit(request.modelSlot_.has_value(), "Historical JIT observation");
                    const auto& sample = path_->samples_.at(request.modelSlot_->sampleId_);
                    if (!sample.observations_.empty())
                        return sample.observations_.at(request.modelSlot_->outputId_);
                    if (!pair_)
                        return sample.spots_[0];
                    const auto& name = request.key_.canonicalIndex_;
                    Admit(name == pair_->indices_[0] || name == pair_->indices_[1], "Unbound equity");
                    return sample.spots_[name == pair_->indices_[1]];
                }

                size_t Branch(size_t pc, State_* state, size_t depth) {
                    Admit(!exercise_ && depth < 16 && state->vectors_.empty(), "Unsupported JIT branch");
                    auto degree = state->Pop();
                    const size_t middle = ops_[pc + 1], end = ops_[pc + 2], count = ops_[pc + 3], vectors = pc + 4 + count;
                    Admit(vectors < middle && middle <= end && end <= ops_.size() && ops_[vectors] == 0, "Unsupported branch layout");
                    auto yes = *state;
                    Lower(vectors + 1, middle, &yes, depth + 1);
                    Lower(middle, end, state, depth + 1);
                    path_->graph_.guards_.degrees_.push_back(degree.slot_);
                    // At 0 and 1 the interpreter executes only the selected arm.
                    degree = Min(one_, Max(zero_, degree));
                    for (size_t k = 0; k < count; ++k) {
                        const auto slot = ops_[pc + 4 + k];
                        auto& value = state->vars_.at(slot);
                        value = degree * yes.vars_.at(slot) + (one_ - degree) * value;
                    }
                    return end;
                }

                void Lower(size_t pc, size_t end, State_* state, size_t depth = 0) {
                    auto& stack = state->stack_;
                    const auto next = [&]() {
                        Admit(pc < end, "Truncated JIT instruction");
                        return ops_[pc++];
                    };
                    const auto scalar = [&]() { return constants_[next()]; };
                    const auto literal = [&]() { return path_->graph_.Literal(scalar()); };
                    while (pc < end) {
                        const int op = next();
                        switch (op) {
                        case Spot:
                            stack.push_back(sample_.spots_[0]);
                            break;
                        case LoadObservation:
                            stack.push_back(Observation(next()));
                            break;
                        case Const:
                            stack.push_back(literal());
                            break;
                        case ConstVar:
                            stack.push_back(path_->graph_.Input(path_->graph_.active_ - settings_.nConstVars_ + next()));
                            break;
                        case Var:
                            stack.push_back(state->vars_.at(next()));
                            break;
                        case Assign:
                            state->vars_.at(next()) = state->Pop();
                            break;
                        case AssignConst: {
                            const auto x = literal();
                            state->vars_.at(next()) = x;
                            break;
                        }
                        case Pays:
                        case PaysConst:
                        case LsmcFuzzyPays:
                        case LsmcFuzzyPaysConst: {
                            const auto amount = (op == Pays || op == LsmcFuzzyPays) ? state->Pop() : literal();
                            const auto slot = next();
                            if (exercise_) {
                                Admit(static_cast<size_t>(slot) == settings_.payoffIndex_, "Unsupported LSMC payment");
                                payment_ = payment_ + amount;
                            } else {
                                auto& value = state->vars_.at(slot);
                                value = value + amount / sample_.numeraire_;
                            }
                            break;
                        }
                        case PaysOn:
                        case PaysOnConst: {
                            Admit(!exercise_ && !sample_.discounts_.empty(), "Unsupported delayed payment");
                            const auto amount = op == PaysOn ? state->Pop() : literal();
                            const auto discount = sample_.discounts_.at(next());
                            auto& value = state->vars_.at(next());
                            value = value + amount * discount / sample_.numeraire_;
                            break;
                        }
                        case LsmcFuzzyExercise:
                            Admit(exercise_ && next() == 0, "Conditional exercise");
                            intrinsic_ = state->Pop();
                            break;
                        case MultiAddConst: {
                            const auto factor = scalar();
                            stack.back() = stack.back() * factor + scalar();
                            break;
                        }
                        case AddConst:
                            stack.back() = stack.back() + scalar();
                            break;
                        case SubConst:
                            stack.back() = stack.back() - scalar();
                            break;
                        case ConstSub:
                            stack.back() = scalar() - stack.back();
                            break;
                        case MultiConst:
                            stack.back() = stack.back() * scalar();
                            break;
                        case DivConst: {
                            const auto divisor = scalar();
                            Admit(divisor != 0.0, "Zero divisor");
                            stack.back() = stack.back() / divisor;
                            break;
                        }
                        case UMinus:
                            stack.back() = zero_ - stack.back();
                            break;
                        case Min2Const:
                            stack.back() = Min(stack.back(), literal());
                            break;
                        case Max2Const:
                            stack.back() = Max(stack.back(), literal());
                            break;
                        case ConstMin2:
                            stack.back() = Min(literal(), stack.back());
                            break;
                        case ConstMax2:
                            stack.back() = Max(literal(), stack.back());
                            break;
                        case Add:
                        case Sub:
                        case Multi:
                        case Div:
                        case FuzzyAnd:
                        case Max2:
                        case Min2: {
                            const auto b = state->Pop();
                            if (op == Div)
                                path_->graph_.guards_.denominators_.push_back(b.slot_);
                            const auto kind = op == Add    ? Op_::ADD
                                              : op == Sub  ? Op_::SUB
                                              : op == Div  ? Op_::DIV
                                              : op == Min2 ? Op_::MIN
                                              : op == Max2 ? Op_::MAX
                                                           : Op_::MUL;
                            stack.back() = Binary(kind, stack.back(), b);
                            break;
                        }
                        case FuzzySub:
                        case FuzzySubConst:
                        case FuzzyConstSub: {
                            Admit(next() == FuzzyComp, "Unsupported JIT comparison");
                            const int strike = next();
                            const double eps = scalar();
                            next();
                            const double width = eps < 0.0 ? settings_.eps_ : eps;
                            Admit(width > 0.0, "Invalid JIT smoothing width");
                            const auto b = op == FuzzySub ? state->Pop() : path_->graph_.Literal(constants_[strike]);
                            const auto diff = op == FuzzyConstSub ? b - stack.back() : stack.back() - b;
                            stack.back() = Min(Max((diff + 0.5 * width) / width, zero_), one_);
                            break;
                        }
                        case FuzzyNot:
                            stack.back() = one_ - stack.back();
                            break;
                        case FuzzyIf:
                            pc = Branch(pc - 1, state, depth);
                            break;
                        case VectorAppend:
                            state->vectors_.at(next()).push_back(state->Pop());
                            break;
                        case VectorReduce: {
                            const auto& values = state->vectors_.at(next());
                            const auto kind = static_cast<NodeVectorReduce_::Kind_>(next());
                            Admit(kind == NodeVectorReduce_::Kind_::Sum || (kind == NodeVectorReduce_::Kind_::Average && !values.empty()),
                                  "Unsupported JIT vector reduction");
                            auto sum = zero_;
                            for (const auto& v : values)
                                sum = sum + v;
                            stack.push_back(kind == NodeVectorReduce_::Kind_::Average ? sum / static_cast<double>(values.size()) : sum);
                            pc += 3;
                            break;
                        }
                        default:
                            throw Unsupported_{"Unsupported script instruction"};
                        }
                    }
                    Admit(pc == end && stack.empty(), "Unbalanced JIT event");
                }
            };

            Scalar_ Blend(Scalar_ spot, Scalar_ h, Scalar_ hold, const ExerciseRegression_& fit, double width) {
                Admit(fit.powers_.empty() && width > 0.0, "Unsupported JIT exercise basis");
                auto& g = *spot.graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                auto continuation = zero;
                if (fit.coefficients_.size() == 1)
                    continuation = g.Literal(fit.coefficients_[0]);
                else if (!fit.coefficients_.empty()) {
                    Admit(fit.sigma_ > 0, "Invalid JIT regression scale");
                    const auto z = (spot - fit.mean_) / fit.sigma_;
                    for (size_t j = fit.coefficients_.size(); j-- > 0;)
                        continuation = continuation * z + fit.coefficients_[j];
                }
                const auto d = Min(Max((h - continuation + 0.5 * width) / width, zero), one) * Min(Max(h / width, zero), one);
                return d * h + (one - d) * hold;
            }

            void Record(const ScriptProduct_& product,
                        const PreparedScript_* prepared,
                        const ModelData_& data,
                        const ScriptCompiled_& program,
                        const AADBatchSettings_& settings,
                        const JitExercise_* exercise,
                        Path_* path) {
                auto& graph = path->graph_;
                const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                State_ state;
                for (const auto value : product.VarValues())
                    state.vars_.push_back(graph.Literal(value));
                state.vectors_.resize(product.VectorValues().size());
                Values_ pays, intrinsics, spots, numeraires;
                const auto* pair = dynamic_cast<const CorrelatedBSModelData_*>(&data);
                for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                    const auto& sample = path->samples_.at(prepared ? prepared->Plan().EventToSample()[i] : i);
                    EventProgram_ event{prepared, pair, settings, program.NodeStreams()[i], program.ConstStreams()[i], path, sample, zero,
                                        one,      zero, zero,     exercise != nullptr};
                    event.Lower(0, event.ops_.size(), &state);
                    if (exercise) {
                        pays.push_back(event.payment_);
                        intrinsics.push_back(event.intrinsic_);
                        spots.push_back(sample.spots_[0]);
                        numeraires.push_back(sample.numeraire_);
                    }
                }
                if (!exercise) {
                    graph.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                    return;
                }
                auto value = zero;
                for (size_t i = pays.size(); i-- > 0;) {
                    if (i + 1 < pays.size())
                        value = value * (numeraires[i] / numeraires[i + 1]);
                    value = value + pays[i];
                    const size_t day = exercise->eventToExercise_[i];
                    if (day != NO_OPERAND)
                        value = Blend(spots[i], intrinsics[i], value, exercise->fits_[day], exercise->widths_[day]);
                }
                graph.root_ = (value / numeraires.front()).slot_;
            }

            void Evaluate(const Path_& path,
                          const Kernel_& kernel,
                          const AAD::Model_<double>& model,
                          const Vector_<>& inputs,
                          const AADBatchSettings_& settings,
                          size_t offset,
                          AADBatchValues_* result) {
                const auto& graph = path.graph_;
                const ChunkPlan_ chunks(settings.nPaths_);
                const size_t capacity = ChunkPartialCapacity(chunks.BatchCount(), (1 + graph.active_) * sizeof(double));
                OrderedChunkResults_<AADBatchValues_> partials(MakeSimulationPartials(capacity, [&] { return AADBatchValues_(graph.active_); }));
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(settings.rsg_, model, settings.useBb_, std::nullopt, settings.normalPrecision_);
                    Vector_<> draws(graph.normals_);
                    // Adjacent chunk results can share cache lines. Publish only the completed sums.
                    Vector_<> risks(graph.active_);
                    std::vector<AAD::Jit::Pack_> space(kernel.workspacePacks_);
                    auto* adjoints = space.data() + kernel.primalPacks_;
                    adjoints[graph.Seed()].fill(1.0);
                    for (size_t i = 0; i < graph.active_; ++i)
                        space[i].fill(inputs[i]);
                    kernel.Prepare(space.data());
                    run([&](const PathBatch_& batch, AADBatchValues_* values, std::unique_ptr<Random_>) {
                        double total = 0.0;
                        std::fill(risks.begin(), risks.end(), 0.0);
                        if (random)
                            random->SkipNormalTo(offset + batch.firstPath_);
                        for (size_t p = 0; p < batch.pathCount_; p += 4) {
                            const size_t lanes = std::min<size_t>(4, batch.pathCount_ - p);
                            for (size_t lane = 0; lane < lanes && random; ++lane) {
                                random->FillNormal(&draws);
                                for (size_t k = 0; k < graph.normals_; ++k)
                                    space[graph.active_ + k][lane] = draws[k];
                            }
                            for (size_t lane = lanes; lane < 4; ++lane)
                                for (size_t k = graph.active_; k < graph.Inputs(); ++k)
                                    space[k][lane] = space[k][0];
                            kernel.run_(space.data());
                            kernel.Validate(space.data(), lanes);
                            for (size_t lane = 0; lane < lanes; ++lane)
                                total += space[kernel.payoff_][lane];
                            for (size_t i = 0; i < graph.active_; ++i) {
                                double sum = risks[i];
                                for (size_t lane = 0; lane < lanes; ++lane)
                                    sum += adjoints[i][lane];
                                risks[i] = sum;
                            }
                        }
                        values->aggregated_ = total;
                        for (size_t i = 0; i < graph.active_; ++i) {
                            Admit(std::isfinite(risks[i]), "Non-finite JIT adjoint");
                            values->risks_[i] = risks[i] / static_cast<double>(settings.nPaths_);
                        }
                    });
                };
                RunChunkWorkers(ThreadPool_::GetInstance(), chunks, &partials, nullptr, worker, [&](const auto& partial) {
                    result->aggregated_ += partial.aggregated_;
                    for (size_t i = 0; i < graph.active_; ++i)
                        result->risks_[i] += partial.risks_[i];
                });
            }
        } // namespace

        bool TryJit(const ScriptProduct_& product,
                    const PreparedScript_* prepared,
                    const AAD::Model_<double>& model,
                    const ModelData_& data,
                    const ScriptCompiled_* program,
                    const AADBatchSettings_& settings,
                    SimResults_* result,
                    const JitExercise_* exercise) {
            using namespace AAD::Jit;
            try {
                Admit(JitAvailable(), "Native JIT unavailable");
                Admit(program != nullptr, "Tree evaluation");
                // The raw API shares its exact reduction order with direct batch collectors.
                Admit(prepared != nullptr, "Raw script collector order");
                Admit(!AAD::ProfilingActive() && !AAD::HasCallerRecording() && !AAD::Tape()->multi_, "Native recording context");
                Admit(settings.rsg_ != "irn", "Unsupported JIT settings");
                Admit(product.PastEvents().empty(), "Historical replay");
                if (exercise) {
                    const auto& s = prepared->Simulation();
                    Admit(!s.lsmcRqmcReplicates_ && !s.lsmcTrainingMemoryMb_ && s.rsg_ == "sobol" && prepared->Plan().RegressionFeatures().empty() &&
                              typeid(model) == typeid(AAD::BlackScholes_<double>),
                          "Unsupported LSMC policy");
                }
                const auto start = std::chrono::steady_clock::now();
                const auto& times = prepared ? prepared->TimeLine() : product.TimeLine();
                Vector_<> inputs;
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&model);
                if (rates) {
                    Admit(times.size() <= 512, "Unsupported GSR timeline");
                    AAD::GsrJitAccess_::Visit(*rates, [&](double x) {
                        Admit(inputs.size() < MAX_SLOTS, "GSR coefficient limit");
                        inputs.push_back(x);
                    });
                }
                Path_ path(settings, model, data, times, rates, inputs);
                Record(product, prepared, data, *program, settings, exercise, &path);
                const auto& graph = path.graph_;
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(settings.nPaths_).BatchCount());
                const auto code = Compile(graph);
                const auto bytes = code.workspacePacks_ * sizeof(AAD::Jit::Pack_) + graph.active_ * sizeof(double);
                Admit(bytes * workers <= 64 * 1024 * 1024, "JIT worker memory limit");
                const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                if (!rates) {
                    inputs.reserve(graph.active_);
                    for (const auto* parameter : model.Parameters())
                        inputs.push_back(*parameter);
                }
                for (const auto value : product.ConstVarValues())
                    inputs.push_back(value);
                Admit(inputs.size() == graph.active_, "Inconsistent JIT input count");
                AADBatchValues_ totals(graph.active_);
                Evaluate(path, code, model, inputs, settings, exercise ? exercise->offset_ : 0, &totals);
                result->aggregated_ = totals.aggregated_;
                if (rates)
                    PullbackRates(*prepared, data, settings, totals.risks_, &result->risks_);
                else
                    result->risks_ = std::move(totals.risks_);
                result->aad_ = {"JIT", "", code.codeBytes_, bytes, elapsed, code.cacheHit_};
                return true;
            } catch (const Unsupported_& unsupported) {
                // A runtime guard can trip after earlier chunks have been reduced.
                result->aggregated_ = 0.0;
                std::fill(result->risks_.begin(), result->risks_.end(), 0.0);
                result->aad_.fallback_ = unsupported.reason_;
                result->aad_.engine_ = ResolveSweep(false, 1) ? "JIT" : "AADET";
                return false;
            }
        }
    } // namespace Detail
} // namespace Dal::Script
