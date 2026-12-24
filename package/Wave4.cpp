// SPDX-License-Identifier: BSD-2-Clause-Patent
// OnePlus Open PMIC GLINK. One worker owns UCSI, BC and alt-mode messages.
// Never block an ADSP callback or source power solely because XHCI started.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "ShengAdsp.h"
#include "ShengDp.h"
#include "Wave4Policy.h"
extern "C" {
uint32_t qcom_ucsi_start(uint8_t *);
uint32_t qcom_ucsi_receive(const uint8_t *, uint32_t, uint8_t *);
uint32_t qcom_ucsi_tick(uint8_t *);
uint32_t qcom_ucsi_refresh(uint8_t *);
bool qcom_ucsi_polling(void);
bool qcom_ucsi_connection(uint32_t *, uint32_t *);
void qcom_ucsi_offline(void);
bool wave4_source_safe(void);
void xueying_dp_offline(void);
}
namespace {
using namespace wave4;
struct Packet {uint32_t n; uint8_t bytes[1024];};
struct Mailbox {
    IOSimpleLock *lock;
    Packet queue[16];
    uint32_t head, count, epoch, drops;
    bool connected;
};
Mailbox box;
ShengAdspChannel *channel;
uint32_t errors, pmicFlags, lastBC;
int external = -1;
uint8_t out[1024];
void state(void *, int up) {
    IOSimpleLockLock(box.lock);
    box.head = box.count = 0;
    box.connected = up != 0;
    ++box.epoch;
    IOSimpleLockUnlock(box.lock);
}
void receive(void *, const uint8_t *p, uint32_t n) {
    if (!p || n < 12 || n > sizeof(Packet::bytes)) return;
    const unsigned id = sheng_dp_le32(p);
    if (id != charger && id != ucsi && id != alt) return;
    IOSimpleLockLock(box.lock);
    if (box.connected && box.count < 16) {
        Packet &m = box.queue[(box.head + box.count++) % 16];
        memcpy(m.bytes, p, n);
        m.n = n;
    } else ++box.drops;
    IOSimpleLockUnlock(box.lock);
}
bool sendPacket(const void *p, unsigned n) {
    if (!n) return true;
    if (n <= sizeof out && !sheng_adsp_send(channel, p, n)) return true;
    __atomic_fetch_add(&errors, 1u, __ATOMIC_RELAXED);
    return false;
}
#include "Wave4Port.h"
void worker(void *, wait_result_t) {
    Port port = {};
    unsigned enable = 1;
    PE_parse_boot_argn("otg", &enable, sizeof enable);
    port.permitted = enable == 1;
    uint32_t epoch = 0, drops = 0;
    bool up = false;
    for (;;) {
        for (unsigned i = 0; i < 16; ++i) {
            Packet m;
            IOSimpleLockLock(box.lock);
            const bool changed = epoch != box.epoch, lost = drops != box.drops;
            epoch = box.epoch;
            drops = box.drops;
            up = box.connected;
            m.n = 0;
            if (box.count) {
                const Packet &p = box.queue[box.head];
                m.n = p.n;
                memcpy(m.bytes, p.bytes, p.n);
                box.head = (box.head + 1) % 16;
                --box.count;
            }
            IOSimpleLockUnlock(box.lock);
            if (changed) {
                if (up && epoch > 1) xueying_dp_offline();
                port.reset(up, port.stopping || port.supplied || port.command == regulator);
            }
            if (lost) port.fault(QueueLost);
            if (!up || !m.n) break;
            unsigned id = sheng_dp_le32(m.bytes);
            if (id == ucsi) {
                if ((m.n == 64 || m.n == 544) && sheng_dp_le32(m.bytes + 8) == 0x11 &&
                    (sheng_dp_le32(m.bytes + 16) & (1u << 31)) &&
                    !(sheng_dp_le32(m.bytes + 16) & (3u << 29))) port.age = 0;
                if (!sendPacket(out, qcom_ucsi_receive(m.bytes, m.n, out))) port.fault(RefreshFailed);
            } else if (id == alt) sendPacket(out, sheng_dp_altmode_receive(m.bytes, m.n, out));
            else port.bc(m.bytes, m.n);
        }
        if (up) {
            if (qcom_ucsi_polling()) sendPacket(out, qcom_ucsi_tick(out));
            // Refresh while sourcing so a dropped detach cannot leave stale permission.
            if (port.supplied && ++port.age >= 50) {
                if (port.age == 50) {
                    if (!sendPacket(out, qcom_ucsi_refresh(out))) port.fault(RefreshFailed);
                }
                if (port.age >= 150) port.fault(RefreshTimeout);
            }
            port.step();
        }
        IOSleep(20);
    }
}
}
extern "C" int wave4_external_power(void) {return __atomic_load_n(&external, __ATOMIC_ACQUIRE);}
extern "C" void xueying_wave4_report(char *buf, size_t n) {
    snprintf(buf, n, "[usb pmic] flags=%x notify=%x errors=%u set=%x ack=%u/%u/%u/%x fault=%x",
        __atomic_load_n(&pmicFlags, __ATOMIC_ACQUIRE), __atomic_load_n(&lastBC, __ATOMIC_ACQUIRE),
        __atomic_load_n(&errors, __ATOMIC_RELAXED), __atomic_load_n(&lastSet, __ATOMIC_ACQUIRE),
        __atomic_load_n(&setReply[0], __ATOMIC_ACQUIRE), __atomic_load_n(&setReply[1], __ATOMIC_ACQUIRE),
        __atomic_load_n(&setReply[2], __ATOMIC_ACQUIRE), __atomic_load_n(&setReply[3], __ATOMIC_ACQUIRE),
        __atomic_load_n(&lastFault, __ATOMIC_ACQUIRE));
}
extern "C" void xueying_pmic_start(void) {
    box.lock = IOSimpleLockAlloc();
    if (!box.lock) return;
    const ShengAdspClient client = {state, receive};
    channel = sheng_adsp_channel("PMIC_RTR_ADSP_APPS", 1024, 4, 0, &client, nullptr);
    thread_t t = nullptr;
    if (channel && kernel_thread_start(worker, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    else __atomic_fetch_add(&errors, 1u, __ATOMIC_RELAXED);
}
