/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure AudioReach APM/PRM packet encoder & answer parser for OnePlus Open (CPH2551 / SM8550).
 * Matches the live-verified Secondary TDM graph (4-slot 32-bit 48 kHz, 6.144 MHz BCLK):
 *   WR_SH_MEM_EP (0x07001000) -> GAIN (0x07001002) -> TDM_SINK (0x0700100E)
 * Zero I/O, no waits; host-testable and compatible with ShengAudioStream.h. */
#ifndef XUEYING_AUDIOREACH_H
#define XUEYING_AUDIOREACH_H
#include <stdint.h>
#include "ShengGpr.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AR_APM_IID 1u
#define AR_PRM_IID 2u
#define AR_OP_GRAPH_OPEN 0x01001000u
#define AR_OP_GRAPH_PREPARE 0x01001001u
#define AR_OP_GRAPH_START 0x01001002u
#define AR_OP_GRAPH_STOP 0x01001003u
#define AR_OP_GRAPH_CLOSE 0x01001004u
#define AR_OP_SET_CFG 0x01001006u
#define AR_OP_GET_CFG 0x01001007u
#define AR_OP_GET_CFG_DONE 0x02001000u
#define AR_OP_MEM_MAP 0x0100100Cu
#define AR_OP_MEM_UNMAP 0x0100100Du
#define AR_OP_MEM_MAP_DONE 0x02001001u
#define AR_OP_PRM_REQUEST 0x0100100Fu
#define AR_OP_PRM_RELEASE 0x01001010u
#define AR_OP_PRM_REQUEST_DONE 0x02001002u
#define AR_OP_PRM_RELEASE_DONE 0x02001003u
#define AR_OP_WRITE 0x0400100Au
#define AR_OP_WRITE_DONE 0x05001004u
#define AR_OP_READ 0x0400100Bu
#define AR_OP_READ_DONE 0x05001005u

#define AR_MAX_PARAMS 16u
#define AR_MAX_PAYLOAD (GPR_MAX_PACKET - GPR_HEADER_BYTES)

/* OnePlus Open verified Secondary TDM graph IDs (OpenAudio v1.0.0.39). */
#define XAR_SG_STREAM 0x4001u
#define XAR_SG_DEVICE 0x4002u
#define XAR_CT_STREAM 0x4101u
#define XAR_CT_DEVICE 0x4102u
#define XAR_M_EP      0x4201u
#define XAR_M_GAIN    0x4202u
#define XAR_M_TDM     0x4203u

#define XAR_MOD_WR_SHMEM          0x07001000u
#define XAR_MOD_RD_SHMEM          0x07001001u
#define XAR_MOD_GAIN              0x07001002u
#define XAR_MOD_PCM_CNV           0x07001003u
#define XAR_MOD_PCM_ENC           0x07001004u
#define XAR_MOD_TDM_SINK          0x0700100Eu
#define XAR_MOD_CODEC_DMA_SOURCE  0x07001024u

/* WCD9385 TX SoundWire capture graph IDs (disjoint from speaker 0x4001/0x4002). */
#define XAR_SG_CAPTURE            0x4e03u
#define XAR_SG_MIC                0x4e07u
#define XAR_IID_MIC_DMA           0x6070u
#define XAR_IID_CAP_CNV           0x6022u
#define XAR_IID_CAP_ENC           0x6023u
#define XAR_IID_CAP_SHMEM         0x6024u

#define XAR_HW_LPASS_CORE         1u
#define XAR_HW_DCODEC             2u
#define XAR_CLK_SEC_TDM_I         0x202u
#define XAR_CLK_SEC_TDM_E         0x102u
#define XAR_CLK_TX_CORE_MCLK      0x30cu
#define XAR_TDM_BCLK_HZ           6144000u

/* PRM / APM packet builders (return packet size in bytes, or 0 on overflow). */
uint32_t xar_prm_hw_vote(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                         uint32_t block, int enable);
uint32_t xar_prm_clock_req(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                           uint32_t clock_id, uint32_t hz, uint32_t attr, uint32_t root);
uint32_t xar_prm_clock_rel(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                           uint32_t clock_id);

uint32_t xar_open_tdm_graph(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_cfg_ep_media_fmt(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_cfg_tdm_intf(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_cfg_hw_ep_fmt(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_cfg_frame_factor(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_cfg_gain(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token, uint16_t gain_q13);
uint32_t xar_graph_cmd(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                       uint32_t opcode, int reverse);

uint32_t xar_mem_map(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                     uint64_t dsp_addr, uint32_t bytes);
uint32_t xar_mem_unmap(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                       uint32_t handle);
uint32_t xar_write(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                   uint64_t dsp_addr, uint32_t handle, uint32_t bytes);

uint32_t xar_open_mic_device(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_config_mic_device(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                               uint32_t rate, uint16_t bits, uint16_t channels, uint32_t channel_mask);
uint32_t xar_open_capture_stream(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token);
uint32_t xar_config_capture_stream(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                                   uint32_t rate, uint16_t bits, uint16_t channels);
uint32_t xar_mic_graph_cmd(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                           uint32_t opcode, uint32_t sg);
uint32_t xar_read(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                  uint64_t dsp_addr, uint32_t handle, uint32_t bytes);

/* Answer types shared with ShengAudioStream.h. */
typedef struct {
    uint32_t module_instance_id, param_id, payload_bytes, error_code, payload_offset;
} ArParamResult;

typedef struct {
    uint32_t opcode, token, src_port;
    uint32_t result_opcode, status;
    uint32_t handle;
    uint64_t address;
    uint32_t data_bytes, offset;
    uint32_t src_domain, dst_domain, dst_port;
    int kind;
    uint32_t payload_bytes, param_count;
    uint8_t payload[AR_MAX_PAYLOAD];
    ArParamResult params[AR_MAX_PARAMS];
} ArAnswer;

enum {
    ArUnknown = 0, ArBasicResult = 1, ArMapped = 2, ArWriteDone = 3,
    ArReadDone = 4, ArFrameworkState = 5, ArPrmDone = 6, ArGetCfg = 7, ArBad = -1
};

int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a);
int ar_answer_matches(const GprCommand *c, const ArAnswer *a);

#ifdef __cplusplus
}
#endif
#endif
