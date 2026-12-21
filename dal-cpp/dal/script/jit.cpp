#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/random/sobolbatch_internal.hpp>
#include <dal/model/correlatedblackscholes.hpp>
#include <dal/model/gsr.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/detail/jittraining.hpp>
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
                VisitObservations(model, i, bind);
            }
        }

        template <class T_, class F_> static void VisitObservations(const GSR_<T_>& model, size_t i, const F_& bind) {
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

                using Access_ = AAD::GsrJitAccess_;

                template <class F_> Values_ BondPrices(const AAD::GSR_<double>& model, size_t i, const Values_& state, const F_& bind) {
                    Values_ prices;
                    for (const auto& bond : Access_::Bonds(model, i)) {
                        auto exponent = bind(bond.intercept_);
                        for (size_t j = 0; j < state.size(); ++j)
                            exponent = exponent - bind(bond.loading_[j]) * state[j];
                        prices.push_back(AAD::Jit::Exp(exponent));
                        graph_.guards_.denominators_.push_back(prices.back().slot_);
                    }
                    return prices;
                }

                template <class F_>
                void Observe(const AAD::GSR_<double>& model, size_t i, const Values_& prices, Scalar_ zero, const F_& bind, Sample_* sample) {
                    const auto price = [&](const auto& bond) { return prices.at(bond.index_); };
                    const auto libor = [&](const Access_::Libor_& f) {
                        return (bind(f.scale_) * price(f.start_) / price(f.end_) - 1.0) / f.accrual_;
                    };
                    for (const auto& request : Access_::Observations(model, i)) {
                        if (const auto* df = std::get_if<Access_::Discount_>(&request))
                            sample->observations_.push_back(price(df->end_) / price(df->start_));
                        else if (const auto* f = std::get_if<Access_::Libor_>(&request))
                            sample->observations_.push_back(libor(*f));
                        else {
                            const auto& swap = std::get<Access_::Swap_>(request);
                            auto annuity = zero, floating = zero;
                            for (const auto& c : swap.fixed_)
                                annuity = annuity + price(c.payment_) * c.accrual_;
                            graph_.guards_.denominators_.push_back(annuity.slot_);
                            for (const auto& c : swap.floating_)
                                floating = floating + libor(c.fixing_) * c.accrual_ * price(c.payment_);
                            sample->observations_.push_back(floating / annuity);
                        }
                    }
                    for (const auto& bond : Access_::Discounts(model, i))
                        sample->discounts_.push_back(price(bond));
                }

                void BuildRates(const AAD::GSR_<double>& model, const Vector_<>& coefficients, size_t constants) {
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
                        const auto prices = BondPrices(model, i, state, bind);
                        Observe(model, i, prices, zero, bind, &sample);
                        samples_.push_back(std::move(sample));
                    }
                    Admit(random == graph_.Inputs() && bound == coefficients.size(), "Inconsistent GSR path dimension");
                }

                struct Equity_ {
                    Values_ initial_, logs_, vols_, drifts_;
                };

                Equity_ EquityInputs(size_t assets, bool single, Scalar_ rate) {
                    Equity_ values;
                    for (size_t i = 0; i < assets; ++i) {
                        values.initial_.push_back(graph_.Input(i * 3));
                        values.logs_.push_back(AAD::Jit::Log(values.initial_.back()));
                        const auto vol = graph_.Input(i * 3 + 1);
                        values.vols_.push_back(vol);
                        values.drifts_.push_back((rate - graph_.Input(single ? 3 : i * 3 + 2)) - vol * 0.5 * vol);
                    }
                    return values;
                }

                static Matrix_<> FactorCorrelations(const Matrix_<>& correlations) {
                    const int n = correlations.Rows();
                    Admit(n >= 2 && correlations.Cols() == n, "Unsupported correlation matrix");
                    Matrix_<> lower(n, n, 0.0);
                    for (int i = 0; i < n; ++i) {
                        for (int j = 0; j <= i; ++j) {
                            double sum = correlations(i, j);
                            for (int k = 0; k < j; ++k)
                                sum -= lower(i, k) * lower(j, k);
                            if (i == j) {
                                Admit(std::isfinite(sum) && sum > 1e-14, "Invalid correlation matrix");
                                lower(i, j) = std::sqrt(sum);
                            } else
                                lower(i, j) = sum / lower(j, j);
                        }
                    }
                    return lower;
                }

                static Scalar_ CorrelatedDraw(size_t asset, const Values_& z, const Matrix_<>& lower) {
                    Scalar_ shock = z[0] * lower(static_cast<int>(asset), 0);
                    for (size_t j = 1; j <= asset; ++j) {
                        const double entry = lower(static_cast<int>(asset), static_cast<int>(j));
                        if (entry != 0.0)
                            shock = shock + z[j] * entry;
                    }
                    return shock;
                }

                void AdvanceEquityStep(double dt, bool single, const Matrix_<>& lower, const Values_& z, Equity_* values, Sample_* sample) {
                    const double sqrtDt = std::sqrt(dt);
                    for (size_t i = 0; i < values->initial_.size(); ++i) {
                        const auto shock = single ? z[0] : CorrelatedDraw(i, z, lower);
                        values->logs_[i] = values->logs_[i] + (values->drifts_[i] * dt + (values->vols_[i] * sqrtDt) * shock);
                        sample->spots_[i] = AAD::Jit::Exp(values->logs_[i]);
                        graph_.guards_.spots_.push_back(sample->spots_[i].slot_);
                    }
                }

                void BuildEquity(const Vector_<>& times, const CorrelatedBSModelData_* correlated, Scalar_ rate) {
                    const bool single = correlated == nullptr;
                    const size_t assets = single ? 1U : correlated->indices_.size();
                    auto values = EquityInputs(assets, single, rate);
                    const Matrix_<> lower = single ? Matrix_<>() : FactorCorrelations(correlated->correlations_);
                    double previous = 0.0;
                    size_t random = graph_.active_;
                    for (double t : times) {
                        const double dt = t - previous;
                        Admit(ValidTime(t, dt), "Unsupported JIT timeline");
                        Sample_ sample{values.initial_, AAD::Jit::Exp(rate * t), {}, {}};
                        if (dt > 0.0) {
                            Values_ z;
                            z.reserve(assets);
                            for (size_t k = 0; k < assets; ++k)
                                z.push_back(graph_.Input(random++));
                            AdvanceEquityStep(dt, single, lower, z, &values, &sample);
                        }
                        samples_.push_back(std::move(sample));
                        previous = t;
                    }
                    Admit(random == graph_.Inputs(), "Inconsistent JIT path dimension");
                }

                bool ValidTime(double t, double dt) const { return dt > 0.0 || (samples_.empty() && t == 0.0); }

                static bool SupportedCorrelated(const AAD::Model_<double>& model, const CorrelatedBSModelData_* correlated) {
                    return correlated && correlated->indices_.size() >= 2 && typeid(model) == typeid(AAD::CorrelatedBlackScholes_<double>);
                }

                void
                BuildEquityPath(const AADBatchSettings_& settings, const AAD::Model_<double>& model, const ModelData_* data, const Vector_<>& times) {
                    const auto* correlated = data ? dynamic_cast<const CorrelatedBSModelData_*>(data) : nullptr;
                    const bool single = typeid(model) == typeid(AAD::BlackScholes_<double>);
                    Admit(single || SupportedCorrelated(model, correlated), "Unsupported JIT model");
                    const size_t assets = single ? 1U : correlated->indices_.size();
                    Admit(settings.nParams_ == 3 * assets + 1 && graph_.Inputs() <= MAX_SLOTS && times.size() <= 512, "Unsupported JIT dimensions");
                    BuildEquity(times, single ? nullptr : correlated, graph_.Input(single ? 2 : 3 * assets));
                }

                Path_(const AADBatchSettings_& settings,
                      const AAD::Model_<double>& model,
                      const ModelData_* data,
                      const Vector_<>& times,
                      const AAD::GSR_<double>* rates,
                      const Vector_<>& inputs)
                    : graph_{settings.nParams_ + settings.nConstVars_, model.SimDim()} {
                    if (rates)
                        BuildRates(*rates, inputs, settings.nConstVars_);
                    else
                        BuildEquityPath(settings, model, data, times);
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
                    const auto it = std::find(pair_->indices_.begin(), pair_->indices_.end(), name);
                    Admit(it != pair_->indices_.end(), "Unbound equity");
                    return sample.spots_[static_cast<size_t>(it - pair_->indices_.begin())];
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

                struct Cursor_ {
                    EventProgram_& event_;
                    size_t pc_, end_;

                    int Next() {
                        Admit(pc_ < end_, "Truncated JIT instruction");
                        return event_.ops_[pc_++];
                    }
                    double Scalar() { return event_.constants_[Next()]; }
                    Scalar_ Literal() { return event_.path_->graph_.Literal(Scalar()); }
                };

                bool LoadOrAssign(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case Spot:
                        stack.push_back(sample_.spots_[0]);
                        return true;
                    case LoadObservation:
                        stack.push_back(Observation(cursor->Next()));
                        return true;
                    case Const:
                        stack.push_back(cursor->Literal());
                        return true;
                    case ConstVar:
                        stack.push_back(path_->graph_.Input(path_->graph_.active_ - settings_.nConstVars_ + cursor->Next()));
                        return true;
                    case Var:
                        stack.push_back(state->vars_.at(cursor->Next()));
                        return true;
                    case Assign:
                        state->vars_.at(cursor->Next()) = state->Pop();
                        return true;
                    case AssignConst: {
                        const auto x = cursor->Literal();
                        state->vars_.at(cursor->Next()) = x;
                        return true;
                    }
                    default:
                        return false;
                    }
                }

                static bool IsPopPay(int op) { return op == Pays || op == LsmcPays || op == LsmcFuzzyPays; }
                static bool IsConstPay(int op) { return op == PaysConst || op == LsmcPaysConst || op == LsmcFuzzyPaysConst; }

                bool Pay(int op, Cursor_* cursor, State_* state) {
                    const bool pop = IsPopPay(op);
                    if (!pop && !IsConstPay(op))
                        return false;
                    const auto amount = pop ? state->Pop() : cursor->Literal();
                    const auto slot = cursor->Next();
                    if (exercise_) {
                        Admit(static_cast<size_t>(slot) == settings_.payoffIndex_, "Unsupported LSMC payment");
                        payment_ = payment_ + amount;
                    }
                    auto& value = state->vars_.at(slot);
                    value = value + amount / sample_.numeraire_;
                    return true;
                }

                bool ExerciseOrDelay(int op, Cursor_* cursor, State_* state) {
                    switch (op) {
                    case PaysOn:
                    case PaysOnConst: {
                        Admit(!exercise_ && !sample_.discounts_.empty(), "Unsupported delayed payment");
                        const auto amount = op == PaysOn ? state->Pop() : cursor->Literal();
                        const auto discount = sample_.discounts_.at(cursor->Next());
                        auto& value = state->vars_.at(cursor->Next());
                        value = value + amount * discount / sample_.numeraire_;
                        return true;
                    }
                    case LsmcExercise:
                    case LsmcFuzzyExercise:
                        Admit(exercise_ && cursor->Next() == 0, "Conditional exercise");
                        intrinsic_ = state->Pop();
                        return true;
                    default:
                        return false;
                    }
                }

                bool Arithmetic(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case MultiAddConst: {
                        const auto factor = cursor->Scalar();
                        stack.back() = stack.back() * factor + cursor->Scalar();
                        return true;
                    }
                    case AddConst:
                        stack.back() = stack.back() + cursor->Scalar();
                        return true;
                    case SubConst:
                        stack.back() = stack.back() - cursor->Scalar();
                        return true;
                    case ConstSub:
                        stack.back() = cursor->Scalar() - stack.back();
                        return true;
                    case MultiConst:
                        stack.back() = stack.back() * cursor->Scalar();
                        return true;
                    case DivConst: {
                        const auto divisor = cursor->Scalar();
                        Admit(divisor != 0.0, "Zero divisor");
                        stack.back() = stack.back() / divisor;
                        return true;
                    }
                    default:
                        return false;
                    }
                }

                bool MathOp(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case ConstDiv:
                        path_->graph_.guards_.denominators_.push_back(stack.back().slot_);
                        stack.back() = cursor->Literal() / stack.back();
                        return true;
                    case PowConst:
                        stack.back() = Binary(Op_::POW, stack.back(), cursor->Literal());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case ConstPow:
                        stack.back() = Binary(Op_::POW, cursor->Literal(), stack.back());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case Sqrt:
                        stack.back() = Unary(Op_::SQRT, stack.back());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case Log:
                        stack.back() = Unary(Op_::LOG, stack.back());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case Exp:
                        stack.back() = Unary(Op_::EXP, stack.back());
                        return true;
                    default:
                        return false;
                    }
                }

                bool ExtremaAndNegation(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case UMinus:
                        stack.back() = zero_ - stack.back();
                        return true;
                    case Min2Const:
                        stack.back() = Min(stack.back(), cursor->Literal());
                        return true;
                    case Max2Const:
                        stack.back() = Max(stack.back(), cursor->Literal());
                        return true;
                    case ConstMin2:
                        stack.back() = Min(cursor->Literal(), stack.back());
                        return true;
                    case ConstMax2:
                        stack.back() = Max(cursor->Literal(), stack.back());
                        return true;
                    case FuzzyNot:
                        stack.back() = one_ - stack.back();
                        return true;
                    default:
                        return false;
                    }
                }

                static Op_ BinaryOp(int op) {
                    switch (op) {
                    case Add:
                        return Op_::ADD;
                    case Sub:
                        return Op_::SUB;
                    case Div:
                        return Op_::DIV;
                    case Min2:
                        return Op_::MIN;
                    case Max2:
                        return Op_::MAX;
                    case Multi:
                    case FuzzyAnd:
                        return Op_::MUL;
                    default:
                        throw Unsupported_{"Unsupported script instruction"};
                    }
                }

                void Combine(int op, State_* state) {
                    const auto kind = op == Pow ? Op_::POW : BinaryOp(op);
                    const auto b = state->Pop();
                    if (kind == Op_::DIV)
                        path_->graph_.guards_.denominators_.push_back(b.slot_);
                    auto& a = state->stack_.back();
                    a = Binary(kind, a, b);
                    if (kind == Op_::POW)
                        path_->graph_.guards_.spots_.push_back(a.slot_);
                }

                void Compare(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    Admit(cursor->Next() == FuzzyComp, "Unsupported JIT comparison");
                    const int strike = cursor->Next();
                    const double eps = cursor->Scalar();
                    cursor->Next();
                    const double width = eps < 0.0 ? settings_.eps_ : eps;
                    Admit(width > 0.0, "Invalid JIT smoothing width");
                    const auto b = op == FuzzySub ? state->Pop() : path_->graph_.Literal(constants_[strike]);
                    const auto diff = op == FuzzyConstSub ? b - stack.back() : stack.back() - b;
                    stack.back() = Min(Max((diff + 0.5 * width) / width, zero_), one_);
                }

                Scalar_ ReduceVector(NodeVectorReduce_::Kind_ kind, const Values_& values) const {
                    if (kind == NodeVectorReduce_::Kind_::Sum || kind == NodeVectorReduce_::Kind_::Average) {
                        Admit(kind == NodeVectorReduce_::Kind_::Sum || !values.empty(), "Empty JIT vector average");
                        auto sum = zero_;
                        for (const auto& v : values)
                            sum = sum + v;
                        return kind == NodeVectorReduce_::Kind_::Average ? sum / static_cast<double>(values.size()) : sum;
                    }
                    Admit(!values.empty(), "Empty JIT vector extremum");
                    auto acc = values.front();
                    for (size_t i = 1; i < values.size(); ++i)
                        acc = kind == NodeVectorReduce_::Kind_::Minimum ? Min(acc, values[i]) : Max(acc, values[i]);
                    return acc;
                }

                bool VectorOperation(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case VectorAppend:
                        state->vectors_.at(cursor->Next()).push_back(state->Pop());
                        return true;
                    case VectorReduce: {
                        const auto& values = state->vectors_.at(cursor->Next());
                        const auto kind = static_cast<NodeVectorReduce_::Kind_>(cursor->Next());
                        stack.push_back(ReduceVector(kind, values));
                        cursor->pc_ += 3;
                        return true;
                    }
                    default:
                        return false;
                    }
                }

                void Lower(size_t pc, size_t end, State_* state, size_t depth = 0) {
                    Cursor_ cursor{*this, pc, end};
                    while (cursor.pc_ < end) {
                        const int op = cursor.Next();
                        if (LoadOrAssign(op, &cursor, state) || Arithmetic(op, &cursor, state) || MathOp(op, &cursor, state) ||
                            ExtremaAndNegation(op, &cursor, state))
                            continue;
                        LowerControl(op, &cursor, state, depth);
                    }
                    Admit(cursor.pc_ == end && state->stack_.empty(), "Unbalanced JIT event");
                }

                void LowerControl(int op, Cursor_* cursor, State_* state, size_t depth) {
                    if (Pay(op, cursor, state) || ExerciseOrDelay(op, cursor, state) || VectorOperation(op, cursor, state))
                        return;
                    switch (op) {
                    case FuzzyIf:
                        cursor->pc_ = Branch(cursor->pc_ - 1, state, depth);
                        break;
                    case FuzzySub:
                    case FuzzySubConst:
                    case FuzzyConstSub:
                        Compare(op, cursor, state);
                        break;
                    default:
                        Combine(op, state);
                    }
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

            Scalar_ ExerciseValue(const JitExercise_& exercise,
                                  const Values_& pays,
                                  const Values_& intrinsics,
                                  const Values_& spots,
                                  const Values_& numeraires,
                                  Scalar_ zero) {
                auto value = zero;
                for (size_t i = pays.size(); i-- > 0;) {
                    if (i + 1 < pays.size())
                        value = value * (numeraires[i] / numeraires[i + 1]);
                    value = value + pays[i];
                    const size_t day = exercise.eventToExercise_[i];
                    if (day != NO_OPERAND)
                        value = Blend(spots[i], intrinsics[i], value, exercise.fits_[day], exercise.widths_[day]);
                }
                return value / numeraires.front();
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
                graph.root_ = ExerciseValue(*exercise, pays, intrinsics, spots, numeraires, zero).slot_;
            }

            size_t MaxTilePacks(size_t normals) { return normals ? std::clamp<size_t>(256 / normals, 4, 64) : 64; }

            FORCE_INLINE void FillNormalTile(size_t normals, size_t tilePacks, Random_* random, Vector_<>* draws, AAD::Jit::Pack_* buf) {
                if (!random || normals == 0)
                    return;
                if (Dal::Detail::TryFillSobolNormalPacks(random, buf->data(), tilePacks))
                    return;
                for (size_t pack = 0; pack < tilePacks; ++pack) {
                    auto* dst = buf + pack * normals;
                    for (size_t lane = 0; lane < 4; ++lane) {
                        random->FillNormal(draws);
                        for (size_t k = 0; k < normals; ++k)
                            dst[k][lane] = (*draws)[k];
                    }
                }
            }

            FORCE_INLINE void FillTailPack(size_t normals, size_t lanes, Random_* random, Vector_<>* draws, AAD::Jit::Pack_* dst) {
                if (!random || normals == 0)
                    return;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    random->FillNormal(draws);
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = (*draws)[k];
                }
                for (size_t lane = lanes; lane < 4; ++lane)
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = dst[k][0];
            }

            FORCE_INLINE void SumLanes(size_t count, size_t lanes, const AAD::Jit::Pack_* adjoints, Vector_<>* risks) {
                for (size_t i = 0; i < count; ++i) {
                    double sum = (*risks)[i];
                    for (size_t lane = 0; lane < lanes; ++lane)
                        sum += adjoints[i][lane];
                    (*risks)[i] = sum;
                }
            }

            void Evaluate(const Path_& path,
                          const Kernel_& kernel,
                          const AAD::Model_<double>& model,
                          const Vector_<>& inputs,
                          const AADBatchSettings_& settings,
                          size_t offset,
                          AADBatchValues_* result) {
                const auto& graph = path.graph_;
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(settings.nPaths_);
                const size_t capacity = ChunkPartialCapacity(chunks.BatchCount(), (1 + graph.active_) * sizeof(double));
                OrderedChunkResults_<AADBatchValues_> partials(MakeSimulationPartials(capacity, [&] { return AADBatchValues_(graph.active_); }));
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(settings.rsg_, model, settings.useBb_, std::nullopt, settings.normalPrecision_);
                    Vector_<> draws(graph.normals_);
                    // Adjacent chunk results can share cache lines. Publish only the completed sums.
                    Vector_<> risks(graph.active_);
                    std::vector<AAD::Jit::Pack_> space(kernel.workspacePacks_);
                    std::vector<AAD::Jit::Pack_> normalsBuf(maxTilePacks * std::max<size_t>(1, graph.normals_));
                    auto* adjoints = space.data() + kernel.primalPacks_;
                    // Keep the unit seed in adjoints[active_] while adjoints[0..active_-1] accumulate across packs.
                    adjoints[graph.active_].fill(1.0);
                    for (size_t i = 0; i < graph.active_; ++i)
                        space[i].fill(inputs[i]);
                    kernel.Prepare(space.data());
                    run([&](const PathBatch_& batch, AADBatchValues_* values, std::unique_ptr<Random_>) {
                        double total = 0.0;
                        std::fill(risks.begin(), risks.end(), 0.0);
                        if (random)
                            random->SkipNormalTo(offset + batch.firstPath_);
                        const size_t fullPacks = batch.pathCount_ / 4;
                        if (fullPacks > 0) {
                            for (size_t i = 0; i < graph.active_; ++i)
                                adjoints[i].fill(0.0);
                            AAD::Jit::Pack_ payoffAcc{};
                            payoffAcc.fill(0.0);
                            for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                                const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                                FillNormalTile(graph.normals_, tilePacks, random.get(), &draws, normalsBuf.data());
                                const size_t failed = kernel.runBatch_(space.data(), normalsBuf.data(), tilePacks, &payoffAcc);
                                if (failed) {
                                    kernel.Validate(space.data(), 4);
                                    throw Unsupported_{"Invalid JIT batch"};
                                }
                            }
                            for (size_t lane = 0; lane < 4; ++lane)
                                total += payoffAcc[lane];
                            SumLanes(graph.active_, 4, adjoints, &risks);
                        }
                        const size_t tail = batch.pathCount_ % 4;
                        if (tail > 0) {
                            for (size_t i = 0; i < graph.active_; ++i)
                                adjoints[i].fill(0.0);
                            AAD::Jit::Pack_ tailPayoff{};
                            tailPayoff.fill(0.0);
                            FillTailPack(graph.normals_, tail, random.get(), &draws, normalsBuf.data());
                            const size_t failed = kernel.runBatch_(space.data(), normalsBuf.data(), 1, &tailPayoff);
                            if (failed) {
                                kernel.Validate(space.data(), tail);
                                throw Unsupported_{"Invalid JIT tail"};
                            }
                            for (size_t lane = 0; lane < tail; ++lane)
                                total += tailPayoff[lane];
                            SumLanes(graph.active_, tail, adjoints, &risks);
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

            bool SupportsExercise(const PreparedScript_& prepared, const AAD::Model_<double>& model) {
                const auto& s = prepared.Simulation();
                return !s.lsmcRqmcReplicates_ && !s.lsmcTrainingMemoryMb_ && s.rsg_ == "sobol" && prepared.Plan().RegressionFeatures().empty() &&
                       typeid(model) == typeid(AAD::BlackScholes_<double>);
            }

            Vector_<> BindCoefficients(const AAD::GSR_<double>* rates, size_t dates) {
                Vector_<> inputs;
                if (rates) {
                    Admit(dates <= 512, "Unsupported GSR timeline");
                    AAD::GsrJitAccess_::Visit(*rates, [&](double x) {
                        Admit(inputs.size() < MAX_SLOTS, "GSR coefficient limit");
                        inputs.push_back(x);
                    });
                }
                return inputs;
            }

            void CheckPath(const ScriptProduct_& product,
                           const PreparedScript_* prepared,
                           const AAD::Model_<double>& model,
                           const ScriptCompiled_* program,
                           const AADBatchSettings_& settings,
                           const JitExercise_* exercise) {
                Admit(JitAvailable(), "Native JIT unavailable");
                Admit(program != nullptr, "Tree evaluation");
                // The raw API shares its exact reduction order with direct batch collectors.
                Admit(prepared != nullptr, "Raw script collector order");
                Admit(!AAD::ProfilingActive() && !AAD::HasCallerRecording() && !AAD::Tape()->multi_, "Native recording context");
                Admit(settings.rsg_ != "irn", "Unsupported JIT settings");
                Admit(product.PastEvents().empty(), "Historical replay");
                if (exercise)
                    Admit(SupportsExercise(*prepared, model), "Unsupported LSMC policy");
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
                CheckPath(product, prepared, model, program, settings, exercise);
                const auto start = std::chrono::steady_clock::now();
                const auto& times = prepared->TimeLine();
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&model);
                auto inputs = BindCoefficients(rates, times.size());
                Path_ path(settings, model, &data, times, rates, inputs);
                Record(product, prepared, data, *program, settings, exercise, &path);
                const auto& graph = path.graph_;
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(settings.nPaths_).BatchCount());
                const auto code = Compile(graph);
                const auto bytes =
                    (code.workspacePacks_ + MaxTilePacks(graph.normals_) * graph.normals_) * sizeof(AAD::Jit::Pack_) + graph.active_ * sizeof(double);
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

        namespace {
            size_t ResolveTrainingRegressor(const JitLsmcTrainingRequest_& req) {
                const String_& name = req.prepared_.Plan().RegressionIndexName();
                if (typeid(req.model_) == typeid(AAD::BlackScholes_<double>))
                    return 0;
                const auto* correlated = req.modelData_ ? dynamic_cast<const CorrelatedBSModelData_*>(req.modelData_) : nullptr;
                Admit(Path_::SupportedCorrelated(req.model_, correlated), "Unsupported LSMC training model");
                if (name.empty())
                    return 0;
                const auto it = std::find(correlated->indices_.begin(), correlated->indices_.end(), name);
                Admit(it != correlated->indices_.end(), "Unbound LSMC regressor");
                return static_cast<size_t>(it - correlated->indices_.begin());
            }

            void CheckTrainingRequest(const JitLsmcTrainingRequest_& req) {
                Admit(JitAvailable(), "Native JIT unavailable");
                Admit(req.compiled_ != nullptr, "Tree evaluation");
                Admit(!req.anyConditional_, "Conditional LSMC exercise");
                Admit(req.prepared_.Product().PastEvents().empty(), "Historical LSMC training");
                Admit(req.prepared_.Plan().RegressionFeatures().empty(), "Multivariate LSMC features");
                Admit(req.prepared_.Simulation().rsg_ != "irn", "Unsupported JIT RNG");
                Admit(req.model_.NumeraireIsDeterministic(), "Stochastic numeraire training");
                Admit(req.exerciseDayCount_ > 0, "No LSMC exercise days");
            }

            void AppendGraphOutputs(Graph_* graph, const Values_& values) {
                for (const auto& value : values)
                    graph->AddOutput(value.slot_);
            }

            void RecordLsmcTraining(const JitLsmcTrainingRequest_& req, const AADBatchSettings_& settings, size_t regAsset, Path_* path) {
                auto& graph = path->graph_;
                const auto& product = req.prepared_.Product();
                const auto& program = *req.compiled_;
                const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                State_ state;
                for (const auto value : product.VarValues())
                    state.vars_.push_back(graph.Literal(value));
                state.vectors_.resize(product.VectorValues().size());
                Values_ pays(req.paysEventIds_.size(), zero);
                Values_ xs(req.exerciseDayCount_, zero);
                Values_ hs(req.exerciseDayCount_, zero);
                const auto* correlated = req.modelData_ ? dynamic_cast<const CorrelatedBSModelData_*>(req.modelData_) : nullptr;
                for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                    const auto& sample = path->samples_.at(req.prepared_.Plan().EventToSample()[i]);
                    EventProgram_ event{
                        &req.prepared_, correlated, settings, program.NodeStreams()[i], program.ConstStreams()[i], path, sample, zero, one,
                        zero,           zero,       true};
                    event.Lower(0, event.ops_.size(), &state);
                    if (req.eventToPays_[i] != NO_OPERAND)
                        pays[req.eventToPays_[i]] = event.payment_;
                    const size_t day = req.eventToExercise_[i];
                    if (day != NO_OPERAND) {
                        xs[day] = sample.spots_.at(regAsset);
                        hs[day] = event.intrinsic_;
                    }
                }
                AppendGraphOutputs(&graph, pays);
                AppendGraphOutputs(&graph, xs);
                AppendGraphOutputs(&graph, hs);
            }

            FORCE_INLINE void FillTrainingTile(size_t normals,
                                               size_t tilePacks,
                                               size_t firstPath,
                                               Random_* random,
                                               TrainingGaussians_* gaussians,
                                               size_t gaussianOffset,
                                               Vector_<>* draws,
                                               AAD::Jit::Pack_* buf) {
                if (normals == 0)
                    return;
                if (!gaussians) {
                    FillNormalTile(normals, tilePacks, random, draws, buf);
                    return;
                }
                for (size_t pack = 0; pack < tilePacks; ++pack) {
                    auto* dst = buf + pack * normals;
                    for (size_t lane = 0; lane < 4; ++lane) {
                        gaussians->FillNormal(random, gaussianOffset + firstPath + pack * 4 + lane, draws);
                        for (size_t k = 0; k < normals; ++k)
                            dst[k][lane] = (*draws)[k];
                    }
                }
            }

            FORCE_INLINE void FillTrainingTail(size_t normals,
                                               size_t lanes,
                                               size_t firstPath,
                                               Random_* random,
                                               TrainingGaussians_* gaussians,
                                               size_t gaussianOffset,
                                               Vector_<>* draws,
                                               AAD::Jit::Pack_* dst) {
                if (normals == 0)
                    return;
                if (!gaussians) {
                    FillTailPack(normals, lanes, random, draws, dst);
                    return;
                }
                for (size_t lane = 0; lane < lanes; ++lane) {
                    gaussians->FillNormal(random, gaussianOffset + firstPath + lane, draws);
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = (*draws)[k];
                }
                for (size_t lane = lanes; lane < 4; ++lane)
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = dst[k][0];
            }

            FORCE_INLINE bool StoreOutputRow(const AAD::Jit::Pack_& pack, size_t lanes, double* dst) {
                for (size_t lane = 0; lane < lanes; ++lane) {
                    const double v = pack[lane];
                    if (!std::isfinite(v))
                        return false;
                    dst[lane] = v;
                }
                return true;
            }

            FORCE_INLINE bool ScatterTrainingOutputs(
                const JitLsmcTrainingRequest_& req, const AAD::Jit::Pack_* outBuf, size_t packs, size_t basePath, size_t lastLanes) {
                const size_t nPays = req.paysEventIds_.size();
                const size_t nDays = req.exerciseDayCount_;
                const size_t outCount = nPays + 2 * nDays;
                for (size_t pack = 0; pack < packs; ++pack) {
                    const size_t lanes = pack + 1 == packs ? lastLanes : 4;
                    const size_t path = basePath + pack * 4;
                    const auto* src = outBuf + pack * outCount;
                    for (size_t k = 0; k < nPays; ++k)
                        if (!StoreOutputRow(src[k], lanes, (*req.pays_)[k] + path))
                            return false;
                    for (size_t d = 0; d < nDays; ++d)
                        if (!StoreOutputRow(src[nPays + d], lanes, (*req.xByDay_)[d] + path) ||
                            !StoreOutputRow(src[nPays + nDays + d], lanes, (*req.hByDay_)[d] + path))
                            return false;
                }
                return true;
            }

            struct TrainingWorker_ {
                std::unique_ptr<Random_> random_;
                Vector_<> draws_;
                std::vector<AAD::Jit::Pack_> space_;
                std::vector<AAD::Jit::Pack_> normalsBuf_;
                std::vector<AAD::Jit::Pack_> outBuf_;

                TrainingWorker_(const JitLsmcTrainingRequest_& req,
                                const Kernel_& kernel,
                                const Vector_<>& inputs,
                                size_t normals,
                                size_t maxTilePacks,
                                size_t outCount)
                    : random_(CreateRNG(req.prepared_.Simulation().rsg_,
                                        req.model_,
                                        req.prepared_.Simulation().useBb_,
                                        req.scrambleKey_,
                                        req.prepared_.Simulation().normalPrecision_)),
                      draws_(normals), space_(kernel.workspacePacks_), normalsBuf_(maxTilePacks * std::max<size_t>(1, normals)),
                      outBuf_(maxTilePacks * outCount) {
                    for (size_t i = 0; i < inputs.size(); ++i)
                        space_[i].fill(inputs[i]);
                    kernel.Prepare(space_.data());
                }
            };

            bool RunTrainingBatch(const JitLsmcTrainingRequest_& req,
                                  const Kernel_& kernel,
                                  size_t normals,
                                  size_t maxTilePacks,
                                  const PathBatch_& batch,
                                  TrainingWorker_* worker) {
                if (worker->random_)
                    worker->random_->SkipTo(req.pathOffset_ + batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / 4;
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    const size_t basePath = batch.firstPath_ + done * 4;
                    FillTrainingTile(normals, tilePacks, basePath, worker->random_.get(), req.gaussians_, req.gaussianOffset_, &worker->draws_,
                                     worker->normalsBuf_.data());
                    kernel.forwardBatch_(worker->space_.data(), worker->normalsBuf_.data(), tilePacks, worker->outBuf_.data());
                    if (!ScatterTrainingOutputs(req, worker->outBuf_.data(), tilePacks, basePath, 4))
                        return false;
                }
                const size_t tail = batch.pathCount_ % 4;
                if (tail > 0) {
                    const size_t basePath = batch.firstPath_ + fullPacks * 4;
                    FillTrainingTail(normals, tail, basePath, worker->random_.get(), req.gaussians_, req.gaussianOffset_, &worker->draws_,
                                     worker->normalsBuf_.data());
                    kernel.forwardBatch_(worker->space_.data(), worker->normalsBuf_.data(), 1, worker->outBuf_.data());
                    if (!ScatterTrainingOutputs(req, worker->outBuf_.data(), 1, basePath, tail))
                        return false;
                }
                return true;
            }

            Vector_<> CollectTrainingInputs(const JitLsmcTrainingRequest_& req, size_t expected) {
                Vector_<> inputs;
                inputs.reserve(expected);
                for (const auto* parameter : req.model_.Parameters())
                    inputs.push_back(*parameter);
                const auto& consts = req.constValues_ ? *req.constValues_ : req.prepared_.Product().ConstVarValues();
                for (const auto value : consts)
                    inputs.push_back(value);
                Admit(inputs.size() == expected, "Inconsistent JIT training input count");
                return inputs;
            }
        } // namespace

        bool TryJitLsmcTraining(const JitLsmcTrainingRequest_& req) {
            using namespace AAD::Jit;
            try {
                CheckTrainingRequest(req);
                const size_t regAsset = ResolveTrainingRegressor(req);
                const auto& simulation = req.prepared_.Simulation();
                const auto& product = req.prepared_.Product();
                const AADBatchSettings_ settings{simulation.rsg_,
                                                 simulation.useBb_,
                                                 -1,
                                                 simulation.smooth_,
                                                 req.batchPlan_.PathCount(),
                                                 req.model_.Parameters().size(),
                                                 product.ConstVarNames().size(),
                                                 product.PayOffIdx(),
                                                 simulation.normalPrecision_,
                                                 false};
                const Vector_<> emptyRates;
                Path_ path(settings, req.model_, req.modelData_, req.prepared_.TimeLine(), nullptr, emptyRates);
                RecordLsmcTraining(req, settings, regAsset, &path);
                const auto& graph = path.graph_;
                const auto kernel = Compile(graph);
                const size_t outCount = graph.OutputCount();
                const size_t maxTilePacks = MaxTilePacks(std::max(graph.normals_, outCount));
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), std::max<size_t>(1, req.batchPlan_.BatchCount()));
                const size_t bytes =
                    (kernel.workspacePacks_ + maxTilePacks * (std::max<size_t>(1, graph.normals_) + outCount)) * sizeof(AAD::Jit::Pack_);
                Admit(bytes * workers <= 64 * 1024 * 1024, "JIT training memory limit");
                const Vector_<> inputs = CollectTrainingInputs(req, graph.active_);
                if (req.batchPlan_.BatchCount() == 0)
                    return true;
                ThreadPool_* pool = ThreadPool_::GetInstance();
                Vector_<std::unique_ptr<TrainingWorker_>> states(pool->NumThreads());
                std::atomic<bool> failed{false};
                SimulationTaskGroup_ tasks(pool, req.batchPlan_.BatchCount());
                for (size_t batchIndex = 0; batchIndex < req.batchPlan_.BatchCount(); ++batchIndex) {
                    const PathBatch_ batch = req.batchPlan_.BatchAt(batchIndex);
                    tasks.Spawn([&, batch]() {
                        if (failed.load(std::memory_order_relaxed))
                            return true;
                        auto& local = states[ThreadPool_::ThreadNum()];
                        if (!local)
                            local = std::make_unique<TrainingWorker_>(req, kernel, inputs, graph.normals_, maxTilePacks, outCount);
                        if (!RunTrainingBatch(req, kernel, graph.normals_, maxTilePacks, batch, local.get()))
                            failed.store(true, std::memory_order_relaxed);
                        return true;
                    });
                }
                tasks.Complete();
                return !failed.load(std::memory_order_relaxed);
            } catch (const Unsupported_&) {
                return false;
            }
        }
    } // namespace Detail
} // namespace Dal::Script
