

extern "C" __declspec(dllexport) OPER_* xl_XVA_Allocation_Get
    (const OPER_* xl_result, const OPER_* xl_attribute)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_Allocation_Get");        
        argName = "result (input #1)";
        const Handle_<StorableXvaAllocationResult_> result = Excel::ToHandle<StorableXvaAllocationResult_>(_env, xl_result);
        argName = "attribute (input #2)";
        const String_ attribute = Excel::ToString(xl_attribute);
        argName = 0;
		Matrix_<Cell_> value;
        XVA_Allocation_Get(result, attribute, &value);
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

struct XlRegister_XVA_Allocation_Get_
{
    XlRegister_XVA_Allocation_Get_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Trade allocation result handle");
        argHelp.push_back("totalCva, totalDva, tradeIds, tradeCvaAllocation, tradeDvaAllocation, baselineCollateralCva, residualCva");
        Excel::Register("Base", "xl_XVA_Allocation_Get", "XVA.ALLOCATION.GET", "Read an attribute from an XVA trade allocation result", "QQQ", "result,attribute", argHelp, false);
    }
};
static XlRegister_XVA_Allocation_Get_ The_XVA_Allocation_Get_XlRegisterer;
