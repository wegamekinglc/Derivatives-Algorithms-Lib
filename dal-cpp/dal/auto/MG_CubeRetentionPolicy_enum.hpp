#pragma once

class  CubeRetentionPolicy_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     None,
     NettingSetOnly,
     FullTradeCube,
     _N_VALUES
    } val_;
      
    CubeRetentionPolicy_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const CubeRetentionPolicy_& lhs, const CubeRetentionPolicy_& rhs);
    friend struct ReadStringCubeRetentionPolicy_;
    friend Vector_<CubeRetentionPolicy_> CubeRetentionPolicyListAll();
    friend bool operator<(const CubeRetentionPolicy_& lhs, const CubeRetentionPolicy_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit CubeRetentionPolicy_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    CubeRetentionPolicy_() : val_(Value_::_NOT_SET) {};
};

Vector_<CubeRetentionPolicy_> CubeRetentionPolicyListAll();

bool operator==(const CubeRetentionPolicy_& lhs, const CubeRetentionPolicy_& rhs);
inline bool operator!=(const CubeRetentionPolicy_& lhs, const CubeRetentionPolicy_& rhs) {return !(lhs == rhs);}
inline bool operator==(const CubeRetentionPolicy_& lhs, CubeRetentionPolicy_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const CubeRetentionPolicy_& lhs, CubeRetentionPolicy_::Value_ rhs) {return lhs.Switch() != rhs;}
