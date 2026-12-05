

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeQuoteRiskResult_New
    (const OPER_* xl_name, const OPER_* xl_request)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeQuoteRiskResult_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeQuoteRiskResult_New; name");
        argName = "request (input #2)";
        const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_> request = Excel::ToHandle<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_>(_env, xl_request);
        argName = 0;
		Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_> result;
        MarketIvEarlyExercisePdeQuoteRiskResult_New(name, request, &result);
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

struct XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_New_
{
    XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Object name");
        argHelp.push_back("Owning quote risk request");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeQuoteRiskResult_New", "MARKETIVEARLYEXERCISEPDEQUOTERISKRESULT.NEW", "Refit and reprice both sides of two bumps on a shared time grid", "QQQ", "name,request", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_New_ The_MarketIvEarlyExercisePdeQuoteRiskResult_New_XlRegisterer;
