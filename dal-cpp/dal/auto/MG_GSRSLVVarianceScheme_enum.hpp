#pragma once

class  GSRSLVVarianceScheme_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     FullTruncationEuler,
     AndersenQE,
     _N_VALUES
    } val_;
      
    GSRSLVVarianceScheme_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const GSRSLVVarianceScheme_& lhs, const GSRSLVVarianceScheme_& rhs);
    friend struct ReadStringGSRSLVVarianceScheme_;
    friend Vector_<GSRSLVVarianceScheme_> GSRSLVVarianceSchemeListAll();
    friend bool operator<(const GSRSLVVarianceScheme_& lhs, const GSRSLVVarianceScheme_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit GSRSLVVarianceScheme_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    GSRSLVVarianceScheme_() : val_(Value_::_NOT_SET) {};
};

Vector_<GSRSLVVarianceScheme_> GSRSLVVarianceSchemeListAll();

bool operator==(const GSRSLVVarianceScheme_& lhs, const GSRSLVVarianceScheme_& rhs);
inline bool operator!=(const GSRSLVVarianceScheme_& lhs, const GSRSLVVarianceScheme_& rhs) {return !(lhs == rhs);}
inline bool operator==(const GSRSLVVarianceScheme_& lhs, GSRSLVVarianceScheme_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const GSRSLVVarianceScheme_& lhs, GSRSLVVarianceScheme_::Value_ rhs) {return lhs.Switch() != rhs;}
