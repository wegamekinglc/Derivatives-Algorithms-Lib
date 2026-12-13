

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid
    (const OPER_* xl_result, const OPER_* xl_trade_id)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_> result = Excel::ToHandle<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>(_env, xl_result);
        argName = "trade_id"; Excel::ValidateRiskRequestText(xl_trade_id, "trade_id");
        argName = "trade_id (input #2)";
        const String_ trade_id = Excel::ToString(xl_trade_id);
        argName = 0;
		Matrix_<Cell_> table;
        MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid(result, trade_id, &table);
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

struct XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid_
{
    XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Owning quote risk result");
        argHelp.push_back("Portfolio trade ID");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid", "MARKETIVEARLYEXERCISEPDEPORTFOLIOQUOTERISKRESULT.GET.TIMEGRID", "Read the common time grid for one portfolio trade", "QQQ", "result,trade_id", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid_ The_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid_XlRegisterer;
