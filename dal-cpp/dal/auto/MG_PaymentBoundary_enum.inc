
bool operator==(const PaymentBoundary_& lhs, const PaymentBoundary_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<PaymentBoundary_>& ThePaymentBoundaryList() {
        RETURN_STATIC(Vector_<PaymentBoundary_>);
    }
}    // leave local

Vector_<PaymentBoundary_> PaymentBoundaryListAll() {
   if (ThePaymentBoundaryList().empty()) {
        ThePaymentBoundaryList().emplace_back(PaymentBoundary_::Value_::PrePayment);
        ThePaymentBoundaryList().emplace_back(PaymentBoundary_::Value_::PostPayment);
   }
   return ThePaymentBoundaryList();
}


const char* PaymentBoundary_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::PrePayment:
        return "PrePayment";
    case Value_::PostPayment:
        return "PostPayment";
        
    }}

struct ReadStringPaymentBoundary_
{
    ReadStringPaymentBoundary_() {}

    bool operator()(const String_& src, PaymentBoundary_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "PREPAYMENT"))
        *val = PaymentBoundary_::Value_::PrePayment;

	else if (String::Equivalent(src, "POSTPAYMENT"))
        *val = PaymentBoundary_::Value_::PostPayment;
        else
            ret_val = false;
        return ret_val;
    }
};

PaymentBoundary_::PaymentBoundary_(const String_& src) {
    static const ReadStringPaymentBoundary_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable PaymentBoundary");
}



