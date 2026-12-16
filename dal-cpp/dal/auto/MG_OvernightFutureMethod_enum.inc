
bool operator==(const OvernightFutureMethod_& lhs, const OvernightFutureMethod_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<OvernightFutureMethod_>& TheOvernightFutureMethodList() {
        RETURN_STATIC(Vector_<OvernightFutureMethod_>);
    }
}    // leave local

Vector_<OvernightFutureMethod_> OvernightFutureMethodListAll() {
   if (TheOvernightFutureMethodList().empty()) {
        TheOvernightFutureMethodList().emplace_back(OvernightFutureMethod_::Value_::Arithmetic);
        TheOvernightFutureMethodList().emplace_back(OvernightFutureMethod_::Value_::Compound);
   }
   return TheOvernightFutureMethodList();
}


const char* OvernightFutureMethod_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::Arithmetic:
        return "Arithmetic";
    case Value_::Compound:
        return "Compound";

    }}

struct ReadStringOvernightFutureMethod_
{
    ReadStringOvernightFutureMethod_() {}

    bool operator()(const String_& src, OvernightFutureMethod_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }

	else if (String::Equivalent(src, "ARITHMETIC"))
        *val = OvernightFutureMethod_::Value_::Arithmetic;

	else if (String::Equivalent(src, "COMPOUND"))
        *val = OvernightFutureMethod_::Value_::Compound;
        else
            ret_val = false;
        return ret_val;
    }
};

OvernightFutureMethod_::OvernightFutureMethod_(const String_& src) {
    static const ReadStringOvernightFutureMethod_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable OvernightFutureMethod");
}
