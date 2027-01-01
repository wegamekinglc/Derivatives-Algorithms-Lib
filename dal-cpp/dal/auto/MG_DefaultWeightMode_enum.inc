
bool operator==(const DefaultWeightMode_& lhs, const DefaultWeightMode_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<DefaultWeightMode_>& TheDefaultWeightModeList() {
        RETURN_STATIC(Vector_<DefaultWeightMode_>);
    }
}    // leave local

Vector_<DefaultWeightMode_> DefaultWeightModeListAll() {
   if (TheDefaultWeightModeList().empty()) {
        TheDefaultWeightModeList().emplace_back(DefaultWeightMode_::Value_::Unilateral);
        TheDefaultWeightModeList().emplace_back(DefaultWeightMode_::Value_::BilateralFirstToDefault);
   }
   return TheDefaultWeightModeList();
}


const char* DefaultWeightMode_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::Unilateral:
        return "Unilateral";
    case Value_::BilateralFirstToDefault:
        return "BilateralFirstToDefault";
        
    }}

struct ReadStringDefaultWeightMode_
{
    ReadStringDefaultWeightMode_() {}

    bool operator()(const String_& src, DefaultWeightMode_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "UNILATERAL"))
        *val = DefaultWeightMode_::Value_::Unilateral;

	else if (String::Equivalent(src, "BILATERALFIRSTTODEFAULT"))
        *val = DefaultWeightMode_::Value_::BilateralFirstToDefault;
        else
            ret_val = false;
        return ret_val;
    }
};

DefaultWeightMode_::DefaultWeightMode_(const String_& src) {
    static const ReadStringDefaultWeightMode_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable DefaultWeightMode");
}



