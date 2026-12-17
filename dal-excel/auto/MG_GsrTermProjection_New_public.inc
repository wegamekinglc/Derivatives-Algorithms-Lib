

extern "C" __declspec(dllexport) OPER_* xl_GsrTermProjection_New
    (const OPER_* xl_family, const OPER_* xl_tenor, const OPER_* xl_curve, const OPER_* xl_baseFamily, const OPER_* xl_baseTenor)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("GsrTermProjection_New");        
        argName = "family (input #1)";
        const String_ family = Excel::ToString(xl_family);
        argName = "tenor (input #2)";
        const String_ tenor = Excel::ToString(xl_tenor);
        argName = "curve (input #3)";
        const Handle_<StorableDiscountCurve_> curve = Excel::ToHandle<StorableDiscountCurve_>(_env, xl_curve);
        argName = "baseFamily (input #4)";
        const String_ baseFamily = Excel::ToString(xl_baseFamily, true);
        argName = "baseTenor (input #5)";
        const String_ baseTenor = Excel::ToString(xl_baseTenor, true);
        argName = 0;
		Handle_<StorableGsrTermProjection_> projection;
        GsrTermProjection_New(family, tenor, curve, baseFamily, baseTenor, &projection);
        Excel::Retval_ retval;
        retval.Load(_env, projection);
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

struct XlRegister_GsrTermProjection_New_
{
    XlRegister_GsrTermProjection_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Index family");
        argHelp.push_back("Index tenor");
        argHelp.push_back("Standalone projection or spread curve");
        argHelp.push_back("Direct parent family for a spread");
        argHelp.push_back("Direct parent tenor for a spread");
        Excel::Register("Base", "xl_GsrTermProjection_New", "GSRTERMPROJECTION.NEW", "Identify a direct projection or its spread over a named projection", "QQQQQQ", "family,tenor,curve,[baseFamily],[baseTenor]", argHelp, false);
    }
};
static XlRegister_GsrTermProjection_New_ The_GsrTermProjection_New_XlRegisterer;
