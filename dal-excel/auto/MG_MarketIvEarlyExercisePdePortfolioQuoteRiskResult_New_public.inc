

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New
    (const OPER_* xl_name, const OPER_* xl_request)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New; name");
        argName = "request (input #2)";
        const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_> request = Excel::ToHandle<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_>(_env, xl_request);
        argName = 0;
		Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_> result;
        MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New(name, request, &result);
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

struct XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New_
{
    XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Object name");
        argHelp.push_back("Owning quote risk request");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New", "MARKETIVEARLYEXERCISEPDEPORTFOLIOQUOTERISKRESULT.NEW", "Evaluate trade and weighted portfolio market IV quote risk", "QQQ", "name,request", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New_ The_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New_XlRegisterer;
