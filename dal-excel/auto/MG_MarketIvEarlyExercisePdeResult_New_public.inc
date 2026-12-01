

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeResult_New
    (const OPER_* xl_name, const OPER_* xl_request)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeResult_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeResult_New; name");
        argName = "request (input #2)";
        const Handle_<StorableMarketIvEarlyExercisePdeRequest_> request = Excel::ToHandle<StorableMarketIvEarlyExercisePdeRequest_>(_env, xl_request);
        argName = 0;
		Handle_<StorableMarketIvEarlyExercisePdeResult_> result;
        MarketIvEarlyExercisePdeResult_New(name, request, &result);
        Excel::Retval_ retval;
        retval.Load(_env, result);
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

struct XlRegister_MarketIvEarlyExercisePdeResult_New_
{
    XlRegister_MarketIvEarlyExercisePdeResult_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Object name");
        argHelp.push_back("Owning request handle");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeResult_New", "MARKETIVEARLYEXERCISEPDERESULT.NEW", "Price an early exercise option using market local volatility", "QQQ", "name,request", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeResult_New_ The_MarketIvEarlyExercisePdeResult_New_XlRegisterer;
