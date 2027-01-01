#pragma once

class  MvaModelMode_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     StaticScalarScale,
     SensitivitySimmProxy,
     _N_VALUES
    } val_;
      
    MvaModelMode_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const MvaModelMode_& lhs, const MvaModelMode_& rhs);
    friend struct ReadStringMvaModelMode_;
    friend Vector_<MvaModelMode_> MvaModelModeListAll();
    friend bool operator<(const MvaModelMode_& lhs, const MvaModelMode_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit MvaModelMode_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    MvaModelMode_() : val_(Value_::_NOT_SET) {};
};

Vector_<MvaModelMode_> MvaModelModeListAll();

bool operator==(const MvaModelMode_& lhs, const MvaModelMode_& rhs);
inline bool operator!=(const MvaModelMode_& lhs, const MvaModelMode_& rhs) {return !(lhs == rhs);}
inline bool operator==(const MvaModelMode_& lhs, MvaModelMode_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const MvaModelMode_& lhs, MvaModelMode_::Value_ rhs) {return lhs.Switch() != rhs;}
