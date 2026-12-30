#!/usr/bin/env bash
# ==============================================================================
# 脚本作用：使用 Linux tc netem 在回环网卡 (lo) 上自动模拟 5 种 IPC 弱网场景，
#           依次运行 WebRTC 回环 Demo，收集 CSV 指标供 Python 绘图对比。
# 使用注意：lo 上的规则会对双向 UDP 都生效（例如 loss 5% 实际等效双向各丢 5%），
#           写实验报告时可以主动说明这一点，面试非常加分。
# ==============================================================================

set -euo pipefail

# 项目与输出路径配置
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DEMO_BIN="${SCRIPT_DIR}/../local_demo/build/local_ipc_loopback"
MEDIA_IN="${SCRIPT_DIR}/../media/ipc_720p_30fps.h264"
OUT_DIR="${SCRIPT_DIR}/../results"

mkdir -p "${OUT_DIR}"

# 清理函数：无论正常结束还是按 Ctrl+C，都确保删除 lo 上的弱网规则，避免影响虚拟机网络
cleanup() {
    echo "[BENCH] 正在清理 lo 网卡上的 tc 弱网规则..."
    sudo tc qdisc del dev lo root 2>/dev/null || true
}
trap cleanup EXIT

# 定义单个弱网场景的运行函数：参数1=场景名，参数2=tc netem 参数（为空表示正常网络）
run_case() {
    local name="$1"
    local netem_args="$2"

    echo ""
    echo "=========================================================="
    echo "[BENCH] 开始场景: ${name}  |  netem: ${netem_args:-none}"
    echo "=========================================================="

    # 先清理上一轮可能残留的规则
    sudo tc qdisc del dev lo root 2>/dev/null || true

    # 如果指定了弱网参数，则挂到 lo 网卡上
    if [[ -n "${netem_args}" ]]; then
        sudo tc qdisc add dev lo root netem ${netem_args}
    fi

    # 运行一次完整的 30 秒 WebRTC 传输并保存输出视频与 CSV 日志
    "${DEMO_BIN}" \
        "${MEDIA_IN}" \
        "${OUT_DIR}/out_${name}.h264" \
        "${OUT_DIR}/metrics_${name}.csv"

    # 每跑完一个场景立即移除规则，避免干扰下一个场景
    sudo tc qdisc del dev lo root 2>/dev/null || true
    sleep 1
}

# 提前确认 sudo 权限可用，避免脚本跑到一半卡在密码输入
sudo -v

# 检查 Demo 可执行文件和测试码流是否存在
if [[ ! -x "${DEMO_BIN}" ]]; then
    echo "[ERROR] 找不到可执行文件: ${DEMO_BIN}，请先编译 local_demo"
    exit 1
fi

# 依次跑 5 组典型弱网对比实验（完整跑完约 2.5 分钟，不要按 Ctrl+C）
run_case "normal"          ""
run_case "loss5"           "loss 5%"
run_case "loss15"          "loss 15%"
run_case "jitter40"        "delay 40ms 20ms distribution normal"
run_case "loss10_jitter40" "loss 10% delay 40ms 20ms distribution normal"

echo ""
echo "[BENCH] 全部 5 组场景测试完成！结果已保存至: ${OUT_DIR}"
