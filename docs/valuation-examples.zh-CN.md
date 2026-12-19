# 估值实验手册

从一笔已定盘、尚未付款的交易开始，逐步核对现金流、定价方法、行权策略和组合风险。每个案例都给出一项可以独立复算的结果。有关交易表示与模型适用范围，见[《Bones》与 DAL 对照](hyer-bones-vs-dal.zh-CN.md)。

## 先复现一笔交易

在仓库根目录执行以下命令。构建环境、子模块和 Python 开发依赖见[安装指南](installation.md)。只运行 C++ 时可以关闭 `DAL_BUILD_PYTHON`，并从构建目标中去掉 `_dal`。

```bash
cmake -S . -B build/lab -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDAL_CPP_BUILD_EXAMPLES=ON -DDAL_BUILD_PUBLIC=ON -DDAL_PUBLIC_BUILD_EXAMPLES=ON \
  -DDAL_PUBLIC_BUILD_BENCHMARKS=ON -DDAL_BUILD_PYTHON=ON
cmake --build build/lab --parallel 4 --target fixing_window valuation_lab_public _dal
lab=build/lab/dal-public/examples/valuation_lab/valuation_lab_public
"$lab" settlement
export PYTHONPATH="$PWD/build/lab/dal-python"
python dal-python/examples/026.fixing_lifecycle.py
```

估值日为 2026-09-28，七天前的定盘为 91，付款日为 2027-09-28。年化连续利率为 5%，收益率或波动率增加一个单位表示增加 100 个百分点。原始现值等于 `91 × exp(−0.05) = 86.56187763`。利率敏感度约为 −86.56188，增加 1 bp 对应的一阶变化约为 −0.008656。现货敏感度为零。付款日当天仍保留 91，利率敏感度归零。

把定盘更正为 105 后重新估值，得到 99.87908957。C++ 用原归档和指纹回放后仍然得到 86.56187763。Python 026 通过重新构造原始输入复算。归档回放的输入范围、外部可信指纹和失败条件见[估值快照](public-api.md#capturing-and-replaying-a-valuation)。

## 从问题找到入口

[核心示例](../dal-cpp/examples/products/fixing_window/)只依赖 `DAL::cpp`。[公共示例](../dal-public/examples/valuation_lab/)用 `"$lab" 场景名` 单独运行，省略场景名时依次运行十个场景。表中数字链接到 Python 脚本。Excel 工作表取自[估值工作簿](../dal-excel/examples/015.valuation_lab.xlsx)。

| 需要核对的行为 | C++ 入口 | Python | Excel 工作表 |
|---|---|---|---|
| 定时观察、极值和缺失值 | `fixing_window` | 核心接口 | Window，公式 |
| 固定金额从观察到付款 | [settlement](../dal-public/examples/valuation_lab/pricing.cpp) | [026](../dal-python/examples/026.fixing_lifecycle.py) | Settlement |
| 按风险阶数筛选方法 | `engines` | [027](../dal-python/examples/027.engine_comparison.py) | Engines |
| 混合组合的一阶估计和全量重估 | [portfolio](../dal-public/examples/valuation_lab/scenarios.cpp) | [028](../dal-python/examples/028.portfolio_shocks.py) | Orders，隔离期权 |
| 同期限不同指数和利差曲线 | [delivery](../dal-public/examples/valuation_lab/delivery.cpp) | [029](../dal-python/examples/029.term_delivery.py) | Delivery |
| 统一行权日比较 Black、PDE 和模拟 | `engines` | 027 | Engines |
| 历史、准备与组合的分项耗时 | [valuation_perf](../dal-public/benchmarks/README.md#valuation-workflows) | [计时规则](../dal-python/benchmarks/README.md#measurement-and-correctness) | 无计时 |
| 实物行权、交割后仍应支付的票息 | `delivery` | 029 | Delivery 演示未来行权 |
| 跨接口请求和冲击顺序 | `portfolio` | 028 | Orders |
| 报价重拟合、行权策略重训 | `refit` | [031](../dal-python/examples/031.valuation_crosscheck.py) 核对 | Controls，公式 |
| 定价注册表和选定计划复用 | `engines` | 027 检查方法，031 核对复用结果 | Engines 检查方法 |
| 冻结、重训和混合二阶风险 | `policy` | [030](../dal-python/examples/030.policy_risk.py) | Policy，一阶 |
| 归档指纹和回放 | `settlement`、`delivery` | 031 核对 | Controls，公式 |
| 外币股票的固定汇率和浮动汇率支付 | `currency` | 031 核对 | Controls，公式 |
| 信用、通胀与离散分红 | [credit、inflation、dividends](../dal-public/examples/valuation_lab/assets.cpp) | 031 核对 | Controls，公式 |

## 三种运行方式

- **C++** 运行 `build/lab/dal-cpp/examples/products/fixing_window/fixing_window`。每天 10 点采样，忽略中午的 140 和右端点的 60。93 与 108 经上下限裁剪后得到 95 和 105。删去第二次定盘会触发异常，程序捕获预期异常后正常退出。
- **Python** 026 至 030 直接使用 `dal` 包。031 只依赖标准库，从标准输入读取 `LAB,名称,数值` 记录，再用 Black 公式、现金流恒等式及风险分解核对。也可以重定向已保存的完整输出。重复指标、非有限值、缺少所需指标或超差都会导致失败。
- **Excel** 按[安装说明](../dal-excel/README.md)加载 XLL，打开工作簿，从 Start 跳转并完整重算。蓝色为输入，绿色为公式和返回值。Engines 提供 Settlement、Orders 和 Policy 的模型。Delivery 使用自己的曲线。Controls 和 Window 只含普通公式，灰色基准来自 C++ 原始运行。修改输入后出现 Review 表示偏离基准。Controls 使用保存的拟合结果，改动报价不会触发曲线重拟合。

```bash
python dal-python/examples/027.engine_comparison.py
python dal-python/examples/028.portfolio_shocks.py
python dal-python/examples/029.term_delivery.py
DAL_NUM_THREADS=1 python dal-python/examples/030.policy_risk.py
"$lab" all | python dal-python/examples/031.valuation_crosscheck.py
ctest --test-dir build/lab -R '^(fixing_window|valuation_lab_public|valuation_crosscheck)$' --output-on-failure
```

## 如何判断结果

### 价格与行权

看跌期权的现货和执行价都是 100，期限一年，波动率 20%，利率 5%，股息率为零。单一行权日下 Black 价格约为 5.573526，Delta 约为 −0.363169。复用所选计划把现货改为 105，价格约为 3.980849。新增 2027-03-27 行权机会后，检查拒绝原因可见 Black 不再适用。两日期 PDE 约为 5.833073，65,536 条路径的 LSMC 约为 5.837877。示例用 0.05 的绝对容差核对同一组行权日。提前行权溢价与两个数值方法之间的差额应分别解释。

`policy` 用 4,096 条训练路径和 4,096 条估值路径，平滑宽度 0.5。冻结 Delta 加策略贡献应等于重训 Delta。再用现货上下各 0.5 做完整重估，观察有限步长的偏差。混合导数同时对现货和波动率求导，波动率步长为 0.01。详见[策略风险](public-api.md#comparing-frozen-and-retrained-exercise-risks)。

`delivery` 在零波动 GSR 下交割一笔期限为 91 天的利差。A 和 B 的期限都为 3M，B 相对 A 有独立利差，折现由 OIS 和 CSA1 确定。折现后的利差约为 0.00984997。另一个合约上周已行权，未来票息的现值为 `0.03 × exp(−0.04)`。历史决定必须随估值输入一起传递。

### 两种市场变化

`portfolio` 对美元 IRS 和看跌期权同时施加 −0.0000001 的对数折现因子变化与 +0.00001 的现货变化。一阶估计和完整重估分别约为 0.0050029713 与 0.0050029712 美元。大幅冲击时，先加 10 再乘 0.8 得到 88，反过来得到 90。Orders 隔离期权，利率腿在这两次纯现货冲击下均无变化。检查 Steps 的最后一列，再比较 Totals。若交易失败，先检查 Trades 的错误列，缺失的币种合计不能按零处理。

`refit` 从 4% 的两年期市场报价开始，先加 10 bp 再减 2 bp，同时将现货下调 12、波动率上调 0.02。最终报价为 4.08%，受影响曲线重拟合一次，百慕大期权策略重训一次。两笔交易的变化之和约为 84.08578 美元。详见[报价情景](public-api.md#revaluing-market-quotes)。

### 资产现金流

| 场景 | 复算依据 |
|---|---|
| `currency` | EUR/USD 为每欧元 1.2 美元。固定汇率支付使用含相关性修正的漂移，浮动汇率支付的参考现值为 `120 × exp(−0.01)`。模拟结果分别允许 0.02 和 0.03 的绝对偏差。 |
| `credit` | 以 100、150 bp 两笔 CDS 报价逐段拟合，回收率为 40%。两年生存率为两个年度风险强度之和取负后的指数。买方合约付 120 bp，现值等于 −30 乘带符号的票息 PV01。 |
| `inflation` | 10 点公布前后 CPI 从预测 105 切换为 108。基期 100，本金 1,000，折现因子 0.98，现值增加 29.4。 |
| `dividends` | 先扣除第 210 天支付的 2 的现值，余额乘 0.9，再扣除第 455 天支付的 1 的现值。扣掉执行价 90 的现值后约为 1.700821。 |

## 复建工作簿与分项计时

要在其他库中复算已知金额和延付的浮动票息，参见[跨库基准实例](valuation-comparisons.zh-CN.md)。其中单独说明 Python 和原生程序的计时范围。

使用 openpyxl 3.1.5 运行[生成器](../scripts/gen_valuation_lab.py)。省略 `--output` 将写入仓库中的示例路径。结构测试比较随库文件和生成结果，并核对 XLL 注册名和数组输出范围。Windows Excel 中的公式重算需要独立验证。

```bash
python scripts/gen_valuation_lab.py --output build/lab/valuation_lab.xlsx
python -m unittest discover -s scripts/tests -p 'test_valuation_lab_workbooks.py'
cmake --build build/lab --parallel 4 --target valuation_perf
ctest --test-dir build/lab -R '^valuation_perf_(history|preparation|portfolio)$' --output-on-failure
```

三种计时分别覆盖 1 或 250 个定盘、未来观察与已知待付金额、1 或 32 对互换和期权。结果用于定位单项开销。判断回退还需按[配对基准规则](../dal-python/benchmarks/README.md#ci-regression-gate)控制构建、采样、噪声与执行顺序。
