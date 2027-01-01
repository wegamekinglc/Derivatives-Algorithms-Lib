

extern "C" __declspec(dllexport) OPER_* xl_XVA_FastIncremental
    (const OPER_* xl_snapshot, const OPER_* xl_candidateTrades)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_FastIncremental");        
        argName = "snapshot (input #1)";
        const Handle_<StorableXvaSnapshot_> snapshot = Excel::ToHandle<StorableXvaSnapshot_>(_env, xl_snapshot);
        argName = "candidateTrades (input #2)";
        const Vector_<Handle_<Storable_>> candidateTrades = Excel::ToHandleBaseVector(_env, xl_candidateTrades);
        argName = 0;
		Handle_<StorableXvaIncrementalResult_> result;
        XVA_FastIncremental(snapshot, candidateTrades, &result);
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

struct XlRegister_XVA_FastIncremental_
{
    XlRegister_XVA_FastIncremental_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Cached netting-set snapshot handle");
        argHelp.push_back("Candidate XVA trade handles");
        Excel::Register("Base", "xl_XVA_FastIncremental", "XVA.FASTINCREMENTAL", "Compute fast pre-trade incremental xVA using a cached netting-set snapshot", "QQQ", "snapshot,candidateTrades", argHelp, false);
    }
};
static XlRegister_XVA_FastIncremental_ The_XVA_FastIncremental_XlRegisterer;
