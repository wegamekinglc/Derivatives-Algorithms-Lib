#pragma once

class  InsideThresholdPolicy_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     RespectMta,
     ZeroInsideThreshold,
     _N_VALUES
    } val_;
      
    InsideThresholdPolicy_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const InsideThresholdPolicy_& lhs, const InsideThresholdPolicy_& rhs);
    friend struct ReadStringInsideThresholdPolicy_;
    friend Vector_<InsideThresholdPolicy_> InsideThresholdPolicyListAll();
    friend bool operator<(const InsideThresholdPolicy_& lhs, const InsideThresholdPolicy_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit InsideThresholdPolicy_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    InsideThresholdPolicy_() : val_(Value_::_NOT_SET) {};
};

Vector_<InsideThresholdPolicy_> InsideThresholdPolicyListAll();

bool operator==(const InsideThresholdPolicy_& lhs, const InsideThresholdPolicy_& rhs);
inline bool operator!=(const InsideThresholdPolicy_& lhs, const InsideThresholdPolicy_& rhs) {return !(lhs == rhs);}
inline bool operator==(const InsideThresholdPolicy_& lhs, InsideThresholdPolicy_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const InsideThresholdPolicy_& lhs, InsideThresholdPolicy_::Value_ rhs) {return lhs.Switch() != rhs;}
