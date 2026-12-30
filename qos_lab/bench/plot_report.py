#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
脚本作用：读取 qos_lab/results/metrics_*.csv，统计各弱网场景的关键 QoS 指标，
          在终端打印可直接贴进 GitHub README 的 Markdown 对比表，
          并生成 3 合 1 对比图表 qos_comparison.png。
说明：图表标题与坐标轴统一用英文，避免 Linux 默认缺少中文字体导致方框乱码。
"""

import glob
import os
import pandas as pd
import numpy as np
import matplotlib.pyplot as plt

# 路径配置
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
RESULTS_DIR = os.path.join(SCRIPT_DIR, "..", "results")
OUT_PNG = os.path.join(RESULTS_DIR, "qos_comparison.png")

# 希望按固定顺序展示的实验场景
SCENARIO_ORDER = ["normal", "loss5", "loss15", "jitter40", "loss10_jitter40"]


def load_scenarios():
    """扫描 results 目录下所有 metrics_*.csv 并按预设顺序加载"""
    data = {}
    for name in SCENARIO_ORDER:
        path = os.path.join(RESULTS_DIR, f"metrics_{name}.csv")
        if os.path.exists(path):
            df = pd.read_csv(path)
            if len(df) > 1:
                data[name] = df
    # 兼容后续新增的自定义场景 CSV（例如优化后的 opt_* 对比组）
    for path in sorted(glob.glob(os.path.join(RESULTS_DIR, "metrics_*.csv"))):
        base = os.path.basename(path)
        name = base.replace("metrics_", "").replace(".csv", "")
        if name not in data:
            df = pd.read_csv(path)
            if len(df) > 1:
                data[name] = df
    return data


def main():
    scenarios = load_scenarios()
    if not scenarios:
        print(f"[ERROR] 在 {RESULTS_DIR} 下没有找到 metrics_*.csv，请先运行 run_weaknet.sh")
        return

    # 汇总各场景核心指标
    rows = []
    for name, df in scenarios.items():
        # 丢弃首帧（首帧 inter_frame_ms 固定为 0，不参与延迟分布计算）
        inter = df["inter_frame_ms"].iloc[1:].to_numpy()
        duration_s = (df["rel_ms"].iloc[-1] - df["rel_ms"].iloc[0]) / 1000.0
        total_bytes = df["size_bytes"].sum()
        avg_kbps = (total_bytes * 8.0 / 1000.0 / duration_s) if duration_s > 0 else 0.0
        freeze_cnt = int(df["is_freeze"].iloc[1:].sum())
        freeze_rate = freeze_cnt * 100.0 / len(inter) if len(inter) > 0 else 0.0

        rows.append({
            "scenario": name,
            "frames": len(df),
            "avg_kbps": avg_kbps,
            "p50_ms": float(np.percentile(inter, 50)),
            "p95_ms": float(np.percentile(inter, 95)),
            "max_ms": float(np.max(inter)),
            "freeze_cnt": freeze_cnt,
            "freeze_rate": freeze_rate,
        })

    summary = pd.DataFrame(rows)

    # 在终端打印 Markdown 表格（可直接复制到 GitHub README.md）
    print("\n### Weak-Network QoS Benchmark Summary\n")
    print("| Scenario | Frames | Avg Bitrate (kbps) | P50 (ms) | P95 (ms) | Max (ms) | Freezes | Freeze Rate (%) |")
    print("| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |")
    for _, r in summary.iterrows():
        print(
            f"| {r['scenario']} | {r['frames']} | {r['avg_kbps']:.1f} | "
            f"{r['p50_ms']:.2f} | {r['p95_ms']:.2f} | {r['max_ms']:.1f} | "
            f"{r['freeze_cnt']} | {r['freeze_rate']:.2f}% |"
        )

    # 绘制 3 合 1 对比图（CDF 曲线 + 卡顿率柱状图 + 平均码率柱状图）
    fig, axes = plt.subplots(1, 3, figsize=(16, 4.8))
    fig.suptitle("IPC WebRTC QoS Baseline under Simulated Weak Networks (tc netem)", fontsize=13)

    # 图 1：帧间隔 CDF 分布（越靠左越好，直观看出长尾延迟）
    ax = axes[0]
    for name, df in scenarios.items():
        vals = np.sort(df["inter_frame_ms"].iloc[1:].to_numpy())
        cdf = np.arange(1, len(vals) + 1) / len(vals)
        ax.plot(vals, cdf, label=name, linewidth=1.8)
    ax.axvline(33.3, color="gray", linestyle="--", linewidth=1, label="30fps (33.3ms)")
    ax.axvline(100.0, color="red", linestyle=":", linewidth=1, label="freeze (100ms)")
    ax.set_xlim(0, 250)
    ax.set_xlabel("Inter-frame Interval (ms)")
    ax.set_ylabel("CDF")
    ax.set_title("Inter-frame Interval CDF")
    ax.grid(True, alpha=0.3)
    ax.legend(fontsize=8)

    # 图 2：各场景卡顿率对比（越低越好）
    ax = axes[1]
    bars = ax.bar(summary["scenario"], summary["freeze_rate"], color="#d95f02")
    ax.set_ylabel("Freeze Rate (%)")
    ax.set_title("Freeze Rate (Interval > 100ms)")
    ax.tick_params(axis="x", rotation=25)
    ax.grid(axis="y", alpha=0.3)
    for b, val in zip(bars, summary["freeze_rate"]):
        ax.text(b.get_x() + b.get_width() / 2, val + 0.1, f"{val:.2f}%",
                ha="center", va="bottom", fontsize=8)

    # 图 3：各场景平均接收码率对比
    ax = axes[2]
    bars = ax.bar(summary["scenario"], summary["avg_kbps"], color="#1b9e77")
    ax.set_ylabel("Avg Bitrate (kbps)")
    ax.set_title("Avg Received Bitrate")
    ax.tick_params(axis="x", rotation=25)
    ax.grid(axis="y", alpha=0.3)
    for b, val in zip(bars, summary["avg_kbps"]):
        ax.text(b.get_x() + b.get_width() / 2, val + 10, f"{val:.0f}",
                ha="center", va="bottom", fontsize=8)

    plt.tight_layout(rect=[0, 0, 1, 0.93])
    plt.savefig(OUT_PNG, dpi=150)
    print(f"\n[PLOT] 对比图已生成: {OUT_PNG}")


if __name__ == "__main__":
    main()
