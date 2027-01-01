#pragma once

class  PaymentBoundary_
{
public:
    enum class Value_ : char
    {
     _NOT_SET=-1,
     PrePayment,
     PostPayment,
     _N_VALUES
    } val_;
      
    PaymentBoundary_(Value_ val) : val_(val) {
        REQUIRE(val < Value_::_N_VALUES, "val is not valid");
    }
private:
    friend bool operator==(const PaymentBoundary_& lhs, const PaymentBoundary_& rhs);
    friend struct ReadStringPaymentBoundary_;
    friend Vector_<PaymentBoundary_> PaymentBoundaryListAll();
    friend bool operator<(const PaymentBoundary_& lhs, const PaymentBoundary_& rhs) {
        return lhs.val_ < rhs.val_;
    }
public:
    explicit PaymentBoundary_(const String_& src);
    const char* String() const;
    Value_ Switch() const {return val_;}
    PaymentBoundary_() : val_(Value_::_NOT_SET) {};
};

Vector_<PaymentBoundary_> PaymentBoundaryListAll();

bool operator==(const PaymentBoundary_& lhs, const PaymentBoundary_& rhs);
inline bool operator!=(const PaymentBoundary_& lhs, const PaymentBoundary_& rhs) {return !(lhs == rhs);}
inline bool operator==(const PaymentBoundary_& lhs, PaymentBoundary_::Value_ rhs) {return lhs.Switch() == rhs;}
inline bool operator!=(const PaymentBoundary_& lhs, PaymentBoundary_::Value_ rhs) {return lhs.Switch() != rhs;}
