// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PenBleProtocol.h"
#include <assert.h>
#include <vector>

using namespace pen;
using A = Action;
struct Test final : PenBleMachine {
    std::vector<A> events;
    bool manual = false;
    bool emit(A a, unsigned v) override {
        if (a == A::Enable) {
            assert(v == 3);
            if (manual) return false;
        }
        events.push_back(a);
        return true;
    }
    void expect(std::initializer_list<A> wanted) {
        assert(events == std::vector<A>(wanted));
        events.clear();
    }
    uint64_t discover(bool known = false) {
        begin(known);
        if (!known) candidate();
        candidate();
        expect({A::Connect});
        onConnected(token());
        return token();
    }
};

static void discoveryAndFailure() {
    assert(isCandidate("OnePlus Pencil Pro", false));
    assert(isCandidate("ONEPLUS stylo 2", false));
    assert(isCandidate("oppo PENCIL", false));
    assert(isCandidate("OPPO Stylo", false));
    assert(isCandidate(nullptr, true) && isCandidate("unknown", true));
    assert(!isCandidate(nullptr, false) && !isCandidate("", false));
    assert(!isCandidate("OnePlus Pad", false) && !isCandidate("My OPPO Pencil", false));
    Test m;
    m.begin(false);
    auto scan = m.token();
    m.begin(false);
    assert(!m.endDiscovery(scan));
    assert(m.endDiscovery(m.token()));
    m.candidate();
    m.expect({});
    m.begin(false);
    scan = m.token();
    m.candidate();
    assert(!m.endDiscovery(scan));
    assert(!m.onConnectFailed(scan));
    assert(m.onConnectFailed(m.token()));
    m.onConnected(m.token());
    m.onServicesDiscovered(m.token(), true, false);
    m.expect({A::Connect});

    m.begin(true);
    auto t = m.token();
    assert(m.onConnectFailed(t));
    m.onDisconnected(t);
    m.expect({A::Connect});

    t = m.discover();
    assert(!m.onConnectFailed(t));
    m.onServicesDiscovered(t, true, false);
    m.onNotifyEnabled(t, true);
    m.onTimeout(t);
    m.onWritten(t, true);
    m.onTimeout(scan);
    m.expect({A::Subscribe, A::Query, A::WaitReply});
    m.onTimeout(t);
    m.onTimeout(t);
    m.onDisconnected(t);
    m.expect({A::Disconnect});

    t = m.discover();
    m.onServicesDiscovered(t, true, false);
    m.onNotifyEnabled(t, true);
    m.onWritten(t, true);
    const uint8_t reply[] = {0x2c,6,1,5,0x4d,0x45,3,0,0x12};
    m.onNotifyValue(t, reply, sizeof(reply));
    m.onTimeout(t);
    m.expect({A::Subscribe, A::Query, A::WaitReply, A::PersistBinding});
    m.hall(true);
    m.expect({A::Dock});
}

int main() {
    discoveryAndFailure();
    assert(type("4857.11") == 1 && type("4D45.11") == 2 && type("4D45.03.00.12") == 3);
    assert(type("5357.01.11") == 4 && type("4D45.04") == 5 && type("4D45.05") == 6);
    assert(!type("5357.02") && !type(nullptr) && !type(""));
    uint8_t reply[] = {0x2c,6,1,5,0x4d,0x45,3,0,0x12};
    Version fw;
    assert(decode(reply, sizeof(reply), fw) && !strcmp(fw, "4D45.03.00.12"));
    assert(!decode(reply, 8, fw) && !decode(reply, 10, fw));
    reply[0] = 0;
    assert(!decode(reply, sizeof(reply), fw));
    reply[0] = 0x2c;
    const uint8_t hz[] = {0x2c,0x90,1,1,1}, in[] = {0x2c,0x38,1,1}, out[] = {0x2c,0x39,1,1};
    assert(sizeof(hz) == sizeof(sync120) && !memcmp(hz, sync120, sizeof(hz)));
    assert(sizeof(in) == sizeof(dock) && !memcmp(in, dock, sizeof(in)));
    assert(sizeof(out) == sizeof(undock) && !memcmp(out, undock, sizeof(out)));

    Test m;
    m.candidate();
    m.begin(false);
    m.stop();
    m.candidate();
    m.expect({});
    auto old = m.discover();
    m.onServicesDiscovered(old, false, true);
    m.expect({A::Disconnect});
    auto t = m.discover();
    m.hall(false);
    m.onServicesDiscovered(old, false, false);
    m.onServicesDiscovered(t, true, false);
    m.onNotifyEnabled(old, true);
    m.onNotifyValue(t, reply, sizeof(reply));
    m.expect({A::Subscribe});
    m.onNotifyEnabled(t, true);
    m.onNotifyValue(old, nullptr, 0);
    m.onNotifyValue(t, reply, sizeof(reply));
    m.onWritten(old, true);
    m.expect({A::Query});
    m.onWritten(t, true);
    m.expect({A::PersistBinding, A::Enable, A::Sync});
    m.onDisconnected(old);
    m.onWritten(t, true);
    m.expect({A::Undock});
    m.onWritten(t, true);
    m.hall(true);
    m.hall(true);
    m.expect({A::Disable, A::Dock});
    m.hall(false);
    m.expect({});
    m.onWritten(t, true);
    m.expect({A::Enable, A::Sync});
    m.onDisconnected(t);
    m.expect({A::Disable, A::Connect});
    m.onDisconnected(t);
    m.onDisconnected(m.token());
    m.expect({});

    t = m.discover(true);
    m.onServicesDiscovered(t, true, false);
    m.onNotifyEnabled(t, false);
    m.onDisconnected(t);
    m.expect({A::Subscribe, A::Disconnect});
    t = m.discover();
    m.onServicesDiscovered(t, true, false);
    m.onNotifyEnabled(t, true);
    m.onWritten(t, true);
    m.onNotifyValue(t, reply, 8);
    m.expect({A::Subscribe, A::Query, A::WaitReply, A::Disconnect});
    t = m.discover();
    m.onServicesDiscovered(t, true, true);
    m.onNotifyEnabled(t, true);
    m.onFwRevision(t, "unknown");
    m.expect({A::Subscribe, A::Read, A::Disconnect});

    m.manual = true;
    t = m.discover();
    m.onServicesDiscovered(t, true, true);
    m.onNotifyEnabled(t, true);
    m.onFwRevision(old, "4857");
    m.expect({A::Subscribe, A::Read});
    m.onFwRevision(t, "4D45.03");
    m.expect({A::PersistBinding, A::Sync});
    m.hall(true);
    m.onWritten(t, true);
    m.expect({A::Dock});
    m.onDisconnected(t);
    m.expect({A::Connect});
    m.stop();
    m.expect({A::Disconnect});
}
