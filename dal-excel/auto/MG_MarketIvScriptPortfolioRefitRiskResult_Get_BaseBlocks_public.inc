

extern "C" __declspec(dllexport) OPER_* xl_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks
    (const OPER_* xl_result)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_> result = Excel::ToHandle<StorableMarketIvScriptPortfolioRefitRiskResult_>(_env, xl_result);
        argName = 0;
		Vector_<double> means;
        MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks(result, &means);
        Excel::Retval_ retval;
        retval.Load(means);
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

struct XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks_
{
    XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Portfolio quote-refit result");
        Excel::Register("Base", "xl_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks", "MARKETIVSCRIPTPORTFOLIOREFITRISKRESULT.GET.BASEBLOCKS", "Base portfolio mean PV of each sampling block in path order", "QQ", "result", argHelp, false);
    }
};
static XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks_ The_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks_XlRegisterer;
