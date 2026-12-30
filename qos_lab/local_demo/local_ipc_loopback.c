
#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

static volatile int g_running = 1;
static volatile int g_connected = 0;

typedef struct {
    FILE *out_fp;
    UINT64 frames_recv;
    UINT64 bytes_recv;
} RecvCtx;

static void sig_handler(int sig) {
    (void)sig;
    g_running = 0;
}

static VOID on_ice_candidate(UINT64 customData, PCHAR candidateJson) {
    PRtcPeerConnection peer = (PRtcPeerConnection)customData;
    if (peer != NULL && candidateJson != NULL) {
        addIceCandidate(peer, candidateJson);
    }
}

static VOID on_conn_state(UINT64 customData, RTC_PEER_CONNECTION_STATE newState) {
    const char *role = (const char *)customData;
    printf("[%s] Connection state: %d\n", role, (int)newState);
    if (newState == RTC_PEER_CONNECTION_STATE_CONNECTED) {
        g_connected = 1;
    } else if (newState == RTC_PEER_CONNECTION_STATE_FAILED ||
               newState == RTC_PEER_CONNECTION_STATE_CLOSED) {
        g_running = 0;
    }
}

static VOID on_frame_received(UINT64 customData, PFrame pFrame) {
    RecvCtx *ctx = (RecvCtx *)customData;
    if (!ctx || !pFrame || !pFrame->frameData || pFrame->size == 0) {
        return;
    }
    if (ctx->out_fp) {
        fwrite(pFrame->frameData, 1, pFrame->size, ctx->out_fp);
    }
    ctx->frames_recv++;
    ctx->bytes_recv += pFrame->size;
    if (ctx->frames_recv % 30 == 0) {
        printf("[RECEIVER] frames=%llu bytes=%llu last_size=%u flags=%u\n",
               (unsigned long long)ctx->frames_recv,
               (unsigned long long)ctx->bytes_recv,
               pFrame->size, pFrame->flags);
    }
}

/* 简单 Annex-B 起始码扫描（按 Access Unit / NALU 切分） */
static size_t find_start_code(const uint8_t *buf, size_t len, size_t offset) {
    for (size_t i = offset; i + 3 < len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0 &&
            (buf[i + 2] == 1 || (buf[i + 2] == 0 && buf[i + 3] == 1))) {
            return i;
        }
    }
    return len;
}

static int is_key_nalu(const uint8_t *data, size_t len) {
    size_t off = (len > 3 && data[2] == 1) ? 3 : 4;
    if (off >= len) return 0;
    uint8_t nalu_type = data[off] & 0x1F;
    return (nalu_type == 5 || nalu_type == 7 || nalu_type == 8); /* IDR / SPS / PPS */
}

int main(int argc, char **argv) {
    const char *in_path = (argc > 1) ? argv[1] : "../../qos_lab/media/ipc_720p_30fps.h264";
    const char *out_path = (argc > 2) ? argv[2] : "../../qos_lab/results/out.h264";

    signal(SIGINT, sig_handler);

    FILE *fp = fopen(in_path, "rb");
    if (!fp) {
        fprintf(stderr, "Failed to open input H264: %s\n", in_path);
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    size_t file_size = (size_t)ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *file_buf = (uint8_t *)malloc(file_size);
    if (!file_buf || fread(file_buf, 1, file_size, fp) != file_size) {
        fclose(fp);
        free(file_buf);
        return 1;
    }
    fclose(fp);

    RecvCtx rctx;
    memset(&rctx, 0, sizeof(rctx));
    rctx.out_fp = fopen(out_path, "wb");
    if (!rctx.out_fp) {
        free(file_buf);
        fprintf(stderr, "Failed to open output file: %s\n", out_path);
        return 1;
    }

    STATUS ret = initKvsWebRtc();
    if (ret != STATUS_SUCCESS) {
        fprintf(stderr, "initKvsWebRtc failed: 0x%08x\n", ret);
        return 1;
    }

    RtcConfiguration config;
    memset(&config, 0, sizeof(config));
    config.iceTransportPolicy = ICE_TRANSPORT_POLICY_ALL;

    PRtcPeerConnection pc_send = NULL, pc_recv = NULL;
    createPeerConnection(&config, &pc_send);
    createPeerConnection(&config, &pc_recv);

    addSupportedCodec(pc_send, RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE);
    addSupportedCodec(pc_recv, RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE);

    RtcMediaStreamTrack track;
    memset(&track, 0, sizeof(track));
    track.kind = MEDIA_STREAM_TRACK_KIND_VIDEO;
    track.codec = RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE;
    STRCPY(track.streamId, "ipc-stream");
    STRCPY(track.trackId, "ipc-video");

    RtcRtpTransceiverInit init_send = { .direction = RTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY };
    RtcRtpTransceiverInit init_recv = { .direction = RTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY };
    PRtcRtpTransceiver tx_send = NULL, tx_recv = NULL;

    addTransceiver(pc_send, &track, &init_send, &tx_send);
    addTransceiver(pc_recv, &track, &init_recv, &tx_recv);

    transceiverOnFrame(tx_recv, (UINT64)&rctx, on_frame_received);
    peerConnectionOnConnectionStateChange(pc_send, (UINT64)"SENDER", on_conn_state);
    peerConnectionOnConnectionStateChange(pc_recv, (UINT64)"RECEIVER", on_conn_state);
    peerConnectionOnIceCandidate(pc_send, (UINT64)pc_recv, on_ice_candidate);
    peerConnectionOnIceCandidate(pc_recv, (UINT64)pc_send, on_ice_candidate);

    RtcSessionDescriptionInit offer, answer;
    memset(&offer, 0, sizeof(offer));
    memset(&answer, 0, sizeof(answer));

    /* 内存直接交换 Offer/Answer（替代 AWS 云信令） */
    createOffer(pc_send, &offer);
    setLocalDescription(pc_send, &offer);
    setRemoteDescription(pc_recv, &offer);
    createAnswer(pc_recv, &answer);
    setLocalDescription(pc_recv, &answer);
    setRemoteDescription(pc_send, &answer);

    printf("[LOOPBACK] Waiting for ICE/DTLS connected...\n");
    for (int i = 0; i < 100 && !g_connected && g_running; i++) {
        usleep(100000);
    }
    if (!g_connected) {
        fprintf(stderr, "[LOOPBACK] Timed out waiting for connection\n");
    } else {
        printf("[LOOPBACK] Connected! Sending H.264 stream...\n");
        size_t pos = find_start_code(file_buf, file_size, 0);
        UINT64 frames_sent = 0;
        UINT64 pts_100ns = 0;
        while (g_running && pos < file_size) {
            size_t next = find_start_code(file_buf, file_size, pos + 4);
            size_t nalu_len = next - pos;
            Frame frame;
            memset(&frame, 0, sizeof(frame));
            frame.frameData = file_buf + pos;
            frame.size = (UINT32)nalu_len;
            frame.presentationTs = pts_100ns;
            frame.decodingTs = pts_100ns;
            frame.flags = is_key_nalu(frame.frameData, frame.size) ? FRAME_FLAG_KEY_FRAME : FRAME_FLAG_NONE;

            STATUS wr = writeFrame(tx_send, &frame);
            if (wr == STATUS_SUCCESS) {
                frames_sent++;
            }
            if (!is_key_nalu(frame.frameData, frame.size)) {
                pts_100ns += (HUNDREDS_OF_NANOS_IN_A_SECOND / 30);
                usleep(33000);
            }
            pos = next;
        }
        printf("[SENDER] Done. Sent %llu NALUs. Waiting 1s for trailing frames...\n",
               (unsigned long long)frames_sent);
        sleep(1);
    }

    fclose(rctx.out_fp);
    freePeerConnection(&pc_send);
    freePeerConnection(&pc_recv);
    deinitKvsWebRtc();
    free(file_buf);

    printf("[SUMMARY] Received %llu frames (%llu bytes) -> %s\n",
           (unsigned long long)rctx.frames_recv,
           (unsigned long long)rctx.bytes_recv, out_path);
    return 0;
}

