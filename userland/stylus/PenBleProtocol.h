// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace pen {
// Bluetooth SIG Assigned Numbers, Device Information / Firmware Revision String.
constexpr char dis[] = "180A", revision[] = "2A26";
// OxygenOS 17 IPeManager.apk, OPPO Interface Com (#245 §2).
constexpr char service[] = "18092DBC-2A69-11EC-8D3D-0242AC130003";
constexpr char command[] = "18093046-2A69-11EC-8D3D-0242AC130003";
// #245 §2, IPeManager OPPO Interface Com firmware query and 120 Hz sync.
constexpr uint8_t query[] = {0x2c, 0x06, 0x01, 0x05};
constexpr uint8_t sync120[] = {0x2c, 0x90, 0x01, 0x01, 0x01};
// #245 §2, IPeManager OPPO Interface Com Hall commands.
constexpr uint8_t undock[] = {0x2c, 0x39, 0x01, 0x01};
constexpr uint8_t dock[] = {0x2c, 0x38, 0x01, 0x01};

// Bluetooth Core 5.4 Vol 3 Part C Appendix A: scan_fast_period recommends
// 30.72 s minimum for user-initiated scanning. Use one such window for pair.
constexpr int64_t kDiscoveryTimeoutMs = 30720;
// Bluetooth Core Vol 3 Part F §3.3.3: ATT transactions time out at 30 s.
// This agent uses the same budget for a separate, unacknowledged
// firmware notification. ATT itself imposes no deadline on this reply.
constexpr int64_t kAttTimeoutMs = 30000;

// OPD2413 Pencil Pro captures lack the service UUID until GATT discovery.
// These prefixes only select candidates during explicit pairing.
inline bool isCandidate(const char *name, bool hasVendorService) {
    if (hasVendorService || !name) return hasVendorService;
    constexpr const char *prefixes[] = {"oneplus pencil", "oneplus stylo", "oppo pencil", "oppo stylo"};
    for (auto prefix : prefixes) {
        auto p = reinterpret_cast<const unsigned char *>(name);
        while (*prefix && tolower(*p) == *prefix) { ++p; ++prefix; }
        if (!*prefix) return true;
    }
    return false;
}

using Version = char[sizeof("0000.00.00.00")];
inline bool decode(const uint8_t *data, size_t size, Version &out) {
    // #245 §2, OPPO Interface Com returns five octets after the query header.
    if (!data || size != sizeof(query) + 5 || memcmp(data, query, sizeof(query))) return false;
    auto b = data + sizeof(query);
    snprintf(out, sizeof(out), "%02X%02X.%02X.%02X.%02X", b[0], b[1], b[2], b[3], b[4]);
    return true;
}

inline unsigned type(const char *fw) {
    if (!fw) return 0;
    // OxygenOS 17 IPeManager.apk writePencilEnableNodeByFwVersion, StylusHid.h:305-311.
    static constexpr struct { const char *prefix; unsigned value; } types[] = {
        {"4857", 1}, {"4D45.03", 3}, {"4D45.04", 5}, {"4D45.05", 6}, {"4D45", 2}, {"5357.01", 4}
    };
    for (auto &entry : types)
        if (!strncmp(fw, entry.prefix, strlen(entry.prefix))) return entry.value;
    return 0;
}

enum class Action { Connect, Disconnect, Subscribe, Read, Query, WaitReply, PersistBinding,
                    Enable, Disable, Sync, Dock, Undock };

class PenBleMachine {
    enum Phase { Idle, Connecting, Discovering, Subscribing, Reading, Querying, Waiting,
                 Ready, Syncing, Docking, Undocking };
    Phase phase = Idle;
    bool pairingActive = false, bound = false, hasDis = false, ownedPenType = false;
    bool hallKnown = false, attached = false;
    unsigned mapped = 0;
    uint64_t activeToken = 0;

    void release() {
        if (ownedPenType) emit(Action::Disable);
        ownedPenType = false;
    }
    void start() {
        ++activeToken;
        mapped = 0;
        phase = Connecting;
        emit(Action::Connect);
    }
    void apply() {
        if (!hallKnown || phase != Ready) return;
        if (attached) {
            release();
            phase = Docking;
            emit(Action::Dock);
        } else {
            ownedPenType = emit(Action::Enable, mapped);
            phase = Syncing;
            emit(Action::Sync);
        }
    }
    void verified() {
        if (!mapped) return stop();
        if (!bound) emit(Action::PersistBinding);
        bound = true;
        phase = Ready;
        apply();
    }
protected:
    ~PenBleMachine() = default;
    virtual bool emit(Action action, unsigned value = 0) = 0;
public:
    uint64_t token() const { return activeToken; }
    void stop() {
        pairingActive = false;
        if (phase == Idle) return;
        phase = Idle;
        release();
        emit(Action::Disconnect);
    }
    void begin(bool known) {
        stop();
        bound = known;
        pairingActive = !known;
        if (known) start();
        else ++activeToken;
    }
    bool endDiscovery(uint64_t t) {
        if (t != activeToken || !pairingActive) return false;
        pairingActive = false;
        return true;
    }
    bool onConnectFailed(uint64_t t) {
        if (t != activeToken || phase != Connecting) return false;
        phase = Idle;
        return true;
    }
    void onTimeout(uint64_t t) {
        if (t == activeToken && phase == Waiting) stop();
    }
    void candidate() {
        if (!pairingActive) return;
        pairingActive = false;
        start();
    }
    void onConnected(uint64_t t) {
        if (t == activeToken && phase == Connecting) phase = Discovering;
    }
    void onServicesDiscovered(uint64_t t, bool vendor, bool firmware) {
        if (t != activeToken || phase != Discovering) return;
        if (!vendor) return stop();
        hasDis = firmware;
        phase = Subscribing;
        emit(Action::Subscribe);
    }
    // Bluetooth Core Vol 3 Part F §3.3.2/§3.3.3: wait for ATT completion.
    // CoreBluetooth owns the 30 s transaction timeout. Never advance on a timer.
    void onNotifyEnabled(uint64_t t, bool ok) {
        if (t != activeToken || phase != Subscribing) return;
        if (!ok) return stop();
        phase = hasDis ? Reading : Querying;
        emit(hasDis ? Action::Read : Action::Query);
    }
    void onFwRevision(uint64_t t, const char *fw) {
        if (t != activeToken || phase != Reading) return;
        mapped = type(fw);
        verified();
    }
    void onNotifyValue(uint64_t t, const uint8_t *data, size_t n) {
        if (t != activeToken || (phase != Querying && phase != Waiting) || mapped) return;
        Version fw;
        if (!decode(data, n, fw) || !(mapped = type(fw))) return stop();
        if (phase == Waiting) verified();
    }
    void onWritten(uint64_t t, bool ok) {
        if (t != activeToken || phase == Idle) return;
        if (!ok) return stop();
        if (phase == Querying) {
            phase = Waiting;
            if (mapped) verified();
            else emit(Action::WaitReply);
        } else if (phase == Syncing && !attached) {
            phase = Undocking;
            emit(Action::Undock);
        } else if (phase == Syncing || phase == Docking || phase == Undocking) {
            bool changed = (phase == Docking) != attached;
            phase = Ready;
            if (changed) apply();
        }
    }
    void hall(bool docked) {
        if (hallKnown && attached == docked) return;
        hallKnown = true;
        attached = docked;
        apply();
    }
    void onDisconnected(uint64_t t) {
        if (t != activeToken || phase == Idle) return;
        bool reconnect = bound && phase >= Ready;
        phase = Idle;
        release();
        if (reconnect) start();
    }
};
} // namespace pen
