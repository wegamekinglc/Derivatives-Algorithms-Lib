

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeResult_Get_TimeGrid
    (const OPER_* xl_result)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeResult_Get_TimeGrid");        
        argName = "result (input #1)";
        const Handle_<StorableMarketIvEarlyExercisePdeResult_> result = Excel::ToHandle<StorableMarketIvEarlyExercisePdeResult_>(_env, xl_result);
        argName = 0;
		Matrix_<Cell_> table;
        MarketIvEarlyExercisePdeResult_Get_TimeGrid(result, &table);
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

struct XlRegister_MarketIvEarlyExercisePdeResult_Get_TimeGrid_
{
    XlRegister_MarketIvEarlyExercisePdeResult_Get_TimeGrid_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Owning result handle");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeResult_Get_TimeGrid", "MARKETIVEARLYEXERCISEPDERESULT.GET.TIMEGRID", "Copy rollback times, scheduled events and carry knots", "QQ", "result", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeResult_Get_TimeGrid_ The_MarketIvEarlyExercisePdeResult_Get_TimeGrid_XlRegisterer;
