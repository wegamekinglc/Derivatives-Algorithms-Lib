"""Audit the raw measurements and emit a reproducible human-readable summary."""

import argparse
import csv
import json
import math
from pathlib import Path
import re
from statistics import median

from measure import ENGINES, ROUNDS, SAMPLES, WORKERS

NAMES = {"call": "欧式看涨", "digital": "现金数字", "asian": "算术亚式", "lookback": "浮动执行价回望看跌",
         "forward": "远期起始看涨", "cliquet": "棘轮", "upout": "周度向上敲出", "corridor": "区间计息",
         "snowball": "雪球", "phoenix": "记忆票息 Phoenix"}
FIELDS = ("pv", "delta", "vega", "rate", "dividend")


def read(path):
    return json.loads(path.read_text())


def call(strike):
    t, s, v, r, q = 366 / 365, 100, 0.20, 0.03, 0.01
    d1 = (math.log(s / strike) + (r - q + v * v / 2) * t) / (v * math.sqrt(t))
    d2 = d1 - v * math.sqrt(t)
    asset = s * math.exp(-q * t)
    spot_leg = asset * math.erfc(-d1 / math.sqrt(2)) / 2
    strike_leg = strike * math.exp(-r * t) * math.erfc(-d2 / math.sqrt(2)) / 2
    vega = asset * math.sqrt(t / (2 * math.pi)) * math.exp(-d1 * d1 / 2)
    return [spot_leg - strike_leg, spot_leg / s, vega, t * strike_leg, -t * spot_leg]


def extrema(rows, arm, key):
    times = [r[arm][key] / 1e6 for r in rows]
    return min(times), median(times), min(times[:SAMPLES]), min(times[SAMPLES:])


def verdict(a, b):
    shifts = [jit / base - 1 for base, jit in zip(a[2:], b[2:])]
    if max(shifts) < -0.04:
        return "faster"
    if min(shifts) > 0.04:
        return "slower"
    return "inconclusive"


def measurements(folder, rows, threads, a):
    times = {k: extrema(rows, a, k + "_ns") for k in ("warm", "cold", "script", "prepare", "emit")}
    if "training_ns" in rows[0][a]:
        times["training"] = extrema(rows, a, "training_ns")
    rss = [r[a]["peak_rss_kib"] / 1024 for r in rows]
    for i, row in enumerate(rows):
        if row[a] != read(folder / f"{i:02d}-{threads}-{a}.json"):
            raise ValueError("Raw sample mismatch")
    return times, rss


def add_timings(entry, times, rows, a):
    for k, values in times.items():
        for key, val in zip(("min", "median", "r1_min", "r2_min"), values):
            entry[f"{k}_{key}_ms"] = val
    for k in ("warm", "cold"):
        jit = extrema(rows, "jit", k + "_ns")
        entry[k + "_jit_speedup"] = times[k][0] / jit[0]
        entry[k + "_jit_verdict"] = verdict(times[k], jit) if a != "jit" else ""


def summarize(run, case, paths, threads, fields=FIELDS):
    folder = run / f"{case}-{paths}"
    samples = [r for r in read(folder / "results.json") if r["threads"] == threads]
    rows = [r["engines"] for r in samples]
    if [r["index"] for r in samples] != list(range(ROUNDS * SAMPLES)):
        raise ValueError(f"Missing samples in {folder}")
    result = []
    for a in ENGINES:
        times, rss = measurements(folder, rows, threads, a)
        entry = dict(case=case, paths=paths, threads=threads, engine=a, steps=rows[0][a]["steps"],
                     rss_median_mib=median(rss), rss_max_mib=max(rss), code_bytes=rows[0][a]["code_bytes"],
                     jit_bytes=rows[0][a]["used_bytes"])
        add_timings(entry, times, rows, a)
        entry.update(zip(fields, rows[0][a]["result"]))
        result.append(entry)
    return result


def table(lines, header, rows):
    lines.extend(["| " + " | ".join(header) + " |", "|" + "---|" * len(header)])
    for row in rows:
        lines.append("| " + " | ".join(map(str, row)) + " |")
    lines.append("")


def performance(lines, cases, groups):
    for n in sorted({p for _, p in cases}, reverse=True):
        for t in reversed(WORKERS):
            lines += [f"## {n:,} 条路径，{t} 线程", "",
                      "三项时间均以 ms 计，顺序为 Adept / AADET / JIT。加速比为各基准耗时除以 JIT 耗时。", ""]
            def triple(group, k):
                return " / ".join(f"{r[k]:.3f}" for r in group)
            values = []
            for case, count in cases:
                if count != n:
                    continue
                g = groups[case, n, t]
                values.append([NAMES[case], triple(g, "warm_min_ms"), *(f"{r['warm_jit_speedup']:.2f}×" for r in g[:2]),
                               triple(g, "cold_min_ms"), triple(g, "rss_median_mib"), f"{g[2]['prepare_min_ms']*1000:.1f}"])
            table(lines, ["产品", "稳态", "对 Adept", "对 AADET", "首次", "峰值 RSS (MiB)", "JIT 准备 (µs)"], values)


def numerics(lines, run):
    lines += ["## 数值校验", "",
              "各产品 16,384 条路径。表中为一线程 AADET 值，离差列取全部引擎、线程数和所有重复的最大值减最小值。",
              "同路径验证另调用 DAL 原生 MCSimulation。中心差分在第二组市场输入上用 257 条共同路径、独立的双精度模糊脚本树计算，"
              "末列为三个引擎四项导数中最大的绝对误差。风险按参数变动一个单位计。", ""]
    fd = dict(re.findall(r"(\w+) max absolute finite difference error ([0-9.e+-]+)", (run / "tests.txt").read_text()))
    checks = []
    for name in NAMES:
        rows = read(run / f"{name}-16384/results.json")
        value = rows[0]["engines"]["aadet"]["result"]
        spread = [max(v) - min(v) for v in zip(*(r["engines"][a]["result"] for r in rows for a in ENGINES))]
        checks.append([NAMES[name], *(f"{v:.8f}" for v in value), f"{spread[0]:.3g}", f"{max(spread[1:]):.3g}", fd[name]])
    table(lines, ["产品", "价格", "Delta", "Vega", "利率", "股息率", "价格离差", "风险离差", "差分误差"], checks)


def analytic(lines, groups):
    lines += ["### 解析解抽查", "",
              "现金数字期权采用宽度 2 的线性平滑，对应执行价 99 与 101 的看涨价差除以 2。"
              "下表列出解析值和 16,384 条 Sobol 路径的估计偏差，包含有限路径的积分误差。", ""]
    values = []
    for name, exact in [("call", call(100)), ("digital", [(a - b) / 2 for a, b in zip(call(99), call(101))])]:
        mc = groups[name, 16384, 1][1]
        values.append([NAMES[name] + "解析值", *(f"{x:.8f}" for x in exact)])
        values.append([NAMES[name] + " MC 减解析值", *(f"{mc[k] - x:+.6g}" for k, x in zip(FIELDS, exact))])
    table(lines, ["产品", "价格", "Delta", "Vega", "利率", "股息率"], values)


def build_samples(builds, arm, meta):
    selected = [r for r in builds if r["arm"] == arm]
    if sorted(r["index"] for r in selected) != list(range(ROUNDS * SAMPLES)):
        raise ValueError("Missing build samples")
    if any(r["hash"] != meta["binaries"][arm] for r in selected):
        raise ValueError("Inconsistent build samples")
    return selected


def compilation(lines, run, meta):
    lines += ["## C++ 构建", "",
              "每次重新编译后端翻译单元并链接同一程序，复用公共驱动、脚本构造与依赖库。5 个固定 CPU 各串行处理匹配的三组构建，"
              "每个引擎共 20 次。所有可执行文件均与计时版本逐字节匹配。每个产品的运行时编译费用已计入首次请求。", ""]
    builds = read(run / "build/results.json")
    values = []
    for a in ENGINES:
        selected = build_samples(builds, a, meta)
        times = [r["build_ns"] / 1e9 for r in selected]
        rss = [r["compiler_kib"] / 1024 for r in selected]
        values.append([a, *(f"{v:.2f}" for v in (min(times), median(times), median(rss), max(rss)))])
    table(lines, ["后端", "最短 (s)", "中位数 (s)", "峰值 RSS 中位数 (MiB)", "最高 RSS (MiB)"], values)


def report(run):
    cases = read(run / "complete.json")
    meta = read(run / "environment.json")
    groups = {(name, n, t): summarize(run, name, n, t) for name, n in cases for t in WORKERS}
    entries = [r for group in groups.values() for r in group]
    with (run / "comparison.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=entries[0].keys())
        writer.writeheader()
        writer.writerows(entries)
    lines = ["# DAL Script MC 三引擎实测", "",
             "JIT 为 DAL 的实验性 AVX2 原型。三个后端共用脚本事件流、Black–Scholes 参数、Sobol 路径编号和 DAL 分批调度。",
             "计时包含随机数生成、路径演化、贴现、逆向传播和汇总。首次请求还含解析、脚本编译、后端准备和线程池启动。",
             "每种组合分两轮各 10 个独立进程，交替次序。耗时取最小值，峰值 RSS 取中位数。两轮耗时差都超过 4% 才判定方向。",
             "运行环境为 " + meta["cpu"].split(":")[-1].strip() + "，" + meta["kernel"] + "，" + meta["compiler"] + "。",
             "主机有其他构建任务，绝对时间存在波动。各轮最小值、中位数、峰值、全部风险值和判定见 [CSV](comparison.csv)。", ""]
    performance(lines, cases, groups)
    numerics(lines, run)
    analytic(lines, groups)
    if (run / "build/results.json").exists():
        compilation(lines, run, meta)
    (run / "report.md").write_text("\n".join(lines))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    report(parser.parse_args().run)
