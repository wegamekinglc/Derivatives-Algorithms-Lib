# 从《Derivatives Algorithms, Volume 1: Bones》看 DAL 的实现与边界

一笔交易在定盘后、付款前还值多少钱？若两条预测曲线今天给出的价格完全一样，明天该对哪条曲线计算风险？这两个问题贯穿 Tom Hyer 的《Derivatives Algorithms, Volume 1: Bones》第二版，也能用来检验 DAL 的交易表示、模型选择和风险报告是否一致。

DAL 在利率曲线、多因子高斯模型、脚本蒙特卡洛和自动伴随微分（AAD）上都有可独立验证的实现。**跨方法复用交易时，最容易丢失的信息是观察时间、交割条件、指数身份和风险计算时冻结的选择。** 例如，两个引擎可以给出相近的掉期期权价格，却在行权后保留完全不同的现金流。

下文按书中章、节号定位设计目标。实现范围以链接中的 DAL 接口和测试为准。表中的限制针对指定入口，不能由一个 C++ 类型的存在推断 Python 或 Excel 也支持相同组合。

## 各章如何对应到 DAL

| 章 | 在 DAL 中可以核对的实现 | 使用边界 |
|---|---|---|
| 1　导言 | [核心库、公共接口与绑定](architecture.md)分层 | 跨产品的复用程度取决于各入口接受的交易类型 |
| 2　设计原则 | 共享句柄、工厂、[约定查询](../dal-cpp/dal/utilities/facts.hpp)和线程池 | 估值日期和部分定盘数据有进程级状态 |
| 3　类型与接口 | `Cell_`、字典、环境、异常上下文及生成式接口 | [C++](public-api.md)、[Python](python/README.md) 与 [Excel](excel/README.md) 的功能集合各有边界 |
| 4　向量与矩阵 | [分解接口](../dal-cpp/dal/math/matrix/decompositions.hpp)、带状矩阵、[线性求解伴随](../dal-cpp/dal/math/aad/linearsolve.hpp) | 选型时须核对矩阵结构、条件数和求解误差 |
| 5　持久化 | [对象归档](../dal-cpp/dal/storage/archive.hpp)、Splat、JSON、[审计与回读](../dal-cpp/dal/storage/audit.hpp) | 能恢复对象图，仍须为整次估值保存约定、历史、模型和数值设置 |
| 6　测试 | 分入口回归、独立算法对照、完整重估及拒绝行为测试 | 同进程执行可能掩盖初始化依赖，单个用例也要能独立运行 |
| 7　数学 | [欠定求解](../dal-cpp/dal/math/optimization/underdetermined.cpp)、求积、Sobol、PDE、LSMC 和 AAD | 网格、采样和策略拟合分别引入误差 |
| 8　日程 | [计息、定盘与支付日历](../dal-cpp/dal/time/schedules.hpp)、短桩、[复利隔夜规则](ccy-curves/compounded-ois.md) | 识别短桩后仍须确定对应的插值和发布规则 |
| 9　指数 | [名称解析](methodology/index_parsing.md)、历史快照、反向汇率及模型观察检查 | 能解析名称和读出历史值，未来观察还须模型支持 |
| 10　定价协议 | [观察计划](../dal-cpp/dal/script/observationplan.hpp)、历史回放、延迟支付、条件交割 | 普通脚本、实物交割与 PDE 各自约束合同和状态 |
| 11　标准交易 | [原生利率交易](../dal-cpp/dal/curve/ratecashflowpricing.hpp)、独立期权描述、脚本支付流 | 标量支付和交割一笔存续交易的后续义务不同 |
| 12　曲线 | [曲线构造](yield-curves/construction.md)、多曲线校准、[跨币种定价](ccy-curves/pricing-calibration.md)、报价风险 | 参数化、报价顺序和可移动方向决定风险口径 |
| 13　模型 | [高斯短率模型 GSR](models/gaussian-short-rate.md)、随机期限价差、局部波动率、Hybrid | 组合模型受计价单位、可用观察及风险阶数限制 |
| 14　半解析方法 | [高斯欧式定价](../dal-cpp/dal/model/gsreuropean.cpp)、脚本校准识别和定价方法查询 | 方法选择覆盖指定合同类型，任意脚本仍需单独检查 |
| 15　风险 | [AAD](methodology/aad/README.md)、报价重拟合、混合组合的一阶估算与完整重估 | 重估范围由冲击坐标、重校准和重训规则决定 |
| 16　附录 | 共享路径和多输出风险可用于组合分析 | 给交易输出加权与根据市场价格反求路径概率是两个问题 |

## 定盘、支付与历史路径

### 一笔已经确定的款项何时退出估值

书中 §10.3 区分定盘分界、会计日、折现价值日和波动起算时刻。普通脚本使用估值日、当日定盘策略和历史快照来决定观察来源。这四个时间在该入口不能任意独立移动。

[延迟支付测试](../dal-cpp/tests/script/test_delayed_payment.cpp)中的 `TestFixedPaymentLifecycle` 把同一条语句放在不同日期估值。事件日为 2023 年 2 月 28 日，历史定盘为 77，付款日为 3 月 31 日。

```text
pay PAYS FIX(EQ[A]) ON 2023-03-31
```

| 估值日 | 金额来源 | 付款状态 |
|---|---|---|
| 2 月 27 日 | 模型生成未来定盘 | 按 3 月 31 日支付估值 |
| 2 月 28 日 | 默认取模型值，可配置为要求当日历史定盘 | 仍待支付 |
| 3 月 1 日 | 历史快照中的 77，缺定盘时报错 | 现值为 $77D(t,T)$ |
| 3 月 31 日 | 同一历史金额 | 当日计入 77，剩余折现期限为零 |
| 4 月 1 日 | 这份只有一笔支付的合同已到期 | 价格和风险均为零 |

在平坦连续复利利率 $r$ 下，若剩余年数为 $\tau$，已定未付金额的利率导数为 $-77\tau e^{-r\tau}$，对当前股票现价的导数为零。一个只按事件日删去历史语句的实现会同时漏掉现值和折现风险。

[脚本准备](../dal-cpp/dal/script/preparation.cpp)在历史回放时保存原分支执行到支付语句时的金额，再在估值日样本上处理待付款项。之后给同一变量重新赋值不会改变这笔款项。暂存金额使用私有槽位，不增加调用者看到的加权风险或雅可比输出。详见[观察和付款日规则](methodology/script_engine.md#retained-observations-and-payment-dates)。

### 历史极值与障碍监控

§10.6 讨论如何在事件之间查询路径信息。[历史区间查询](methodology/index_parsing.md#historical-monitoring)按左闭右开的时间窗口和给定步长取样。若两个应观察点的定盘为 40、60，价格上下限为 0、100，最大值为 60，最小值为 40。把上下限改为 45、55，结果分别为 55 和 45。上下限只截断观察到的极值。

[历史路径测试](../dal-cpp/tests/indice/test_indexpath.cpp)还覆盖空窗口、缺记录、额外记录和日内步长。自然日网格跨过周末时也要求周末定盘。若合同只在营业日观察，应按实际日期查询。不能靠跳过缺失记录来表达休市。

未来路径还要处理观察点之间的不确定性。例如，某股票在两个时点都低于上障碍，期间仍可能触碰障碍。布朗桥可以重新安排模拟坐标，边界平滑可以改善部分导数估计。连续监控合同仍需要区间穿越概率模型或经过误差验证的离散近似。

## 从合同选择定价方法

§11.7–11.8 和 §14.2–14.5 的共同问题是定价器能否保留合同的全部权利与义务。[公共 C++ 方法查询](public-api.md#choosing-a-pricing-method)使用同一份 `PricingRequest_` 检查适用性和执行估值。`InspectPricingMethods` 返回候选方法、引擎、最高风险阶数和拒绝原因。`ValueByPricingMethod` 返回实际选择和风险结果。

| 合同 | 解析 | PDE | 蒙特卡洛 |
|---|---|---|---|
| 单日股票看涨或看跌 | Black | 只在到期日行权 | Black-Scholes 模拟 |
| 多个离散行权日的股票期权 | 不适用 | 按给定日历回溯 | 最小二乘蒙特卡洛（LSMC） |
| 未来可行权的实物交割 `EXERCISE INTO` | 此入口不提供 | 股票 PDE 无法交割掉期 | 独立一因子或二因子 GSR 上的交割现金流估值 |

股票合同要求单资产 Black-Scholes 模型。零阶取价格，一阶加现价 Delta，二阶再加 Gamma。解析风险要求正的总波动率，该入口的蒙特卡洛最高支持一阶。用户明确指定的方法不可用或执行失败时，调用会报告错误。[方法选择测试](../dal-public/tests/test_pricing_methods.cpp)还检查了 PDE 预算不足的情况，避免重估时悄悄换成另一种数值方法。

**同一笔掉期期权在行权后还剩什么？** 普通 `EXERCISE` 取得标量金额。`STREAM` 和 `EXERCISE INTO` 可以保留交割后的未来票息和带符号的支付。行权时比较的是根据当时信息估计的交割价值和续持价值，后续已实现的负现金流也要保留。历史行权决策由[专用交割入口](../dal-cpp/dal/script/amc.cpp)处理，见[历史状态及独立回溯测试](../dal-cpp/tests/script/test_amc.cpp)。

[现金流报告](public-api.md#reconciling-physical-exercise-with-swap-payments)分别列出各行权日的首次行权概率和各笔票息的现值贡献。同一交割流可以在多个日期行权，票息贡献已经包含交割概率。若一笔应付 20 的票息只在四分之一的路径上交割，折现前的期望金额就是 −5。对账时直接相加各行现值，再乘一次概率会低估现金流。

[独立 GSR 欧式引擎](../dal-cpp/dal/model/gsreuropean.cpp)还能直接处理符合条件的债券期权、单期利率上限期权和掉期期权。这里的有效随机方向、结算约定和定盘要求须单独核对。某笔欧式掉期期权能用该引擎积分定价，无法据此推定多日交割脚本也可走相同的解析路径。

## 利率曲线如何影响模拟和风险

### 同币种、同期限，两个不同的指数

§12.2 区分贴现和预测。设一份合约在同一天观察两个 USD 3M 指数 A、B，到期支付它们的利差。两条曲线今天即使给出相同远期，分别扰动它们也会产生相反的风险。如果只用币种和月份标识曲线，风险报告就无法解释这个头寸。

1. [静态曲线簿](yield-curves/term-projection-keys.md)以抵押协议和指数身份选择预测曲线。价差预测要同时使用基准和利差因子。历史定盘仍按指数身份查询。
2. [GSR 命名预测曲线](models/gaussian-short-rate.md#named-term-projections)通过 `SnapshotGSRTermCurves` 从一份协议抽取折现和预测因子。快照以首个节点为基准，在节点间对对数因子插值。若原曲线使用其他插值法，复核时应把计息起止日纳入节点。
3. 随机价差因子按预测曲线的完整名称绑定。脚本使用两个 `Index::TermRate_` 的观察名，AAD 报告分别保留两个曲线参数标签。将报价风险映射到市场工具还需要与快照行序匹配的校准记录。

[双指数测试](../dal-cpp/tests/model/test_gsr_term_routes.cpp)在零波动率下核对 $D(t,T)(F_A-F_B)$，再逐个扰动独立的价差因子。序列化并恢复模型后，改变 A 的因子不会改变 B 的观察值。[曲线风险测试](../dal-cpp/tests/model/test_gsr_curve_risk.cpp)特意让两条预测曲线数值相同，验证对调名称仍会被拒绝。

命名快照限于同一抵押协议，不能把缺失的指数自动归到另一条同期限曲线。只带期限的波动率报价也无法指定 A 或 B。只按期限建模的快照另有自己的匹配规则。跨币种掉期的[抵押协议切换](ccy-curves/scheduled-collateral.md)是单独的交易约定，不改变这项限制。

### 回价准确时，报价风险为什么仍会不同

§7.4 和 §12.1 讨论欠定求解和风险表示。设 $x$ 是曲线参数，$q$ 是报价，校准方程为 $c(x)=q$。对条款固定且只通过曲线依赖报价的交易，若 $g=\nabla_x V$，局部报价敏感度为

$$
\frac{\partial V}{\partial q}=g^\top R,\qquad R=\frac{\partial x}{\partial q}.
$$

记 $J$ 为 $c$ 的雅可比。方阵且满秩时 $R=J^{-1}$。欠定且满行秩时，若 $JR=I$ 且 $JN=0$，那么 $R+N$ 也能在一阶上配平同一组报价，交易的风险却可能相差 $g^\top N$。因此，对照两次校准要同时核对可移动方向、报价顺序和市场状态。详见[联合校准报价风险](yield-curves/joint-quote-risk.md)及[映射来源检查](../dal-cpp/dal/curve/quoteriskprovenance.cpp)。

在十进制利率坐标上，报价上移 1 bp 对应的有符号一阶价值变化为该坐标的导数乘 $10^{-4}$。合同直接依赖被扰动报价时，还要计入直接偏导。对一份固定票息 OIS 做全量重标后重估，与每次都把票息调回平价，回答的是不同问题。[复利 OIS 指南](ccy-curves/compounded-ois.md)分别说明固定合同价值和平价利率的敏感度。

### 日期约定也会改变参考价格

书中第 260 页的预测示例使用整数天数 `(365 × 月数) / 12`。以 2025 年 1 月 31 日为定盘日，3M 对应 91 天，到 5 月 2 日。[DAL 的名义到期日计算](../dal-cpp/dal/time/periodlength.cpp)加三个日历月并截到 4 月 30 日，共 89 天。两者采用的曲线区间和年分数可能同时改变。该差异仅适用于这种名义期限换算，显式指定起止日的票息须按自身日程核对。

## 组合风险要解释哪些变化

§15.1–15.5 将小扰动求导和大幅市场变化分开处理。[组合情景接口](public-api.md#portfolio-changes-under-market-shocks)让一笔单币种利率互换（IRS）和一笔欧式股票期权使用同一个估值时点。两种计算都保留基准输入、冲击顺序、变动前后的数值、交易结果和报告币种。

| 问题 | 入口 | 结果含义 |
|---|---|---|
| 对很小的变动，现有风险能解释多少损益 | `EstimatePortfolioChange` | 用基准股票 Delta 和利率节点梯度乘以净输入变动 |
| 交易在冲击后的市场上值多少 | `RevaluePortfolio` | 在变动后的输入上重新计算交易价值，保留非线性变化 |

[情景测试](../dal-public/tests/test_portfolio_scenarios.cpp)从现价 100 出发，先加 10 再乘 0.8 得到 88，反过来得到 90。互换使用指定曲线的对数折现因子节点。例中节点从 −0.02 改为 −0.03，互换重估值可与直接使用该曲线估值的结果核对。无效的冲击目标会使请求失败。若个别交易定价失败，该交易记录错误，受影响币种的合计留空，其他币种仍可核对。

这两个入口对独立的对数折现曲线和期权现价施加冲击。报告中的 `recalibrated_` 和 `retrained_` 均为 `false`。

需要从市场报价重建模型时，C++ 的 [`RevaluePortfolioWithRefit`](public-api.md#revaluing-market-quotes) 按顺序应用冲击，再根据净变动重校准利率曲线或[重拟合波动率曲面](models/market-iv-surface.md)。共用同一曲面的脚本复用拟合结果。Black-Scholes 百慕大期权的现价或波动率改变时会[重训行权策略](methodology/aad/lsmc-policy-risk.md)。报告列出实际重拟合的组件和重训的交易。互换的曲线变动不会自动传到期权的独立利率输入，Market IV 局部波动率脚本仍不支持提前行权。

第 16 章的路径权重还涉及另一层问题。DAL 的[加权风险](../dal-cpp/dal/script/weightedrisk.hpp)给输出指定权重 $a_i$，计算 $\sum_i a_i V_i$ 的梯度。书中讨论的是寻找路径概率 $w_p$，使每个对冲工具的贴现支付 $H_{jp}$ 满足 $\sum_p w_p H_{jp}=q_j$。后者需要另外处理非负性、归一化和市场约束是否可行。共享路径或汇总交易敏感度都无法直接给出这组概率。

## 数值复核时先对齐行权日

[看跌期权算例](../dal-cpp/examples/methods/american_put_mc/american_put_mc.cpp)使用现价和执行价各 100、年化波动率 20%、连续利率 5% 和零股息。2026 年 9 月 20 日到 2028 年 3 月 20 日有 547 天，恰好是 78 个整周加一天。按周增加行权日，最后一次只能到 3 月 19 日。

| 行权约定 | 粗网格 PDE | 细网格 PDE | 同合同的其他计算 |
|---|---:|---:|---|
| 仅 2028 年 3 月 20 日 | 6.215394 | 6.215771 | Black 为 6.215896，普通 MC 为 6.216300 |
| 2027 年 9 月 20 日和到期日 | 6.605308 | 6.605688 | 三次基 LSMC 为 6.605652 至 6.605692 |
| 78 个周度行权日 | 7.010976 | 7.011372 | 三次基 LSMC 为 6.992111 至 6.998554 |
| 78 个周度行权日再加到期日 | 7.015489 | 7.015876 | 单独衡量增加最后一天的影响 |
| 持续可行权至到期日 | 7.026430 | 7.026867 | 单独衡量连续行权的影响 |

细网格上，补上最后一天的价值约为 **0.00450**，从这份 79 日合约改成连续行权再增加约 **0.01099**。若直接从连续美式 PDE 价格减去周度 LSMC 价格，这两项合同差异也会被算入所谓的算法误差。

[完整比较模式](methodology/monte-carlo/lsm.md#comparing-identical-exercise-calendars)分别输出四种指标。

- 比较**网格变化**时，PDE 使用 600 和 1,200 个普通时间步，空间节点分别为 601 和 1,201，再插入准确行权日。两档价格之差仅反映这次加密的影响。
- 检查**训练稳定性**时，每次使用 16,384 条训练路径，训练种子为 11 至 14。周度合约跨训练种子的价格极差约为 0.00644（三次基）和 0.00441（五次基）。极差更小不能证明策略更接近最优。
- 估计**条件采样误差**时，固定每次训练的策略，定价种子为 2468，使用 16 组随机数字移位，每组 65,536 条路径。周度三次基的条件标准误约为 0.00327 至 0.00449。它没有计入重训的不确定性或回归近似偏差。不同训练种子共用定价样本，各行之间有关联。
- 计算两日合约的**完整重估差分**时，分别采用 1 和 0.5 两种现价步长，上下扰动后各自重训。与相同步长的细网格 PDE 中心差分相比，两次 Delta 差异的绝对值约为 $8.56\times10^{-7}$ 和 $9.02\times10^{-5}$。这些结果只适用于这组输入和步长。

### 复算命令

按[安装说明](installation.md)配置包含公共接口、测试和核心示例的 Linux Release 构建后，在仓库根目录运行以下命令。CTest 运行较小的固定种子比较，最后一条命令生成上表所用的完整结果。

```bash
export DAL_NUM_THREADS=4
build=build/Release-linux
cmake --build "$build" --target dal_cpp_tests dal_public_tests american_put_mc --parallel 4
ctest --test-dir "$build" --output-on-failure \
  -R '^(IndexTest\.TestHistorical|ScriptDelayedPaymentTest\.|PricingMethodsTest\.|PortfolioScenarioTest\.|GSRTermRouteTest\.|GSRCurveRiskTest\.TestEqualProjectionValues|american_put_mc_compare$)'
"$build/dal-cpp/examples/methods/american_put_mc/american_put_mc" --compare --full
```

## 哪些问题仍需在具体产品上确认

**整次估值能否重放？** `ScriptProductData_` 保存输入，`ScriptProduct_` 表示解析后的合同，`PreparedScript_` 绑定估值环境。只存一个模型和一份合同，无法还原所有运行时选择。需要复核的交易应同时保存日期、[定盘快照](../dal-cpp/dal/indice/fixingsnapshot.hpp)、市场约定、模型输入、实际定价引擎、数值容限和采样设置。涉及行权时还要保存历史行权决定和策略处理方式。

**资产类别的支持覆盖了哪些环节？** 信用产品需要把保费日程、生存概率、回收率、违约应计和保护腿结算连接起来。[日期规则](../dal-cpp/dal/time/dateincrement.cpp)和[标的描述](../dal-cpp/dal/protocol/underlying.hpp)只覆盖其中部分信息。通胀腿还涉及指数发布月份与观察滞后。连续股息率模型也不能直接表达离散现金分红日的价格跳变。这些场景应分别验证产品构造、历史状态、市场校准和风险输出，不能从一个相近的类型名推断出完整支持。
