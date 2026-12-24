// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared PMIC state machine. Include inside the transport namespace.
#pragma once
// The Open charger SET response is a completion, not a property read.
// Keep the latest response and the last failure visible after the command ends.
static uint32_t setReply[4], lastFault, lastSet;
enum PortFailure : unsigned { SendFailed=1, QueueLost, SetRejected, SetTimeout, RefreshFailed, RefreshTimeout };
struct Port {
    bool permitted, subscribed, armed, requested, supplied, blocked, stopping;
    unsigned wait, command, attempts, age, check, notifyWait;
    bool target, guardOff, retriedOnAttach;
    unsigned retryDelay, armFailures;
    void reset(bool up, bool uncertain) {
        const bool enable = permitted;
        *this = {};
        permitted = enable;
        stopping = uncertain;
        guardOff = uncertain;
        __atomic_store_n(&external, -1, __ATOMIC_RELEASE);
        qcom_ucsi_offline();
        if (!up) xueying_dp_offline();
        __atomic_store_n(&pmicFlags, 0u, __ATOMIC_RELEASE);
        if (!up) return;
        sendPacket(out, qcom_ucsi_start(out));
        sendPacket(out, sheng_dp_altmode_start(out));
        const uint32_t subscribe[] = {charger, 2, 4, 0, 0, 0, 0};
        sendPacket(subscribe, sizeof subscribe);
    }
    void set(unsigned prop, bool on) {
        Request req = usbProperty(true, prop, on);
        command = prop;
        __atomic_store_n(&lastSet, (prop << 8) | (unsigned)on, __ATOMIC_RELEASE);
        target = on;
        wait = 50;
        ++attempts;
        if (!sendPacket(&req, sizeof req) && on) fault(SendFailed);
    }
    void stopSupply() {
        // If ON is still in flight, its late zero-valued ACK is ambiguous.
        // Send OFF immediately and require a second OFF transaction in that case.
        if (command == regulator && target) guardOff = true;
        stopping = true;
        requested = false;
        attempts = wait = command = 0;
    }
    void fault(unsigned why) {
        __atomic_store_n(&lastFault, (command << 8) | why, __ATOMIC_RELEASE);
        __atomic_fetch_add(&errors, 1u, __ATOMIC_RELAXED);
        if (command == apEnable && !stopping && !supplied &&
            (why == SendFailed || why == SetRejected || why == SetTimeout)) {
            command = wait = attempts = 0;
            if (++armFailures < 3) {
                retryDelay = 25 * armFailures; // 500 ms, then 1 s
                return;
            }
        }
        if (supplied || command == regulator) stopSupply();
        blocked = true;
        requested = false;
        wait = command = 0;
        attempts = 0;
    }
    void bc(const uint8_t *p, unsigned n) {
        if (n < 12) return;
        unsigned op = sheng_dp_le32(p + 8);
        if (op == 4 && (n == 12 || (n == 16 && !sheng_dp_le32(p + 12)))) {subscribed = true; return;}
        if (op == 7 && n >= 16) {
            unsigned event = sheng_dp_le32(p + 12);
            __atomic_store_n(&lastBC, event, __ATOMIC_RELEASE);
            // An attach can arrive long after the initial AP setup timed out.
            // Retry setup once per physical cycle, never retry a failed boost.
            if (event == 0x50 && blocked && !armed && !stopping && !command &&
                armFailures >= 3 && !retriedOnAttach) {
                retriedOnAttach = true;
                blocked = false;
                armFailures = retryDelay = 0;
            }
            if (event == 0x50 && !blocked && !stopping) {requested = true; notifyWait = 250;}
            if (event == 0x51) {
                retriedOnAttach = false;
                requested = false;
                if (!stopping && (supplied || (command == regulator && target))) stopSupply();
                if (!stopping && !command) {
                    blocked = false;
                    armFailures = retryDelay = 0;
                }
            }
            return;
        }
        if (op != 0x33 || !command || sheng_dp_le32(p + 4) != 1) return;
        const unsigned prop = n == 24 ? sheng_dp_le32(p + 12) : 0;
        const unsigned value = n == 24 ? sheng_dp_le32(p + 16) : 0;
        const unsigned rc = n == 24 ? sheng_dp_le32(p + 20) : 0;
        __atomic_store_n(&setReply[0], n, __ATOMIC_RELEASE);
        __atomic_store_n(&setReply[1], prop, __ATOMIC_RELEASE);
        __atomic_store_n(&setReply[2], value, __ATOMIC_RELEASE);
        __atomic_store_n(&setReply[3], rc, __ATOMIC_RELEASE);
        // Only one BC SET can be pending. Accept an empty AP success tuple or
        // a matching property. Do not infer success from an unrelated reply.
        if (n != 24 || (prop != command && !(command == apEnable && !prop && !value && !rc))) return;
        if (rc || value > (unsigned)target) {
            if (target) fault(SetRejected);
            else __atomic_store_n(&lastFault, (command << 8) | SetRejected, __ATOMIC_RELEASE);
            return;
        }
        if (command == apEnable) {
            armed = target;
            armFailures = retryDelay = 0;
        }
        if (command == regulator) {
            if (!target && guardOff) {
                guardOff = false;
                wait = command = 0;
                return;
            }
            supplied = target;
            stopping = false;
            age = check = 0;
        }
        wait = command = attempts = 0;
    }
    void step() {
        uint32_t gen = 0, status = 0;
        const bool valid = qcom_ucsi_connection(&gen, &status);
        const bool connected = valid && (status & (1u << 19));
        __atomic_store_n(&external, valid ? (connected && !(status & (1u << 20))) : -1, __ATOMIC_RELEASE);
        if (requested && notifyWait && !--notifyWait && !supplied) requested = false;
        const bool want = permitted && subscribed && armed && !blocked &&
                          allowBoost(requested, wave4_source_safe(), valid, status);
        if (!want && !stopping && (supplied || (command == regulator && target))) stopSupply();
        if (retryDelay) --retryDelay;
        if (wait && !--wait) {
            if (target) fault(SetTimeout);
            else {
                __atomic_store_n(&lastFault, (command << 8) | SetTimeout, __ATOMIC_RELEASE);
                command = 0;
            }
        }
        if (!command) {
            if (stopping) {
                if (attempts < 3 || ++check >= 250) {check = 0; set(regulator, false);}
            } else if (permitted && subscribed && !armed && !blocked && !retryDelay) set(apEnable, true);
            else if (want && !blocked && !supplied) set(regulator, true);
        }
        __atomic_store_n(&pmicFlags, (unsigned)subscribed | (armed << 1) | (requested << 2) |
            (supplied << 3) | (stopping << 4) | (blocked << 5) | (wave4_source_safe() << 6) |
            (command << 8), __ATOMIC_RELEASE);
    }
};
