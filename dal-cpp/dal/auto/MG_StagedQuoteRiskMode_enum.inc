
bool operator==(const StagedQuoteRiskMode_& lhs, const StagedQuoteRiskMode_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<StagedQuoteRiskMode_>& TheStagedQuoteRiskModeList() {
        RETURN_STATIC(Vector_<StagedQuoteRiskMode_>);
    }
}    // leave local

Vector_<StagedQuoteRiskMode_> StagedQuoteRiskModeListAll() {
   if (TheStagedQuoteRiskModeList().empty()) {
        TheStagedQuoteRiskModeList().emplace_back(StagedQuoteRiskMode_::Value_::TWO_STAGE);
        TheStagedQuoteRiskModeList().emplace_back(StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT);
   }
   return TheStagedQuoteRiskModeList();
}


const char* StagedQuoteRiskMode_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::TWO_STAGE:
        return "TWO_STAGE";
    case Value_::SHARED_OIS_DISCOUNT:
        return "SHARED_OIS_DISCOUNT";
        
    }}

struct ReadStringStagedQuoteRiskMode_
{
    ReadStringStagedQuoteRiskMode_() {}

    bool operator()(const String_& src, StagedQuoteRiskMode_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "TWOSTAGE"))
        *val = StagedQuoteRiskMode_::Value_::TWO_STAGE;

	else if (String::Equivalent(src, "SHAREDOISDISCOUNT"))
        *val = StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT;
        else
            ret_val = false;
        return ret_val;
    }
};

StagedQuoteRiskMode_::StagedQuoteRiskMode_(const String_& src) {
    static const ReadStringStagedQuoteRiskMode_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable StagedQuoteRiskMode");
}



