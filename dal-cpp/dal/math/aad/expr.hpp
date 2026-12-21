//
// Created by wegam on 2021/1/15.
//

#pragma once

#include <cmath>
#include <limits>
#include <type_traits>
#include <dal/math/specialfunctions.hpp>
#include <dal/platform/host.hpp>

#include <dal/math/aad/tape.hpp>

namespace Dal::AAD {

    namespace ForwardOverReverseDetail {
        struct NumberAccess_;
    } // namespace ForwardOverReverseDetail

    FORCE_INLINE Tape_* Tape() {
#if defined(DAL_AAD_SHARED_TLS)
        // Each module caches a pointer. The shared core owns the only tape on this thread.
        thread_local Tape_* const current = Tape_::DefaultForThread();
        return current;
#else
        thread_local Tape_ tape(Tape_::ThreadDefault_{});
        return &tape;
#endif
    }

    struct OPAdd_;
    struct OPSub_;

    template <class E_> struct Expression_ {
        static constexpr int inlineTag_ = 0;
        template <class EE_>
        friend double Value(const Expression_<EE_>&);

        explicit operator double() const { return Value(*this); }
        [[nodiscard]] const TapNode_* FirstOperand() const { return static_cast<const E_&>(*this).template Operand<0>(); }
        template <size_t I_> [[nodiscard]] const TapNode_* Operand() const { return nullptr; }
    };

    template <class LHS_, class RHS_, class OP_>
    class BinaryExpression_ : public Expression_<BinaryExpression_<LHS_, RHS_, OP_>> {
        const double value_;
        const LHS_ lhs_;
        const RHS_ rhs_;

    public:
        explicit BinaryExpression_(const Expression_<LHS_>& l, const Expression_<RHS_>& r)
            : value_(OP_::Eval(Value(l), Value(r))), lhs_(static_cast<const LHS_&>(l)),
              rhs_(static_cast<const RHS_&>(r)) {}

        template <class L_, class R_, class O_>
        friend double Value(const BinaryExpression_<L_, R_, O_>&);

        static constexpr int numNumbers_ = static_cast<int>(LHS_::numNumbers_) + static_cast<int>(RHS_::numNumbers_);

        static constexpr int inlineTag_ = [] {
            if constexpr (std::is_same_v<LHS_, Number_> && (std::is_same_v<OP_, OPAdd_> || std::is_same_v<OP_, OPSub_>)) {
                if constexpr (numNumbers_ == 2)
                    return NodeDetail::SUM;
                if constexpr (numNumbers_ == 3)
                    return NodeDetail::UNIT_FIRST;
            }
            if constexpr (numNumbers_ == 3 && std::is_same_v<RHS_, Number_> && std::is_same_v<OP_, OPAdd_>)
                return NodeDetail::UNIT_LAST;
            return 0;
        }();

        template <size_t I_> [[nodiscard]] const TapNode_* Operand() const {
            if constexpr (I_ < LHS_::numNumbers_)
                return lhs_.template Operand<I_>();
            else
                return rhs_.template Operand<I_ - LHS_::numNumbers_>();
        }

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        void ValidateOperands(Tape_* tape, const char* operation) const {
            lhs_.ValidateOperands(tape, operation);
            rhs_.ValidateOperands(tape, operation);
        }
#endif

        template <size_t N_, size_t n_> void PushAdjoint(TapNode_& exprNode, double adjoint, Tape_* tape) const {
            if constexpr (LHS_::numNumbers_ > 0)
                lhs_.template PushAdjoint<N_, n_>(exprNode, adjoint * OP_::LeftDerivative(Value(lhs_), Value(rhs_), Value(*this)), tape);

            if constexpr (RHS_::numNumbers_ > 0)
                rhs_.template PushAdjoint<N_, n_ + LHS_::numNumbers_>(
                    exprNode, adjoint * OP_::RightDerivative(Value(lhs_), Value(rhs_), Value(*this)), tape);
        }
    };

    struct OPMult_ {
        FORCE_INLINE static double Eval(double l, double r) { return l * r; }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) { return r; }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) { return l; }
    };

    struct OPAdd_ {
        FORCE_INLINE static double Eval(double l, double r) { return l + r; }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) { return 1.; }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) { return 1.; }
    };

    struct OPSub_ {
        FORCE_INLINE static double Eval(double l, double r) { return l - r; }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) { return 1.; }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) { return -1.; }
    };

    struct OPDiv_ {
        FORCE_INLINE static double Eval(double l, double r) { return l / r; }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) { return 1. / r; }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) { return -l / r / r; }
    };

    struct OPPow_ {
        FORCE_INLINE static double Eval(double l, double r) { return std::pow(l, r); }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) {
            if (l != 0.0)
                return r * v / l;
            // At zero only nonnegative integer powers have a two-sided real base derivative.
            if (!std::isfinite(r) || r < 0.0 || std::trunc(r) != r)
                return std::numeric_limits<double>::quiet_NaN();
            return r == 1.0 ? 1.0 : 0.0;
        }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) {
            if (l == 0.0)
                return r > 0.0 && std::isfinite(r) ? 0.0 : std::numeric_limits<double>::quiet_NaN();
            return std::log(l) * v;
        }
    };

    struct OPMax_ {
        FORCE_INLINE static double Eval(double l, double r) { return std::max(l, r); }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) { return l > r ? 1.0 : 0.0; }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) { return r > l ? 1.0 : 0.0; }
    };

    struct OPMin_ {
        FORCE_INLINE static double Eval(double l, double r) { return std::min(l, r); }

        FORCE_INLINE static double LeftDerivative(double l, double r, double v) { return l < r ? 1.0 : 0.0; }

        FORCE_INLINE static double RightDerivative(double l, double r, double v) { return r < l ? 1.0 : 0.0; }
    };

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPMult_> operator*(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPMult_>(lhs, rhs);
    }

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPAdd_> operator+(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPAdd_>(lhs, rhs);
    }

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPSub_> operator-(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPSub_>(lhs, rhs);
    }

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPDiv_> operator/(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPDiv_>(lhs, rhs);
    }

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPPow_> pow(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPPow_>(lhs, rhs);
    }

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPMax_> max(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPMax_>(lhs, rhs);
    }

    template <class LHS_, class RHS_>
    FORCE_INLINE BinaryExpression_<LHS_, RHS_, OPMin_> min(const Expression_<LHS_>& lhs, const Expression_<RHS_>& rhs) {
        return BinaryExpression_<LHS_, RHS_, OPMin_>(lhs, rhs);
    }

    template <class ARG_, class OP_> class UnaryExpression_ : public Expression_<UnaryExpression_<ARG_, OP_>> {
        const double value_;
        const ARG_ arg_;
        const double d_arg_ = 0.0;

    public:
        explicit UnaryExpression_(const Expression_<ARG_>& a)
            : value_(OP_::Eval(Value(a), 0.0)), arg_(static_cast<const ARG_&>(a)) {}

        explicit UnaryExpression_(const Expression_<ARG_>& a, double b)
            : value_(OP_::Eval(Value(a), b)), arg_(static_cast<const ARG_&>(a)), d_arg_(b) {}

        template <class A_, class O_>
        friend double Value(const UnaryExpression_<A_, O_>&);

        static constexpr int numNumbers_ = ARG_::numNumbers_;

        template <size_t I_> [[nodiscard]] const TapNode_* Operand() const { return arg_.template Operand<I_>(); }

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        void ValidateOperands(Tape_* tape, const char* operation) const { arg_.ValidateOperands(tape, operation); }
#endif

        template <size_t N_, size_t n_>
        FORCE_INLINE void PushAdjoint(TapNode_& exprNode, double adjoint, Tape_* tape) const {
            if constexpr (ARG_::numNumbers_ > 0)
                arg_.template PushAdjoint<N_, n_>(exprNode, adjoint * OP_::Derivative(Value(arg_), value_, d_arg_), tape);
        }
    };

    struct OPExp_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::exp(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return v; }
    };

    struct OPLog_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::log(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return 1.0 / r; }
    };

    struct OPSqrt_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::sqrt(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return 0.5 / v; }
    };

    struct OPAbs_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::abs(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return r > 0.0 ? 1.0 : -1.0; }
    };

    struct OPNormalDens_ {
        FORCE_INLINE static double Eval(double r, double d) { return Dal::NPDF(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return -r * v; }
    };

    struct OPNormalCdf_ {
        FORCE_INLINE static double Eval(double r, double d) { return Dal::NCDF(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return Dal::NPDF(r); }
    };

    struct OPErfc_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::erfc(r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return -1.12837916709551 * std::exp(-r*r); }
    };

    struct OPMultD_ {
        FORCE_INLINE static double Eval(double r, double d) { return r * d; }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return d; }
    };

    struct OPAddD_ {
        FORCE_INLINE static double Eval(double r, double d) { return r + d; }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return 1.0; }
    };

    struct OPSubDL_ {
        FORCE_INLINE static double Eval(double r, double d) { return d - r; }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return -1.0; }
    };

    struct OPSubDR_ {
        FORCE_INLINE static double Eval(double r, double d) { return r - d; }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return 1.0; }
    };

    struct OPDivDL_ {
        FORCE_INLINE static double Eval(double r, double d) { return d / r; }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return -d / r / r; }
    };

    struct OPDivDR_ {
        FORCE_INLINE static double Eval(double r, double d) { return r / d; }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return 1.0 / d; }
    };

    struct OPPowDL_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::pow(d, r); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return OPPow_::RightDerivative(d, r, v); }
    };

    struct OPPowDR_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::pow(r, d); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return OPPow_::LeftDerivative(r, d, v); }
    };

    struct OPMaxD_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::max(r, d); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return r > d ? 1.0 : 0.0; }
    };

    struct OPMinD_ {
        FORCE_INLINE static double Eval(double r, double d) { return std::min(r, d); }

        FORCE_INLINE static double Derivative(double r, double v, double d) { return r < d ? 1.0 : 0.0; }
    };

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPExp_> exp(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPExp_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPLog_> log(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPLog_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPSqrt_> sqrt(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPSqrt_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPAbs_> abs(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPAbs_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPNormalDens_> NPDF(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPNormalDens_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPNormalCdf_> NCDF(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPNormalCdf_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPErfc_> erfc(const Expression_<ARG_>& arg) {
        return UnaryExpression_<ARG_, OPErfc_>(arg);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPMultD_> operator*(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPMultD_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPMultD_> operator*(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPMultD_>(lhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPAddD_> operator+(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPAddD_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPAddD_> operator+(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPAddD_>(lhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPSubDL_> operator-(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPSubDL_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPSubDR_> operator-(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPSubDR_>(lhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPDivDL_> operator/(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPDivDL_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPDivDR_> operator/(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPDivDR_>(lhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPPowDL_> pow(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPPowDL_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPPowDR_> pow(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPPowDR_>(lhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPMaxD_> max(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPMaxD_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPMaxD_> max(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPMaxD_>(lhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPMinD_> min(double d, const Expression_<ARG_>& rhs) {
        return UnaryExpression_<ARG_, OPMinD_>(rhs, d);
    }

    template <class ARG_>
    FORCE_INLINE UnaryExpression_<ARG_, OPMinD_> min(const Expression_<ARG_>& lhs, double d) {
        return UnaryExpression_<ARG_, OPMinD_>(lhs, d);
    }

    template <class E_, class F_>
    FORCE_INLINE bool operator==(const Expression_<E_>& lhs, const Expression_<F_>& rhs) { return Value(lhs) == Value(rhs); }

    template <class E_>
    FORCE_INLINE bool operator==(const Expression_<E_>& lhs, double rhs) { return Value(lhs) == rhs; }

    template <class E_>
    FORCE_INLINE bool operator==(double lhs, const Expression_<E_>& rhs) { return lhs == Value(rhs); }

    template <class E_, class F_>
    FORCE_INLINE bool operator!=(const Expression_<E_>& lhs, const Expression_<F_>& rhs) {
        return Value(lhs) != Value(rhs);
    }

    template <class E_>
    FORCE_INLINE bool operator!=(const Expression_<E_>& lhs, double rhs) { return Value(lhs) != rhs; }

    template <class E_>
    FORCE_INLINE bool operator!=(double lhs, const Expression_<E_>& rhs) { return lhs != Value(rhs); }

    template <class E_, class F_>
    FORCE_INLINE bool operator<(const Expression_<E_>& lhs, const Expression_<F_>& rhs) {
        return Value(lhs) < Value(rhs);
    }

    template <class E_>
    FORCE_INLINE bool operator<(const Expression_<E_>& lhs, double rhs) { return Value(lhs) < rhs; }

    template <class E_>
    FORCE_INLINE bool operator<(double lhs, const Expression_<E_>& rhs) { return lhs < Value(rhs); }

    template <class E_, class F_>
    FORCE_INLINE bool operator>(const Expression_<E_>& lhs, const Expression_<F_>& rhs) {
        return Value(lhs) > Value(rhs);
    }

    template <class E_>
    FORCE_INLINE bool operator>(const Expression_<E_>& lhs, double rhs) { return Value(lhs) > rhs; }

    template <class E_>
    FORCE_INLINE bool operator>(double lhs, const Expression_<E_>& rhs) { return lhs > Value(rhs); }

    template <class E_, class F_>
    FORCE_INLINE bool operator<=(const Expression_<E_>& lhs, const Expression_<F_>& rhs) {
        return Value(lhs) <= Value(rhs);
    }

    template <class E_>
    FORCE_INLINE bool operator<=(const Expression_<E_>& lhs, double rhs) { return Value(lhs) <= rhs; }

    template <class E_>
    FORCE_INLINE bool operator<=(double lhs, const Expression_<E_>& rhs) { return lhs <= Value(rhs); }

    template <class E_, class F_>
    FORCE_INLINE bool operator>=(const Expression_<E_>& lhs, const Expression_<F_>& rhs) {
        return Value(lhs) >= Value(rhs);
    }

    template <class E_>
    FORCE_INLINE bool operator>=(const Expression_<E_>& lhs, double rhs) { return Value(lhs) >= rhs; }

    template <class E_>
    FORCE_INLINE bool operator>=(double lhs, const Expression_<E_>& rhs) { return lhs >= Value(rhs); }

    template <class RHS_>
    FORCE_INLINE UnaryExpression_<RHS_, OPSubDL_> operator-(const Expression_<RHS_>& rhs) {
        return 0.0 - rhs;
    }

    template <class RHS_>
    FORCE_INLINE UnaryExpression_<RHS_, OPAddD_> operator+(const Expression_<RHS_>& rhs) {
        return rhs + 0.0;
    }

    class Number_ : public Expression_<Number_> {
        double value_;
        TapNode_* node_;

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        Tape_::NodeBinding_ binding_;
        friend struct NativeLifetimeTestAccess_;
#endif

        template <size_t N_> FORCE_INLINE TapNode_* CreateMultiNode() {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            auto* tape = Tape();
            auto* node = tape->RecordNode<N_>();
            binding_ = tape->CaptureBinding(node);
            return node;
#else
            return Tape()->RecordNode<N_>();
#endif
        }

        TapNode_* CreatePassiveConstantNode(Tape_* tape);

        FORCE_INLINE TapNode_* CreateConstantNode() {
            auto* tape = Tape();
            if (tape->passiveConstants_)
                return CreatePassiveConstantNode(tape);
            return CreateMultiNode<0>();
        }

        // Keep ordinary pair recording out of loops that also record sums.
        template <class E_>
#if defined(__GNUC__) || defined(__clang__)
        __attribute__((noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        static TapNode_* RecordPair(Tape_* tape, const E_& expression) {
            auto* node = tape->AllocateNode<2, NodeDetail::PAIR>(expression.FirstOperand(), expression.template Operand<1>());
            expression.template PushAdjoint<2, 0>(*node, 1.0, tape);
            return node;
        }

        // Let the compiler choose the inlining budget for expressions outside the common sum loops.
        template <class E_> void RecordGeneral(const Expression_<E_>& e) { FromExpr(e, Tape()); }

        template <class E_> FORCE_INLINE void FromExpr(const Expression_<E_>& e, Tape_* tape) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            static_cast<const E_&>(e).ValidateOperands(tape, "Number.Materialize");
#endif
            const auto& expression = static_cast<const E_&>(e);
            TapNode_* node;
            if constexpr (E_::numNumbers_ == 2 && !E_::inlineTag_)
                node = RecordPair(tape, expression);
            else {
                if constexpr (E_::numNumbers_ == 3 && E_::inlineTag_)
                    node = tape->AllocateNode<3, E_::inlineTag_>(expression.FirstOperand(), expression.template Operand<1>(),
                                                                expression.template Operand<2>());
                else
                    node = tape->AllocateNode<E_::numNumbers_, E_::inlineTag_>(expression.FirstOperand());
                expression.template PushAdjoint<E_::numNumbers_, 0>(*node, 1.0, tape);
            }
            node_ = node;
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            binding_ = tape->CaptureBinding(node);
#endif
        }

        template <size_t n_> static FORCE_INLINE void StoreVectorWeight(TapNode_& exprNode, double adjoint) {
            if constexpr (n_ == 0)
                exprNode.edges_->derivative_ = adjoint;
            else if constexpr (n_ == 1)
                exprNode.edges_->secondDerivative_ = adjoint;
        }

        template <size_t N_, size_t n_> FORCE_INLINE void StoreTaggedWeight(TapNode_& exprNode, double adjoint) const {
            const auto tag = exprNode.firstOffset_ & NodeDetail::TAG_MASK;
            if constexpr (N_ == 2) {
                if (tag == NodeDetail::SUM)
                    exprNode.secondDestination_ = &node_->adjoint_;
            }
            if constexpr (n_ == 1) {
                if (tag == NodeDetail::SUM || tag == NodeDetail::UNIT_FIRST)
                    exprNode.inlineDerivative_ = adjoint;
                else
                    exprNode.secondDerivative_ = adjoint;
            } else if (tag == NodeDetail::UNIT_FIRST)
                exprNode.secondDerivative_ = adjoint;
        }

        template <size_t N_, size_t n_> FORCE_INLINE bool StoreInlineWeight(TapNode_& exprNode, double adjoint) const {
            if constexpr (n_ == 0) {
                if (exprNode.firstOffset_) {
                    exprNode.inlineDerivative_ = adjoint;
                    return true;
                }
            } else if constexpr (N_ == 2 || N_ == 3) {
                if (exprNode.firstOffset_ & 1) {
                    StoreTaggedWeight<N_, n_>(exprNode, adjoint);
                    return true;
                }
            }
            return false;
        }

    public:
        static constexpr int numNumbers_ = 1;
        template <size_t I_> [[nodiscard]] const TapNode_* Operand() const {
            static_assert(I_ == 0);
            return node_;
        }

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        void ValidateOperands(Tape_* tape, const char* operation) const {
            auto* live = Tape();
            if (tape != live)
                live->RejectLifetime(operation, "requires the calling thread's default tape", &binding_);
            live->ValidateBinding(binding_, node_, operation);
        }
#endif

        template <size_t N_, size_t n_>
        FORCE_INLINE void PushAdjoint(TapNode_& exprNode, double adjoint, Tape_* tape) const {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            ValidateOperands(tape, "Number.PushAdjoint");
#endif
            if constexpr (N_ == 3) {
                if (exprNode.firstOffset_ && tape->multi_)
                    return StoreVectorWeight<n_>(exprNode, adjoint);
            }
            if (StoreInlineWeight<N_, n_>(exprNode, adjoint))
                return;
            auto& edge = exprNode.edges_[n_ - (exprNode.firstOffset_ != 0)];
            edge.destination_ = tape->multi_ ? node_->pAdjoints_ : &node_->adjoint_;
            edge.derivative_ = adjoint;
        }

        Number_(): value_(0.0), node_(nullptr) {}

        Number_(double val) : value_(val) { node_ = CreateConstantNode(); }

        FORCE_INLINE Number_& operator=(double val) {
            node_ = CreateConstantNode();
            value_ = val;
            return *this;
        }

        [[nodiscard]] bool IsPassive() const { return node_ != nullptr && node_ == Tape()->constantSink_; }

        template <class E_>
        FORCE_INLINE Number_(const Expression_<E_>& e) : value_(Value(e)) {
            if constexpr (E_::inlineTag_ == NodeDetail::UNIT_LAST || E_::inlineTag_ == NodeDetail::SUM)
                FromExpr(e, Tape());
            else
                RecordGeneral(e);
        }

        template <class E_>
        FORCE_INLINE Number_& operator=(const Expression_<E_>& e) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            static_cast<const E_&>(e).ValidateOperands(Tape(), "Number.Assign");
#endif
            return *this = Number_(e);
        }

        friend void PutOnTape(Number_&);
        friend void RegisterIndependent(Number_&, double);

        friend double Value(const Number_&);
        friend double& Adjoint(const Number_&);
        friend struct NativeOperations_;
        friend struct NativeRecordedOperation_;
        friend struct ForwardOverReverseDetail::NumberAccess_;

        template <class E_>
        FORCE_INLINE Number_& operator+=(const Expression_<E_>& e) {
            *this = *this + e;
            return *this;
        }

        template <class E_>
        FORCE_INLINE Number_& operator*=(const Expression_<E_>& e) {
            *this = *this * e;
            return *this;
        }

        template <class E_>
        FORCE_INLINE Number_& operator-=(const Expression_<E_>& e) {
            *this = *this - e;
            return *this;
        }

        template <class E_>
        FORCE_INLINE Number_& operator/=(const Expression_<E_>& e) {
            *this = *this / e;
            return *this;
        }

        FORCE_INLINE Number_& operator+=(const double& e) {
            *this = *this + e;
            return *this;
        }

        FORCE_INLINE Number_& operator*=(const double& e) {
            *this = *this * e;
            return *this;
        }

        FORCE_INLINE Number_& operator-=(const double& e) {
            *this = *this - e;
            return *this;
        }

        FORCE_INLINE Number_& operator/=(const double& e) {
            *this = *this / e;
            return *this;
        }
    };

    FORCE_INLINE double Value(const double& num) { return num; }

    template <class T_, class = decltype(std::declval<const T_&>().PrimalValue())> FORCE_INLINE double Value(const T_& num) {
        return num.PrimalValue();
    }

    template<class E_>
    FORCE_INLINE double Value(const Expression_<E_>& e) { return Value(*static_cast<const E_*>(&e)); }

    template <class LHS_, class RHS_, class OP_>
    FORCE_INLINE double Value(const BinaryExpression_<LHS_, RHS_, OP_>& e) { return e.value_; }

    template <class ARG_, class OP_>
    FORCE_INLINE double Value(const UnaryExpression_<ARG_, OP_>& e) { return e.value_; }

    FORCE_INLINE double Value(const Number_& num) { return num.value_; }
    FORCE_INLINE double& Adjoint(const Number_& num) {
        if (NativeThread::EventValidationRequired())
            NativeThread::RequireEventState();
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        num.ValidateOperands(Tape(), "Number.Adjoint");
#endif
        REQUIRE(num.node_ != nullptr, "Adjoint: Number_ has no tape node");
        REQUIRE(!num.IsPassive(), "Adjoint: passive constant requires explicit independent registration");
        return num.node_->Adjoint();
    }

    FORCE_INLINE void PutOnTape(Number_& n) { n.node_ = n.CreateMultiNode<0>(); }
} // namespace Dal::AAD

namespace Dal::AAD {
    FORCE_INLINE double AdjointValue(const Number_& num) { return Adjoint(num); }
} // namespace Dal::AAD
