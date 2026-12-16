#pragma once

class  OvernightFutureMethod_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     Arithmetic,
     Compound,
     _N_VALUES
    } val_;

    OvernightFutureMethod_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const OvernightFutureMethod_& lhs, const OvernightFutureMethod_& rhs);
    friend struct ReadStringOvernightFutureMethod_;
    friend Vector_<OvernightFutureMethod_> OvernightFutureMethodListAll();
    friend bool operator<(const OvernightFutureMethod_& lhs, const OvernightFutureMethod_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit OvernightFutureMethod_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    OvernightFutureMethod_() : val_(Value_::_NOT_SET) {};
};

Vector_<OvernightFutureMethod_> OvernightFutureMethodListAll();

bool operator==(const OvernightFutureMethod_& lhs, const OvernightFutureMethod_& rhs);
inline bool operator!=(const OvernightFutureMethod_& lhs, const OvernightFutureMethod_& rhs) {return !(lhs == rhs);}
inline bool operator==(const OvernightFutureMethod_& lhs, OvernightFutureMethod_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const OvernightFutureMethod_& lhs, OvernightFutureMethod_::Value_ rhs) {return lhs.Switch() != rhs;}
