/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "XueyingAudioReach.h"

#define PARAM_HEADER 16u
#define CMD_HEADER 16u

typedef struct {
    uint8_t *p;
    uint32_t n, cap;
    int bad;
} W;

static void put8(W *w, uint32_t v) {
    if (w->n + 1u > w->cap) {w->bad = 1; return;}
    w->p[w->n++] = (uint8_t)v;
}
static void put16(W *w, uint32_t v) {put8(w, v); put8(w, v >> 8);}
static void put32(W *w, uint32_t v) {put16(w, v); put16(w, v >> 16);}
static void pad8_from(W *w, uint32_t start) {
    while (!w->bad && ((w->n - start) & 7u) != 0u) put8(w, 0u);
}
static uint32_t align8(uint32_t v) {return (v + 7u) & ~7u;}
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void set32(W *w, uint32_t at, uint32_t v) {
    if (at + 4u <= w->n) {
        w->p[at] = (uint8_t)v;
        w->p[at + 1] = (uint8_t)(v >> 8);
        w->p[at + 2] = (uint8_t)(v >> 16);
        w->p[at + 3] = (uint8_t)(v >> 24);
    }
}

static void begin_gpr(W *w, uint8_t *out, uint32_t cap, uint32_t port, uint32_t dst,
                      uint32_t token, uint32_t opcode) {
    w->p = out;
    w->n = 0;
    w->cap = cap < GPR_MAX_PACKET ? cap : GPR_MAX_PACKET;
    w->bad = (!out || !port || !token) ? 1 : 0;
    put32(w, 0u);
    put32(w, GPR_DOMAIN_ADSP | (GPR_DOMAIN_APPS << 8));
    put32(w, port);
    put32(w, dst);
    put32(w, token);
    put32(w, opcode);
}

static uint32_t finish_gpr(W *w) {
    if (w->bad) return 0;
    set32(w, 0u, (GPR_VERSION & 0xfu) | ((GPR_HEADER_BYTES / 4u) << 4) | (w->n << 8));
    return w->n;
}

static uint32_t begin_apm(W *w) {
    const uint32_t at = w->n;
    put32(w, 0u); put32(w, 0u); put32(w, 0u); put32(w, 0u);
    return at;
}

static void end_apm(W *w, uint32_t at) {
    set32(w, at + 12u, w->n - at - CMD_HEADER);
}

static void param_hdr(W *w, uint32_t iid, uint32_t pid, uint32_t size) {
    put32(w, iid); put32(w, pid); put32(w, size); put32(w, 0u);
}

uint32_t xar_prm_hw_vote(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                         uint32_t block, int enable) {
    W w;
    begin_gpr(&w, out, cap, port, AR_PRM_IID, token,
              enable ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, AR_PRM_IID, 0x08001032u, 4u);
    put32(&w, block);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_prm_clock_req(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                           uint32_t clock_id, uint32_t hz, uint32_t attr, uint32_t root) {
    W w;
    begin_gpr(&w, out, cap, port, AR_PRM_IID, token, AR_OP_PRM_REQUEST);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, AR_PRM_IID, 0x0800102Cu, 20u);
    put32(&w, 1u);
    put32(&w, clock_id);
    put32(&w, hz);
    put32(&w, attr);
    put32(&w, root);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_prm_clock_rel(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                           uint32_t clock_id) {
    W w;
    begin_gpr(&w, out, cap, port, AR_PRM_IID, token, AR_OP_PRM_RELEASE);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, AR_PRM_IID, 0x0800102Cu, 8u);
    put32(&w, 1u);
    put32(&w, clock_id);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

/* Exact 520-byte 2-subgraph Secondary TDM graph open verified on OnePlus Open. */
uint32_t xar_open_tdm_graph(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_GRAPH_OPEN);
    const uint32_t cmd = begin_apm(&w);

    /* PARAM_SG_CONFIG (0x08001001): 96 B */
    uint32_t p = w.n;
    param_hdr(&w, AR_APM_IID, 0x08001001u, 96u);
    put32(&w, 2u);
    put32(&w, XAR_SG_STREAM); put32(&w, 3u);
    put32(&w, 0x0800100Eu); put32(&w, 4u); put32(&w, 2u);
    put32(&w, 0x0800100Fu); put32(&w, 4u); put32(&w, 2u);
    put32(&w, 0x08001010u); put32(&w, 4u); put32(&w, 1u);
    put32(&w, XAR_SG_DEVICE); put32(&w, 3u);
    put32(&w, 0x0800100Eu); put32(&w, 4u); put32(&w, 2u);
    put32(&w, 0x0800100Fu); put32(&w, 4u); put32(&w, 2u);
    put32(&w, 0x08001010u); put32(&w, 4u); put32(&w, 1u);
    pad8_from(&w, p);

    /* PARAM_CONTAINER_CONFIG (0x08001000): 128 B */
    p = w.n;
    param_hdr(&w, AR_APM_IID, 0x08001000u, 128u);
    put32(&w, 2u);
    put32(&w, XAR_CT_STREAM); put32(&w, 4u);
    put32(&w, 0x08001011u); put32(&w, 8u); put32(&w, 1u); put32(&w, 0x0B001001u);
    put32(&w, 0x08001012u); put32(&w, 4u); put32(&w, 1u);
    put32(&w, 0x08001013u); put32(&w, 4u); put32(&w, 4096u);
    put32(&w, 0x08001014u); put32(&w, 4u); put32(&w, GPR_DOMAIN_ADSP);
    put32(&w, XAR_CT_DEVICE); put32(&w, 4u);
    put32(&w, 0x08001011u); put32(&w, 8u); put32(&w, 1u); put32(&w, 0x0B001001u);
    put32(&w, 0x08001012u); put32(&w, 4u); put32(&w, 4u);
    put32(&w, 0x08001013u); put32(&w, 4u); put32(&w, 4096u);
    put32(&w, 0x08001014u); put32(&w, 4u); put32(&w, GPR_DOMAIN_ADSP);
    pad8_from(&w, p);

    /* PARAM_MODULE_LIST (0x08001002): 56 B */
    p = w.n;
    param_hdr(&w, AR_APM_IID, 0x08001002u, 56u);
    put32(&w, 2u);
    put32(&w, XAR_SG_STREAM); put32(&w, XAR_CT_STREAM); put32(&w, 2u);
    put32(&w, XAR_MOD_WR_SHMEM); put32(&w, XAR_M_EP);
    put32(&w, XAR_MOD_GAIN);     put32(&w, XAR_M_GAIN);
    put32(&w, XAR_SG_DEVICE); put32(&w, XAR_CT_DEVICE); put32(&w, 1u);
    put32(&w, XAR_MOD_TDM_SINK); put32(&w, XAR_M_TDM);
    pad8_from(&w, p);

    /* PARAM_MODULE_PROP (0x08001003): 80 B */
    p = w.n;
    param_hdr(&w, AR_APM_IID, 0x08001003u, 80u);
    put32(&w, 3u);
    put32(&w, XAR_M_EP);   put32(&w, 1u); put32(&w, 0x08001015u); put32(&w, 8u); put32(&w, 0u); put32(&w, 1u);
    put32(&w, XAR_M_GAIN); put32(&w, 1u); put32(&w, 0x08001015u); put32(&w, 8u); put32(&w, 1u); put32(&w, 1u);
    put32(&w, XAR_M_TDM);  put32(&w, 1u); put32(&w, 0x08001015u); put32(&w, 8u); put32(&w, 1u); put32(&w, 0u);
    pad8_from(&w, p);

    /* PARAM_MODULE_CONN (0x08001004): 40 B */
    p = w.n;
    param_hdr(&w, AR_APM_IID, 0x08001004u, 40u);
    put32(&w, 2u);
    put32(&w, XAR_M_EP);   put32(&w, 1u); put32(&w, XAR_M_GAIN); put32(&w, 2u);
    put32(&w, XAR_M_GAIN); put32(&w, 1u); put32(&w, XAR_M_TDM);  put32(&w, 2u);
    pad8_from(&w, p);

    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_cfg_ep_media_fmt(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    W w;
    begin_gpr(&w, out, cap, port, XAR_M_EP, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, XAR_M_EP, 0x0800100Cu, 32u);
    put32(&w, 1u);
    put32(&w, 0x09001000u);
    put32(&w, 20u);
    put32(&w, 48000u);
    put16(&w, 32u); put16(&w, 1u); put16(&w, 32u);
    put16(&w, 31u); put16(&w, 1u); put16(&w, 4u);
    put8(&w, 1u); put8(&w, 2u); put8(&w, 4u); put8(&w, 5u);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_cfg_tdm_intf(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, XAR_M_TDM, 0x0800101Au, 28u);
    put32(&w, 0u);  /* lpaif_type = 0 */
    put32(&w, 1u);  /* intf_idx = 1 (Secondary) */
    put16(&w, 1u);  /* sync_src = 1 (INTERNAL) */
    put16(&w, 1u);  /* ctrl_data_out_enable = 1 */
    put32(&w, 0xFu);/* ctrl_slot_mask = 0xF (4 active slots) */
    put16(&w, 4u);  /* nslots_per_frame = 4 */
    put16(&w, 32u); /* slot_width = 32 */
    put16(&w, 0u);  /* sync_mode = 0 (SHORT 1-BCLK sync) */
    put16(&w, 0u);  /* invert_sync = 0 */
    put16(&w, 1u);  /* delay = 1 */
    put16(&w, 0u);  /* reserved = 0 */
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_cfg_hw_ep_fmt(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, XAR_M_TDM, 0x08001017u, 12u);
    put32(&w, 48000u);
    put16(&w, 32u);
    put16(&w, 4u);
    put32(&w, 1u);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_cfg_frame_factor(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, XAR_M_TDM, 0x08001018u, 4u);
    put32(&w, 1u);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_cfg_gain(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token, uint16_t gain_q13) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, XAR_M_GAIN, 0x08001006u, 4u);
    put16(&w, gain_q13);
    put16(&w, 0u);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_graph_cmd(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                       uint32_t opcode, int reverse) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, opcode);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t p = w.n;
    param_hdr(&w, AR_APM_IID, 0x08001005u, 12u);
    put32(&w, 2u);
    put32(&w, reverse ? XAR_SG_DEVICE : XAR_SG_STREAM);
    put32(&w, reverse ? XAR_SG_STREAM : XAR_SG_DEVICE);
    pad8_from(&w, p);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_mem_map(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                     uint64_t dsp_addr, uint32_t bytes) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_MEM_MAP);
    put16(&w, 3u); /* pool_id = 3 (shared memory) */
    put16(&w, 1u); /* num_regions = 1 */
    put32(&w, 0u); /* property_flag */
    put32(&w, (uint32_t)dsp_addr);
    put32(&w, (uint32_t)(dsp_addr >> 32));
    put32(&w, bytes);
    return finish_gpr(&w);
}

uint32_t xar_mem_unmap(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                       uint32_t handle) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_MEM_UNMAP);
    put32(&w, handle);
    return finish_gpr(&w);
}

uint32_t xar_write(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                   uint64_t dsp_addr, uint32_t handle, uint32_t bytes) {
    W w;
    begin_gpr(&w, out, cap, port, XAR_M_EP, token, AR_OP_WRITE);
    put32(&w, (uint32_t)dsp_addr);
    put32(&w, (uint32_t)(dsp_addr >> 32));
    put32(&w, handle);
    put32(&w, bytes);
    for (unsigned i = 0; i < 7u; ++i) put32(&w, 0u);
    return finish_gpr(&w);
}

/* --- WCD9385 TX SoundWire capture graph builders (match ShengAudioReach.c byte-for-byte) --- */
#define XAR_PARAM_SG_CONFIG       0x08001001u
#define XAR_PARAM_CONT_CONFIG     0x08001000u
#define XAR_PARAM_MODULE_LIST     0x08001002u
#define XAR_PARAM_MODULE_PROP     0x08001003u
#define XAR_PARAM_MODULE_CONN     0x08001004u
#define XAR_PARAM_SG_LIST         0x08001005u
#define XAR_PROP_SG_PERF          0x0800100Eu
#define XAR_PROP_SG_DIR           0x0800100Fu
#define XAR_PROP_SG_SCENARIO      0x08001010u
#define XAR_PROP_CONT_CAPS        0x08001011u
#define XAR_PROP_CONT_POS         0x08001012u
#define XAR_PROP_CONT_STACK       0x08001013u
#define XAR_PROP_CONT_DOMAIN      0x08001014u
#define XAR_PROP_PORT_INFO        0x08001015u
#define XAR_PARAM_HW_EP_MF        0x08001017u
#define XAR_PARAM_FRAME_FACTOR    0x08001018u
#define XAR_PARAM_PCM_OUTPUT      0x08001008u
#define XAR_PARAM_CODEC_DMA_INTF  0x08001063u
#define XAR_PARAM_HW_EP_PWR_MODE  0x08001176u
#define XAR_CONTAINER_GC          0x0B001001u
#define XAR_MEDIA_PCM             0x09001000u

static uint32_t xar_param_begin(W *w, uint32_t iid, uint32_t pid) {
    const uint32_t at = w->n;
    put32(w, iid); put32(w, pid); put32(w, 0u); put32(w, 0u);
    return at;
}
static void xar_param_end(W *w, uint32_t at) {
    pad8_from(w, at);
    set32(w, at + 8u, w->n - at - PARAM_HEADER);
}

typedef struct { uint32_t module, iid, inputs, outputs; } XarMod;
typedef struct { uint32_t from, to; } XarLink;

static uint32_t xar_open_single_sg(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                                   uint32_t sg_id, const XarMod *mods, unsigned nmods,
                                   const XarLink *links, unsigned nlinks) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_GRAPH_OPEN);
    const uint32_t cmd = begin_apm(&w);
    uint32_t at = xar_param_begin(&w, AR_APM_IID, XAR_PARAM_SG_CONFIG);
    put32(&w, 1u);
    put32(&w, sg_id); put32(&w, 3u);
    put32(&w, XAR_PROP_SG_PERF); put32(&w, 4u); put32(&w, 2u);     /* PERF_LOW_LATENCY */
    put32(&w, XAR_PROP_SG_DIR); put32(&w, 4u); put32(&w, 1u);      /* DIR_TX */
    put32(&w, XAR_PROP_SG_SCENARIO); put32(&w, 4u); put32(&w, 2u); /* SCENARIO_RECORD */
    xar_param_end(&w, at);
    at = xar_param_begin(&w, AR_APM_IID, XAR_PARAM_CONT_CONFIG);
    put32(&w, 1u);
    put32(&w, sg_id); put32(&w, 4u);
    put32(&w, XAR_PROP_CONT_CAPS); put32(&w, 8u); put32(&w, 1u); put32(&w, XAR_CONTAINER_GC);
    put32(&w, XAR_PROP_CONT_POS); put32(&w, 4u); put32(&w, 4u);    /* POS_GLOBAL_DEV */
    put32(&w, XAR_PROP_CONT_STACK); put32(&w, 4u); put32(&w, 8192u);
    put32(&w, XAR_PROP_CONT_DOMAIN); put32(&w, 4u); put32(&w, 2u); /* DOMAIN_ADSP */
    xar_param_end(&w, at);
    at = xar_param_begin(&w, AR_APM_IID, XAR_PARAM_MODULE_LIST);
    put32(&w, 1u);
    put32(&w, sg_id); put32(&w, sg_id); put32(&w, nmods);
    for (unsigned i = 0; i < nmods; ++i) { put32(&w, mods[i].module); put32(&w, mods[i].iid); }
    xar_param_end(&w, at);
    at = xar_param_begin(&w, AR_APM_IID, XAR_PARAM_MODULE_PROP);
    put32(&w, nmods);
    for (unsigned i = 0; i < nmods; ++i) {
        put32(&w, mods[i].iid); put32(&w, 1u); put32(&w, XAR_PROP_PORT_INFO);
        put32(&w, 8u); put32(&w, mods[i].inputs); put32(&w, mods[i].outputs);
    }
    xar_param_end(&w, at);
    at = xar_param_begin(&w, AR_APM_IID, XAR_PARAM_MODULE_CONN);
    put32(&w, nlinks);
    for (unsigned i = 0; i < nlinks; ++i) {
        put32(&w, links[i].from); put32(&w, 1u); put32(&w, links[i].to); put32(&w, 2u);
    }
    xar_param_end(&w, at);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_open_mic_device(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    static const XarMod mods[1] = {{XAR_MOD_CODEC_DMA_SOURCE, XAR_IID_MIC_DMA, 0u, 1u}};
    return xar_open_single_sg(out, cap, port, token, XAR_SG_MIC, mods, 1u, 0, 0u);
}

uint32_t xar_open_capture_stream(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token) {
    static const XarMod mods[3] = {
        {XAR_MOD_PCM_CNV, XAR_IID_CAP_CNV, 1u, 1u},
        {XAR_MOD_PCM_ENC, XAR_IID_CAP_ENC, 1u, 1u},
        {XAR_MOD_RD_SHMEM, XAR_IID_CAP_SHMEM, 1u, 0u},
    };
    static const XarLink links[3] = {
        {XAR_IID_MIC_DMA, XAR_IID_CAP_CNV},
        {XAR_IID_CAP_CNV, XAR_IID_CAP_ENC},
        {XAR_IID_CAP_ENC, XAR_IID_CAP_SHMEM},
    };
    return xar_open_single_sg(out, cap, port, token, XAR_SG_CAPTURE, mods, 3u, links, 3u);
}

uint32_t xar_config_mic_device(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                               uint32_t rate, uint16_t bits, uint16_t channels, uint32_t channel_mask) {
    if (!rate || !bits || !channels || channels > 2u) return 0;
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    uint32_t at = xar_param_begin(&w, XAR_IID_MIC_DMA, XAR_PARAM_HW_EP_MF);
    put32(&w, rate); put16(&w, bits); put16(&w, channels); put32(&w, 1u);
    xar_param_end(&w, at);
    at = xar_param_begin(&w, XAR_IID_MIC_DMA, XAR_PARAM_FRAME_FACTOR);
    put32(&w, 1u);
    xar_param_end(&w, at);
    at = xar_param_begin(&w, XAR_IID_MIC_DMA, XAR_PARAM_CODEC_DMA_INTF);
    put32(&w, 1u); /* LPAIF_RXTX */
    put32(&w, 4u); /* CODEC_TX3 */
    put32(&w, channel_mask);
    xar_param_end(&w, at);
    at = xar_param_begin(&w, XAR_IID_MIC_DMA, XAR_PARAM_HW_EP_PWR_MODE);
    put32(&w, 0u);
    xar_param_end(&w, at);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

static void xar_pcm_output(W *w, uint32_t iid, uint16_t bits, uint16_t channels) {
    const uint32_t at = xar_param_begin(w, iid, XAR_PARAM_PCM_OUTPUT);
    put32(w, 1u); put32(w, XAR_MEDIA_PCM); put32(w, (16u + channels + 3u) & ~3u);
    put16(w, bits); put16(w, 1u); put16(w, bits); put16(w, bits - 1u);
    put16(w, 1u); put16(w, 1u /* INTERLEAVED */); put16(w, 0u); put16(w, channels);
    for (unsigned i = 0; i < channels; ++i) put8(w, i + 1u);
    xar_param_end(w, at);
}

uint32_t xar_config_capture_stream(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                                   uint32_t rate, uint16_t bits, uint16_t channels) {
    (void)rate;
    if (!bits || !channels || channels > 2u) return 0;
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = begin_apm(&w);
    xar_pcm_output(&w, XAR_IID_CAP_CNV, bits, channels);
    xar_pcm_output(&w, XAR_IID_CAP_ENC, bits, channels);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_mic_graph_cmd(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                           uint32_t opcode, uint32_t sg) {
    W w;
    begin_gpr(&w, out, cap, port, AR_APM_IID, token, opcode);
    const uint32_t cmd = begin_apm(&w);
    const uint32_t at = xar_param_begin(&w, AR_APM_IID, XAR_PARAM_SG_LIST);
    put32(&w, 1u);
    put32(&w, sg);
    xar_param_end(&w, at);
    end_apm(&w, cmd);
    return finish_gpr(&w);
}

uint32_t xar_read(uint8_t *out, uint32_t cap, uint32_t port, uint32_t token,
                  uint64_t dsp_addr, uint32_t handle, uint32_t bytes) {
    W w;
    begin_gpr(&w, out, cap, port, XAR_IID_CAP_SHMEM, token, AR_OP_READ);
    put32(&w, (uint32_t)dsp_addr);
    put32(&w, (uint32_t)(dsp_addr >> 32));
    put32(&w, handle);
    put32(&w, bytes);
    put32(&w, 0u); put32(&w, 0u); put32(&w, 0u); put32(&w, 0u);
    return finish_gpr(&w);
}

static int parse_get_cfg(ArAnswer *a) {
    if (a->payload_bytes < 4u) return ArBad;
    a->status = le32(a->payload);
    a->result_opcode = AR_OP_GET_CFG;
    uint32_t at = 4u;
    while (at < a->payload_bytes) {
        if (a->param_count == AR_MAX_PARAMS || a->payload_bytes - at < PARAM_HEADER) return ArBad;
        const uint8_t *d = a->payload + at;
        const uint32_t bytes = le32(d + 8u);
        const uint32_t remaining = a->payload_bytes - at - PARAM_HEADER;
        if (bytes > remaining || (!bytes && !le32(d + 12u))) return ArBad;
        ArParamResult *pr = &a->params[a->param_count++];
        *pr = (ArParamResult){le32(d), le32(d + 4u), bytes, le32(d + 12u), at + PARAM_HEADER};
        if (!pr->module_instance_id || !pr->param_id) return ArBad;
        at += PARAM_HEADER + bytes;
        if (at == a->payload_bytes) break;
        const uint32_t padding = align8(bytes) - bytes;
        if (padding > a->payload_bytes - at) return ArBad;
        at += padding;
    }
    if (!a->param_count && !a->status) return ArBad;
    return ArGetCfg;
}

static int parse_answer(const uint8_t *in, uint32_t length, ArAnswer *a) {
    GprPacket p;
    for (unsigned i = 0; i < sizeof *a; ++i) ((uint8_t *)a)[i] = 0;
    if (gpr_decode(in, length, &p) != GprOk || p.payload_bytes > AR_MAX_PAYLOAD) return ArBad;
    a->opcode = p.opcode; a->token = p.token; a->src_port = p.src_port;
    a->src_domain = p.src_domain; a->dst_domain = p.dst_domain; a->dst_port = p.dst_port;
    a->payload_bytes = p.payload_bytes;
    for (uint32_t i = 0; i < p.payload_bytes; ++i) a->payload[i] = p.payload[i];
    const uint8_t *d = a->payload;
    switch (p.opcode) {
    case AR_OP_GET_CFG_DONE:
        return parse_get_cfg(a);
    case GPR_OP_BASIC_RESULT:
        if (p.payload_bytes != 8u) return ArBad;
        a->result_opcode = le32(d);
        a->status = le32(d + 4u);
        return ArBasicResult;
    case AR_OP_PRM_REQUEST_DONE:
    case AR_OP_PRM_RELEASE_DONE:
        if (p.payload_bytes < 4u) return ArBad;
        a->status = le32(d + (p.payload_bytes >= 8u ? 4u : 0u));
        return ArPrmDone;
    case GPR_OP_APM_SPF_STATE:
        if (p.payload_bytes < 4u) return ArBad;
        a->status = le32(d);
        return ArFrameworkState;
    case AR_OP_MEM_MAP_DONE:
        if (p.payload_bytes < 4u) return ArBad;
        a->handle = le32(d);
        return ArMapped;
    case AR_OP_WRITE_DONE:
        if (p.payload_bytes < 16u) return ArBad;
        a->address = le32(d) | ((uint64_t)le32(d + 4u) << 32);
        a->handle = le32(d + 8u);
        a->status = le32(d + 12u);
        return ArWriteDone;
    case AR_OP_READ_DONE:
        if (p.payload_bytes < 20u) return ArBad;
        a->status = le32(d);
        a->address = le32(d + 4u) | ((uint64_t)le32(d + 8u) << 32);
        a->handle = le32(d + 12u);
        a->data_bytes = le32(d + 16u);
        a->offset = 0u;
        return ArReadDone;
    default:
        return ArUnknown;
    }
}

int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a) {
    if (!a) return ArBad;
    const int kind = parse_answer(in, length, a);
    a->kind = kind;
    return kind;
}

int ar_answer_matches(const GprCommand *c, const ArAnswer *a) {
    if (!a || a->kind <= ArUnknown || a->kind > ArGetCfg || a->payload_bytes > AR_MAX_PAYLOAD)
        return GprUnmatched;
    uint32_t opcode;
    switch (a->kind) {
    case ArBasicResult: opcode = GPR_OP_BASIC_RESULT; break;
    case ArMapped: opcode = AR_OP_MEM_MAP_DONE; break;
    case ArWriteDone: opcode = AR_OP_WRITE_DONE; break;
    case ArReadDone: opcode = AR_OP_READ_DONE; break;
    case ArFrameworkState: opcode = GPR_OP_APM_SPF_STATE; break;
    case ArGetCfg: opcode = AR_OP_GET_CFG_DONE; break;
    case ArPrmDone:
        if (a->opcode != AR_OP_PRM_REQUEST_DONE && a->opcode != AR_OP_PRM_RELEASE_DONE)
            return GprUnmatched;
        opcode = a->opcode;
        break;
    default:
        return GprUnmatched;
    }
    if (a->opcode != opcode) return GprUnmatched;
    const GprPacket p = {
        .src_domain = a->src_domain,
        .dst_domain = a->dst_domain,
        .src_port = a->src_port,
        .dst_port = a->dst_port,
        .token = a->token,
        .opcode = a->opcode,
        .payload = a->payload,
        .payload_bytes = a->payload_bytes
    };
    return gpr_command_matches(c, &p);
}
