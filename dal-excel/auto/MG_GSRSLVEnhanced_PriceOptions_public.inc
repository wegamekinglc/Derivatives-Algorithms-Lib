

extern "C" __declspec(dllexport) OPER_* xl_GSRSLVEnhanced_PriceOptions
    (const OPER_* xl_gaussianModel, const OPER_* xl_options, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("GSRSLVEnhanced_PriceOptions");        
        argName = "gaussianModel (input #1)";
        const Handle_<ModelData_> gaussianModel = Excel::ToHandle<ModelData_>(_env, xl_gaussianModel);
        argName = "options (input #2)";
        const Vector_<Handle_<Storable_>> options = Excel::ToHandleBaseVector(_env, xl_options);
        argName = "settings (input #3)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = 0;
		Matrix_<Cell_> result;
        GSRSLVEnhanced_PriceOptions(gaussianModel, options, settings, &result);
        Excel::Retval_ retval;
        retval.Load(result);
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

struct XlRegister_GSRSLVEnhanced_PriceOptions_
{
    XlRegister_GSRSLVEnhanced_PriceOptions_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("MultiFactorGSRModelData base model");
        argHelp.push_back("European option handles");
        argHelp.push_back("Key/value rows: paths, seed, kappa, volOfVol, maxStep, perFactor, scheme");
        Excel::Register("Base", "xl_GSRSLVEnhanced_PriceOptions", "GSRSLVENHANCED.PRICEOPTIONS", "Price European rate options under the enhanced per-factor GSR-SLV model", "QQQQ", "gaussianModel,options,[settings]", argHelp, false);
    }
};
static XlRegister_GSRSLVEnhanced_PriceOptions_ The_GSRSLVEnhanced_PriceOptions_XlRegisterer;
