

extern "C" __declspec(dllexport) OPER_* xl_ScenarioReport_Get
    (const OPER_* xl_report, const OPER_* xl_table)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("ScenarioReport_Get");        
        argName = "report (input #1)";
        const Handle_<StorableScenarioReport_> report = Excel::ToHandle<StorableScenarioReport_>(_env, xl_report);
        argName = "table (input #2)";
        const String_ table = Excel::ToString(xl_table);
        argName = 0;
		Matrix_<Cell_> values;
        ScenarioReport_Get(report, table, &values);
        Excel::Retval_ retval;
        retval.Load(values);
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

struct XlRegister_ScenarioReport_Get_
{
    XlRegister_ScenarioReport_Get_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Portfolio change report");
        argHelp.push_back("Steps, Trades, Totals or Settings");
        Excel::Register("Base", "xl_ScenarioReport_Get", "SCENARIOREPORT.GET", "Read an ordered scenario report table", "QQQ", "report,table", argHelp, false);
    }
};
static XlRegister_ScenarioReport_Get_ The_ScenarioReport_Get_XlRegisterer;
