// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared PMIC state machine. Include inside the transport namespace.
#pragma once
struct Port {
    bool permitted, subscribed, armed, requested, supplied, blocked, stopping;
    unsigned wait, command, attempts, age, check, notifyWait;
    bool target;
    void reset(bool up, bool uncertain) {
        const bool enable = permitted;
        *this = {};
        permitted = enable;
        stopping = uncertain;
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
        target = on;
        wait = 50;
        ++attempts;
        if (!sendPacket(&req, sizeof req) && on) fault();
    }
    void fault() {
        if (supplied || command == regulator) stopping = true;
        blocked = true;
        requested = false;
        wait = command = 0;
        attempts = 0;
        __atomic_fetch_add(&errors, 1u, __ATOMIC_RELAXED);
    }
    void bc(const uint8_t *p, unsigned n) {
        unsigned op = sheng_dp_le32(p + 8);
        if (op == 4 && n >= 12 && n <= 16 && (n == 12 || !sheng_dp_le32(p + 12))) {subscribed = true; return;}
        if (op == 7 && n >= 16) {
            unsigned event = sheng_dp_le32(p + 12);
            __atomic_store_n(&lastBC, event, __ATOMIC_RELEASE);
            if (event == 0x50 && !blocked && !stopping) {requested = true; notifyWait = 250;}
            if (event == 0x51) {
                requested = false;
                if (supplied || (command == regulator && target)) {
                    stopping = true;
                    wait = command = attempts = 0;
                }
                if (!stopping && armed) blocked = false;
            }
            return;
        }
        if (op != 0x33 || n != 24 || !command || sheng_dp_le32(p + 12) != command) return;
        // A late ON reply cannot count as OFF. Retry OFF on error or timeout.
        if (sheng_dp_le32(p + 20) || sheng_dp_le32(p + 16) != (unsigned)target) {
            if (target) fault();
            return;
        }
        if (command == apEnable) armed = target;
        if (command == regulator) {supplied = target; stopping = false; age = check = 0;}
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
        if (!want && (supplied || (command == regulator && target))) {
            if (!stopping) {stopping = true; attempts = wait = command = 0;}
            requested = false;
        }
        if (wait && !--wait) {
            if (target) fault();
            else command = 0;
        }
        if (!command) {
            if (stopping) {
                if (attempts < 3 || ++check >= 250) {check = 0; set(regulator, false);}
            } else if (permitted && subscribed && !armed && !blocked) set(apEnable, true);
            else if (want && !blocked && !supplied) set(regulator, true);
        }
        __atomic_store_n(&pmicFlags, (unsigned)subscribed | (armed << 1) | (requested << 2) |
            (supplied << 3) | (stopping << 4) | (blocked << 5) | (wave4_source_safe() << 6) |
            (command << 8), __ATOMIC_RELEASE);
    }
};
