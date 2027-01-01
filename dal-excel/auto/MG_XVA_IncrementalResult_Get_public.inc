

extern "C" __declspec(dllexport) OPER_* xl_XVA_IncrementalResult_Get
    (const OPER_* xl_result, const OPER_* xl_attribute)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_IncrementalResult_Get");        
        argName = "result (input #1)";
        const Handle_<StorableXvaIncrementalResult_> result = Excel::ToHandle<StorableXvaIncrementalResult_>(_env, xl_result);
        argName = "attribute (input #2)";
        const String_ attribute = Excel::ToString(xl_attribute);
        argName = 0;
		Matrix_<Cell_> value;
        XVA_IncrementalResult_Get(result, attribute, &value);
        Excel::Retval_ retval;
        retval.Load(value);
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

struct XlRegister_XVA_IncrementalResult_Get_
{
    XlRegister_XVA_IncrementalResult_Get_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Incremental xVA result handle");
        argHelp.push_back("incrementalCva, incrementalDva, incrementalValueImpact, incrementalCvaStdError, incrementalEe, incrementalPfe");
        Excel::Register("Base", "xl_XVA_IncrementalResult_Get", "XVA.INCREMENTALRESULT.GET", "Read an attribute from an XVA incremental result", "QQQ", "result,attribute", argHelp, false);
    }
};
static XlRegister_XVA_IncrementalResult_Get_ The_XVA_IncrementalResult_Get_XlRegisterer;
