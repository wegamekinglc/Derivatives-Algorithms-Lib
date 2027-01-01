#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>

#include <dal/math/matrix/covariance.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/crossasset.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        AAD::GSR_<double> MakeCrossGsrKernel(const Handle_<ModelData_>& h) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(h.get()))
                return AAD::GSR_<double>(*g1);
            if (const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(h.get()))
                return AAD::GSR_<double>(*gm);
            THROW("InvalidCrossAssetModel: rate component must be GSRModelData_ or MultiFactorGSRModelData_");
        }

        const GSRCurveData_& ExtractCurveData(const Handle_<ModelData_>& h) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(h.get()))
                return *g1->curve_;
            if (const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(h.get()))
                return *gm->curve_;
            THROW("InvalidCrossAssetModel: rate component must be GSRModelData_ or MultiFactorGSRModelData_");
        }

        double PiecewiseRightCont(const Vector_<Date_>& dates, const Vector_<>& vals, const Date_& evalDate, double t) {
            if (vals.empty())
                return 0.0;
            if (vals.size() == 1 || dates.empty())
                return vals.front();
            size_t idx = 0;
            for (size_t i = 0; i < dates.size(); ++i) {
                const double kt = (dates[i] - evalDate) / DAYS_PER_YEAR;
                if (kt <= t + 1e-12)
                    idx = i;
                else
                    break;
            }
            return vals[std::min(idx, vals.size() - 1)];
        }

        double InterpLinearCurve(const Vector_<Date_>& dates, const Vector_<>& vals, const Date_& evalDate, double t) {
            if (vals.empty() || dates.empty())
                return 0.0;
            if (vals.size() == 1)
                return vals.front();
            Vector_<double> ts(dates.size());
            for (size_t i = 0; i < dates.size(); ++i)
                ts[i] = (dates[i] - evalDate) / DAYS_PER_YEAR;
            if (t <= ts.front())
                return vals.front();
            if (t >= ts.back())
                return vals.back();
            const size_t hi = static_cast<size_t>(std::upper_bound(ts.begin(), ts.end(), t) - ts.begin());
            const double w = (t - ts[hi - 1]) / (ts[hi] - ts[hi - 1]);
            return (1.0 - w) * vals[hi - 1] + w * vals[hi];
        }

        double DotLocal(const Vector_<>& a, const Vector_<>& b) {
            double s = 0.0;
            for (size_t i = 0; i < a.size(); ++i)
                s += a[i] * b[i];
            return s;
        }

        double QuadLocal(const Vector_<>& v, const Matrix_<>& m) {
            double s = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    s += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return s;
        }

        Matrix_<> CholeskyPsdLocal(const Matrix_<>& cov) {
            const int n = cov.Rows();
            Matrix_<> lower(n, n, 0.0);
            Vector_<int> active;
            for (int i = 0; i < n; ++i)
                if (cov(i, i) > 1e-18)
                    active.push_back(i);
            if (active.empty())
                return lower;
            const int m = static_cast<int>(active.size());
            Matrix_<> sub(m, m, 0.0);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j < m; ++j)
                    sub(i, j) = cov(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]);
            const Matrix_<> subL = AAD::CovarianceFactor(sub);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j <= i; ++j)
                    lower(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]) = subL(i, j);
            return lower;
        }

        String_ LowerAsciiCross(const String_& s) {
            std::string out(s.begin(), s.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateCrossGenerator(const XvaSimulationSettings_& sim, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAsciiCross(sim.rsg_);
            if (rsg == "mrg32" || rsg == "irn") {
                auto gen = New(RNGType_(rsg == "mrg32" ? "MRG32" : "IRN"), sim.seed_, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(sim.seed_), true, false);
            THROW("InvalidCrossAssetSim: unsupported rsg '" + sim.rsg_ + "'");
        }

        double LookupDupireVol(const Vector_<>& logSpots, const Vector_<>& times, const Matrix_<>& vols, double logS, double t) {
            int c0 = 0, c1 = 0;
            double wt = 0.0;
            if (times.size() > 1 && t > times.front()) {
                if (t >= times.back()) {
                    c0 = c1 = static_cast<int>(times.size()) - 1;
                } else {
                    c1 = static_cast<int>(std::upper_bound(times.begin(), times.end(), t) - times.begin());
                    c0 = c1 - 1;
                    wt = (t - times[static_cast<size_t>(c0)]) / (times[static_cast<size_t>(c1)] - times[static_cast<size_t>(c0)]);
                }
            }
            auto atRow = [&](int r) { return (1.0 - wt) * vols(r, c0) + wt * vols(r, c1); };
            if (logSpots.size() == 1 || logS <= logSpots.front())
                return atRow(0);
            if (logS >= logSpots.back())
                return atRow(vols.Rows() - 1);
            const int hi = static_cast<int>(std::upper_bound(logSpots.begin(), logSpots.end(), logS) - logSpots.begin());
            const double ws = (logS - logSpots[static_cast<size_t>(hi - 1)]) / (logSpots[static_cast<size_t>(hi)] - logSpots[static_cast<size_t>(hi - 1)]);
            return (1.0 - ws) * atRow(hi - 1) + ws * atRow(hi);
        }

        double EvalEquityLocalVol(const EquityComponentSpec_& spec,
                                  const Vector_<>& logSpots,
                                  const Vector_<>& lvTimes,
                                  const Matrix_<>& lvGrid,
                                  double baseVol,
                                  double spot,
                                  double t) {
            if (spec.volModel_ == EquityVolModel_::BlackScholes)
                return baseVol;
            if (spec.volModel_ == EquityVolModel_::DupireLocalVol) {
                const double lv = LookupDupireVol(logSpots, lvTimes, lvGrid, std::log(std::max(1e-12, spot)), t);
                return std::clamp(lv, spec.minLocalVol_, spec.maxLocalVol_);
            }
            const double ratio = std::max(1e-8, spot / spec.spot_);
            const double lv = baseVol * std::pow(ratio, spec.cevBeta_ - 1.0);
            return std::clamp(lv, spec.minLocalVol_, spec.maxLocalVol_);
        }

        void AppendKernelKnots(const AAD::GSR_<double>& kernel, const Date_& evalDate, const Date_& maxDate, Vector_<Date_>* dates) {
            const double maxT = (maxDate - evalDate) / DAYS_PER_YEAR;
            for (const double kt : kernel.RateKnots(maxT)) {
                const Date_ d = evalDate.AddDays(static_cast<int>(std::llround(kt * DAYS_PER_YEAR)));
                if (d > evalDate && d < maxDate)
                    dates->push_back(d);
            }
        }

        void AppendScheduleKnots(const Vector_<Date_>& knots, const Date_& evalDate, const Date_& maxDate, Vector_<Date_>* dates) {
            for (const auto& d : knots)
                if (d > evalDate && d < maxDate)
                    dates->push_back(d);
        }

        Vector_<double> BuildSubStepGridCross(const Vector_<double>& simTimes, double maxStepYears) {
            Vector_<double> grid{0.0};
            for (size_t i = 1; i < simTimes.size(); ++i) {
                const double span = simTimes[i] - simTimes[i - 1];
                const size_t nDiv = std::max<size_t>(1, static_cast<size_t>(std::ceil(span / maxStepYears - 1e-12)));
                for (size_t j = 1; j <= nDiv; ++j)
                    grid.push_back(j == nDiv ? simTimes[i] : simTimes[i - 1] + span * static_cast<double>(j) / static_cast<double>(nDiv));
            }
            return grid;
        }
        void ValidateCrossRatesFx(const MultiCcyGsrFxModel_& ratesFx, const Matrix_<>& fullCorr) {
            if (!ratesFx.jointCorrelation_.Empty() || fullCorr.Empty()) {
                ratesFx.Validate();
                return;
            }
            MultiCcyGsrFxModel_ rfCopy = ratesFx;
            REQUIRE(bool(rfCopy.domesticModel_), "InvalidCrossAssetModel: domesticModel is required");
            int rfDim = static_cast<int>(MakeCrossGsrKernel(rfCopy.domesticModel_).NumFactors());
            for (const auto& fc : rfCopy.foreignCurrencies_) {
                REQUIRE(bool(fc.ratesModel_), "InvalidCrossAssetModel: foreign ratesModel is required");
                rfDim += static_cast<int>(MakeCrossGsrKernel(fc.ratesModel_).NumFactors()) + 1;
            }
            REQUIRE(fullCorr.Rows() >= rfDim && fullCorr.Cols() >= rfDim, "InvalidCrossAssetModel: jointCorrelation smaller than rates+FX factors");
            rfCopy.jointCorrelation_ = Matrix_<>(rfDim, rfDim);
            for (int i = 0; i < rfDim; ++i)
                for (int j = 0; j < rfDim; ++j)
                    rfCopy.jointCorrelation_(i, j) = fullCorr(i, j);
            rfCopy.Validate();
        }
    } // namespace

    void CrossAssetHybridModel_::Validate() const {
        ValidateCrossRatesFx(ratesFx_, jointCorrelation_);
        REQUIRE(maxStepDays_ > 0, "InvalidCrossAssetModel: maxStepDays must be positive");
        for (const auto& eq : equities_) {
            REQUIRE(!eq.equityId_.empty() && eq.spot_ > 0.0, "InvalidCrossAssetModel: equity requires id and positive spot");
            if (eq.volModel_ == EquityVolModel_::DupireLocalVol)
                REQUIRE(bool(eq.localVolSurface_), "InvalidCrossAssetModel: DupireLocalVol requires localVolSurface_");
            else
                REQUIRE(!eq.volValues_.empty(), "InvalidCrossAssetModel: equity requires volValues_");
        }
        for (const auto& inf : inflations_) {
            REQUIRE(!inf.indexId_.empty() && inf.initialIndex_ > 0.0 && bool(inf.realRatesModel_),
                    "InvalidCrossAssetModel: inflation requires id, positive initialIndex, and realRatesModel");
            REQUIRE(!inf.cpiVolValues_.empty(), "InvalidCrossAssetModel: inflation requires cpiVolValues");
        }
    }

    void CrossAssetPathEngine_::InitCurrenciesAndEquities(const CrossAssetHybridModel_& model, size_t* drvOff) {
        nomKernels_.push_back(MakeCrossGsrKernel(model.ratesFx_.domesticModel_));
        evaluationDate_ = *nomKernels_[0].EvaluationDate();
        NominalCcyMeta_ dm;
        dm.currency_ = nomKernels_[0].Currency();
        dm.nFactors_ = nomKernels_[0].NumFactors();
        dm.rateOffset_ = *drvOff;
        ccyIndex_.emplace(dm.currency_, 0);
        *drvOff += dm.nFactors_;
        nomCcys_.push_back(std::move(dm));

        for (const auto& fc : model.ratesFx_.foreignCurrencies_) {
            auto k = MakeCrossGsrKernel(fc.ratesModel_);
            REQUIRE(*k.EvaluationDate() == evaluationDate_, "InvalidCrossAssetModel: foreign evaluation date mismatch");
            NominalCcyMeta_ fm;
            fm.currency_ = fc.currency_;
            fm.nFactors_ = k.NumFactors();
            fm.rateOffset_ = *drvOff;
            *drvOff += fm.nFactors_;
            fm.fxDriverIdx_ = (*drvOff)++;
            fm.fxSpot_ = fc.fxSpot_;
            fm.fxVolDates_ = fc.fxVolKnotDates_;
            fm.fxVolVals_ = fc.fxVolValues_;
            if (!fc.xccyBasisLogDf_.empty()) {
                fm.xccyBasisLogDf_ = fc.xccyBasisLogDf_;
                fm.xccyBasisDates_ = ExtractCurveData(fc.ratesModel_).nodeDates_;
            }
            ccyIndex_.emplace(fm.currency_, nomCcys_.size());
            nomCcys_.push_back(std::move(fm));
            nomKernels_.push_back(std::move(k));
        }

        for (const auto& eq : model.equities_) {
            EquityMeta_ em;
            em.spec_ = eq;
            em.ccyIdx_ = CurrencyIndex(eq.currency_);
            em.driverIdx_ = (*drvOff)++;
            if (eq.volModel_ == EquityVolModel_::DupireLocalVol) {
                em.logSpots_.Resize(eq.localVolSurface_->spots_.size());
                for (size_t i = 0; i < eq.localVolSurface_->spots_.size(); ++i)
                    em.logSpots_[i] = std::log(eq.localVolSurface_->spots_[i]);
                em.lvTimes_ = eq.localVolSurface_->times_;
                em.lvGrid_ = eq.localVolSurface_->vols_;
            }
            eqIndex_.emplace(eq.equityId_, equities_.size());
            equities_.push_back(std::move(em));
        }
    }

    namespace {
        void CopyMatrixBlock(const Matrix_<>& src, int rowOff, int colOff, Matrix_<>* dst) {
            for (int i = 0; i < src.Rows(); ++i)
                for (int j = 0; j < src.Cols(); ++j)
                    (*dst)(rowOff + i, colOff + j) = src(i, j);
        }
    } // namespace

    void CrossAssetPathEngine_::InitInflationsAndCorrelation(const CrossAssetHybridModel_& model, size_t* drvOff) {
        for (const auto& inf : model.inflations_) {
            auto rk = MakeCrossGsrKernel(inf.realRatesModel_);
            REQUIRE(*rk.EvaluationDate() == evaluationDate_, "InvalidCrossAssetModel: real rate evaluation date mismatch");
            InflationMeta_ im;
            im.indexId_ = inf.indexId_;
            im.ccyIdx_ = CurrencyIndex(inf.currency_);
            im.initialIndex_ = inf.initialIndex_;
            im.nRealFactors_ = rk.NumFactors();
            im.realRateOffset_ = *drvOff;
            *drvOff += im.nRealFactors_;
            im.cpiDriverIdx_ = (*drvOff)++;
            im.cpiVolDates_ = inf.cpiVolKnotDates_;
            im.cpiVolVals_ = inf.cpiVolValues_;
            infIndex_.emplace(im.indexId_, inflations_.size());
            inflations_.push_back(std::move(im));
            realKernels_.push_back(std::move(rk));
        }
        totalEndDrivers_ = *drvOff;
        totalBankAccounts_ = nomCcys_.size() + inflations_.size();
        if (model.jointCorrelation_.Empty()) {
            jointCorr_ = Matrix_<>(static_cast<int>(totalEndDrivers_), static_cast<int>(totalEndDrivers_), 0.0);
            for (int i = 0; i < static_cast<int>(totalEndDrivers_); ++i)
                jointCorr_(i, i) = 1.0;
            CopyMatrixBlock(model.ratesFx_.jointCorrelation_, 0, 0, &jointCorr_);
            for (size_t k = 0; k < inflations_.size(); ++k)
                CopyMatrixBlock(realKernels_[k].FactorCorrelations(), static_cast<int>(inflations_[k].realRateOffset_),
                                static_cast<int>(inflations_[k].realRateOffset_), &jointCorr_);
        } else {
            REQUIRE(model.jointCorrelation_.Rows() == static_cast<int>(totalEndDrivers_) &&
                        model.jointCorrelation_.Cols() == static_cast<int>(totalEndDrivers_),
                    "InvalidCrossAssetModel: jointCorrelation dimension mismatch");
            jointCorr_ = model.jointCorrelation_;
        }
        endCorrLower_ = CholeskyPsdLocal(jointCorr_);
    }

    void CrossAssetPathEngine_::CollectTimelineModelKnots(const Date_& evalDate, const Date_& maxDate) {
        for (const auto& k : nomKernels_)
            AppendKernelKnots(k, evalDate, maxDate, &simDates_);
        for (const auto& k : realKernels_)
            AppendKernelKnots(k, evalDate, maxDate, &simDates_);
        for (const auto& c : nomCcys_)
            AppendScheduleKnots(c.fxVolDates_, evalDate, maxDate, &simDates_);
        for (const auto& e : equities_)
            AppendScheduleKnots(e.spec_.volKnotDates_, evalDate, maxDate, &simDates_);
        for (const auto& inf : inflations_)
            AppendScheduleKnots(inf.cpiVolDates_, evalDate, maxDate, &simDates_);
    }

    void CrossAssetPathEngine_::InitTimelineAndGrid(const CrossAssetHybridModel_& model, const Vector_<Date_>& requiredDates) {
        Date_ maxDate = evaluationDate_;
        for (const auto& d : requiredDates) {
            REQUIRE(d.IsValid() && d >= evaluationDate_, "InvalidCrossAssetTimeline: date precedes evaluation date");
            if (d > maxDate)
                maxDate = d;
        }
        simDates_.push_back(evaluationDate_);
        for (const auto& d : requiredDates)
            simDates_.push_back(d);
        CollectTimelineModelKnots(evaluationDate_, maxDate);
        std::sort(simDates_.begin(), simDates_.end());
        simDates_.erase(std::unique(simDates_.begin(), simDates_.end()), simDates_.end());
        simTimes_.Resize(simDates_.size());
        for (size_t i = 0; i < simDates_.size(); ++i)
            simTimes_[i] = (simDates_[i] - evaluationDate_) / DAYS_PER_YEAR;
        const bool needFineSteps = std::any_of(equities_.begin(), equities_.end(), [](const EquityMeta_& e) {
            return e.spec_.volModel_ != EquityVolModel_::BlackScholes;
        });
        stepGrid_ = BuildSubStepGridCross(simTimes_, needFineSteps ? (static_cast<double>(model.maxStepDays_) / DAYS_PER_YEAR) : 100.0);
        simDateStepIdx_.Resize(simTimes_.size());
        for (size_t i = 0; i < simTimes_.size(); ++i)
            simDateStepIdx_[i] = static_cast<size_t>(std::lower_bound(stepGrid_.begin(), stepGrid_.end(), simTimes_[i] - 1e-12) - stepGrid_.begin());
    }

    void CrossAssetPathEngine_::PrepareOneStepNominal(size_t s, double from, double to, double sqrtDt) {
        const size_t nM = nomCcys_.size(), nE = equities_.size();
        Step_& st = steps_[s];
        st.nomLoadings_.Resize(nM);
        st.nomStateVols_.Resize(nM);
        st.nomHalfLoadVols_.Resize(nM);
        st.nomQuantoDrifts_.Resize(nM);
        st.nomRateDrifts_.Resize(nM);
        st.fxVols_.Resize(nM > 1 ? nM - 1 : 0);
        st.xccyBasisStep_.Resize(nM > 1 ? nM - 1 : 0);
        st.eqBaseVols_.Resize(nE);
        for (size_t c = 0; c < nM; ++c) {
            const auto& k = nomKernels_[c];
            const size_t nf = nomCcys_[c].nFactors_;
            st.nomLoadings_[c] = k.GaussianBondLoading(from, to);
            st.nomStateVols_[c] = k.FactorVolatilities(from);
            st.nomHalfLoadVols_[c].Resize(nf);
            for (size_t i = 0; i < nf; ++i) {
                st.nomStateVols_[c][i] *= sqrtDt;
                st.nomHalfLoadVols_[c][i] = 0.5 * st.nomLoadings_[c][i] * st.nomStateVols_[c][i];
            }
            const double varC = QuadLocal(st.nomHalfLoadVols_[c], k.FactorCorrelations());
            st.nomRateDrifts_[c] = k.InitialLogDiscount(from) - k.InitialLogDiscount(to) -
                                   DotLocal(st.nomLoadings_[c], DiscountedStateMean(k, from)) +
                                   0.5 * QuadLocal(st.nomLoadings_[c], k.GaussianVariance(from)) + (2.0 / 3.0) * varC;
            st.nomQuantoDrifts_[c] = Vector_<>(nf, 0.0);
            if (c > 0) {
                const double sigFx = PiecewiseRightCont(nomCcys_[c].fxVolDates_, nomCcys_[c].fxVolVals_, evaluationDate_, from);
                st.fxVols_[c - 1] = sigFx;
                const double b0 = InterpLinearCurve(nomCcys_[c].xccyBasisDates_, nomCcys_[c].xccyBasisLogDf_, evaluationDate_, from);
                const double b1 = InterpLinearCurve(nomCcys_[c].xccyBasisDates_, nomCcys_[c].xccyBasisLogDf_, evaluationDate_, to);
                st.xccyBasisStep_[c - 1] = b1 - b0;
                for (size_t i = 0; i < nf; ++i)
                    st.nomQuantoDrifts_[c][i] = -jointCorr_(static_cast<int>(nomCcys_[c].rateOffset_ + i), static_cast<int>(nomCcys_[c].fxDriverIdx_)) *
                                                st.nomStateVols_[c][i] * sigFx * sqrtDt;
            }
        }
        for (size_t e = 0; e < nE; ++e)
            st.eqBaseVols_[e] = PiecewiseRightCont(equities_[e].spec_.volKnotDates_, equities_[e].spec_.volValues_, evaluationDate_, from);
    }

    namespace {
        double BankPairCov(const Vector_<>& vA, size_t offA, const Vector_<>& vB, size_t offB, const Matrix_<>& corr) {
            double c = 0.0;
            for (size_t i = 0; i < vA.size(); ++i)
                for (size_t j = 0; j < vB.size(); ++j)
                    c += vA[i] * corr(static_cast<int>(offA + i), static_cast<int>(offB + j)) * vB[j];
            return c / 3.0;
        }
    } // namespace

    void CrossAssetPathEngine_::PrepareOneStepBridge(size_t s) {
        const size_t nM = nomCcys_.size();
        Step_& st = steps_[s];
        Matrix_<> bridgeCov(static_cast<int>(totalBankAccounts_), static_cast<int>(totalBankAccounts_), 0.0);
        for (size_t a = 0; a < totalBankAccounts_; ++a) {
            const size_t offA = a < nM ? nomCcys_[a].rateOffset_ : inflations_[a - nM].realRateOffset_;
            const auto& vA = a < nM ? st.nomHalfLoadVols_[a] : st.realHalfLoadVols_[a - nM];
            for (size_t b = 0; b <= a; ++b) {
                const size_t offB = b < nM ? nomCcys_[b].rateOffset_ : inflations_[b - nM].realRateOffset_;
                const auto& vB = b < nM ? st.nomHalfLoadVols_[b] : st.realHalfLoadVols_[b - nM];
                const double c = BankPairCov(vA, offA, vB, offB, jointCorr_);
                bridgeCov(static_cast<int>(a), static_cast<int>(b)) = c;
                bridgeCov(static_cast<int>(b), static_cast<int>(a)) = c;
            }
        }
        st.bridgeLower_ = CholeskyPsdLocal(bridgeCov);
    }

    void CrossAssetPathEngine_::PrepareOneStepInflationAndBridge(size_t s, double from, double to, double dt, double sqrtDt) {
        const size_t nK = inflations_.size();
        Step_& st = steps_[s];
        st.realLoadings_.Resize(nK);
        st.realStateVols_.Resize(nK);
        st.realHalfLoadVols_.Resize(nK);
        st.realQuantoDrifts_.Resize(nK);
        st.realRateDrifts_.Resize(nK);
        st.cpiVols_.Resize(nK);
        st.cpiQuantoDrifts_.Resize(nK);
        for (size_t inf = 0; inf < nK; ++inf) {
            const auto& rk = realKernels_[inf];
            const size_t nf = inflations_[inf].nRealFactors_, cIdx = inflations_[inf].ccyIdx_;
            const double sigI = PiecewiseRightCont(inflations_[inf].cpiVolDates_, inflations_[inf].cpiVolVals_, evaluationDate_, from);
            st.cpiVols_[inf] = sigI;
            st.realLoadings_[inf] = rk.GaussianBondLoading(from, to);
            st.realStateVols_[inf] = rk.FactorVolatilities(from);
            st.realHalfLoadVols_[inf].Resize(nf);
            for (size_t i = 0; i < nf; ++i) {
                st.realStateVols_[inf][i] *= sqrtDt;
                st.realHalfLoadVols_[inf][i] = 0.5 * st.realLoadings_[inf][i] * st.realStateVols_[inf][i];
            }
            const double varR = QuadLocal(st.realHalfLoadVols_[inf], rk.FactorCorrelations());
            st.realRateDrifts_[inf] = rk.InitialLogDiscount(from) - rk.InitialLogDiscount(to) -
                                      DotLocal(st.realLoadings_[inf], DiscountedStateMean(rk, from)) +
                                      0.5 * QuadLocal(st.realLoadings_[inf], rk.GaussianVariance(from)) + (2.0 / 3.0) * varR;
            st.realQuantoDrifts_[inf] = Vector_<>(nf, 0.0);
            for (size_t i = 0; i < nf; ++i) {
                const int row = static_cast<int>(inflations_[inf].realRateOffset_ + i);
                double q = -jointCorr_(row, static_cast<int>(inflations_[inf].cpiDriverIdx_)) * st.realStateVols_[inf][i] * sigI * sqrtDt;
                if (cIdx > 0)
                    q -= jointCorr_(row, static_cast<int>(nomCcys_[cIdx].fxDriverIdx_)) * st.realStateVols_[inf][i] * st.fxVols_[cIdx - 1] * sqrtDt;
                st.realQuantoDrifts_[inf][i] = q;
            }
            st.cpiQuantoDrifts_[inf] = cIdx > 0 ? (-jointCorr_(static_cast<int>(inflations_[inf].cpiDriverIdx_),
                                                               static_cast<int>(nomCcys_[cIdx].fxDriverIdx_)) *
                                                   sigI * st.fxVols_[cIdx - 1] * dt)
                                                : 0.0;
        }
        PrepareOneStepBridge(s);
    }

    CrossAssetPathEngine_::CrossAssetPathEngine_(const CrossAssetHybridModel_& model,
                                                 const Vector_<Date_>& requiredDates,
                                                 const XvaSimulationSettings_& settings,
                                                 PaymentBoundary_ boundary)
        : settings_(settings) {
        model.Validate();
        REQUIRE(settings_.nPaths_ > 0 && settings_.chunkSize_ > 0, "InvalidCrossAssetEngine: nPaths and chunkSize must be positive");
        size_t drvOff = 0;
        InitCurrenciesAndEquities(model, &drvOff);
        InitInflationsAndCorrelation(model, &drvOff);
        InitTimelineAndGrid(model, requiredDates);
        steps_.Resize(stepGrid_.size() > 1 ? stepGrid_.size() - 1 : 0);
        for (size_t s = 0; s < steps_.size(); ++s) {
            const double from = stepGrid_[s], to = stepGrid_[s + 1], dt = to - from, sqrtDt = std::sqrt(dt);
            steps_[s].from_ = from;
            steps_[s].dt_ = dt;
            steps_[s].sqrtDt_ = sqrtDt;
            PrepareOneStepNominal(s, from, to, sqrtDt);
            PrepareOneStepInflationAndBridge(s, from, to, dt, sqrtDt);
        }
        std::ostringstream os;
        os << "CrossAsset:" << model.name_ << ":ccy=" << nomCcys_.size() << ":eq=" << equities_.size() << ":inf=" << inflations_.size();
        identity_.modelDigest_ = String_(os.str());
        identity_.numeraireCcy_ = nomCcys_[0].currency_;
        identity_.simGrid_ = simDates_;
        identity_.rngSignature_ = LowerAsciiCross(settings_.rsg_) + ":seed=" + String_(std::to_string(settings_.seed_));
        identity_.pathOffset_ = settings_.pathOffset_;
        identity_.pathCount_ = settings_.nPaths_;
        identity_.boundary_ = boundary;
    }

    Vector_<> CrossAssetPathEngine_::DiscountedStateMean(const AAD::GSR_<double>& kernel, double time) const {
        const size_t nF = kernel.NumFactors();
        Vector_<> mean(nF, 0.0);
        if (time <= 0.0)
            return mean;
        const Vector_<> knots = kernel.RateKnots(time);
        const Matrix_<>& corr = kernel.FactorCorrelations();
        for (size_t k = 1; k < knots.size(); ++k) {
            const double a = knots[k - 1], b = knots[k], dt = b - a;
            const Vector_<> g = kernel.FactorVolatilities(a);
            const Vector_<> h = kernel.ShortRateLoadings(a);
            const Vector_<> bEnd = kernel.GaussianBondLoading(b, time);
            Vector_<> avg(nF);
            for (size_t j = 0; j < nF; ++j)
                avg[j] = bEnd[j] + 0.5 * h[j] * dt;
            for (size_t i = 0; i < nF; ++i)
                for (size_t j = 0; j < nF; ++j)
                    mean[i] -= dt * g[i] * corr(static_cast<int>(i), static_cast<int>(j)) * g[j] * avg[j];
        }
        return mean;
    }

    size_t CrossAssetPathEngine_::CurrencyIndex(const String_& ccy) const {
        const auto it = ccyIndex_.find(ccy);
        REQUIRE(it != ccyIndex_.end(), "UnknownCrossAssetCurrency: '" + ccy + "'");
        return it->second;
    }

    size_t CrossAssetPathEngine_::EquityIndex(const String_& id) const {
        const auto it = eqIndex_.find(id);
        REQUIRE(it != eqIndex_.end(), "UnknownCrossAssetEquity: '" + id + "'");
        return it->second;
    }

    size_t CrossAssetPathEngine_::InflationIndex(const String_& id) const {
        const auto it = infIndex_.find(id);
        REQUIRE(it != infIndex_.end(), "UnknownCrossAssetInflation: '" + id + "'");
        return it->second;
    }

    double CrossAssetPathEngine_::Time(const Date_& date) const {
        REQUIRE(date >= evaluationDate_, "InvalidCrossAssetDate: precedes evaluation date");
        return (date - evaluationDate_) / DAYS_PER_YEAR;
    }

    size_t CrossAssetPathEngine_::DateIndex(const Date_& date) const {
        const auto it = std::lower_bound(simDates_.begin(), simDates_.end(), date);
        REQUIRE(it != simDates_.end() && *it == date, "InvalidCrossAssetDate: date not on simulation timeline");
        return static_cast<size_t>(it - simDates_.begin());
    }

    double CrossAssetPathEngine_::InitialDiscount(size_t ccyIdx, const Date_& date) const {
        return std::exp(nomKernels_[ccyIdx].InitialLogDiscount(Time(date)));
    }

    double CrossAssetPathEngine_::InitialRealDiscount(size_t kIdx, const Date_& date) const {
        return std::exp(realKernels_[kIdx].InitialLogDiscount(Time(date)));
    }

    double CrossAssetPathEngine_::ProjectionScale(size_t ccyIdx, const Date_& start, const Date_& end, const String_& tenor) const {
        if (tenor.empty() || String::Equivalent(tenor, "OIS"))
            return 1.0;
        const double tS = Time(start), tE = Time(end);
        const auto& k = nomKernels_[ccyIdx];
        return std::exp((k.InitialLogProjection(tS, tenor) - k.InitialLogProjection(tE, tenor)) -
                        (k.InitialLogDiscount(tS) - k.InitialLogDiscount(tE)));
    }

    Vector_<> CrossAssetPathEngine_::NominalBondLoading(size_t ccyIdx, double from, double to) const {
        return nomKernels_[ccyIdx].GaussianBondLoading(from, to);
    }

    Matrix_<> CrossAssetPathEngine_::NominalStateVariance(size_t ccyIdx, double from, double to) const {
        const auto vTo = nomKernels_[ccyIdx].GaussianVariance(to);
        const auto vFrom = nomKernels_[ccyIdx].GaussianVariance(from);
        Matrix_<> diff(vTo.Rows(), vTo.Cols());
        for (int i = 0; i < vTo.Rows(); ++i)
            for (int j = 0; j < vTo.Cols(); ++j)
                diff(i, j) = vTo(i, j) - vFrom(i, j);
        return diff;
    }

    PreparedBond_ CrossAssetPathEngine_::PrepareNominalBond(size_t ccyIdx, const Date_& obsDate, const Date_& maturity) const {
        const auto& k = nomKernels_[ccyIdx];
        const double t0 = Time(obsDate), t1 = Time(maturity);
        auto loading = k.GaussianBondLoading(t0, t1);
        const double intercept =
            k.InitialLogDiscount(t1) - k.InitialLogDiscount(t0) + DotLocal(loading, DiscountedStateMean(k, t0)) -
            0.5 * QuadLocal(loading, k.GaussianVariance(t0));
        return {std::move(loading), intercept};
    }

    PreparedBond_ CrossAssetPathEngine_::PrepareRealBond(size_t kIdx, const Date_& obsDate, const Date_& maturity) const {
        const auto& k = realKernels_[kIdx];
        const double t0 = Time(obsDate), t1 = Time(maturity);
        auto loading = k.GaussianBondLoading(t0, t1);
        const double intercept =
            k.InitialLogDiscount(t1) - k.InitialLogDiscount(t0) + DotLocal(loading, DiscountedStateMean(k, t0)) -
            0.5 * QuadLocal(loading, k.GaussianVariance(t0));
        return {std::move(loading), intercept};
    }

    double CrossAssetPathEngine_::FxForwardLogVariance(size_t fIdx, double tObs, double tExp) const {
        if (tExp <= tObs + 1e-12)
            return 0.0;
        const size_t c = fIdx + 1;
        double var = 0.0;
        for (size_t s = 0; s < steps_.size(); ++s) {
            const double a = std::max(tObs, stepGrid_[s]);
            const double b = std::min(tExp, stepGrid_[s + 1]);
            if (b <= a + 1e-14)
                continue;
            const double mid = 0.5 * (a + b), dt = b - a;
            const Vector_<> gD = nomKernels_[0].FactorVolatilities(mid);
            const Vector_<> bD = nomKernels_[0].GaussianBondLoading(mid, tExp);
            const Vector_<> gF = nomKernels_[c].FactorVolatilities(mid);
            const Vector_<> bF = nomKernels_[c].GaussianBondLoading(mid, tExp);
            const double sigFx = steps_[s].fxVols_[fIdx];
            // Instantaneous volatility of log(S(t) P_f(t, T) / P_d(t, T)) is:
            //   sigFx * dW_fx + (B_d(u, T) .* g_d) dW_d - (B_f(u, T) .* g_f) dW_f.
            Vector_<> v(totalEndDrivers_, 0.0);
            for (size_t i = 0; i < gD.size(); ++i)
                v[nomCcys_[0].rateOffset_ + i] = bD[i] * gD[i];
            for (size_t i = 0; i < gF.size(); ++i)
                v[nomCcys_[c].rateOffset_ + i] = -bF[i] * gF[i];
            v[nomCcys_[c].fxDriverIdx_] = sigFx;
            var += dt * QuadLocal(v, jointCorr_);
        }
        return std::max(0.0, var);
    }

    double CrossAssetPathEngine_::EquityIntegratedVariance(size_t eIdx, double tObs, double tExp, double currentSpot) const {
        if (tExp <= tObs + 1e-12)
            return 0.0;
        const auto& em = equities_[eIdx];
        const size_t c = em.ccyIdx_;
        const size_t rOff = nomCcys_[c].rateOffset_;
        const int eRow = static_cast<int>(em.driverIdx_);
        double var = 0.0;
        for (size_t s = 0; s < steps_.size(); ++s) {
            const double a = std::max(tObs, stepGrid_[s]);
            const double b = std::min(tExp, stepGrid_[s + 1]);
            if (b <= a + 1e-14)
                continue;
            const double mid = 0.5 * (a + b), dt = b - a;
            const double sigE = EvalEquityLocalVol(em.spec_, em.logSpots_, em.lvTimes_, em.lvGrid_, steps_[s].eqBaseVols_[eIdx], currentSpot, mid);
            const Vector_<> gC = nomKernels_[c].FactorVolatilities(mid);
            const Vector_<> bC = nomKernels_[c].GaussianBondLoading(mid, tExp);
            double rateQuad = 0.0, cross = 0.0;
            for (size_t i = 0; i < gC.size(); ++i) {
                const double vi = bC[i] * gC[i];
                const int ri = static_cast<int>(rOff + i);
                cross += vi * jointCorr_(ri, eRow);
                for (size_t j = 0; j < gC.size(); ++j)
                    rateQuad += vi * (bC[j] * gC[j]) * jointCorr_(ri, static_cast<int>(rOff + j));
            }
            var += dt * (sigE * sigE + 2.0 * sigE * cross + rateQuad);
        }
        return std::max(0.0, var);
    }

    double CrossAssetPathEngine_::YoyInflationConvexity(size_t kIdx, double tObs, double tPrev, double tPay) const {
        if (tPrev <= tObs + 1e-12 || tPay <= tPrev + 1e-12)
            return 0.0;
        const auto& im = inflations_[kIdx];
        const size_t c = im.ccyIdx_;
        double conv = 0.0;
        for (size_t s = 0; s < steps_.size(); ++s) {
            const double a = std::max(tObs, stepGrid_[s]);
            const double b = std::min(tPrev, stepGrid_[s + 1]);
            if (b <= a + 1e-14)
                continue;
            const double mid = 0.5 * (a + b), dt = b - a;
            const Vector_<> gR = realKernels_[kIdx].FactorVolatilities(mid);
            const Vector_<> bRPrev = realKernels_[kIdx].GaussianBondLoading(mid, tPrev);
            const Vector_<> bRPay = realKernels_[kIdx].GaussianBondLoading(mid, tPay);
            const Vector_<> gN = nomKernels_[c].FactorVolatilities(mid);
            const Vector_<> bNPay = nomKernels_[c].GaussianBondLoading(mid, tPay);
            const double sigI = steps_[s].cpiVols_[kIdx];
            for (size_t i = 0; i < gR.size(); ++i) {
                const double dBRi = (bRPay[i] - bRPrev[i]) * gR[i];
                const int rRow = static_cast<int>(im.realRateOffset_ + i);
                double inner = jointCorr_(rRow, static_cast<int>(im.cpiDriverIdx_)) * sigI;
                for (size_t j = 0; j < gR.size(); ++j)
                    inner += jointCorr_(rRow, static_cast<int>(im.realRateOffset_ + j)) * gR[j] * bRPrev[j];
                for (size_t j = 0; j < gN.size(); ++j)
                    inner -= jointCorr_(rRow, static_cast<int>(nomCcys_[c].rateOffset_ + j)) * gN[j] * bNPay[j];
                conv += dt * dBRi * inner;
            }
        }
        return conv;
    }

    double CrossAssetPathEngine_::ResetQuantoConvexity(size_t fIdx, double tObs, double tReset, const Vector_<>& domLoading) const {
        if (tReset <= tObs + 1e-12)
            return 0.0;
        const size_t c = fIdx + 1;
        double acc = 0.0;
        for (size_t s = 0; s < steps_.size(); ++s) {
            const double a = std::max(tObs, stepGrid_[s]);
            const double b = std::min(tReset, stepGrid_[s + 1]);
            if (b <= a + 1e-14)
                continue;
            const double mid = 0.5 * (a + b), dt = b - a;
            const Vector_<> gD = nomKernels_[0].FactorVolatilities(mid);
            const Vector_<> bD = nomKernels_[0].GaussianBondLoading(mid, tReset);
            const Vector_<> gF = nomKernels_[c].FactorVolatilities(mid);
            const Vector_<> bF = nomKernels_[c].GaussianBondLoading(mid, tReset);
            const double sigFx = steps_[s].fxVols_[fIdx];
            for (size_t i = 0; i < domLoading.size(); ++i) {
                const int rRow = static_cast<int>(nomCcys_[0].rateOffset_ + i);
                double inner = jointCorr_(rRow, static_cast<int>(nomCcys_[c].fxDriverIdx_)) * sigFx;
                for (size_t j = 0; j < gD.size(); ++j)
                    inner += jointCorr_(rRow, static_cast<int>(nomCcys_[0].rateOffset_ + j)) * gD[j] * bD[j];
                for (size_t j = 0; j < gF.size(); ++j)
                    inner -= jointCorr_(rRow, static_cast<int>(nomCcys_[c].rateOffset_ + j)) * gF[j] * bF[j];
                acc -= dt * domLoading[i] * gD[i] * inner;
            }
        }
        return acc;
    }

    struct CrossAssetPathEngine_::PathWork_ {
        Vector_<> corrZ_, bridgeNoise_;
        Vector_<Vector_<>> nomX_, realX_;
        Vector_<> nomLogN_, realLogN_, logFx_, logEq_, logCpi_, dNomLogN_;
    };

    namespace {
        void ApplyLowerMatVec(const Matrix_<>& lower, const double* in, Vector_<>* out) {
            const size_t n = out->size();
            for (size_t i = 0; i < n; ++i) {
                double v = 0.0;
                for (size_t j = 0; j <= i; ++j)
                    v += lower(static_cast<int>(i), static_cast<int>(j)) * in[j];
                (*out)[i] = v;
            }
        }
    } // namespace

    void CrossAssetPathEngine_::RecordPathDate(size_t p, size_t outIdx, const PathWork_& pw, CrossAssetPathChunk_* chunk) const {
        const size_t idx = p * simDates_.size() + outIdx;
        for (size_t c = 0; c < nomCcys_.size(); ++c) {
            std::copy(pw.nomX_[c].begin(), pw.nomX_[c].end(), chunk->currencyChunks_[c].MutableState(p, outIdx));
            chunk->currencyChunks_[c].logNumeraires_[idx] = pw.nomLogN_[c];
        }
        for (size_t m = 0; m + 1 < nomCcys_.size(); ++m)
            chunk->fxSpots_[m][idx] = std::exp(pw.logFx_[m]);
        for (size_t e = 0; e < equities_.size(); ++e)
            chunk->equitySpots_[e][idx] = std::exp(pw.logEq_[e]);
        for (size_t k = 0; k < inflations_.size(); ++k) {
            std::copy(pw.realX_[k].begin(), pw.realX_[k].end(), chunk->realRateChunks_[k].MutableState(p, outIdx));
            chunk->realRateChunks_[k].logNumeraires_[idx] = pw.realLogN_[k];
            chunk->cpiLevels_[k][idx] = std::exp(pw.logCpi_[k]);
        }
    }

    void CrossAssetPathEngine_::AdvancePathStep(size_t s, const double* zEnd, const double* zBr, PathWork_* pw) const {
        const auto& st = steps_[s];
        const size_t nM = nomCcys_.size();
        ApplyLowerMatVec(endCorrLower_, zEnd, &pw->corrZ_);
        ApplyLowerMatVec(st.bridgeLower_, zBr, &pw->bridgeNoise_);
        for (size_t c = 0; c < nM; ++c) {
            double dLN = st.nomRateDrifts_[c] + pw->bridgeNoise_[c];
            const size_t off = nomCcys_[c].rateOffset_;
            for (size_t i = 0; i < nomCcys_[c].nFactors_; ++i) {
                dLN += st.nomLoadings_[c][i] * pw->nomX_[c][i] + st.nomHalfLoadVols_[c][i] * pw->corrZ_[off + i];
                pw->nomX_[c][i] += st.nomQuantoDrifts_[c][i] + st.nomStateVols_[c][i] * pw->corrZ_[off + i];
            }
            pw->dNomLogN_[c] = dLN;
            pw->nomLogN_[c] += dLN;
        }
        for (size_t m = 0; m + 1 < nM; ++m) {
            const double sig = st.fxVols_[m];
            pw->logFx_[m] += (pw->dNomLogN_[0] - pw->dNomLogN_[m + 1]) - st.xccyBasisStep_[m] - 0.5 * sig * sig * st.dt_ +
                             sig * st.sqrtDt_ * pw->corrZ_[nomCcys_[m + 1].fxDriverIdx_];
        }
        for (size_t e = 0; e < equities_.size(); ++e) {
            const auto& em = equities_[e];
            const double sigE =
                EvalEquityLocalVol(em.spec_, em.logSpots_, em.lvTimes_, em.lvGrid_, st.eqBaseVols_[e], std::exp(pw->logEq_[e]), st.from_);
            const double quanto =
                em.ccyIdx_ > 0 ? (-jointCorr_(static_cast<int>(em.driverIdx_), static_cast<int>(nomCcys_[em.ccyIdx_].fxDriverIdx_)) * sigE *
                                  st.fxVols_[em.ccyIdx_ - 1] * st.dt_)
                               : 0.0;
            pw->logEq_[e] += pw->dNomLogN_[em.ccyIdx_] - em.spec_.dividendYield_ * st.dt_ + quanto - 0.5 * sigE * sigE * st.dt_ +
                             sigE * st.sqrtDt_ * pw->corrZ_[em.driverIdx_];
        }
        for (size_t k = 0; k < inflations_.size(); ++k) {
            double dLR = st.realRateDrifts_[k] + pw->bridgeNoise_[nM + k];
            const size_t off = inflations_[k].realRateOffset_;
            for (size_t i = 0; i < inflations_[k].nRealFactors_; ++i) {
                dLR += st.realLoadings_[k][i] * pw->realX_[k][i] + st.realHalfLoadVols_[k][i] * pw->corrZ_[off + i];
                pw->realX_[k][i] += st.realQuantoDrifts_[k][i] + st.realStateVols_[k][i] * pw->corrZ_[off + i];
            }
            pw->realLogN_[k] += dLR;
            const double sigI = st.cpiVols_[k];
            pw->logCpi_[k] += (pw->dNomLogN_[inflations_[k].ccyIdx_] - dLR) + st.cpiQuantoDrifts_[k] - 0.5 * sigI * sigI * st.dt_ +
                              sigI * st.sqrtDt_ * pw->corrZ_[inflations_[k].cpiDriverIdx_];
        }
    }

    void CrossAssetPathEngine_::AllocateChunkBuffers(size_t chunkPaths, size_t localPathOffset, CrossAssetPathChunk_* chunk) const {
        const size_t nDates = simDates_.size(), nM = nomCcys_.size(), nE = equities_.size(), nK = inflations_.size();
        chunk->pathOffset_ = settings_.pathOffset_ + localPathOffset;
        chunk->pathCount_ = chunkPaths;
        chunk->numDates_ = nDates;
        chunk->currencyChunks_.Resize(nM);
        for (size_t c = 0; c < nM; ++c)
            chunk->currencyChunks_[c].Resize(chunk->pathOffset_, chunkPaths, nomCcys_[c].nFactors_, nDates);
        chunk->fxSpots_.Resize(nM > 1 ? nM - 1 : 0);
        for (auto& fx : chunk->fxSpots_)
            fx.Resize(chunkPaths * nDates);
        chunk->equitySpots_.Resize(nE);
        for (auto& eq : chunk->equitySpots_)
            eq.Resize(chunkPaths * nDates);
        chunk->realRateChunks_.Resize(nK);
        for (size_t k = 0; k < nK; ++k)
            chunk->realRateChunks_[k].Resize(chunk->pathOffset_, chunkPaths, inflations_[k].nRealFactors_, nDates);
        chunk->cpiLevels_.Resize(nK);
        for (auto& cp : chunk->cpiLevels_)
            cp.Resize(chunkPaths * nDates);
    }

    void CrossAssetPathEngine_::ResetPathWork(PathWork_* pw) const {
        for (size_t c = 0; c < nomCcys_.size(); ++c)
            std::fill(pw->nomX_[c].begin(), pw->nomX_[c].end(), 0.0);
        std::fill(pw->nomLogN_.begin(), pw->nomLogN_.end(), 0.0);
        for (size_t m = 0; m + 1 < nomCcys_.size(); ++m)
            pw->logFx_[m] = std::log(nomCcys_[m + 1].fxSpot_);
        for (size_t e = 0; e < equities_.size(); ++e)
            pw->logEq_[e] = std::log(equities_[e].spec_.spot_);
        for (size_t k = 0; k < inflations_.size(); ++k) {
            std::fill(pw->realX_[k].begin(), pw->realX_[k].end(), 0.0);
            pw->realLogN_[k] = 0.0;
            pw->logCpi_[k] = std::log(inflations_[k].initialIndex_);
        }
    }

    void CrossAssetPathEngine_::SimulateOnePath(size_t p,
                                                const Vector_<>& draw,
                                                size_t perStep,
                                                PathWork_* pw,
                                                CrossAssetPathChunk_* chunk) const {
        const size_t nDates = simDates_.size();
        ResetPathWork(pw);
        size_t nextOut = 0;
        while (nextOut < nDates && simDateStepIdx_[nextOut] == 0)
            RecordPathDate(p, nextOut++, *pw, chunk);
        for (size_t s = 0; s < steps_.size(); ++s) {
            AdvancePathStep(s, &draw[s * perStep], &draw[s * perStep + totalEndDrivers_], pw);
            while (nextOut < nDates && simDateStepIdx_[nextOut] == s + 1)
                RecordPathDate(p, nextOut++, *pw, chunk);
        }
    }

    void CrossAssetPathEngine_::GenerateChunk(size_t localPathOffset, size_t chunkPaths, CrossAssetPathChunk_* chunk) const {
        const size_t nM = nomCcys_.size(), nK = inflations_.size();
        AllocateChunkBuffers(chunkPaths, localPathOffset, chunk);
        const size_t dim = SimDim(), perStep = totalEndDrivers_ + totalBankAccounts_;
        auto gen = dim > 0 ? CreateCrossGenerator(settings_, dim, chunk->pathOffset_) : nullptr;
        Vector_<> draw(dim);
        PathWork_ pw{Vector_<>(totalEndDrivers_), Vector_<>(totalBankAccounts_), Vector_<Vector_<>>(nM), Vector_<Vector_<>>(nK), Vector_<>(nM),
                     Vector_<>(nK), Vector_<>(nM > 1 ? nM - 1 : 0), Vector_<>(equities_.size()), Vector_<>(nK), Vector_<>(nM)};
        for (size_t c = 0; c < nM; ++c)
            pw.nomX_[c].Resize(nomCcys_[c].nFactors_);
        for (size_t k = 0; k < nK; ++k)
            pw.realX_[k].Resize(inflations_[k].nRealFactors_);

        for (size_t p = 0; p < chunkPaths; ++p) {
            if (gen)
                gen->FillNormal(&draw);
            SimulateOnePath(p, draw, perStep, &pw, chunk);
        }
    }
} // namespace Dal::Xva
