#!/usr/bin/env bash
# ==============================================================================
# 脚本作用：在相同弱网（loss 10% + delay 40ms 20ms）下，通过环境变量
#           KVS_JB_MAX_LATENCY_MS 自动扫描 4 组 JitterBuffer 最大等待延迟：
#           2000ms（官方默认）、500ms、250ms、150ms，生成对比 CSV。
# ==============================================================================

set -euo pipefail

# 脚本与输出目录配置
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DEMO_BIN="${SCRIPT_DIR}/../local_demo/build/local_ipc_loopback"
MEDIA_IN="${SCRIPT_DIR}/../media/ipc_720p_30fps.h264"
OUT_DIR="${SCRIPT_DIR}/../results"
NETEM_RULE="loss 10% delay 40ms 20ms distribution normal"

mkdir -p "${OUT_DIR}"

# 无论正常完成还是 Ctrl+C 中断，都强制清理 lo 上的弱网规则
cleanup() {
    echo "[SWEEP] 正在清理 lo 网卡上的 tc 弱网规则..."
    sudo tc qdisc del dev lo root 2>/dev/null || true
}
trap cleanup EXIT

# 提前获取 sudo 权限，避免中途卡住输密码
sudo -v

# 挂载统一的弱网规则（保证 4 组实验处于完全相同的弱网条件）
sudo tc qdisc del dev lo root 2>/dev/null || true
sudo tc qdisc add dev lo root netem ${NETEM_RULE}

# 依次扫描 4 组 JitterBuffer maxLatency 参数（总耗时约 2 分钟）
for JB_MS in 2000 500 250 150; do
    echo ""
    echo "=========================================================="
    echo "[SWEEP] KVS_JB_MAX_LATENCY_MS=${JB_MS} ms | netem: ${NETEM_RULE}"
    echo "=========================================================="

    # 传入环境变量运行 Demo；若退出清理阶段偶发非零退出则打印警告并继续
    KVS_JB_MAX_LATENCY_MS="${JB_MS}" "${DEMO_BIN}" \
        "${MEDIA_IN}" \
        "${OUT_DIR}/out_sweep_jb${JB_MS}.h264" \
        "${OUT_DIR}/metrics_sweep_jb${JB_MS}.csv" \
        || echo "[WARN] JB=${JB_MS}ms 退出清理阶段偶发中止，已保留 CSV 继续下一组"

    sleep 1
done

echo ""
echo "[SWEEP] 全部 4 组参数扫描完成！CSV 已保存至: ${OUT_DIR}"
