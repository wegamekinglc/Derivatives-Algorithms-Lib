

extern "C" __declspec(dllexport) OPER_* xl_SnapshotGSRTermCurves
    (const OPER_* xl_name, const OPER_* xl_collateralType, const OPER_* xl_agreement, const OPER_* xl_discount, const OPER_* xl_projections, const OPER_* xl_nodes)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("SnapshotGSRTermCurves");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "collateralType (input #2)";
        const String_ collateralType = Excel::ToString(xl_collateralType);
        argName = "agreement (input #3)";
        const String_ agreement = Excel::ToString(xl_agreement);
        argName = "discount (input #4)";
        const Handle_<StorableDiscountCurve_> discount = Excel::ToHandle<StorableDiscountCurve_>(_env, xl_discount);
        argName = "projections (input #5)";
        const Vector_<Handle_<Storable_>> projections = Excel::ToHandleBaseVector(_env, xl_projections);
        argName = "nodes (input #6)";
        const Vector_<Date_> nodes = Excel::ToDateVector(xl_nodes);
        argName = 0;
		Handle_<GSRCurveData_> snapshot;
        SnapshotGSRTermCurves(name, collateralType, agreement, discount, projections, nodes, &snapshot);
        Excel::Retval_ retval;
        retval.Load(_env, snapshot);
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

struct XlRegister_SnapshotGSRTermCurves_
{
    XlRegister_SnapshotGSRTermCurves_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Snapshot name");
        argHelp.push_back("OIS or GC");
        argHelp.push_back("Collateral agreement identifier");
        argHelp.push_back("Discount curve defining the common currency");
        argHelp.push_back("Named term projections in output order");
        argHelp.push_back("Increasing node dates beginning at valuation");
        Excel::Register("Base", "xl_SnapshotGSRTermCurves", "DA.SNAPSHOTGSRTERMCURVES", "Sample GSR curves with explicit agreement and projection identities", "QQQQQQQ", "name,collateralType,agreement,discount,projections,nodes", argHelp, false);
    }
};
static XlRegister_SnapshotGSRTermCurves_ The_SnapshotGSRTermCurves_XlRegisterer;
