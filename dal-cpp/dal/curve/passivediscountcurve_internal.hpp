#pragma once

#include <dal/curve/discount.hpp>

namespace Dal::Tape {
    template <class T_> class PassiveDiscountCurve_ : public Tape::DiscountCurve_<T_> {
        const Dal::DiscountCurve_* source_;

    public:
        explicit PassiveDiscountCurve_(const Dal::DiscountCurve_& source)
            : Tape::DiscountCurve_<T_>(source.Name(), source.ccy_.String()), source_(&source) {}

        T_ operator()(const Date_& from, const Date_& to) const override { return T_((*source_)(from, to)); }
        void Poll(Vector_<const YCComponent_*>* all) const override { all->push_back(this); }
        void Poll(std::map<const YCComponent_*, Handle_<YCComponent_>>*) const override {}
        [[nodiscard]] std::unique_ptr<YCComponent_> Clone(const String_&, const YCComponent_::substitutions_t&) const override {
            return std::make_unique<PassiveDiscountCurve_>(*source_);
        }
        void Write(Archive::Store_&) const override {}
    };
} // namespace Dal::Tape
