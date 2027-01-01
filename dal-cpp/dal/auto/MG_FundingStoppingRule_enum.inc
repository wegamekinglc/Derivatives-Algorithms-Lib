
bool operator==(const FundingStoppingRule_& lhs, const FundingStoppingRule_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<FundingStoppingRule_>& TheFundingStoppingRuleList() {
        RETURN_STATIC(Vector_<FundingStoppingRule_>);
    }
}    // leave local

Vector_<FundingStoppingRule_> FundingStoppingRuleListAll() {
   if (TheFundingStoppingRuleList().empty()) {
        TheFundingStoppingRuleList().emplace_back(FundingStoppingRule_::Value_::NoDefault);
        TheFundingStoppingRuleList().emplace_back(FundingStoppingRule_::Value_::CounterpartyDefault);
        TheFundingStoppingRuleList().emplace_back(FundingStoppingRule_::Value_::OwnDefault);
        TheFundingStoppingRuleList().emplace_back(FundingStoppingRule_::Value_::FirstToDefault);
   }
   return TheFundingStoppingRuleList();
}


const char* FundingStoppingRule_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::NoDefault:
        return "NoDefault";
    case Value_::CounterpartyDefault:
        return "CounterpartyDefault";
    case Value_::OwnDefault:
        return "OwnDefault";
    case Value_::FirstToDefault:
        return "FirstToDefault";
        
    }}

struct ReadStringFundingStoppingRule_
{
    ReadStringFundingStoppingRule_() {}

    bool operator()(const String_& src, FundingStoppingRule_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "NODEFAULT"))
        *val = FundingStoppingRule_::Value_::NoDefault;

	else if (String::Equivalent(src, "COUNTERPARTYDEFAULT"))
        *val = FundingStoppingRule_::Value_::CounterpartyDefault;

	else if (String::Equivalent(src, "OWNDEFAULT"))
        *val = FundingStoppingRule_::Value_::OwnDefault;

	else if (String::Equivalent(src, "FIRSTTODEFAULT"))
        *val = FundingStoppingRule_::Value_::FirstToDefault;
        else
            ret_val = false;
        return ret_val;
    }
};

FundingStoppingRule_::FundingStoppingRule_(const String_& src) {
    static const ReadStringFundingStoppingRule_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable FundingStoppingRule");
}



