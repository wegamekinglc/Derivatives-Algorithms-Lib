
bool operator==(const GSRSLVVarianceScheme_& lhs, const GSRSLVVarianceScheme_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<GSRSLVVarianceScheme_>& TheGSRSLVVarianceSchemeList() {
        RETURN_STATIC(Vector_<GSRSLVVarianceScheme_>);
    }
}    // leave local

Vector_<GSRSLVVarianceScheme_> GSRSLVVarianceSchemeListAll() {
   if (TheGSRSLVVarianceSchemeList().empty()) {
        TheGSRSLVVarianceSchemeList().emplace_back(GSRSLVVarianceScheme_::Value_::FullTruncationEuler);
        TheGSRSLVVarianceSchemeList().emplace_back(GSRSLVVarianceScheme_::Value_::AndersenQE);
   }
   return TheGSRSLVVarianceSchemeList();
}


const char* GSRSLVVarianceScheme_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::FullTruncationEuler:
        return "FullTruncationEuler";
    case Value_::AndersenQE:
        return "AndersenQE";
        
    }}

struct ReadStringGSRSLVVarianceScheme_
{
    ReadStringGSRSLVVarianceScheme_() {}

    bool operator()(const String_& src, GSRSLVVarianceScheme_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "FULLTRUNCATIONEULER"))
        *val = GSRSLVVarianceScheme_::Value_::FullTruncationEuler;

	else if (String::Equivalent(src, "ANDERSENQE"))
        *val = GSRSLVVarianceScheme_::Value_::AndersenQE;
        else
            ret_val = false;
        return ret_val;
    }
};

GSRSLVVarianceScheme_::GSRSLVVarianceScheme_(const String_& src) {
    static const ReadStringGSRSLVVarianceScheme_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable GSRSLVVarianceScheme");
}



