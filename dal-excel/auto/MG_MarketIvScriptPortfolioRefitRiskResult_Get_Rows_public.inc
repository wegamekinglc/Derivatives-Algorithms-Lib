

extern "C" __declspec(dllexport) OPER_* xl_MarketIvScriptPortfolioRefitRiskResult_Get_Rows
    (const OPER_* xl_result)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvScriptPortfolioRefitRiskResult_Get_Rows");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_> result = Excel::ToHandle<StorableMarketIvScriptPortfolioRefitRiskResult_>(_env, xl_result);
        argName = 0;
		Matrix_<Cell_> rows;
        MarketIvScriptPortfolioRefitRiskResult_Get_Rows(result, &rows);
        Excel::Retval_ retval;
        retval.Load(rows);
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

struct XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_Rows_
{
    XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_Rows_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Portfolio quote-refit result");
        Excel::Register("Base", "xl_MarketIvScriptPortfolioRefitRiskResult_Get_Rows", "MARKETIVSCRIPTPORTFOLIOREFITRISKRESULT.GET.ROWS", "Portfolio PVs, paired statistics, fit branches and failed trade IDs", "QQ", "result", argHelp, false);
    }
};
static XlRegister_MarketIvScriptPortfolioRefitRiskResult_Get_Rows_ The_MarketIvScriptPortfolioRefitRiskResult_Get_Rows_XlRegisterer;
