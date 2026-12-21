"""Audit and summarize the extended Script MC run."""

import argparse
import csv
from pathlib import Path
import re
from statistics import median
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "script"))
from report import ENGINES, ROUNDS, SAMPLES, WORKERS, build_samples, extrema, read, summarize, table, verdict

NAMES = {
    "basket": "篮子看涨", "spread": "价差看涨", "worst": "最差表现看跌", "beststrip": "季度最佳表现看涨",
    "bermput": "百慕大看跌", "bermcall": "百慕大看涨", "bermstraddle": "百慕大跨式",
    "bondcall": "债券看涨", "cap": "四期利率上限", "swaption": "支付固定端互换期权",
}
FAMILIES = {
    "双资产": ("basket", "spread", "worst", "beststrip"),
    "LSMC": ("bermput", "bermcall", "bermstraddle"),
    "双因子 GSR": ("bondcall", "cap", "swaption"),
}
LABELS = {
    "双资产": "标的 A、B 的现价，标的 A、B 的波动率",
    "LSMC": "现价、波动率、利率、股息率",
    "双因子 GSR": "1 年及 5 年的 OIS 对数贴现因子，第一、第二因子的波动率",
}
FIELDS = ("pv", "risk1", "risk2", "risk3", "risk4")


def triple(rows, field):
    return " / ".join(f"{r[field]:.3f}" for r in rows)


def family_results(groups, names, t, i):
    pairs = [(groups[name, 16384, t][i], groups[name, 16384, t][2]) for name in names]
    speed = [median(a[key] / b[key] for a, b in pairs)
             for key in ("warm_min_ms", "warm_median_ms", "cold_min_ms")]
    wins = [sum(a[phase + "_jit_verdict"] == "faster" for a, _ in pairs)
            for phase in ("warm", "cold")]
    return speed, wins


def overview(lines, groups):
    lines += ["## 16,384 条路径的加速比", "",
              "各产品用基准引擎耗时除以 JIT 耗时，表内取各产品加速比的中位数。稳态和首次各列使用最短时间，"
              "另给出基于稳态中位时间的比值。确认数要求两轮最短时间都缩短超过 4%。", ""]
    rows = []
    for t in WORKERS:
        for family, names in [("全部", NAMES), *FAMILIES.items()]:
            for i, arm in enumerate(ENGINES[:2]):
                speed, wins = family_results(groups, names, t, i)
                rows.append([t, family, arm, *(f"{s:.2f}×" for s in speed), *(f"{k}/{len(names)}" for k in wins)])
    table(lines, ["线程", "组别", "基准", "稳态", "稳态中位时间", "首次", "稳态确认", "首次确认"], rows)


def training(lines, groups):
    lines += ["## LSMC 训练与复用", "",
              "4,096 条 Sobol 路径训练三次多项式，后续 16,384 条路径定价。"
              "训练列包含 DAL 策略提取和一个丢弃的定价样本。稳态复用冻结策略，首次包含训练。"
              "各阶段单独取中位数，单位 ms，顺序为 Adept / AADET / JIT。", ""]
    rows = []
    for name in FAMILIES["LSMC"]:
        for t in WORKERS:
            g = groups[name, 16384, t]
            rows.append([NAMES[name], t, *(triple(g, k + "_median_ms") for k in ("training", "warm", "cold"))])
    table(lines, ["产品", "线程", "训练", "复用", "首次"], rows)


def details(lines, jobs, groups):
    for paths in sorted({n for _, n in jobs}, reverse=True):
        for t in reversed(WORKERS):
            lines += [f"## {paths:,} 条路径，{t} 线程", "",
                      "三项数值依次为 Adept / AADET / JIT。时间单位 ms，峰值 RSS 取中位数。"
                      "JIT 准备包括记录、代码生成和申请工作区，已计入首次请求。", ""]
            rows = []
            for name, n in jobs:
                if n != paths:
                    continue
                g = groups[name, n, t]
                rows.append([NAMES[name], triple(g, "warm_min_ms"), triple(g, "cold_min_ms"),
                             *(f"{r['warm_jit_speedup']:.2f}×" for r in g[:2]),
                             triple(g, "rss_median_mib"), f"{g[2]['prepare_min_ms']*1000:.1f}"])
            table(lines, ["产品", "稳态", "首次", "稳态对 Adept", "稳态对 AADET", "峰值 RSS (MiB)", "JIT 准备 (µs)"], rows)
    training(lines, groups)



def verify_pairs(folder, pairs, arm):
    if len(pairs) != SAMPLES * ROUNDS:
        raise ValueError("Incomplete confirmation pairs")
    for i, pair in enumerate(pairs):
        for a in (arm, "jit"):
            if pair[a] != read(folder / f"{i:02d}-{a}.json"):
                raise ValueError("Confirmation sample mismatch")


def confirmed_ratios(original, arm, phase, pairs):
    key = phase + "_ns"
    before = original[ENGINES.index(arm)]
    if before[phase + "_jit_verdict"] != "inconclusive":
        raise ValueError("Unexpected confirmation")
    ratios = [before[k] / original[-1][k] for k in (phase + "_r1_min_ms", phase + "_r2_min_ms")]
    a, b = (extrema(pairs, engine, key) for engine in (arm, "jit"))
    ratios += [a[i] / b[i] for i in (2, 3)]
    return ratios, verdict(a, b)


def confirmation(run, lines, groups):
    result = run / "confirmation/results.json"
    if not result.exists():
        return
    rows = []
    for item in read(result):
        name, n, t, arm = (item[k] for k in ("case", "paths", "threads", "arm"))
        folder = result.parent / f"{name}-{n}-{t}-{arm}"
        pairs = item["pairs"]
        verify_pairs(folder, pairs, arm)
        original = groups[name, n, t]
        for phase in item["phases"]:
            ratios, status = confirmed_ratios(original, arm, phase, pairs)
            rows.append([NAMES[name], n, t, arm, phase, *(f"{v:.2f}×" for v in ratios), status])
    if rows:
        lines += ["## 小批量补测", "",
                  "原两轮未得到一致判定的项目追加两轮，每轮 10 对交替进程。下表按轮列出基准最短时间除以 JIT 最短时间。"
                  "最后一列只反映补测。保留原始结果，避免高估小批量收益。", ""]
        table(lines, ["产品", "路径", "线程", "基准", "阶段", "原一", "原二", "补一", "补二", "补测判定"], rows)


def numerical_errors(text, name):
    matches = re.findall(rf"\b{name} native (\d+) ([0-9.e+-]+) ([0-9.e+-]+)", text)
    fd = re.findall(rf"\b{name} fd ([0-9.e+-]+)", text)
    if sorted(int(m[0]) for m in matches) != [2051]*3 + [16384]*3 or len(fd) != 3:
        raise ValueError(f"Incomplete numerical checks for {name}")
    errors = [max(float(m[j]) for m in matches) for j in (1, 2)] + [max(map(float, fd))]
    if any(v > lim for v, lim in zip(errors, (1e-9, 1e-8, 2e-6))):
        raise ValueError(f"Numerical check failed for {name}")
    return errors


def checks(run, lines):
    text = (run / "tests.txt").read_text()
    lines += ["## 价格和一阶敏感度", "",
              "列出 16,384 条路径单线程 AADET 的价格及每单位风险值。原生误差取三引擎相对独立 DAL MCSimulation 的"
              "最大绝对差，覆盖 1、4、8 线程与 2,051、16,384 条路径。差分使用第二组市场输入、257 条相同路径、"
              "双精度计算及固定回归系数。引擎一致性无法衡量采样误差和回归偏差。", ""]
    for family, names in FAMILIES.items():
        lines += [f"### {family}", "", "风险 1 至 4 依次对应" + LABELS[family] + "。", ""]
        rows = []
        for name in names:
            errors = numerical_errors(text, name)
            data = read(run / f"{name}-16384/results.json")
            value = data[0]["engines"]["aadet"]["result"]
            rows.append([NAMES[name], *(f"{v:.8f}" for v in value), *(f"{v:.3g}" for v in errors)])
        table(lines, ["产品", "价格", "风险 1", "风险 2", "风险 3", "风险 4", "原生价格误差", "原生风险误差", "差分误差"], rows)


def compilation(run, lines, meta):
    builds = read(run / "build/results.json")
    lines += ["## C++ 编译与链接", "",
              "按同一份 Release 构建命令重编后端翻译单元并重新链接。公共脚本、驱动、DAL 和依赖库已预编译。"
              "5 个固定 CPU 各自串行执行交错构建，每个引擎共 20 次。所有输出的哈希与运行时二进制一致。", ""]
    rows = []
    for arm in ENGINES:
        selected = build_samples(builds, arm, meta)
        stats = [median(r[k + "_ns"] / 1e9 for r in selected) for k in ("compile", "link", "build")]
        stats += [min(r["build_ns"] / 1e9 for r in selected), median(r["compiler_kib"]/1024 for r in selected)]
        rows.append([arm, *(f"{v:.2f}" for v in stats)])
    table(lines, ["后端", "编译中位 (s)", "链接中位 (s)", "合计中位 (s)", "合计最短 (s)", "峰值 RSS 中位 (MiB)"], rows)


def write_csv(run, groups):
    entries = [dict(**r, risks=LABELS[family]) for g in groups.values() for r in g
               for family, names in FAMILIES.items() if r["case"] in names]
    with (run / "comparison.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=entries[0].keys())
        writer.writeheader()
        writer.writerows(entries)


def large_cases(lines, groups):
    large = [groups[name, 16384, 8] for name in NAMES]
    speedup = median(g[0]["warm_min_ms"] / g[1]["warm_min_ms"] for g in large)
    lines += ["## 8 线程数据摘要", "",
              f"16,384 条路径下，AADET 相对 Adept 的稳态加速比中位数为 {speedup:.2f}×。"
              "首次请求包含初始化成本，两种场景应分开比较。下表先计算各产品的统计量，再取 10 个产品的中位数。", ""]
    summary = [[arm, *(f"{median(g[i][k] for g in large):.3f}" for k in
                       ("warm_min_ms", "cold_min_ms", "rss_median_mib"))] for i, arm in enumerate(ENGINES)]
    table(lines, ["后端", "稳态最短 (ms)", "首次最短 (ms)", "峰值 RSS (MiB)"], summary)
    lines += ["## JIT 准备成本", "",
              "8 线程，16,384 条路径。准备阶段包含机器码生成，其余时间用于记录和工作区初始化。"
              "用时取最小值，内存为机器码和工作区的实际字节数，进程总峰值另列。", ""]
    table(lines, ["产品", "准备 (µs)", "生成机器码 (µs)", "代码 (B)", "代码及工作区 (B)"],
          [[NAMES[r["case"]], f"{r['prepare_min_ms']*1000:.1f}", f"{r['emit_min_ms']*1000:.1f}",
            r["code_bytes"], r["jit_bytes"]] for _, _, r in large])


def main(run):
    jobs, meta = read(run / "complete.json"), read(run / "environment.json")
    if meta["suite"] != "extended" or {c for c, n in jobs if n == 16384} != set(NAMES):
        raise ValueError("Expected all ten extended products")
    groups = {(c, n, t): summarize(run, c, n, t, FIELDS) for c, n in jobs for t in WORKERS}
    write_csv(run, groups)
    lines = ["# DAL 扩展 Script MC 实测", "",
             "本地 AVX2 JIT 原型与 Adept、AADET 共用 DAL 编译的脚本、Sobol 路径、分批调度和针对三组配置的模型实现。"
             "JIT 在记录时展开脚本，两个 tape 引擎逐路径执行。DAL 原生端到端定价用于数值对照。实验未使用 MatLogica 商业软件。", "",
             "首次请求包含脚本准备、适用的 LSMC 训练、后端初始化和首次定价。稳态复用脚本、策略与机器码，"
             "包含随机数、路径、折现、逆向求导和汇总。每项固定 CPU 交替测两轮，每轮 10 个独立进程。"
             "WSL2 共享环境存在调度噪声。各轮最小值、中位数、峰值及判定见 [CSV](comparison.csv)。", "",
             meta["cpu"].split(":")[-1].strip() + "，" + meta["kernel"] + "，" + meta["compiler"] + "。", ""]
    large_cases(lines, groups)
    overview(lines, groups)
    details(lines, jobs, groups)
    confirmation(run, lines, groups)
    checks(run, lines)
    compilation(run, lines, meta)
    (run / "report.md").write_text("\n".join(lines))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    main(parser.parse_args().run)
