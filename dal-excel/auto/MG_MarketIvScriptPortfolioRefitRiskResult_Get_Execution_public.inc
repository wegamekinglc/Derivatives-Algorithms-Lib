

extern "C" __declspec(dllexport) OPER_* xl_MarketIvScriptPortfolioRefitRiskResult_Get_Execution
    (const OPER_* xl_result)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvScriptPortfolioRefitRiskResult_Get_Execution");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_> result = Excel::ToHandle<StorableMarketIvScriptPortfolioRefitRiskResult_>(_env, xl_result);
        argName = 0;
		Matrix_<Cell_> table;
        MarketIvScriptPortfolioRefitRiskResult_Get_Execution(result, &table);
        Excel::Retval_ retval;
        retval.Load(table);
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

struct XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_Execution_
{
    XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_Execution_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Portfolio quote-refit result");
        Excel::Register("Base", "xl_MarketIvScriptPortfolioRefitRiskResult_Get_Execution", "MARKETIVSCRIPTPORTFOLIOREFITRISKRESULT.GET.EXECUTION", "Return planned and actual refit, path, trade and workspace work counts", "QQ", "result", argHelp, false);
    }
};
static XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_Execution_ The_MarketIvScriptPortfolioRefitRiskResult_Get_Execution_XlRegisterer;
