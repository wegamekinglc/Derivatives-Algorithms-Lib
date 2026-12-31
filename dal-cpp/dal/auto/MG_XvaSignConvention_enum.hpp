#pragma once

class  XvaSignConvention_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     ValueImpact,
     ChargePositive,
     _N_VALUES
    } val_;
      
    XvaSignConvention_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const XvaSignConvention_& lhs, const XvaSignConvention_& rhs);
    friend struct ReadStringXvaSignConvention_;
    friend Vector_<XvaSignConvention_> XvaSignConventionListAll();
    friend bool operator<(const XvaSignConvention_& lhs, const XvaSignConvention_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit XvaSignConvention_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    XvaSignConvention_() : val_(Value_::_NOT_SET) {};
};

Vector_<XvaSignConvention_> XvaSignConventionListAll();

bool operator==(const XvaSignConvention_& lhs, const XvaSignConvention_& rhs);
inline bool operator!=(const XvaSignConvention_& lhs, const XvaSignConvention_& rhs) {return !(lhs == rhs);}
inline bool operator==(const XvaSignConvention_& lhs, XvaSignConvention_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const XvaSignConvention_& lhs, XvaSignConvention_::Value_ rhs) {return lhs.Switch() != rhs;}
