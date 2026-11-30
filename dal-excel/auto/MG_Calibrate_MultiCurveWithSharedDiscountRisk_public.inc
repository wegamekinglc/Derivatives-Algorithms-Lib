

extern "C" __declspec(dllexport) OPER_* xl_Calibrate_MultiCurveWithSharedDiscountRisk
    (const OPER_* xl_stages)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("Calibrate_MultiCurveWithSharedDiscountRisk");        
        argName = "stages (input #1)";
        const Vector_<Handle_<Storable_>> stages = Excel::ToHandleBaseVector(_env, xl_stages);
        argName = 0;
		Handle_<StorableMultiCurveCalibrationResult_> result;
        Calibrate_MultiCurveWithSharedDiscountRisk(stages, &result);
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

struct XlRegister_Calibrate_MultiCurveWithSharedDiscountRisk_
{
    XlRegister_Calibrate_MultiCurveWithSharedDiscountRisk_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("CURVECALIBRATIONSTAGE.NEW handles in calibration order, beginning with the OIS discount stage");
        Excel::Register("Base", "xl_Calibrate_MultiCurveWithSharedDiscountRisk", "CALIBRATE.MULTICURVEWITHSHAREDDISCOUNTRISK", "Fit an OIS discount curve and distinct forecast tenors with staged quote risk", "QQ", "stages", argHelp, false);
    }
};
static XlRegister_Calibrate_MultiCurveWithSharedDiscountRisk_ The_Calibrate_MultiCurveWithSharedDiscountRisk_XlRegisterer;
