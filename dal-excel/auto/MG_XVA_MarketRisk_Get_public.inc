

extern "C" __declspec(dllexport) OPER_* xl_XVA_MarketRisk_Get
    (const OPER_* xl_result, const OPER_* xl_attribute)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_MarketRisk_Get");        
        argName = "result (input #1)";
        const Handle_<StorableXvaMarketRiskResult_> result = Excel::ToHandle<StorableXvaMarketRiskResult_>(_env, xl_result);
        argName = "attribute (input #2)";
        const String_ attribute = Excel::ToString(xl_attribute);
        argName = 0;
		Matrix_<Cell_> value;
        XVA_MarketRisk_Get(result, attribute, &value);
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

struct XlRegister_XVA_MarketRisk_Get_
{
    XlRegister_XVA_MarketRisk_Get_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Market risk result handle");
        argHelp.push_back("cva, dva, fva, colva, totalXvaValueImpact, labels, cvaSensitivities, dvaSensitivities, totalXvaSensitivities, usedCompiledJit, jitSegments");
        Excel::Register("Base", "xl_XVA_MarketRisk_Get", "XVA.MARKETRISK.GET", "Read an attribute from an XVA market risk result", "QQQ", "result,attribute", argHelp, false);
    }
};
static XlRegister_XVA_MarketRisk_Get_ The_XVA_MarketRisk_Get_XlRegisterer;
