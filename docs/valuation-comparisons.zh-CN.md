# 用同一笔现金流比较 DAL、QuantLib、rateslib 和 InFine

[估值实验](valuation-examples.zh-CN.md)演示了定盘、支付和交割。这里把一笔票息拆成可逐笔核对的计算。先检查付款时间和现金流方向，再观察同一运行环境下调用曲线、计算金额和返回结果的开销。

## 选定比较边界

| 报告 | 比较对象 | 计时包含 |
|---|---|---|
| `run_comparisons.py` | DAL Python、QuantLib-Python、rateslib | Python 到各曲线的调用、折现结果列表、票息计算、最终浮点列表 |
| `run_native_queries.py` | DAL C++、QuantLib C++、InFine Quant Finance Library C# | 原生曲线调用、票息计算、结果向量或数组 |

同一份日期、节点、逐笔参考值和容差用于两组比较。曲线、日期转换和参考值在计时前准备。进程启动、校验、文件读写、跨进程通信均在计时之外。原生报告保留 .NET 与 C++ 的运行时差异。比较速度时在同一张表中读取同一轮的数据。

两个入口都通过 `--case` 选择以下案例。它们独立于默认的 Python 比较清单和原生折现查询。每个完整案例返回 4,096 个值，保留全部逐笔结果以发现顺序颠倒或抵消误差。

| 案例 | 每笔取数 | 每笔结果 | 首笔参考值 |
|---|---|---|---|
| `known_payment_pv` | 付款日折现因子 | 已知金额 91 的现值 | 90.520835838086 |
| `term_coupon_pv` | 起息、计息截止和支付三个日期的折现因子 | 单位本金浮动票息现值 | 0.005097061284 |
| `term_coupon_delay_change` | 同样三个日期 | 延付现值减去即付现值 | −0.000000572579 |

### 独立复算第一笔

估值日为 2025-01-15，第一笔从 2025-01-16 开始计息，91 天后在 2025-04-17 结束，2025-04-19 付款。按自然日计算，即使遇到周末也不调整。ACT/365F 下的年化远期利率与计息年分数相乘后，票息金额为 `D(s)/D(e) − 1`。其中 `D` 是从估值日到指定日期的折现因子，`s`、`e` 和 `p` 分别表示起息日、计息截止日和付款日。

- 实测代码把票息金额乘以 `D(p)` 得到延付现值，乘以 `D(p) − D(e)` 得到延付变化。
- [参考计算](../dal-python/benchmarks/dal_comparisons/scenarios.py)先将即付现值化简为 `D(s) − D(e)`，再乘以 `D(p)/D(e)`。检查延付变化时从这个结果扣回即付现值。
- 在给定的正利率曲线上，推迟收款降低现值。已知金额案例只需要一个付款日折现因子。浮动票息案例需要三次查询。不要把两种案例的耗时差额全部归因于引擎效率。

曲线从估值日到 2046 年每年一个节点，共 22 个节点，使用对数折现因子线性插值。第 `i` 笔从估值日后第 `1 + (1777 × i) mod 7500` 天起息，编号从零开始。所有付款日均在最后一个节点之前。逐笔绝对容差为 `2e-12`，相对容差为 `1e-10`，采用两者给出的较大误差上限。

## 运行 Python 比较

使用 Python 3.13 的 Release 构建，按[锁定依赖与运行说明](../dal-python/benchmarks/README.md#third-party-comparison)安装依赖。以下命令从仓库根目录运行。`build/lab/dal-python` 对应[实验手册的构建目录](valuation-examples.zh-CN.md)。每次运行使用新输出目录。

```bash
cases=(--case known_payment_pv --case term_coupon_pv --case term_coupon_delay_change)
python dal-python/benchmarks/run_comparisons.py \
  --dal-package build/lab/dal-python --output-dir benchmark-results/payments-smoke \
  "${cases[@]}" --smoke

python dal-python/benchmarks/run_comparisons.py \
  --dal-package build/lab/dal-python --output-dir benchmark-results/payments-python \
  --case discount_queries "${cases[@]}" --samples 10 --rounds 2
```

冒烟运行只用四笔现金流验证接口。完整运行加入 `discount_queries`，便于观察单纯查询的开销。原有折现查询使用自己的日期序列，不能直接从票息计时中相减。Python 每个进程先校验，预热两次，再计时一次。rateslib 使用其自身许可条款，安装和运行前请确认适用条件。

## 运行原生比较

按[InFine 构建说明](../dal-python/benchmarks/README.md#native-only-infine-worker)生成锁定版本的 .NET 工作程序，按[原生构建说明](../dal-python/benchmarks/README.md#native-cnet-curve-comparisons)构建 QuantLib 1.43 和 DAL。使用干净的 Git 工作树。控制器会清理并重新构建指定的 QuantLib 与 DAL 构建目录，建议使用专用目录。以下示例在同一次构建中运行四项比较。

```bash
native=build/Release-native-queries
export CMAKE_BUILD_PARALLEL_LEVEL=4
python dal-python/benchmarks/run_native_queries.py \
  --native-worker "$native/dal-cpp/benchmarks/native_query_comparison/native_query_comparison" \
  --native-build-root "$native" \
  --quantlib-build-root benchmark-results/quantlib-build \
  --quantlib-source benchmark-results/quantlib-source \
  --infine-build benchmark-results/infine-build \
  --output-dir benchmark-results/payments-native \
  --case discount_queries --case known_payment_pv \
  --case term_coupon_pv --case term_coupon_delay_change --samples 10 --rounds 2
```

原生控制器每个案例、每个后端、每轮启动 10 个独立进程，每个进程先做三次带校验的预热。DAL 和 QuantLib 由[C++ 程序](../dal-cpp/benchmarks/native_query_comparison/queryworker.cpp)调用，InFine 由[C# 程序](../dal-python/benchmarks/infine/Rates.cs)调用。若 InFine 报告适配代码与清单不一致，在新目录重新运行 `prepare_infine.py`。若出现宽度错误，先检查已知付款的 4,096 个日期和浮动票息的 12,288 个日期是否被混用。

## 解释报告并延伸实验

先确认 `results.json` 中 `status` 为 `passed`。逐轮查看 `summary.md`，最小耗时以毫秒表示，比值为对照库的最小耗时除以 DAL 的最小耗时。大于 1 表示这一轮 DAL 耗时更短。检查 `rounds[].cases[].backends` 的 `samples_ns`、中位数和逐笔值，遇到轮次间排序改变时，应保留不确定性。关键算法的版本回退由[单独的配对回归测试](../dal-python/benchmarks/README.md#ci-regression-gate)判断。

| 要追踪的成本 | 追加的 `--case` | 可比较的接口及限制 |
|---|---|---|
| 固定组合后替换市场 | `irs_prepared_pv_32`、`irs_market_update_pv_32` | Python 三库。后者返回两组冲击结果，比较时考虑输出宽度与缓存差异 |
| 重建贴现和预测曲线 | `calibration_multi_staged_5`、`calibration_multi_staged_15` | Python 或原生。分阶段校准包括求解，区别于预先建好的曲线查询 |
| 行权策略与风险重估 | `mc_bermudan_price_16384`、`mc_bermudan_greeks_16384` | Python 选 `--backends dal quantlib`。固定行权日，用相同扰动重训策略，采样方法和回归求解器仍有差异 |
| 固定支付表与临时构建 | `gsr_swap_reused_cashflows_32`、`gsr_swap_fresh_cashflows_32` | Python 三库。比较现金流的构造与复用，不能据此推断掉期期权模型的性能 |

这些案例只测表中说明的运算。历史观察完整性、归档回放、完整交割状态、外汇相关性、信用拟合、CPI 发布时点与分红事件仍在[估值实验](valuation-examples.zh-CN.md)中逐项核验。
