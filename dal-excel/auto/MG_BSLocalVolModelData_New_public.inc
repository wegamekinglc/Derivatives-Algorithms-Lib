

extern "C" __declspec(dllexport) OPER_* xl_BSLocalVolModelData_New
    (const OPER_* xl_name, const OPER_* xl_index, const OPER_* xl_currency, const OPER_* xl_factor, const OPER_* xl_bs, const OPER_* xl_surface, const OPER_* xl_maxStep)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("BSLocalVolModelData_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "index (input #2)";
        const String_ index = Excel::ToString(xl_index);
        argName = "currency (input #3)";
        const String_ currency = Excel::ToString(xl_currency);
        argName = "factor (input #4)";
        const String_ factor = Excel::ToString(xl_factor);
        argName = "bs (input #5)";
        const Handle_<ModelData_> bs = Excel::ToHandle<ModelData_>(_env, xl_bs);
        argName = "surface (input #6)";
        const Handle_<LocalVolSurfaceData_> surface = Excel::ToHandle<LocalVolSurfaceData_>(_env, xl_surface);
        argName = "maxStep (input #7)";
        const double maxStep = Excel::ToDouble(xl_maxStep, true).value_or(0.08333333333333333);
        argName = 0;
		Handle_<ModelData_> model;
        BSLocalVolModelData_New(name, index, currency, factor, bs, surface, maxStep, &model);
        Excel::Retval_ retval;
        retval.Load(_env, model);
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

struct XlRegister_BSLocalVolModelData_New_
{
    XlRegister_BSLocalVolModelData_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Model name");
        argHelp.push_back("Equity index name");
        argHelp.push_back("Domestic currency");
        argHelp.push_back("Brownian factor name");
        argHelp.push_back("Black-Scholes model providing spot, rate and dividend yield");
        argHelp.push_back("Local volatility surface");
        argHelp.push_back("Maximum model time step in years");
        Excel::Register("Base", "xl_BSLocalVolModelData_New", "BSLOCALVOLMODELDATA.NEW", "Use a local volatility surface with Black-Scholes spot and carry", "QQQQQQQQ", "name,index,currency,factor,bs,surface,[maxStep]", argHelp, false);
    }
};
static XlRegister_BSLocalVolModelData_New_ The_BSLocalVolModelData_New_XlRegisterer;
