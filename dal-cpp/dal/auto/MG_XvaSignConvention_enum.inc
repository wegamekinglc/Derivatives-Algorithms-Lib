
bool operator==(const XvaSignConvention_& lhs, const XvaSignConvention_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<XvaSignConvention_>& TheXvaSignConventionList() {
        RETURN_STATIC(Vector_<XvaSignConvention_>);
    }
}    // leave local

Vector_<XvaSignConvention_> XvaSignConventionListAll() {
   if (TheXvaSignConventionList().empty()) {
        TheXvaSignConventionList().emplace_back(XvaSignConvention_::Value_::ValueImpact);
        TheXvaSignConventionList().emplace_back(XvaSignConvention_::Value_::ChargePositive);
   }
   return TheXvaSignConventionList();
}


const char* XvaSignConvention_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::ValueImpact:
        return "ValueImpact";
    case Value_::ChargePositive:
        return "ChargePositive";
        
    }}

struct ReadStringXvaSignConvention_
{
    ReadStringXvaSignConvention_() {}

    bool operator()(const String_& src, XvaSignConvention_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "VALUEIMPACT"))
        *val = XvaSignConvention_::Value_::ValueImpact;

	else if (String::Equivalent(src, "CHARGEPOSITIVE"))
        *val = XvaSignConvention_::Value_::ChargePositive;
        else
            ret_val = false;
        return ret_val;
    }
};

XvaSignConvention_::XvaSignConvention_(const String_& src) {
    static const ReadStringXvaSignConvention_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable XvaSignConvention");
}



