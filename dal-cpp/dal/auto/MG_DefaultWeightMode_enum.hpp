#pragma once

class  DefaultWeightMode_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     Unilateral,
     BilateralFirstToDefault,
     _N_VALUES
    } val_;
      
    DefaultWeightMode_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const DefaultWeightMode_& lhs, const DefaultWeightMode_& rhs);
    friend struct ReadStringDefaultWeightMode_;
    friend Vector_<DefaultWeightMode_> DefaultWeightModeListAll();
    friend bool operator<(const DefaultWeightMode_& lhs, const DefaultWeightMode_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit DefaultWeightMode_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    DefaultWeightMode_() : val_(Value_::_NOT_SET) {};
};

Vector_<DefaultWeightMode_> DefaultWeightModeListAll();

bool operator==(const DefaultWeightMode_& lhs, const DefaultWeightMode_& rhs);
inline bool operator!=(const DefaultWeightMode_& lhs, const DefaultWeightMode_& rhs) {return !(lhs == rhs);}
inline bool operator==(const DefaultWeightMode_& lhs, DefaultWeightMode_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const DefaultWeightMode_& lhs, DefaultWeightMode_::Value_ rhs) {return lhs.Switch() != rhs;}
