#pragma once

class  FundingStoppingRule_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     NoDefault,
     CounterpartyDefault,
     OwnDefault,
     FirstToDefault,
     _N_VALUES
    } val_;
      
    FundingStoppingRule_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const FundingStoppingRule_& lhs, const FundingStoppingRule_& rhs);
    friend struct ReadStringFundingStoppingRule_;
    friend Vector_<FundingStoppingRule_> FundingStoppingRuleListAll();
    friend bool operator<(const FundingStoppingRule_& lhs, const FundingStoppingRule_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit FundingStoppingRule_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    FundingStoppingRule_() : val_(Value_::_NOT_SET) {};
};

Vector_<FundingStoppingRule_> FundingStoppingRuleListAll();

bool operator==(const FundingStoppingRule_& lhs, const FundingStoppingRule_& rhs);
inline bool operator!=(const FundingStoppingRule_& lhs, const FundingStoppingRule_& rhs) {return !(lhs == rhs);}
inline bool operator==(const FundingStoppingRule_& lhs, FundingStoppingRule_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const FundingStoppingRule_& lhs, FundingStoppingRule_::Value_ rhs) {return lhs.Switch() != rhs;}
