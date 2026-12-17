

extern "C" __declspec(dllexport) OPER_* xl_LogDiscountShift_New
    (const OPER_* xl_componentKey, const OPER_* xl_nodeDate, const OPER_* xl_amount)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("LogDiscountShift_New");        
        argName = "componentKey (input #1)";
        const String_ componentKey = Excel::ToString(xl_componentKey);
        argName = "nodeDate (input #2)";
        const Date_ nodeDate = Excel::ToDate(xl_nodeDate);
        argName = "amount (input #3)";
        const double amount = Excel::ToDouble(xl_amount);
        argName = 0;
		Handle_<StorableScenarioShift_> shift;
        LogDiscountShift_New(componentKey, nodeDate, amount, &shift);
        Excel::Retval_ retval;
        retval.Load(_env, shift);
        return retval.ToXloper();
    }
    catch (std::exception& e)
    {
        return Excel::Error(e.what(), argName);
    }
    catch (...)
    {
        return Excel::Error("Unknown error", argName);
    }
}

struct XlRegister_LogDiscountShift_New_
{
    XlRegister_LogDiscountShift_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Curve identifier");
        argHelp.push_back("Date of an existing non-anchor node");
        argHelp.push_back("Absolute change in the natural log of the discount factor");
        Excel::Register("Base", "xl_LogDiscountShift_New", "LOGDISCOUNTSHIFT.NEW", "Add a shift to a log discount factor node", "QQQQ", "componentKey,nodeDate,amount", argHelp, false);
    }
};
static XlRegister_LogDiscountShift_New_ The_LogDiscountShift_New_XlRegisterer;
