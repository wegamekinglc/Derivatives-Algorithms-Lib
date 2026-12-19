
bool operator==(const FdScheme_& lhs, const FdScheme_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<FdScheme_>& TheFdSchemeList() {
        RETURN_STATIC(Vector_<FdScheme_>);
    }
}    // leave local

Vector_<FdScheme_> FdSchemeListAll() {
   if (TheFdSchemeList().empty()) {
        TheFdSchemeList().emplace_back(FdScheme_::Value_::FORWARD);
        TheFdSchemeList().emplace_back(FdScheme_::Value_::CENTRAL);
   }
   return TheFdSchemeList();
}


const char* FdScheme_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::FORWARD:
        return "FORWARD";
    case Value_::CENTRAL:
        return "CENTRAL";
        
    }}

struct ReadStringFdScheme_
{
    ReadStringFdScheme_() {}

    bool operator()(const String_& src, FdScheme_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "FORWARD"))
        *val = FdScheme_::Value_::FORWARD;

	else if (String::Equivalent(src, "CENTRAL"))
        *val = FdScheme_::Value_::CENTRAL;
        else
            ret_val = false;
        return ret_val;
    }
};

FdScheme_::FdScheme_(const String_& src) {
    static const ReadStringFdScheme_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable FdScheme");
}



