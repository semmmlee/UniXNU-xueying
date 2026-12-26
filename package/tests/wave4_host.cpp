// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../Wave4Policy.h"
#include "../ButtonChord.h"
#include "../ThermalOpen.h"
#include "../XueyingAudio.h"
#include "../XueyingTfa9873.h"
#include "../XueyingAudioReach.h"
#include "../ShengDpCore.h"
#include "../../drivers/QcomDwc3/QcomUcsi.h"

namespace {
using namespace wave4;
uint32_t errors, pmicFlags, lastBC, status;
int external;
bool valid, safe = true;
uint8_t out[1024];
Request sent;
bool sendPacket(const void *p, unsigned n) {
    if (n == sizeof sent) memcpy(&sent, p, n);
    return true;
}
bool wave4_source_safe() {return safe;}
void qcom_ucsi_offline() {valid = false;}
void xueying_dp_offline() {}
unsigned qcom_ucsi_start(uint8_t *) {return 12;}
unsigned sheng_dp_altmode_start(uint8_t *) {return 24;}
bool qcom_ucsi_connection(uint32_t *gen, uint32_t *s) {*gen = 1; *s = status; return valid;}
#include "../Wave4Port.h"
void message(Port &p, uint32_t op, uint32_t prop, uint32_t val = 0, uint32_t rc = 0) {
    uint32_t data[] = {charger, op == 7 ? 2u : 1u, op, prop, val, rc};
    p.bc(reinterpret_cast<uint8_t *>(data), op == 4 ? 12 : op == 7 ? 16 : sizeof data);
}
constexpr uint32_t host = 2u << 29 | 7u << 19;
Port connect() {
    Port p = {};
    p.permitted = true;
    p.reset(true, false);
    message(p, 4, 0);
    p.step();
    assert(sent.property == 17 && sent.value == 1 && sent.opcode == 0x33);
    message(p, 0x33, 17, 1);
    valid = true;
    status = host;
    p.step();
    assert(!p.command && !p.supplied);
    message(p, 7, 0x50);
    p.step();
    assert(p.command == 24 && sent.value == 1 && !p.supplied);
    return p;
}
void openPort() {
    assert(fsaPinAvailable(0) && fsaPinAvailable(fsaPinActive));
    assert(!fsaPinAvailable(1u << 9) && !fsaPinAvailable(2u << 2));
    assert(fsaXoClock(0) && fsaXoClock(1));
    assert(!fsaXoClock(3) && !fsaXoClock(0x101) && !fsaXoClock(0x2001));
    const unsigned mouse = 0x40390000u, display = 0x404b0000u;
    assert(sourcePort(mouse) && !sourcePort(display));
    Port p = {};
    p.permitted = true;
    p.reset(true, false);
    valid = safe = true;
    status = display;
    message(p, 4, 0);
    p.step();
    message(p, 0x33, regulator, 0); // wrong property
    assert(!p.armed && p.command == apEnable);
    message(p, 0x33, apEnable, 0); // completion without value echo
    assert(p.armed && !p.blocked && !p.supplied);
    message(p, 7, 0x50);
    p.step();
    assert(!p.command && !p.supplied); // incoming power from the monitor
    message(p, 7, 0x51);
    status = mouse;
    p.step();
    assert(!p.command);
    message(p, 7, 0x50);
    p.step();
    assert(p.command == regulator && sent.value == 1);
    message(p, 0x33, regulator, 0);
    assert(p.supplied);
    message(p, 7, 0x51);
    p.step();
    assert(!sent.value && p.stopping);
    message(p, 0x33, regulator, 0);
    assert(!p.supplied && !p.stopping);

    // No reply at startup. Retries stop, then one fresh attach can rearm.
    p.reset(true, false);
    message(p, 4, 0);
    for (unsigned i = 0; i < 300; ++i) p.step();
    assert(p.armFailures == 3 && p.blocked && !p.command && !p.supplied);
    assert(lastFault == ((apEnable << 8) | SetTimeout));
    valid = true;
    status = mouse;
    message(p, 7, 0x50);
    p.step();
    assert(p.command == apEnable && !p.supplied);
    message(p, 0x33, apEnable, 0, 1);
    assert(!p.armed && p.retryDelay);
    for (unsigned i = 0; i < 25; ++i) p.step();
    assert(p.command == apEnable);
    message(p, 0x33, 0, 0);
    p.step();
    assert(p.armed && p.command == regulator && !p.supplied);
    message(p, 7, 0x51);
    p.step();
    assert(p.stopping && p.guardOff && !sent.value);
    message(p, 0x33, regulator, 0); // late zero-valued ON response
    assert(p.stopping && !p.supplied);
    p.step();
    assert(p.command == regulator && !sent.value);
    message(p, 0x33, regulator, 0);
    assert(!p.stopping && !p.supplied && !p.requested);
    p.reset(true, false);
    message(p, 4, 0);
    p.step();
    p.fault(QueueLost);
    message(p, 7, 0x50);
    p.step();
    assert(p.blocked && !p.command && !p.supplied);
}
void protocol() {
    QcomUcsi u = {};
    uint8_t buf[48] = {};
    assert(ucsi_start(&u, out) == 12);
    u.buffer_bytes = sizeof buf;
    auto reply = [&](uint32_t cci) {
        ucsi_put32(buf + kUcsiOffCci, cci);
        return ucsi_advance(&u, out, buf);
    };
    assert(reply(0) == 64 && u.state == kUcsiResetting);
    reply(kUcsiCciResetComplete);
    reply(kUcsiCciCommandComplete);
    reply(kUcsiCciAckComplete);
    assert(u.state == kUcsiAskStatus);
    ucsi_put32(buf + kUcsiOffMessageIn, host);
    reply(kUcsiCciCommandComplete);
    reply(kUcsiCciAckComplete);
    assert(u.connected && u.usb && u.status_valid && u.partner == kUcsiPartnerUfp);
    reply(2);
    ucsi_put32(buf + kUcsiOffMessageIn, 0);
    reply(kUcsiCciCommandComplete);
    reply(kUcsiCciAckComplete);
    reply(kUcsiCciAckComplete);
    assert(!u.connected && u.state == kUcsiReady);
}
}
int main() {
    for (unsigned first = 4; first <= 8; first += 4) {
        XueyingChord keys;
        assert(keys.apply(first) == first);
        assert(keys.apply(12) == 16 && keys.apply(12) == 0);
        assert(keys.apply(first) == 0 && keys.apply(12) == 0);
        assert(keys.apply(0) == 0 && keys.apply(14) == 14);
        assert(keys.apply(0) == 0 && keys.apply(12) == 16);
        assert(keys.apply(2) == 2 && keys.apply(0) == 0);
    }
    for (unsigned i = 1; i <= 4; ++i) {
        const auto key = OpenShortcut::report(i);
        assert(key.mods == (i == 4 ? 0 : 12));
        assert(key.key == (i == 2 ? 62 : 0));
    }
    puts("PASS Open volume chord and release");
    OpenCooling c;
    assert(c.cpuKHz() == 2803200u && c.cpuKHz(0) == 2016000u && c.cpuKHz(1) == 2803200u && c.cpuKHz(2) == 3187200u);
    for (unsigned i = 1; i <= 8; ++i) assert(c.gpuLevel(i) == i);
    c.update(84999, true);
    assert(!c.tier && c.cpuKHz() == 2803200u && c.cpuKHz(0) == 2016000u && c.cpuKHz(2) == 3187200u && c.gpuLevel(8) == 8);
    c.update(85000, true);
    assert(c.tier == 1 && c.cpuKHz() == 2476800u && c.cpuKHz(0) == 1785600u && c.cpuKHz(1) == 2476800u && c.cpuKHz(2) == 2803200u);
    for (unsigned i = 1; i <= 8; ++i) assert(c.gpuLevel(i) == (i < 6u ? i : 6u));
    c.update(79000, true);
    assert(c.tier == 1);
    c.update(78999, true);
    assert(!c.tier && c.cpuKHz() == 2803200u && c.cpuKHz(0) == 2016000u && c.cpuKHz(2) == 3187200u && c.gpuLevel(8) == 8);
    c.update(90999, true);
    assert(c.tier == 1 && c.gpuLevel(8) == 6);
    c.update(91000, true);
    assert(c.tier == 2 && c.cpuKHz() == 2054400u && c.cpuKHz(0) == 1555200u && c.cpuKHz(1) == 2054400u && c.cpuKHz(2) == 2323200u);
    for (unsigned i = 1; i <= 8; ++i) assert(c.gpuLevel(i) == (i < 4u ? i : 4u));
    c.update(85000, true);
    assert(c.tier == 2);
    c.update(84999, true);
    assert(c.tier == 1 && c.cpuKHz() == 2476800u && c.cpuKHz(2) == 2803200u && c.gpuLevel(8) == 6);
    c.update(91000, true);
    assert(c.tier == 2);
    c.update(95999, true);
    assert(c.tier == 2 && c.cpuKHz() == 2054400u && c.gpuLevel(8) == 4);
    c.update(96000, true);
    assert(c.tier == 3 && c.cpuKHz() == 1555200u && c.cpuKHz(0) == 1555200u && c.cpuKHz(1) == 1555200u && c.cpuKHz(2) == 1555200u);
    for (unsigned i = 1; i <= 8; ++i) assert(c.gpuLevel(i) == (i < 2u ? i : 2u));
    c.update(90000, true);
    assert(c.tier == 3 && c.cpuKHz() == 1555200u && c.gpuLevel(8) == 2);
    c.update(89999, true);
    assert(c.tier == 2 && c.cpuKHz() == 2054400u && c.gpuLevel(8) == 4);
    c.update(85000, true);
    assert(c.tier == 2);
    c.update(84999, true);
    assert(c.tier == 1 && c.cpuKHz() == 2476800u && c.cpuKHz(2) == 2803200u && c.gpuLevel(8) == 6);
    c.update(79000, true);
    assert(c.tier == 1);
    c.update(78999, true);
    assert(!c.tier && c.cpuKHz() == 2803200u && c.cpuKHz(0) == 2016000u && c.cpuKHz(2) == 3187200u && c.gpuLevel(8) == 8);
    c.update(0, false);
    assert(c.tier == 2 && c.cpuKHz() == 2054400u && c.cpuKHz(0) == 1555200u && c.cpuKHz(2) == 2323200u && c.gpuLevel(8) == 4 && c.gpuLevel(1) == 1);
    for (int mc = 25000; mc <= 110000; mc += 100) {
        c.update(mc, true);
        const unsigned cpu[4] = {2803200u, 2476800u, 2054400u, 1555200u};
        const unsigned d0[4] = {2016000u, 1785600u, 1555200u, 1555200u};
        const unsigned d1[4] = {2803200u, 2476800u, 2054400u, 1555200u};
        const unsigned d2[4] = {3187200u, 2803200u, 2323200u, 1555200u};
        const unsigned gpu[4] = {8u, 6u, 4u, 2u};
        assert(c.cpuKHz() == cpu[c.tier]);
        assert(c.cpuKHz(0) == d0[c.tier] && c.cpuKHz(1) == d1[c.tier] && c.cpuKHz(2) == d2[c.tier]);
        for (unsigned i = 1; i <= 8; ++i) {
            assert(c.gpuLevel(i) <= i && c.gpuLevel(i) <= 8 && c.gpuLevel(i) >= 1);
            assert(c.gpuLevel(i) == (i < gpu[c.tier] ? i : gpu[c.tier]));
        }
    }
    puts("PASS Open thermal ceilings, hysteresis and stale sensors");
    protocol();
    openPort();
    xueying_audio::Period pcm = {};
    int32_t stereo[192] = {INT32_MIN, INT32_MAX};
    stereo[96] = 45;
    stereo[97] = -35;
    xueying_audio::pack(pcm, stereo, false);
    assert(pcm.samples[0][2][0] == INT32_MAX);
    assert(pcm.samples[1][0][0] == 45 && pcm.samples[1][1][0] == -35);
    assert(pcm.samples[1][2][0] == -45 && !pcm.samples[1][3][0]);
    xueying_audio::pack(pcm, stereo, true);
    for (auto &block : pcm.samples)
        for (auto &slot : block)
            for (auto v : slot) assert(!v);
    {
        xueying_audio::DspState dsp = {};
        dsp.fadeInRem = xueying_audio::periodFrames;
        int16_t ring[192];
        for (unsigned i = 0; i < 96; ++i) { ring[2 * i] = 16000; ring[2 * i + 1] = -16000; }
        xueying_audio::processS16ToPeriod(dsp, pcm, ring, 96, 0, false);
        assert(pcm.samples[0][0][0] == 0 && pcm.samples[0][1][0] == 0);
        assert(pcm.samples[1][0][47] == -pcm.samples[1][2][47]);
        assert(pcm.samples[1][3][47] == 0);
        assert(xueying_audio::softLimit(0x5C000000LL) == 0x5C000000);
        assert(xueying_audio::softLimit(0x7fffffffLL) <= 0x6E000000);
        assert(xueying_audio::softLimit(-0x7fffffffLL) >= -0x6E000000);
        xueying_audio::fillFadeOutPeriod(dsp, pcm);
        assert(pcm.samples[1][0][47] == 0 && pcm.samples[1][1][47] == 0);
        assert(dsp.lastOut[0] == 0 && dsp.lastOut[1] == 0);
        assert(tfa9873_be16_decode(0x730Bu) == 0x0B73u);
        uint8_t enc[3] = {};
        tfa9873_be16_encode(0x20u, 0x40C7u, enc);
        assert(enc[0] == 0x20u && enc[1] == 0x40u && enc[2] == 0xC7u);
        assert(tfa9873_is_pwdn(0x0000u) && !tfa9873_is_pwdn(0x0048u));
        assert(tfa9873_is_locked(0x0040u, 0x6040u, 0x0048u));
        assert(!tfa9873_needs_reinit(0x0040u, 0x40C7u, 0x047Cu, 0x1183u));
        assert(tfa9873_needs_reinit(0x0041u, 0x40C7u, 0x047Cu, 0x1183u));
        uint8_t pkt[GPR_MAX_PACKET] = {};
        assert(xar_open_tdm_graph(pkt, sizeof pkt, 0x2001u, 1u) == 520u);
        assert(xar_cfg_tdm_intf(pkt, sizeof pkt, 0x2001u, 2u) > GPR_HEADER_BYTES);
        assert(xar_prm_clock_req(pkt, sizeof pkt, 0x2001u, 3u, XAR_CLK_SEC_TDM_I, XAR_TDM_BCLK_HZ, 1u, 0u) > GPR_HEADER_BYTES);
        assert(xar_write(pkt, sizeof pkt, 0x2001u, 4u, 0x1d0000000ULL, 0x1234u, 1536u) == 68u);
        assert(xar_open_mic_device(pkt, sizeof pkt, 0x2001u, 5u) > GPR_HEADER_BYTES);
        assert(xar_config_mic_device(pkt, sizeof pkt, 0x2001u, 6u, 48000u, 16u, 1u, 1u) > GPR_HEADER_BYTES);
        assert(xar_open_capture_stream(pkt, sizeof pkt, 0x2001u, 7u) > GPR_HEADER_BYTES);
        assert(xar_config_capture_stream(pkt, sizeof pkt, 0x2001u, 8u, 48000u, 16u, 1u) > GPR_HEADER_BYTES);
        assert(xar_mic_graph_cmd(pkt, sizeof pkt, 0x2001u, 9u, AR_OP_GRAPH_START, XAR_SG_MIC) > GPR_HEADER_BYTES);
        assert(xar_read(pkt, sizeof pkt, 0x2001u, 10u, 0x1d0008000ULL, 0x1234u, 960u) == 56u);
    }
    assert(weighted(0,100) == 31 && weighted(100,0) == 69 && weighted(83,83) == 83);
    assert(tempCentiC(3072) == 3410 && tempCentiC(2731) == 0);
    Cell ga = {80, 4100, 3031, -500, 1900, 2400};
    Cell gb = {60, 3900, 3051, -300, 1400, 2350};
    assert(combinedSoc(ga, true, gb, true) == weighted(80, 60));
    assert(combinedSoc(ga, true, gb, false) == 80);
    assert(combinedSoc(ga, false, gb, true) == 60);
    assert(combinedMv(ga, true, gb, true) == weighted(4100, 3900));
    assert(combinedMv(ga, true, gb, false) == 4100);
    assert(combinedMv(ga, false, gb, true) == 3900);
    unsigned remMah = 0, fullMah = 0;
    combinedMah(ga, true, gb, true, 74, remMah, fullMah);
    assert(remMah == 3300 && fullMah == 4750);
    combinedMah(ga, true, gb, false, 80, remMah, fullMah);
    assert(fullMah == kDesignMah && remMah == (kDesignMah * 80u + 50u) / 100u);
    Cell gc = {99, 4300, 3000, 100, 2500, 2400};
    Cell gd = {99, 4300, 3000, 100, 2500, 2400};
    combinedMah(gc, true, gd, true, 99, remMah, fullMah);
    assert(fullMah == 4800 && remMah == 4800);
    assert(estimateTimeMinutes(true, 2400, 4800, 1200) == 120);
    assert(estimateTimeMinutes(false, 2400, 4800, -1200) == 120);
    assert(estimateTimeMinutes(true, 2400, 4800, 10) == 0xffff);
    assert(estimateTimeMinutes(false, 2400, 4800, -10) == 0xffff);
    Cell a = {16, 3800, 3000, -300};
    assert(a.canSource());
    a.soc = 15;
    assert(!a.canSource());
    a.soc = 101;
    assert(!a.valid());
    a = {70, 3300, 3000, -300};
    assert(!a.canSource());
    a = {70, 4100, 3200, -300};
    assert(!a.canSource());
    for (unsigned bits = 0; bits < 64; ++bits) {
        unsigned s = ((bits >> 3) << 29) | ((bits & 7) << 19);
        assert(sourcePort(s) == (bits == 23 || bits == 39));
        assert(!allowBoost(false, true, true, s));
        assert(!allowBoost(true, false, true, s));
        assert(!allowBoost(true, true, false, s));
    }
    for (int cause = 0; cause < 5; ++cause) {
        Port p = connect();
        message(p, 0x33, 24, 1);
        assert(p.supplied);
        if (!cause) message(p, 7, 0x51);
        if (cause == 1) safe = false;
        if (cause == 2) status = 0;
        if (cause == 3) status &= ~(1u << 20);
        if (cause == 4) valid = false;
        p.step();
        assert(p.stopping && sent.property == 24 && !sent.value);
        message(p, 0x33, 24, 1);
        assert(p.stopping);
        message(p, 0x33, 24, 0);
        assert(!p.supplied && !p.stopping);
        safe = true;
    }
    Port p = connect();
    for (int i = 0; i < 51; ++i) p.step();
    assert(p.blocked && p.stopping && sent.property == 24 && !sent.value);
    p = connect();
    p.reset(false, true);
    p.reset(true, p.stopping);
    p.step();
    assert(!sent.value && sent.property == 24);
    p = connect();
    message(p, 0x33, 24, 1, 1);
    p.step();
    assert(p.blocked && p.stopping && !sent.value);
    puts("PASS Open PMIC retries, USB-C roles, detach during boost, I2C hub2 pin and clock guards");
    puts("PASS Wave 4 PCM packing, dual gauges, UCSI, PMIC notifications, detach, stale data and errors");
}
