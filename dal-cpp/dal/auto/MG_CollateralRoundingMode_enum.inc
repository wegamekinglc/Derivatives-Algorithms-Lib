
bool operator==(const CollateralRoundingMode_& lhs, const CollateralRoundingMode_& rhs) {return lhs.val_ == rhs.val_;}
namespace {
    Vector_<CollateralRoundingMode_>& TheCollateralRoundingModeList() {
        RETURN_STATIC(Vector_<CollateralRoundingMode_>);
    }
}    // leave local

Vector_<CollateralRoundingMode_> CollateralRoundingModeListAll() {
   if (TheCollateralRoundingModeList().empty()) {
        TheCollateralRoundingModeList().emplace_back(CollateralRoundingMode_::Value_::None);
        TheCollateralRoundingModeList().emplace_back(CollateralRoundingMode_::Value_::Nearest);
        TheCollateralRoundingModeList().emplace_back(CollateralRoundingMode_::Value_::Up);
        TheCollateralRoundingModeList().emplace_back(CollateralRoundingMode_::Value_::Down);
   }
   return TheCollateralRoundingModeList();
}


const char* CollateralRoundingMode_::String() const {
    switch (val_)
    {
    default:
    case Value_::_NOT_SET:
        return 0;
        case Value_::None:
        return "None";
    case Value_::Nearest:
        return "Nearest";
    case Value_::Up:
        return "Up";
    case Value_::Down:
        return "Down";
        
    }}

struct ReadStringCollateralRoundingMode_
{
    ReadStringCollateralRoundingMode_() {}

    bool operator()(const String_& src, CollateralRoundingMode_::Value_* val) const    // returns true iff recognized input
    {
        bool ret_val = true;
        if (0);	// otiose code to allow regular else-if structure
        else if (src.empty())
        { ret_val = false; }
        
	else if (String::Equivalent(src, "NONE"))
        *val = CollateralRoundingMode_::Value_::None;

	else if (String::Equivalent(src, "NEAREST"))
        *val = CollateralRoundingMode_::Value_::Nearest;

	else if (String::Equivalent(src, "UP"))
        *val = CollateralRoundingMode_::Value_::Up;

	else if (String::Equivalent(src, "DOWN"))
        *val = CollateralRoundingMode_::Value_::Down;
        else
            ret_val = false;
        return ret_val;
    }
};

CollateralRoundingMode_::CollateralRoundingMode_(const String_& src) {
    static const ReadStringCollateralRoundingMode_ READ_FIXED;    // allows precomputation for speed, in constructor
    if (READ_FIXED(src, &val_))
        return;
    THROW("'" + src + "' is not a recognizable CollateralRoundingMode");
}



