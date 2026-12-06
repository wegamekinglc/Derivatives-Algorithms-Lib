

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution
    (const OPER_* xl_result)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_> result = Excel::ToHandle<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>(_env, xl_result);
        argName = 0;
		Matrix_<Cell_> table;
        MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution(result, &table);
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

struct XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution_
{
    XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Owning quote risk result");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution", "MARKETIVEARLYEXERCISEPDEQUOTERISKRESULT.GET.EXECUTION", "Read planned and actual quote risk work", "QQ", "result", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution_ The_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution_XlRegisterer;
