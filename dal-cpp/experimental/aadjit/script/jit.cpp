#include <dal/math/random/sobol.hpp>

#include "../jit.hpp"
#include "contract.hpp"

namespace Dal::JitStudy::Mc {
    namespace {
        using namespace ReplayStudy;
        using namespace Script;

        Scalar_ Constant(const Scalar_& anchor, double value) { return Leaf(anchor.graph_, anchor.frame_, value); }

        Scalar_ Ramp(const Scalar_& gap, double width) {
            const double eps = width < 0 ? WIDTH : width;
            REQUIRE(eps > 0.0, "Expected positive smoothing width");
            const auto degree = (gap + 0.5 * eps) / eps;
            return Apply(Op_::SCRIPT_MIN, 1.0, Apply(Op_::SCRIPT_MAX, 0.0, degree));
        }

        struct State_ {
            std::vector<Scalar_> vars_;
            std::vector<std::vector<Scalar_>> vectors_;
            std::vector<Scalar_> stack_;

            Scalar_ Pop() {
                REQUIRE(!stack_.empty(), "Missing compiled operand");
                auto value = stack_.back();
                stack_.pop_back();
                return value;
            }
        };

        // Lower both sides of a scalar branch. Different SIMD lanes can take different paths.
        struct Event_ {
            const Vector_<int>& ops_;
            const Vector_<>& constants_;
            Scalar_ spot_;
            Scalar_ numeraire_;

            size_t Branch(size_t pc, State_* state) const {
                const auto degree = state->Pop();
                const size_t middle = ops_[pc + 1], end = ops_[pc + 2], n = ops_[pc + 3];
                const size_t vectors = pc + 4 + n;
                REQUIRE(ops_[vectors] == 0 && vectors < middle && middle <= end && end <= ops_.size(), "Unsupported fuzzy branch");
                auto yes = *state;
                Lower(vectors + 1, middle, &yes);
                Lower(middle, end, state);
                for (size_t i = 0; i < n; ++i) {
                    const size_t k = ops_[pc + 4 + i];
                    auto& value = state->vars_.at(k);
                    value = degree * yes.vars_.at(k) + (1.0 - degree) * value;
                }
                return end;
            }

            struct Cursor_ {
                const Event_& event_;
                size_t pc_, end_;
                int Next() {
                    REQUIRE(pc_ < end_, "Truncated Script JIT instruction");
                    return event_.ops_[pc_++];
                }
                double Scalar() { return event_.constants_[Next()]; }
            };

            bool Access(int op, Cursor_* cursor, State_* state) const {
                auto& stack = state->stack_;
                switch (op) {
                case Spot:
                    stack.push_back(spot_);
                    return true;
                case Var:
                    stack.push_back(state->vars_.at(cursor->Next()));
                    return true;
                case Const:
                    stack.push_back(Constant(spot_, cursor->Scalar()));
                    return true;
                case Assign:
                    state->vars_.at(cursor->Next()) = state->Pop();
                    return true;
                case AssignConst: {
                    const auto value = Constant(spot_, cursor->Scalar());
                    state->vars_.at(cursor->Next()) = value;
                    return true;
                }
                default:
                    return false;
                }
            }

            bool PaymentOrVector(int op, Cursor_* cursor, State_* state) const {
                auto& stack = state->stack_;
                switch (op) {
                case Pays:
                case PaysConst: {
                    const auto amount = op == Pays ? state->Pop() : Constant(spot_, cursor->Scalar());
                    auto& pay = state->vars_.at(cursor->Next());
                    pay = pay + amount / numeraire_;
                    return true;
                }
                case VectorAppend:
                    state->vectors_.at(cursor->Next()).push_back(state->Pop());
                    return true;
                case VectorReduce: {
                    const auto& values = state->vectors_.at(cursor->Next());
                    REQUIRE(cursor->Next() == static_cast<int>(NodeVectorReduce_::Kind_::Average) && !values.empty(), "Expected nonempty AVERAGE");
                    auto sum = values.front();
                    for (size_t i = 1; i < values.size(); ++i)
                        sum = sum + values[i];
                    stack.push_back(sum / static_cast<double>(values.size()));
                    cursor->pc_ += 3;
                    return true;
                }
                default:
                    return false;
                }
            }

            bool Arithmetic(int op, Cursor_* cursor, State_* state) const {
                auto& stack = state->stack_;
                switch (op) {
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
                case DivConst:
                    stack.back() = stack.back() / cursor->Scalar();
                    return true;
                default:
                    return false;
                }
            }

            bool Compare(int op, Cursor_* cursor, State_* state) const {
                auto& stack = state->stack_;
                switch (op) {
                case FuzzyNot:
                    stack.back() = 1.0 - stack.back();
                    return true;
                case Max2Const:
                case Min2Const:
                    stack.back() = Apply(op == Max2Const ? Op_::SCRIPT_MAX : Op_::SCRIPT_MIN, stack.back(),
                                         {std::numeric_limits<size_t>::max(), cursor->Scalar()});
                    return true;
                case FuzzySubConst:
                case FuzzyConstSub: {
                    REQUIRE(cursor->Next() == FuzzyComp, "Unsupported comparison in Script JIT");
                    const double level = cursor->Scalar(), width = cursor->Scalar();
                    cursor->Next();
                    stack.back() = Ramp(op == FuzzySubConst ? stack.back() - level : level - stack.back(), width);
                    return true;
                }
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
                case Max2:
                    return Op_::SCRIPT_MAX;
                case Min2:
                    return Op_::SCRIPT_MIN;
                case Multi:
                case FuzzyAnd:
                    return Op_::MUL;
                default:
                    THROW("Unsupported Script JIT opcode " + std::to_string(op));
                }
            }

            void Lower(size_t first, size_t end, State_* state) const {
                Cursor_ cursor{*this, first, end};
                auto& stack = state->stack_;
                while (cursor.pc_ < end) {
                    const int op = cursor.Next();
                    if (Access(op, &cursor, state) || Arithmetic(op, &cursor, state) || Compare(op, &cursor, state))
                        continue;
                    if (op == FuzzyIf)
                        cursor.pc_ = Branch(cursor.pc_ - 1, state);
                    else if (!PaymentOrVector(op, &cursor, state)) {
                        const auto kind = BinaryOp(op);
                        const auto rhs = state->Pop();
                        stack.back() = Apply(kind, stack.back(), rhs.Operand());
                    }
                }
                REQUIRE(cursor.pc_ == end && stack.empty(), "Unbalanced Script JIT event");
            }
        };

        Scalar_ Record(const Contract_& c, const std::array<Scalar_, 4>& x, const std::vector<Scalar_>& normals) {
            const auto& times = c.product_.TimeLine();
            State_ state;
            for (double value : c.product_.VarValues())
                state.vars_.push_back(Constant(x[0], value));
            state.vectors_.resize(c.product_.VectorValues().size());
            const auto drift = (x[2] - x[3]) - 0.5 * x[1] * x[1];
            auto logSpot = log(x[0]);
            double previous = 0.0;
            size_t step = 0;
            for (size_t i = 0; i < times.size(); ++i) {
                const double dt = times[i] - previous;
                auto spot = x[0];
                if (dt > 0) {
                    logSpot = logSpot + (drift * dt + (x[1] * std::sqrt(dt)) * normals.at(step++));
                    spot = exp(logSpot);
                }
                const Event_ event{c.program_.NodeStreams()[i], c.program_.ConstStreams()[i], spot, exp(x[2] * times[i])};
                event.Lower(0, event.ops_.size(), &state);
                previous = times[i];
            }
            REQUIRE(step == normals.size(), "Unexpected Script MC timeline");
            return state.vars_.at(c.product_.PayOffIdx());
        }
    } // namespace

    Engine_ MakeJit(const Contract_& contract, const Inputs_& x, size_t workers) {
        auto jit = std::make_shared<Jit_>(contract.steps_, workers, [&](const auto& inputs, const auto& z) { return Record(contract, inputs, z); });
        return {[jit, x, steps = contract.steps_](size_t first, size_t count, size_t worker) {
                    auto rng = NewSobol(static_cast<int>(steps), 2048);
                    rng->SkipNormalTo(first);
                    Vector_<> draws(steps);
                    return jit->EvaluateBatches(x, count, worker, [&](size_t, size_t lanes, auto* packs) {
                        for (size_t lane = 0; lane < lanes; ++lane) {
                            rng->FillNormal(&draws);
                            for (size_t i = 0; i < steps; ++i)
                                packs[i][lane] = draws[i];
                        }
                        for (size_t lane = lanes; lane < 4; ++lane)
                            for (size_t i = 0; i < steps; ++i)
                                packs[i][lane] = packs[i][0];
                    });
                },
                jit->Memory(), jit->EmitNs()};
    }
} // namespace Dal::JitStudy::Mc
