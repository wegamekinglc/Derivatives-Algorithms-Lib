
bool operator==(const InsideThresholdPolicy_& lhs, const InsideThresholdPolicy_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<InsideThresholdPolicy_>& TheInsideThresholdPolicyList() {
        RETURN_STATIC(Vector_<InsideThresholdPolicy_>);
    }
}    // leave local

Vector_<InsideThresholdPolicy_> InsideThresholdPolicyListAll() {
   if (TheInsideThresholdPolicyList().empty()) {
        TheInsideThresholdPolicyList().emplace_back(InsideThresholdPolicy_::Value_::RespectMta);
        TheInsideThresholdPolicyList().emplace_back(InsideThresholdPolicy_::Value_::ZeroInsideThreshold);
   }
   return TheInsideThresholdPolicyList();
}


const char* InsideThresholdPolicy_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::RespectMta:
        return "RespectMta";
    case Value_::ZeroInsideThreshold:
        return "ZeroInsideThreshold";
        
    }}

struct ReadStringInsideThresholdPolicy_
{
    ReadStringInsideThresholdPolicy_() {}

    bool operator()(const String_& src, InsideThresholdPolicy_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "RESPECTMTA"))
        *val = InsideThresholdPolicy_::Value_::RespectMta;

	else if (String::Equivalent(src, "ZEROINSIDETHRESHOLD"))
        *val = InsideThresholdPolicy_::Value_::ZeroInsideThreshold;
        else
            ret_val = false;
        return ret_val;
    }
};

InsideThresholdPolicy_::InsideThresholdPolicy_(const String_& src) {
    static const ReadStringInsideThresholdPolicy_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable InsideThresholdPolicy");
}



