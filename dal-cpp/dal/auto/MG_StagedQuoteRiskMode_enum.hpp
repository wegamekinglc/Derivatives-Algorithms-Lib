#pragma once

class  StagedQuoteRiskMode_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     TWO_STAGE,
     SHARED_OIS_DISCOUNT,
     _N_VALUES
    } val_;
      
    StagedQuoteRiskMode_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const StagedQuoteRiskMode_& lhs, const StagedQuoteRiskMode_& rhs);
    friend struct ReadStringStagedQuoteRiskMode_;
    friend Vector_<StagedQuoteRiskMode_> StagedQuoteRiskModeListAll();
    friend bool operator<(const StagedQuoteRiskMode_& lhs, const StagedQuoteRiskMode_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit StagedQuoteRiskMode_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    StagedQuoteRiskMode_() : val_(Value_::_NOT_SET) {};
};

Vector_<StagedQuoteRiskMode_> StagedQuoteRiskModeListAll();

bool operator==(const StagedQuoteRiskMode_& lhs, const StagedQuoteRiskMode_& rhs);
inline bool operator!=(const StagedQuoteRiskMode_& lhs, const StagedQuoteRiskMode_& rhs) {return !(lhs == rhs);}
inline bool operator==(const StagedQuoteRiskMode_& lhs, StagedQuoteRiskMode_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const StagedQuoteRiskMode_& lhs, StagedQuoteRiskMode_::Value_ rhs) {return lhs.Switch() != rhs;}
