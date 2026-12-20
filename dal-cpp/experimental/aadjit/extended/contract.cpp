#include "contract.hpp"

#include <chrono>

#include <dal/indice/index/ir.hpp>
#include <dal/indice/parser/init.hpp>
#include <dal/model/correlatedblackscholes.hpp>
#include <dal/model/factory.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::JitStudy::Extended {
    namespace {
        using namespace Script;
        const Date_ TODAY(2024, 1, 2);

        String_ Bond(int days) { return "FIX(IR[USD,DF," + Date::ToString(TODAY.AddDays(days)) + "])"; }

        ScriptProductData_ Product(std::string_view name) {
            Vector_<Cell_> dates;
            Vector_<String_> events;
            const auto add = [&](int days, const String_& event) {
                dates.emplace_back(TODAY.AddDays(days));
                events.push_back(event);
            };
            if (name == "basket")
                add(365, "pay PAYS MAX(0.5 * (FIX(EQ[A]) + FIX(EQ[B])) - 98, 0)");
            else if (name == "spread")
                add(365, "pay PAYS MAX(FIX(EQ[A]) - FIX(EQ[B]) - 5, 0)");
            else if (name == "worst")
                add(365, "pay PAYS MAX(95 - MIN(FIX(EQ[A]), FIX(EQ[B])), 0)");
            else if (name == "beststrip") {
                for (int day : {90, 180, 270, 365})
                    add(day, "pay PAYS 0.25 * MAX(MAX(FIX(EQ[A]), FIX(EQ[B])) - 105, 0)");
            } else if (name == "bermput" || name == "bermcall" || name == "bermstraddle") {
                const String_ intrinsic = name == "bermput"    ? "MAX(103 - SPOT(), 0)"
                                          : name == "bermcall" ? "MAX(SPOT() - 97, 0)"
                                                               : "MAX(100 - SPOT(), 0) + MAX(SPOT() - 100, 0)";
                for (int day = 45; day < 360; day += 45)
                    add(day, "EXERCISE " + intrinsic);
                add(365, "pay PAYS " + intrinsic);
            } else if (name == "bondcall")
                add(180, "pay PAYS 100 * MAX(" + Bond(1825) + " - 0.86, 0)");
            else if (name == "cap") {
                for (int day : {90, 180, 270, 360})
                    add(day, "pay PAYS 100 * MAX(1 - 1.0075 * " + Bond(day + 90) + ", 0)");
            } else if (name == "swaption") {
                const String_ annuity = Bond(730) + " + " + Bond(1095) + " + " + Bond(1460) + " + " + Bond(1825);
                add(365, "pay PAYS 100 * MAX(1 - " + Bond(1825) + " - 0.035 * (" + annuity + "), 0)");
            } else
                THROW("Unknown extended MC script");
            return {"extended", dates, events};
        }

        Handle_<ModelData_> Data(const Contract_& c) {
            const auto& x = c.inputs_;
            if (c.family_ == Family_::EXERCISE)
                return Mc::Model(x);
            Matrix_<> rho(2, 2, c.family_ == Family_::EQUITY ? EQUITY_RHO : GSR_RHO);
            rho(0, 0) = rho(1, 1) = 1.0;
            if (c.family_ == Family_::EQUITY)
                return Handle_<ModelData_>(
                    new CorrelatedBSModelData_("pair", {"EQ[A]", "EQ[B]"}, {x[0], x[1]}, {x[2], x[3]}, {0.01, 0.02}, 0.03, rho));
            const Handle_<GSRCurveData_> curve(
                new GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(365), TODAY.AddDays(1825)}, {0.0, x[0], x[1]}, {}, Matrix_<>(0, 0)));
            MultiFactorGSRVolSettings_ v;
            v.factorNames_ = {"level", "slope"};
            v.gKnotDates_ = {TODAY};
            v.hKnotDates_ = {TODAY, TODAY.AddDays(365)};
            v.gValues_ = Matrix_<>(2, 1);
            v.hValues_ = Matrix_<>(2, 2);
            v.gValues_(0, 0) = x[2];
            v.gValues_(1, 0) = x[3];
            v.hValues_(0, 0) = 1.0;
            v.hValues_(1, 0) = -0.4;
            v.hValues_(0, 1) = 0.8;
            v.hValues_(1, 1) = 0.6;
            v.correlations_ = rho;
            const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", v));
            return Handle_<ModelData_>(new MultiFactorGSRModelData_("rates", curve, vol));
        }

        ScriptValuationSettings_ Valuation() {
            ScriptValuationSettings_ valuation;
            valuation.evaluationDate_ = TODAY;
            return valuation;
        }

        MonteCarloSettings_ Settings(bool aad) {
            MonteCarloSettings_ s;
            s.enableAad_ = aad;
            s.smooth_ = WIDTH;
            s.lsmcTrainingPaths_ = TRAINING;
            s.lsmcBasisDegree_ = 3;
            s.lsmcPolicyRiskMode_ = "Frozen";
            return s;
        }

        // Bind the compiled FIX requests once. Each supported event ends in a single payment or exercise.
        Event_ Decode(const PreparedScript_& prepared, size_t event, double previous, Family_ family) {
            const auto& program = prepared.CompiledProgram(true);
            const auto& ops = program.NodeStreams()[event];
            const auto& scalars = program.ConstStreams()[event];
            const auto sample = prepared.Plan().EventToSample()[event];
            const double t = prepared.TimeLine()[sample];
            REQUIRE(t > previous && t <= 1.0, "Unsupported observation date");
            Event_ result{t, t - previous, {}, {}};
            int depth = 0;
            size_t pc = 0;
            const auto next = [&]() {
                REQUIRE(pc < ops.size(), "Truncated MC script");
                return ops[pc++];
            };
            while (pc < ops.size()) {
                const int op = next();
                Instruction_ instruction{op};
                switch (op) {
                case LoadObservation: {
                    const auto& request = prepared.Plan().Request(next());
                    REQUIRE(request.modelSlot_ && request.modelSlot_->sampleId_ == sample, "Unsupported fixing");
                    const auto& index = request.key_.canonicalIndex_;
                    if (family == Family_::EQUITY) {
                        REQUIRE(index == "EQ[A]" || index == "EQ[B]", "Unexpected asset");
                        instruction.slot_ = index == "EQ[B]";
                    } else if (family == Family_::RATES) {
                        const auto* df = dynamic_cast<const Index::DF_*>(request.index_.get());
                        const auto& time = request.key_.fixingTime_;
                        REQUIRE(df && df->StartDate(time) == prepared.EventDates()[event], "Expected spot-starting bond");
                        const auto maturity = df->Maturity(time);
                        const double years = (maturity - TODAY) / 365.0;
                        auto& times = result.maturities_;
                        const auto match = std::find(times.begin(), times.end(), years);
                        instruction.slot_ = match - times.begin();
                        if (match == times.end())
                            times.push_back(years);
                        REQUIRE(times.size() <= 4 && years >= t && years <= 5.0, "Unsupported bond");
                    }
                    ++depth;
                    break;
                }
                case Spot:
                    REQUIRE(family == Family_::EXERCISE, "Expected single asset");
                    ++depth;
                    break;
                case Add:
                case Sub:
                case Max2:
                case Min2:
                    REQUIRE(depth >= 2, "Missing binary operand");
                    --depth;
                    break;
                case SubConst:
                case ConstSub:
                case MultiConst:
                case Max2Const:
                    REQUIRE(depth >= 1, "Missing operand");
                    instruction.value_ = scalars[next()];
                    break;
                case Pays:
                case LsmcFuzzyPays:
                case LsmcFuzzyExercise: {
                    const int slot = next();
                    REQUIRE(depth == 1 && pc == ops.size(), "Expected a single event amount");
                    REQUIRE(op == LsmcFuzzyExercise ? slot == 0 : static_cast<size_t>(slot) == prepared.PayOffIdx(),
                            "Unsupported exercise or pay slot");
                    REQUIRE((op == LsmcFuzzyExercise) == (family == Family_::EXERCISE && event + 1 < prepared.EventDates().size()),
                            "Unexpected exercise schedule");
                    return result;
                }
                default:
                    THROW("Unsupported MC opcode " + std::to_string(op));
                }
                REQUIRE(depth <= 4, "Unsupported MC stack depth");
                result.ops_.push_back(instruction);
            }
            THROW("Missing payment or exercise");
        }
    } // namespace

    Contract_::Contract_(std::string_view name) : name_(name) {
        IndexParsers_::Init();
        const auto product = Product(name);
        family_ = name.substr(0, 4) == "berm"                                   ? Family_::EXERCISE
                  : (name == "bondcall" || name == "cap" || name == "swaption") ? Family_::RATES
                                                                                : Family_::EQUITY;
        inputs_ = family_ == Family_::EQUITY  ? Inputs_{100, 95, 0.2, 0.28}
                  : family_ == Family_::RATES ? Inputs_{-0.03, -0.17, 0.016, 0.011}
                                              : Inputs_{100, 0.24, 0.04, 0.055};
        const auto data = Data(*this);
        auto model = CreateModel<double>(data);
        const auto prepared = PrepareScript(product, model.get(), Valuation(), Settings(true));
        for (size_t i = 0; i < prepared.EventDates().size(); ++i)
            events_.push_back(Decode(prepared, i, i == 0 ? 0.0 : events_.back().t_, family_));
        steps_ = events_.size() * (family_ == Family_::EXERCISE ? 1 : 2);
        REQUIRE(!events_.empty() && events_.size() <= 8 && steps_ == model->SimDim(), "Inconsistent MC dimensions");
        if (family_ == Family_::EXERCISE) {
            const auto start = std::chrono::steady_clock::now();
            const auto training = PrepareScript(product, model.get(), Valuation(), Settings(false));
            LsmcDiagnostics_ diagnostics;
            // DAL exposes the fit on a completed valuation. Discard its one pricing probe.
            MCLsmcSimulation(training, model.get(), 1, &diagnostics);
            offset_ = diagnostics.trainingPaths_;
            REQUIRE(offset_ == TRAINING && diagnostics.events_.size() + 1 == events_.size(), "Unexpected policy size");
            for (const auto& e : diagnostics.events_) {
                REQUIRE(!e.coefficients_.empty() && e.normalizationMeans_.size() == 1 && e.normalizationSigmas_.size() == 1 &&
                            (e.coefficients_.size() == 1 || e.normalizationSigmas_.front() > 0.0),
                        "Unsupported exercise basis");
                policy_.push_back({e.normalizationMeans_.front(), e.normalizationSigmas_.front(), {e.coefficients_.begin(), e.coefficients_.end()}});
            }
            trainNs_ = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
        }
    }

    Result_ Native(const Contract_& c, size_t paths) {
        const auto result = Script::MCSimulation<AAD::Number_>(Product(c.name_), Data(c), paths, Valuation(), Settings(true));
        const std::array<size_t, 4> indices = c.family_ == Family_::EQUITY ? std::array<size_t, 4>{0, 3, 1, 4} : std::array<size_t, 4>{0, 1, 2, 3};
        Result_ out{result.aggregated_ / paths};
        for (size_t i = 0; i < indices.size(); ++i) {
            REQUIRE(indices[i] < result.risks_.size(), "Missing native risk");
            out[i + 1] = result.risks_[indices[i]];
        }
        return out;
    }
} // namespace Dal::JitStudy::Extended
