

extern "C" __declspec(dllexport) OPER_* xl_SpotShift_New
    (const OPER_* xl_optionId, const OPER_* xl_multiplier, const OPER_* xl_amount)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("SpotShift_New");        
        argName = "optionId (input #1)";
        const String_ optionId = Excel::ToString(xl_optionId);
        argName = "multiplier (input #2)";
        const double multiplier = Excel::ToDouble(xl_multiplier);
        argName = "amount (input #3)";
        const double amount = Excel::ToDouble(xl_amount);
        argName = 0;
		Handle_<StorableScenarioShift_> shift;
        SpotShift_New(optionId, multiplier, amount, &shift);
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

struct XlRegister_SpotShift_New_
{
    XlRegister_SpotShift_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Scenario option identifier");
        argHelp.push_back("Factor applied to the current spot");
        argHelp.push_back("Additive spot shift");
        Excel::Register("Base", "xl_SpotShift_New", "SPOTSHIFT.NEW", "Multiply the current spot and then add an amount", "QQQQ", "optionId,multiplier,amount", argHelp, false);
    }
};
static XlRegister_SpotShift_New_ The_SpotShift_New_XlRegisterer;
