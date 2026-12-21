

extern "C" __declspec(dllexport) OPER_* xl_LocalVolSurfaceData_New
    (const OPER_* xl_name, const OPER_* xl_spots, const OPER_* xl_times, const OPER_* xl_vols)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("LocalVolSurfaceData_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "spots (input #2)";
        const Vector_<double> spots = Excel::ToDoubleVector(xl_spots);
        argName = "times (input #3)";
        const Vector_<double> times = Excel::ToDoubleVector(xl_times);
        argName = "vols (input #4)";
        const Matrix_<double> vols = Excel::ToDoubleMatrix(xl_vols);
        argName = 0;
		Handle_<LocalVolSurfaceData_> surface;
        LocalVolSurfaceData_New(name, spots, times, vols, &surface);
        Excel::Retval_ retval;
        retval.Load(_env, surface);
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

struct XlRegister_LocalVolSurfaceData_New_
{
    XlRegister_LocalVolSurfaceData_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Surface name");
        argHelp.push_back("Strictly increasing positive spot levels");
        argHelp.push_back("Strictly increasing nonnegative model times in years");
        argHelp.push_back("Local volatilities in decimal units with spot rows and time columns");
        Excel::Register("Base", "xl_LocalVolSurfaceData_New", "LOCALVOLSURFACEDATA.NEW", "Create a local volatility surface from a spot and time grid", "QQQQQ", "name,spots,times,vols", argHelp, false);
    }
};
static XlRegister_LocalVolSurfaceData_New_ The_LocalVolSurfaceData_New_XlRegisterer;
