
bool operator==(const KvaCapitalMode_& lhs, const KvaCapitalMode_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<KvaCapitalMode_>& TheKvaCapitalModeList() {
        RETURN_STATIC(Vector_<KvaCapitalMode_>);
    }
}    // leave local

Vector_<KvaCapitalMode_> KvaCapitalModeListAll() {
   if (TheKvaCapitalModeList().empty()) {
        TheKvaCapitalModeList().emplace_back(KvaCapitalMode_::Value_::ExposureProfileProxy);
        TheKvaCapitalModeList().emplace_back(KvaCapitalMode_::Value_::CustomProfile);
   }
   return TheKvaCapitalModeList();
}


const char* KvaCapitalMode_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::ExposureProfileProxy:
        return "ExposureProfileProxy";
    case Value_::CustomProfile:
        return "CustomProfile";
        
    }}

struct ReadStringKvaCapitalMode_
{
    ReadStringKvaCapitalMode_() {}

    bool operator()(const String_& src, KvaCapitalMode_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "EXPOSUREPROFILEPROXY"))
        *val = KvaCapitalMode_::Value_::ExposureProfileProxy;

	else if (String::Equivalent(src, "CUSTOMPROFILE"))
        *val = KvaCapitalMode_::Value_::CustomProfile;
        else
            ret_val = false;
        return ret_val;
    }
};

KvaCapitalMode_::KvaCapitalMode_(const String_& src) {
    static const ReadStringKvaCapitalMode_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable KvaCapitalMode");
}



