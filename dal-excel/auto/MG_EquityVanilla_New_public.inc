

extern "C" __declspec(dllexport) OPER_* xl_EquityVanilla_New
    (const OPER_* xl_optionType, const OPER_* xl_strike, const OPER_* xl_exerciseDates)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("EquityVanilla_New");        
        argName = "optionType (input #1)";
        const String_ optionType = Excel::ToString(xl_optionType);
        argName = "strike (input #2)";
        const double strike = Excel::ToDouble(xl_strike);
        argName = "exerciseDates (input #3)";
        const Vector_<Date_> exerciseDates = Excel::ToDateVector(xl_exerciseDates);
        argName = 0;
		Handle_<StorableEquityVanilla_> contract;
        EquityVanilla_New(optionType, strike, exerciseDates, &contract);
        Excel::Retval_ retval;
        retval.Load(_env, contract);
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

struct XlRegister_EquityVanilla_New_
{
    XlRegister_EquityVanilla_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("CALL or PUT");
        argHelp.push_back("Positive strike");
        argHelp.push_back("Increasing exercise dates");
        Excel::Register("Base", "xl_EquityVanilla_New", "EQUITYVANILLA.NEW", "Create an equity contract with explicit exercise dates", "QQQQ", "optionType,strike,exerciseDates", argHelp, false);
    }
};
static XlRegister_EquityVanilla_New_ The_EquityVanilla_New_XlRegisterer;
