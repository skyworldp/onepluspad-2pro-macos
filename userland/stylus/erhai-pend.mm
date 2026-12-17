// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#import <CoreBluetooth/CoreBluetooth.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include "PenBleProtocol.h"

using namespace pen;

// All callbacks run on the main queue. Replace the manager on explicit rebind.
static CBCentralManager *central;
static uint64_t connection;
static CBPeripheral *peer;
static CBCharacteristic *channel, *firmware;
static NSString *const binding = @"PeripheralUUID";
static NSUserDefaults *prefs;

static bool setType(unsigned value) {
    io_service_t dev = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiTouchHID"));
    if (!dev) return false;
    NSNumber *current = CFBridgingRelease(IORegistryEntryCreateCFProperty(
        dev, CFSTR("ErhaiPenType"), kCFAllocatorDefault, 0));
    static unsigned requested;
    // Leave a pre-existing or subsequently changed manual type alone.
    bool allowed = current && (value ? !current.unsignedIntValue :
        (!current.unsignedIntValue || current.unsignedIntValue == requested));
    bool ok = allowed && IORegistryEntrySetCFProperty(dev, CFSTR("ErhaiPenType"),
                                                     (__bridge CFTypeRef)@(value)) == KERN_SUCCESS;
    IOObjectRelease(dev);
    if (ok) requested = value;
    return ok;
}

static NSData *pending;
static void flushCommand();
static void waitForReply(uint64_t t);

template<size_t N> static void sendFrame(const uint8_t (&bytes)[N]) {
    NSData *frame = [NSData dataWithBytes:bytes length:N];
    if (channel.properties & CBCharacteristicPropertyWrite) {
        [peer writeValue:frame forCharacteristic:channel type:CBCharacteristicWriteWithResponse];
    } else {
        pending = frame;
        flushCommand();
    }
}

static struct Agent final : PenBleMachine {
    bool emit(Action a, unsigned value) override {
        switch (a) {
        case Action::Enable: return setType(value);
        case Action::Disable: return setType(0);
        case Action::Connect:
            pending = nil;
            connection = token();
            channel = firmware = nil;
            [central connectPeripheral:peer options:nil];
            break;
        case Action::Disconnect:
            pending = nil;
            [central cancelPeripheralConnection:peer];
            peer.delegate = nil;
            peer = nil;
            break;
        case Action::Subscribe: [peer setNotifyValue:YES forCharacteristic:channel]; break;
        case Action::Read: [peer readValueForCharacteristic:firmware]; break;
        case Action::WaitReply: waitForReply(token()); break;
        case Action::Query: sendFrame(query); break;
        case Action::Sync: sendFrame(sync120); break;
        case Action::Dock: sendFrame(dock); break;
        case Action::Undock: sendFrame(undock); break;
        case Action::PersistBinding: [prefs setObject:peer.identifier.UUIDString forKey:binding]; break;
        }
        return true;
    }
} agent;

// CoreBluetooth sends no didWriteValue callback for a write command.
// Only advance after the controller queue accepts this frame.
static void flushCommand() {
    if (!pending || !peer.canSendWriteWithoutResponse) return;
    [peer writeValue:pending forCharacteristic:channel type:CBCharacteristicWriteWithoutResponse];
    pending = nil;
    agent.onWritten(connection, true);
}

static void waitForReply(uint64_t t) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kAttTimeoutMs * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{ agent.onTimeout(t); });
}

static CBUUID *uuid(const char *s) { return [CBUUID UUIDWithString:@(s)]; }

@interface PenDelegate : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate>
@end

@implementation PenDelegate {
    BOOL pairing;
    CBService *vendor, *info;
    uint64_t token;
}
- (void)request:(NSNotification *)note {
    if (central.state == CBManagerStatePoweredOn) [central stopScan];
    agent.stop();
    central.delegate = nil;
    central = nil;
    pairing = [note.name isEqual:@"org.erhai.pend.pair"];
    if ([note.name isEqual:@"org.erhai.pend.unpair"]) [prefs removeObjectForKey:binding];
    if (pairing || [prefs stringForKey:binding])
        central = [[CBCentralManager alloc] initWithDelegate:self queue:nil];
}
- (void)centralManagerDidUpdateState:(CBCentralManager *)manager {
    if (manager != central) return;
    if (manager.state != CBManagerStatePoweredOn) {
        // A power cycle must not restart an already issued scan.
        if (agent.endDiscovery(agent.token())) pairing = NO;
        agent.stop();
        return;
    }
    if (pairing) {
        agent.begin(false);
        [central scanForPeripheralsWithServices:nil options:nil];
        uint64_t scan = agent.token();
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kDiscoveryTimeoutMs * NSEC_PER_MSEC),
                       dispatch_get_main_queue(), ^{
            if (agent.endDiscovery(scan)) {
                self->pairing = NO;
                [central stopScan];
            }
        });
    } else {
        NSUUID *identifier = [[NSUUID alloc] initWithUUIDString:[prefs stringForKey:binding]];
        if (!identifier) return;
        peer = [central retrievePeripheralsWithIdentifiers:@[identifier]].firstObject;
        if (peer) agent.begin(true);
    }
}
- (void)centralManager:(CBCentralManager *)manager didDiscoverPeripheral:(CBPeripheral *)p
     advertisementData:(NSDictionary *)data RSSI:(NSNumber *)rssi {
    if (manager != central || !pairing || !manager.isScanning) return;
    NSString *name = data[CBAdvertisementDataLocalNameKey] ?: p.name;
    NSArray *services = data[CBAdvertisementDataServiceUUIDsKey];
    if (!isCandidate(name.UTF8String, [services containsObject:uuid(service)])) return;
    pairing = NO;
    [manager stopScan];
    peer = p;
    agent.candidate();
}
- (void)centralManager:(CBCentralManager *)manager didConnectPeripheral:(CBPeripheral *)p {
    if (manager != central || p != peer) return;
    token = connection;
    agent.onConnected(token);
    p.delegate = self;
    vendor = info = nil;
    [p discoverServices:@[uuid(service), uuid(dis)]];
}
- (void)centralManager:(CBCentralManager *)manager didDisconnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    if (manager != central || p != peer) return;
    p.delegate = nil;
    pending = nil;
    agent.onDisconnected(connection);
}
- (void)centralManager:(CBCentralManager *)manager didFailToConnectPeripheral:(CBPeripheral *)p error:(NSError *)error {
    if (manager != central || p != peer) return;
    if (agent.onConnectFailed(connection)) peer = nil;
}
- (void)peripheral:(CBPeripheral *)p didDiscoverServices:(NSError *)error {
    if (p != peer || token != connection) return;
    for (CBService *s in p.services) {
        if ([s.UUID isEqual:uuid(service)]) vendor = s;
        if ([s.UUID isEqual:uuid(dis)]) info = s;
    }
    if (error || !vendor) { agent.stop(); return; }
    [p discoverCharacteristics:@[uuid(command)] forService:vendor];
}
- (void)peripheral:(CBPeripheral *)p didDiscoverCharacteristicsForService:(CBService *)s error:(NSError *)error {
    if (p != peer || token != connection || (s != vendor && s != info)) return;
    if (error) { agent.stop(); return; }
    for (CBCharacteristic *c in s.characteristics) {
        if (s == vendor && [c.UUID isEqual:uuid(command)] &&
            (c.properties & (CBCharacteristicPropertyWrite | CBCharacteristicPropertyWriteWithoutResponse)) &&
            (c.properties & CBCharacteristicPropertyNotify))
            channel = c;
        if (s == info && [c.UUID isEqual:uuid(revision)]) firmware = c;
    }
    if (s == vendor && channel && info) {
        [p discoverCharacteristics:@[uuid(revision)] forService:info];
        return;
    }
    agent.onServicesDiscovered(token, channel != nil, firmware != nil);
}
- (void)peripheral:(CBPeripheral *)p didUpdateNotificationStateForCharacteristic:(CBCharacteristic *)c
             error:(NSError *)error {
    if (p == peer && c == channel) agent.onNotifyEnabled(token, !error && c.isNotifying);
}
- (void)peripheralIsReadyToSendWriteWithoutResponse:(CBPeripheral *)p {
    if (p == peer && token == connection) flushCommand();
}
- (void)peripheral:(CBPeripheral *)p didWriteValueForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    if (p == peer && c == channel) agent.onWritten(token, !error);
}
- (void)peripheral:(CBPeripheral *)p didUpdateValueForCharacteristic:(CBCharacteristic *)c error:(NSError *)error {
    if (p != peer || token != connection) return;
    if (c == firmware) {
        NSString *fw = error ? nil : [[NSString alloc] initWithData:c.value encoding:NSUTF8StringEncoding];
        agent.onFwRevision(token, fw.UTF8String);
    } else if (c == channel) {
        agent.onNotifyValue(token, error ? nullptr : (const uint8_t *)c.value.bytes, c.value.length);
    }
}
@end

static void hall(void *, io_service_t charger, natural_t message, void *) {
    if (message != kIOMessageServicePropertyChange) return;
    NSDictionary *state = CFBridgingRelease(IORegistryEntryCreateCFProperty(
        charger, CFSTR("PenCharger"), kCFAllocatorDefault, 0));
    NSNumber *attached = state[@"Attached"];
    if (attached) agent.hall(attached.boolValue);
}

static io_object_t interest;
static void matched(void *context, io_iterator_t iterator) {
    auto port = static_cast<IONotificationPortRef>(context);
    while (io_service_t charger = IOIteratorNext(iterator)) {
        io_object_t next;
        if (IOServiceAddInterestNotification(port, charger, kIOGeneralInterest,
                                             hall, nullptr, &next) == KERN_SUCCESS) {
            if (interest) IOObjectRelease(interest);
            interest = next;
            hall(nullptr, charger, kIOMessageServicePropertyChange, nullptr);
        }
        IOObjectRelease(charger);
    }
}

int main() {
    @autoreleasepool {
        prefs = [[NSUserDefaults alloc] initWithSuiteName:@"org.erhai.pend"];
        auto port = IONotificationPortCreate(kIOMainPortDefault);
        if (!port) return EXIT_FAILURE;
        IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
        io_iterator_t matches;
        if (IOServiceAddMatchingNotification(port, kIOFirstMatchNotification,
                IOServiceMatching("ErhaiPenCharger"), matched, port, &matches) != KERN_SUCCESS)
            return EXIT_FAILURE;
        matched(port, matches);
        PenDelegate *delegate = [PenDelegate new];
        auto center = [NSDistributedNotificationCenter defaultCenter];
        for (NSString *name in @[@"org.erhai.pend.pair", @"org.erhai.pend.unpair"])
            [center addObserver:delegate selector:@selector(request:) name:name object:nil];
        [delegate request:nil];
        CFRunLoopRun();
        [center removeObserver:delegate];
        agent.stop();
        if (interest) IOObjectRelease(interest);
        IOObjectRelease(matches);
        IONotificationPortDestroy(port);
    }
    return 0;
}
