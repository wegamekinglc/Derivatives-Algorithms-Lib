#pragma once

#include <dal/currency/currency.hpp>
#include <dal/indice/index.hpp>
#include <dal/time/daybasis.hpp>
#include <dal/time/periodlength.hpp>

namespace Dal {
    bool IsTermIdentifier(const String_& value);

    struct TermIndex_ {
        Ccy_ currency_;
        String_ family_;
        PeriodLength_ tenor_;

        [[nodiscard]] String_ FixingKey() const;
    };

    namespace Index {
        class TermRate_ final : public Index_ {
        public:
            const TermIndex_ index_;
            const Date_ start_, end_;
            const DayBasis_ basis_;

            TermRate_(const TermIndex_& index, const Date_& start, const Date_& end, const DayBasis_& basis);
            [[nodiscard]] String_ Name() const override;
            double Fixing(_ENV, const DateTime_& fixingTime) const override;
        };
    } // namespace Index
} // namespace Dal
