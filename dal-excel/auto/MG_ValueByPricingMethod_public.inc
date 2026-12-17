

extern "C" __declspec(dllexport) OPER_* xl_ValueByPricingMethod
    (const OPER_* xl_request, const OPER_* xl_method)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("ValueByPricingMethod");        
        argName = "request (input #1)";
        const Handle_<StorablePricingRequest_> request = Excel::ToHandle<StorablePricingRequest_>(_env, xl_request);
        argName = "method (input #2)";
        const String_ method = Excel::ToString(xl_method, true);
        argName = 0;
		Matrix_<Cell_> values;
        ValueByPricingMethod(request, method, &values);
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

struct XlRegister_ValueByPricingMethod_
{
    XlRegister_ValueByPricingMethod_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Pricing inputs");
        argHelp.push_back("Analytic, PDE or MonteCarlo. Leave blank for automatic selection");
        Excel::Register("Base", "xl_ValueByPricingMethod", "DA.VALUEBYPRICINGMETHOD", "Price by a selected method or the first eligible method", "QQQ", "request,[method]", argHelp, false);
    }
};
static XlRegister_ValueByPricingMethod_ The_ValueByPricingMethod_XlRegisterer;
