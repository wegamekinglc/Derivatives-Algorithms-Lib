#pragma once

class  CollateralRoundingMode_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     None,
     Nearest,
     Up,
     Down,
     _N_VALUES
    } val_;
      
    CollateralRoundingMode_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const CollateralRoundingMode_& lhs, const CollateralRoundingMode_& rhs);
    friend struct ReadStringCollateralRoundingMode_;
    friend Vector_<CollateralRoundingMode_> CollateralRoundingModeListAll();
    friend bool operator<(const CollateralRoundingMode_& lhs, const CollateralRoundingMode_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit CollateralRoundingMode_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    CollateralRoundingMode_() : val_(Value_::_NOT_SET) {};
};

Vector_<CollateralRoundingMode_> CollateralRoundingModeListAll();

bool operator==(const CollateralRoundingMode_& lhs, const CollateralRoundingMode_& rhs);
inline bool operator!=(const CollateralRoundingMode_& lhs, const CollateralRoundingMode_& rhs) {return !(lhs == rhs);}
inline bool operator==(const CollateralRoundingMode_& lhs, CollateralRoundingMode_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const CollateralRoundingMode_& lhs, CollateralRoundingMode_::Value_ rhs) {return lhs.Switch() != rhs;}
