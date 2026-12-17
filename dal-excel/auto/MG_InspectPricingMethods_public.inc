

extern "C" __declspec(dllexport) OPER_* xl_InspectPricingMethods
    (const OPER_* xl_request)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("InspectPricingMethods");        
        argName = "request (input #1)";
        const Handle_<StorablePricingRequest_> request = Excel::ToHandle<StorablePricingRequest_>(_env, xl_request);
        argName = 0;
		Matrix_<Cell_> methods;
        InspectPricingMethods(request, &methods);
        Excel::Retval_ retval;
        retval.Load(methods);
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

struct XlRegister_InspectPricingMethods_
{
    XlRegister_InspectPricingMethods_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Pricing inputs");
        Excel::Register("Base", "xl_InspectPricingMethods", "DA.INSPECTPRICINGMETHODS", "List engines and reasons a method is unavailable", "QQ", "request", argHelp, false);
    }
};
static XlRegister_InspectPricingMethods_ The_InspectPricingMethods_XlRegisterer;
