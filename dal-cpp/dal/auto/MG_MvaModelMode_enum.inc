
bool operator==(const MvaModelMode_& lhs, const MvaModelMode_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<MvaModelMode_>& TheMvaModelModeList() {
        RETURN_STATIC(Vector_<MvaModelMode_>);
    }
}    // leave local

Vector_<MvaModelMode_> MvaModelModeListAll() {
   if (TheMvaModelModeList().empty()) {
        TheMvaModelModeList().emplace_back(MvaModelMode_::Value_::StaticScalarScale);
        TheMvaModelModeList().emplace_back(MvaModelMode_::Value_::SensitivitySimmProxy);
   }
   return TheMvaModelModeList();
}


const char* MvaModelMode_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::StaticScalarScale:
        return "StaticScalarScale";
    case Value_::SensitivitySimmProxy:
        return "SensitivitySimmProxy";
        
    }}

struct ReadStringMvaModelMode_
{
    ReadStringMvaModelMode_() {}

    bool operator()(const String_& src, MvaModelMode_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "STATICSCALARSCALE"))
        *val = MvaModelMode_::Value_::StaticScalarScale;

	else if (String::Equivalent(src, "SENSITIVITYSIMMPROXY"))
        *val = MvaModelMode_::Value_::SensitivitySimmProxy;
        else
            ret_val = false;
        return ret_val;
    }
};

MvaModelMode_::MvaModelMode_(const String_& src) {
    static const ReadStringMvaModelMode_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable MvaModelMode");
}



