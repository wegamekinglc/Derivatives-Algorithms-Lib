

extern "C" __declspec(dllexport) OPER_* xl_XVA_BuildSnapshot
    (const OPER_* xl_model, const OPER_* xl_baseTrades, const OPER_* xl_observationDates, const OPER_* xl_settings, const OPER_* xl_extraSimDates)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_BuildSnapshot");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "baseTrades (input #2)";
        const Vector_<Handle_<Storable_>> baseTrades = Excel::ToHandleBaseVector(_env, xl_baseTrades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "settings (input #4)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = "extraSimDates (input #5)";
        const Vector_<Date_> extraSimDates = Excel::ToDateVector(xl_extraSimDates, true);
        argName = 0;
		Handle_<StorableXvaSnapshot_> snapshot;
        XVA_BuildSnapshot(model, baseTrades, observationDates, settings, extraSimDates, &snapshot);
        Excel::Retval_ retval;
        retval.Load(_env, snapshot);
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

struct XlRegister_XVA_BuildSnapshot_
{
    XlRegister_XVA_BuildSnapshot_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("Base portfolio XVA trade handles");
        argHelp.push_back("Observation grid dates starting on valuation date");
        argHelp.push_back("Key/value xVA configuration rows");
        argHelp.push_back("Optional extra simulation dates for future candidate trade fixings");
        Excel::Register("Base", "xl_XVA_BuildSnapshot", "XVA.BUILDSNAPSHOT", "Build a cached netting-set snapshot for fast pre-trade incremental xVA", "QQQQQQ", "model,baseTrades,observationDates,[settings],[extraSimDates]", argHelp, false);
    }
};
static XlRegister_XVA_BuildSnapshot_ The_XVA_BuildSnapshot_XlRegisterer;
