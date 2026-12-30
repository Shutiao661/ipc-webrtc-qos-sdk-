#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
脚本作用：读取 metrics_sweep_jb*.csv，打印 JitterBuffer maxLatency 参数扫描
          的 Markdown 对比表，并生成 3 合 1 权衡分析图 qos_jb_sweep.png。
"""

import os
import numpy as np
import pandas as pd
import matplotlib.pyplot as plt

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
RESULTS_DIR = os.path.join(SCRIPT_DIR, "..", "results")
OUT_PNG = os.path.join(RESULTS_DIR, "qos_jb_sweep.png")

# 与 run_jb_sweep.sh 中保持一致的参数顺序（从大到小）
JB_LIST = [2000, 500, 250, 150]


def main():
    rows = []
    for jb_ms in JB_LIST:
        path = os.path.join(RESULTS_DIR, f"metrics_sweep_jb{jb_ms}.csv")
        if not os.path.exists(path):
            print(f"[WARN] 缺少文件: {path}")
            continue
        df = pd.read_csv(path)
        if len(df) <= 1:
            continue

        # 去掉首帧（inter_frame_ms 固定为 0）
        inter = df["inter_frame_ms"].iloc[1:].to_numpy()
        duration_s = (df["rel_ms"].iloc[-1] - df["rel_ms"].iloc[0]) / 1000.0
        avg_kbps = (df["size_bytes"].sum() * 8.0 / 1000.0 / duration_s) if duration_s > 0 else 0.0
        freeze_cnt = int(df["is_freeze"].iloc[1:].sum())
        freeze_rate = freeze_cnt * 100.0 / len(inter)

        rows.append({
            "jb_ms": jb_ms,
            "label": f"{jb_ms}ms" + (" (default)" if jb_ms == 2000 else ""),
            "frames": len(df),
            "avg_kbps": avg_kbps,
            "p95_ms": float(np.percentile(inter, 95)),
            "max_ms": float(np.max(inter)),
            "freeze_cnt": freeze_cnt,
            "freeze_rate": freeze_rate,
        })

    if not rows:
        print("[ERROR] 没有找到任何 metrics_sweep_jb*.csv，请先运行 run_jb_sweep.sh")
        return

    res = pd.DataFrame(rows)

    # 输出 Markdown 汇总表（可直接粘贴进 GitHub README）
    print("\n### JitterBuffer maxLatency Parameter Sweep (loss 10% + delay 40±20ms)\n")
    print("| JB maxLatency | Frames | Avg Bitrate (kbps) | P95 (ms) | Max Stall (ms) | Freezes | Freeze Rate (%) |")
    print("| :--- | :---: | :---: | :---: | :---: | :---: | :---: |")
    for _, r in res.iterrows():
        print(
            f"| {r['label']} | {r['frames']} | {r['avg_kbps']:.1f} | "
            f"{r['p95_ms']:.2f} | {r['max_ms']:.1f} | {r['freeze_cnt']} | {r['freeze_rate']:.2f}% |"
        )

    # 绘制 3 合 1 参数扫描权衡图
    x = np.arange(len(res))
    labels = [f"{int(v)}ms" for v in res["jb_ms"]]
    fig, axes = plt.subplots(1, 3, figsize=(15.5, 4.6))
    fig.suptitle("JitterBuffer maxLatency Sweep under 10% Loss + 40±20ms Jitter", fontsize=13)

    # 子图 1：最大卡顿 Max Stall 与 P95 帧间隔对比（越低越好）
    ax = axes[0]
    w = 0.36
    b1 = ax.bar(x - w / 2, res["max_ms"], w, label="Max Stall (ms)", color="#e41a1c")
    b2 = ax.bar(x + w / 2, res["p95_ms"], w, label="P95 Interval (ms)", color="#377eb8")
    ax.set_xticks(x)
    ax.set_xticklabels(labels)
    ax.set_xlabel("JB maxLatency")
    ax.set_ylabel("Latency / Stall (ms)")
    ax.set_title("Tail Stall vs P95 Interval")
    ax.legend(fontsize=8)
    ax.grid(axis="y", alpha=0.3)
    for b, v in zip(b1, res["max_ms"]):
        ax.text(b.get_x() + b.get_width() / 2, v + 15, f"{v:.0f}", ha="center", va="bottom", fontsize=7)

    # 子图 2：有效收帧数对比（越高越好）
    ax = axes[1]
    b = ax.bar(labels, res["frames"], color="#4daf4a")
    ax.axhline(870, color="gray", linestyle="--", linewidth=1, label="Baseline (870)")
    ax.set_xlabel("JB maxLatency")
    ax.set_ylabel("Received Frames")
    ax.set_title("Received Frames (out of ~870)")
    ax.legend(fontsize=8)
    ax.grid(axis="y", alpha=0.3)
    for bar, v in zip(b, res["frames"]):
        ax.text(bar.get_x() + bar.get_width() / 2, v + 8, f"{int(v)}", ha="center", va="bottom", fontsize=8)

    # 子图 3：卡顿率对比（越低越好）
    ax = axes[2]
    b = ax.bar(labels, res["freeze_rate"], color="#ff7f00")
    ax.set_xlabel("JB maxLatency")
    ax.set_ylabel("Freeze Rate (%)")
    ax.set_title("Freeze Rate (Interval > 100ms)")
    ax.grid(axis="y", alpha=0.3)
    for bar, v in zip(b, res["freeze_rate"]):
        ax.text(bar.get_x() + bar.get_width() / 2, v + 0.3, f"{v:.2f}%", ha="center", va="bottom", fontsize=8)

    plt.tight_layout(rect=[0, 0, 1, 0.93])
    plt.savefig(OUT_PNG, dpi=150)
    print(f"\n[PLOT] 参数扫描对比图已生成: {OUT_PNG}")


if __name__ == "__main__":
    main()
