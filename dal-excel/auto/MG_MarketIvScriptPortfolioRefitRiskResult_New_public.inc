

extern "C" __declspec(dllexport) OPER_* xl_MarketIvScriptPortfolioRefitRiskResult_New
    (const OPER_* xl_name, const OPER_* xl_request)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvScriptPortfolioRefitRiskResult_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
        argName = "request (input #2)";
        const Handle_<StorableMarketIvScriptPortfolioRefitRequest_> request = Excel::ToHandle<StorableMarketIvScriptPortfolioRefitRequest_>(_env, xl_request);
        argName = 0;
		Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_> result;
        MarketIvScriptPortfolioRefitRiskResult_New(name, request, &result);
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

struct XlRegister_MarketIvScriptPortfolioRefitRiskResult_New_
{
    XlRegister_MarketIvScriptPortfolioRefitRiskResult_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Result name");
        argHelp.push_back("Owning portfolio refit request");
        Excel::Register("Base", "xl_MarketIvScriptPortfolioRefitRiskResult_New", "MARKETIVSCRIPTPORTFOLIOREFITRISKRESULT.NEW", "Evaluate portfolio PV on the base and independently refitted sides", "QQQ", "name,request", argHelp, false);
    }
};
static XlRegister_MarketIvScriptPortfolioRefitRiskResult_New_ The_MarketIvScriptPortfolioRefitRiskResult_New_XlRegisterer;
