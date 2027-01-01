
bool operator==(const CubeRetentionPolicy_& lhs, const CubeRetentionPolicy_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<CubeRetentionPolicy_>& TheCubeRetentionPolicyList() {
        RETURN_STATIC(Vector_<CubeRetentionPolicy_>);
    }
}    // leave local

Vector_<CubeRetentionPolicy_> CubeRetentionPolicyListAll() {
   if (TheCubeRetentionPolicyList().empty()) {
        TheCubeRetentionPolicyList().emplace_back(CubeRetentionPolicy_::Value_::None);
        TheCubeRetentionPolicyList().emplace_back(CubeRetentionPolicy_::Value_::NettingSetOnly);
        TheCubeRetentionPolicyList().emplace_back(CubeRetentionPolicy_::Value_::FullTradeCube);
   }
   return TheCubeRetentionPolicyList();
}


const char* CubeRetentionPolicy_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::None:
        return "None";
    case Value_::NettingSetOnly:
        return "NettingSetOnly";
    case Value_::FullTradeCube:
        return "FullTradeCube";
        
    }}

struct ReadStringCubeRetentionPolicy_
{
    ReadStringCubeRetentionPolicy_() {}

    bool operator()(const String_& src, CubeRetentionPolicy_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "NONE"))
        *val = CubeRetentionPolicy_::Value_::None;

	else if (String::Equivalent(src, "NETTINGSETONLY"))
        *val = CubeRetentionPolicy_::Value_::NettingSetOnly;

	else if (String::Equivalent(src, "FULLTRADECUBE"))
        *val = CubeRetentionPolicy_::Value_::FullTradeCube;
        else
            ret_val = false;
        return ret_val;
    }
};

CubeRetentionPolicy_::CubeRetentionPolicy_(const String_& src) {
    static const ReadStringCubeRetentionPolicy_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable CubeRetentionPolicy");
}



