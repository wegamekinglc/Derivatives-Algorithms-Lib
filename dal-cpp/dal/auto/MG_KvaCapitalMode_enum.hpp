#pragma once

class  KvaCapitalMode_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     ExposureProfileProxy,
     CustomProfile,
     _N_VALUES
    } val_;
      
    KvaCapitalMode_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const KvaCapitalMode_& lhs, const KvaCapitalMode_& rhs);
    friend struct ReadStringKvaCapitalMode_;
    friend Vector_<KvaCapitalMode_> KvaCapitalModeListAll();
    friend bool operator<(const KvaCapitalMode_& lhs, const KvaCapitalMode_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit KvaCapitalMode_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    KvaCapitalMode_() : val_(Value_::_NOT_SET) {};
};

Vector_<KvaCapitalMode_> KvaCapitalModeListAll();

bool operator==(const KvaCapitalMode_& lhs, const KvaCapitalMode_& rhs);
inline bool operator!=(const KvaCapitalMode_& lhs, const KvaCapitalMode_& rhs) {return !(lhs == rhs);}
inline bool operator==(const KvaCapitalMode_& lhs, KvaCapitalMode_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const KvaCapitalMode_& lhs, KvaCapitalMode_::Value_ rhs) {return lhs.Switch() != rhs;}
