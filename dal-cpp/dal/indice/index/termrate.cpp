#include <dal/platform/platform.hpp>

#include <dal/indice/index/termrate.hpp>

namespace Dal {
    bool IsTermIdentifier(const String_& value) {
        return !value.empty() &&
               std::string(value.begin(), value.end()).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
    }

    String_ TermIndex_::FixingKey() const {
        REQUIRE(currency_.String() && tenor_.String(), "InvalidIndex: term rate requires currency and tenor");
        REQUIRE(IsTermIdentifier(family_), "InvalidIndex: expected uppercase term family identifier");
        return "IR:" + String_(currency_.String()) + ",TERM," + family_ + "," + String::FromInt(tenor_.Months()) + "M";
    }

    Index::TermRate_::TermRate_(const TermIndex_& index, const Date_& start, const Date_& end, const DayBasis_& basis)
        : index_(index), start_(start), end_(end), basis_(basis) {
        (void)index_.FixingKey();
        REQUIRE(start.IsValid() && end.IsValid() && start < end, "InvalidIndex: expected increasing term rate dates");
        REQUIRE(basis == DayBasis_("ACT_360") || basis == DayBasis::Act365F(), "InvalidIndex: term rate expects ACT_360 or ACT_365F");
    }

    String_ Index::TermRate_::Name() const {
        return "IR[" + index_.FixingKey().substr(3) + "," + Date::ToString(start_) + "," + Date::ToString(end_) + "," + basis_.String() + "]";
    }

    double Index::TermRate_::Fixing(_ENV, const DateTime_& fixingTime) const { return PastFixing(_env, index_.FixingKey(), fixingTime); }
} // namespace Dal
