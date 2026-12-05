

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary
    (const OPER_* xl_result)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_> result = Excel::ToHandle<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>(_env, xl_result);
        argName = 0;
		Matrix_<Cell_> table;
        MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary(result, &table);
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

struct XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary_
{
    XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Owning quote risk result");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary", "MARKETIVEARLYEXERCISEPDEQUOTERISKRESULT.GET.SUMMARY", "Read overall status and base diagnostics", "QQ", "result", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary_ The_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary_XlRegisterer;
