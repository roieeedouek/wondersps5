/* Local Wireless SDK adapter for Bellabel Park's online rooms. Layout and state references:
   Recompia runtime/src/services/ldn_types.h (6c3ed6dc, GPL-3.0-or-later), with its cited Ryujinx and
   Switchbrew LDN references. Wondershot calls the SDK functions directly, rather than sending IPC commands.

   A room holds as many nodes (PCs) as the game's own NetworkConfig asks for, at most the eight nn::ldn
   allows; how many players each PC brings is the game's business, inside its own packets. The room service
   (online-service/rooms_v2.mjs) owns membership and the NetworkInfo; host/wonder_online/transport.cpp joins
   every pair of nodes with an encrypted WebRTC data channel and checks each datagram's source node against
   the channel it came on. This file maps the SDK's calls and its datagram sockets onto that. */
#include "hos.h"
#include <stdlib.h>
#include <string.h>
#ifdef WONDER_WITH_ONLINE
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#endif
#include <windows.h>
#include "wonder_online/online_ui.h"
#endif

enum { LDN_DISABLED = 203 | (16 << 9), LDN_STATE = 203 | (32 << 9), LDN_NODE_MISSING = 203 | (48 << 9),
       LDN_MISSING = 203 | (65 << 9), LDN_REJECTED = 203 | (67 << 9), LDN_ARGUMENT = 203 | (96 << 9),
       LDN_OLDER = 203 | (113 << 9), LDN_NEWER = 203 | (114 << 9), LDN_FULL = 203 | (144 << 9) };
enum { NONE, INITIALIZED, ACCESS_POINT, HOSTING, STATION, CONNECTED };
enum { INFO_SIZE = 0x480, NODE = 0x68, NODE_SIZE = 0x40, MAX_NODES = 8, AD_SIZE = 0x26a, AD_DATA = 0x26c, AD_MAX = 384 };
/* nn::ldn::DisconnectReason */
enum { REASON_NONE, REASON_USER, REASON_SYSTEM, REASON_DESTROYED, REASON_DESTROYED_SYSTEM, REASON_REJECTED, REASON_LOST };

int hos_wonder_ldn_enabled(void) {
#ifdef WONDER_WITH_ONLINE
    return 1; /* SDK replacement stays active even when online is disabled in the menu. */
#else
    return 0;
#endif
}

#ifdef WONDER_WITH_ONLINE
enum { FD_COUNT = 16, FD_BASE = 3, DATA_SIZE = 2048, BROADCAST = 0xff };
#define VIRTUAL_IP(node) (0xa9fe7201u + (unsigned)(node))

typedef struct { int open; uint16_t port; } LocalSocket;
static SRWLOCK state_lock = SRWLOCK_INIT;
static unsigned state;
static volatile uint64_t event;
static unsigned disconnect_reason;
static unsigned char pending_advertise[AD_MAX];
static unsigned pending_size;
static LocalSocket sockets[FD_COUNT];
static _Thread_local unsigned socket_error;
static volatile LONG socket_initialized;
/* The host's own NetworkInfo, republished whenever the game changes it (advertisement, accept policy). */
static unsigned char host_info[INFO_SIZE];
static unsigned char accept_policy, filters[32][6];
static unsigned filter_count;
/* CreateNetworkPrivate's AddressEntry list: the in-game address each returning player had (12 bytes each). */
static unsigned char addresses[MAX_NODES][12];
static unsigned address_count;
/* Nodes listed in the last NetworkInfo the game read: datagrams from any other node wait briefly. */
static volatile LONG seen_nodes;

void imp__ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb(Ctx *);
void hos_system_event_signal(uint64_t);
void hos_wonder_online_room(int active); /* host/nn_vi.c: the frame cap is held at 60 while Local Wireless is in use */
static void online_log(const char *message) { hos_log("wonder-online: %s", message); }
/* Called by the transport's own thread when the members change or the room is lost. It must not take
   state_lock: the thread that holds it may be waiting for the transport to stop. */
static void room_changed(void) {
    uint64_t key = event;
    if (key) hos_system_event_signal(key);
}

/* The game's room task initializes BSD before touching LDN. This replaces that initializer: no BSD
   sockets are opened; the room's datagrams travel through the transport. */
void f_83e23480(Ctx *);
void hos_wonder_discovery_socket_init(Ctx *c) {
    if (!socket_initialized) {
        if (!wonder_profile_enabled()) { RET(LDN_DISABLED); return; }
#ifdef _WIN32
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data)) { RET(LDN_DISABLED); return; }
#endif
        wonder_online_set_logger(online_log);
        wonder_online_set_listener(room_changed);
        InterlockedExchange(&socket_initialized, 1);
    }
    hos_log("wonder-ldn: room task initialized online sockets");
    RET(0);
}

static void put(void *base, size_t offset, uint64_t value, size_t width) {
    memcpy((unsigned char *)base + offset, &value, width);
}
static unsigned get32(const void *base, size_t offset) {
    unsigned value;
    memcpy(&value, (const unsigned char *)base + offset, sizeof value);
    return value;
}
static uint16_t get16(const void *base, size_t offset) {
    uint16_t value;
    memcpy(&value, (const unsigned char *)base + offset, sizeof value);
    return value;
}
static uint16_t swap16(uint16_t value) { return (uint16_t)((value >> 8) | (value << 8)); }
static uint32_t swap32(uint32_t value) {
    return ((uint32_t)swap16((uint16_t)value) << 16) | swap16((uint16_t)(value >> 16));
}
static void transition(unsigned next) {
    state = next;
    hos_log("wonder-ldn: state %u", next);
    if (event) hos_system_event_signal(event);
}
/* Notices a room the transport lost (closed by the host, removed, or out of contact) and moves the SDK's
   state where a real device would be: a station back to scanning, a host back to an idle access point. */
static void check_lost(void) {
    if ((state != CONNECTED && state != HOSTING) || wonder_online_node() >= 0) return;
    unsigned reason = (unsigned)wonder_online_lost_reason();
    disconnect_reason = state == HOSTING ? REASON_DESTROYED_SYSTEM : reason ? reason : REASON_LOST;
    hos_log("wonder-ldn: room lost (reason %u)", disconnect_reason);
    wonder_online_disconnect();
    transition(state == HOSTING ? ACCESS_POINT : STATION);
}
static unsigned leave_room(unsigned next, unsigned reason) {
    wonder_online_disconnect();
    pending_size = 0;
    disconnect_reason = reason;
    InterlockedExchange(&seen_nodes, 0);
    transition(next);
    return 0;
}
static int publish_host_info(void) {
    host_info[0x62] = accept_policy;
    return wonder_online_publish_info(host_info, accept_policy >= 2 ? &filters[0][0] : NULL, accept_policy >= 2 ? filter_count : 0,
                                      address_count ? &addresses[0][0] : NULL, address_count);
}
static unsigned create_room(Ctx *c, int private_room) {
    if (state != ACCESS_POINT) return LDN_STATE;
    if (!ARG(0) || !ARG(1) || !ARG(2) || (private_room && !ARG(3))) return LDN_ARGUMENT;
    const unsigned char *cfg = GP(ARG(0)), *security = GP(ARG(1));
    const unsigned char *user = GP(ARG(private_room ? 3 : 2));
    const unsigned capacity = cfg[0x12];
    hos_log("wonder-ldn: the game asks for a %s room of %u nodes", private_room ? "private" : "public", capacity);
    if (capacity < 1 || capacity > MAX_NODES) return LDN_ARGUMENT;
    address_count = 0;
    if (private_room && ARG(5) && (int)ARG(4) > 0) {
        /* The game re-hosting after its host left: every returning player keeps its address. */
        const unsigned char *entries = GP(ARG(5));
        for (unsigned i = 0; i < (unsigned)ARG(4) && i < MAX_NODES; ++i) {
            const unsigned char *entry = entries + i * 12;
            const uint32_t ip = get32(entry, 0);
            hos_log("wonder-ldn: address entry %u: %u.%u.%u.%u for %02x:%02x:%02x:%02x:%02x:%02x", i, ip >> 24, ip >> 16 & 255, ip >> 8 & 255,
                    ip & 255, entry[4], entry[5], entry[6], entry[7], entry[8], entry[9]);
            if (ip >= VIRTUAL_IP(0) && ip < VIRTUAL_IP(254)) memcpy(addresses[address_count++], entry, 12);
        }
    }
    /* A one-node room is the game's own; the service needs room for at least one guest. */
    if (!wonder_online_prepare_host(security, capacity < 2 ? 2 : capacity)) return LDN_DISABLED;
    const uint32_t actor = wonder_online_identity();
    unsigned char *info = host_info;
    memset(info, 0, INFO_SIZE);
    memcpy(info, cfg, 16);
    if (private_room) {
        const unsigned char *parameter = GP(ARG(2));
        memcpy(info + 0x10, parameter + 16, 16);
        memcpy(info + 0x50, parameter, 16);
    } else {
        put(info, 0x10, GetTickCount64(), 8);
        put(info, 0x18, actor, 4);
        memcpy(info + 0x50, info + 0x10, 16);
    }
    put(info, 0x478, ((uint64_t)actor << 32) | (uint32_t)GetTickCount64(), 8);
    put(info, 0x20, ((uint64_t)actor << 8) | 2, 6);
    info[0x26] = 8;
    memcpy(info + 0x27, "WonderPC", 8);
    memcpy(info + 0x48, cfg + 0x10, 2);
    if (!info[0x48] && !info[0x49]) info[0x48] = 6;
    info[0x4a] = 3;
    info[0x4b] = 2;
    memcpy(info + 0x60, security, 2);
    info[0x66] = (unsigned char)capacity;
    info[0x67] = 1;
    put(info, NODE, VIRTUAL_IP(0), 4);
    memcpy(info + NODE + 4, info + 0x20, 6);
    info[NODE + 11] = 1;
    memcpy(info + NODE + 12, user, 32);
    wonder_profile_name((char *)info + NODE + 12, 33);
    memcpy(info + NODE + 0x2e, cfg + 0x14, 2);
    put(info, AD_SIZE, pending_size, 2);
    memcpy(info + AD_DATA, pending_advertise, pending_size);
    if (!publish_host_info()) { wonder_online_disconnect(); return LDN_DISABLED; }
    disconnect_reason = REASON_NONE;
    InterlockedExchange(&seen_nodes, 1);
    transition(HOSTING);
    hos_log("wonder-ldn: hosting at address %#x", wonder_online_node_ip(0));
    return 0;
}
static int matches(const unsigned char *info, const unsigned char *filter) {
    unsigned flags = get32(filter, 0x5c);
    return (!(flags & 1) || !memcmp(info, filter, 8)) &&
           (!(flags & 2) || !memcmp(info + 0x10, filter + 0x10, 16)) &&
           (!(flags & 4) || (get32(filter, 0x20) & info[0x4b])) &&
           (!(flags & 8) || !memcmp(info + 0x20, filter + 0x24, 6)) &&
           (!(flags & 16) || (filter[0x2a] == info[0x26] &&
                              !memcmp(info + 0x27, filter + 0x2b, info[0x26]))) &&
           (!(flags & 32) || !memcmp(info + 0xa, filter + 0xa, 2));
}
static unsigned scan(Ctx *c) {
    if (!ARG(1)) return LDN_ARGUMENT;
    G32(ARG(1)) = 0;
    if (state < ACCESS_POINT) return LDN_STATE;
    if (!ARG(0) || !ARG(3) || (int32_t)ARG(2) < 1) return LDN_ARGUMENT;
    static unsigned char found[32][INFO_SIZE];
    int count = wonder_online_scan(found, 32);
    if (count < 0) return LDN_DISABLED;
    unsigned written = 0;
    for (int i = 0; i < count && written < (unsigned)ARG(2); ++i) {
        if (!matches(found[i], GP(ARG(3)))) continue;
        memcpy((unsigned char *)GP(ARG(0)) + written++ * INFO_SIZE, found[i], INFO_SIZE);
    }
    G32(ARG(1)) = written;
    hos_log("wonder-ldn: internet scan returned %u rooms", written);
    return 0;
}
static unsigned join_room(Ctx *c, int private_room) {
    if (state != STATION) return LDN_STATE;
    if (!ARG(0) || !ARG(1) || !ARG(2) || (private_room && !ARG(3))) return LDN_ARGUMENT;
    const unsigned version = (unsigned)ARG(private_room ? 4 : 3);
    /* Connect names a scanned NetworkInfo; ConnectPrivate a NetworkConfig and the SecurityParameter, whose
       second half is the session id. Both begin with the local communication id. A private connect is how
       the game reconnects to a new host after its host left, without scanning first. */
    const unsigned char *first = GP(ARG(0));
    const unsigned char *session = private_room ? (const unsigned char *)GP(ARG(2)) + 16 : first + 16;
    int refusal = 1;
    int node = wonder_online_prepare_join(first, session, GP(ARG(1)), version, &refusal);
    unsigned result = node > 0 ? 0 : refusal == 2 ? LDN_FULL : refusal == 3 ? LDN_OLDER : refusal == 4 ? LDN_NEWER :
                      refusal == 5 ? LDN_REJECTED : LDN_MISSING;
    hos_log("wonder-ldn: join result %#x (node %d)", result, node);
    if (result) return result;
    disconnect_reason = REASON_NONE;
    InterlockedExchange(&seen_nodes, 1);
    transition(CONNECTED);
    return 0;
}

static LocalSocket *fd_at(uint64_t fd) {
    return fd >= FD_BASE && fd < FD_BASE + FD_COUNT && sockets[fd - FD_BASE].open ? &sockets[fd - FD_BASE] : NULL;
}
static uint64_t sock_fail(unsigned error) {
    socket_error = error;
    return UINT64_MAX; /* SendTo and RecvFrom return a signed 64-bit count. */
}
static uint64_t open_socket(unsigned family, unsigned type, unsigned protocol) {
    if (family != 2 || (type & 0xf) != 2 || (protocol != 0 && protocol != 17)) return sock_fail(93);
    for (unsigned i = 0; i < FD_COUNT; ++i) {
        if (sockets[i].open) continue;
        sockets[i] = (LocalSocket){.open = 1};
        hos_log("wonder-ldn: created virtual datagram socket %u", i + FD_BASE);
        return i + FD_BASE;
    }
    return sock_fail(24);
}
static uint64_t bind_socket(Ctx *c) {
    LocalSocket *fd = fd_at(ARG(0));
    if (!fd) return sock_fail(9);
    if (!ARG(1) || ARG(2) < 8 || fd->port) return sock_fail(22);
    const unsigned char *addr = GP(ARG(1));
    uint16_t port = get16(addr, 2);
    if (!port || (addr[1] != 2 && get16(addr, 0) != 2)) return sock_fail(22);
    for (unsigned i = 0; i < FD_COUNT; ++i) if (sockets[i].open && sockets[i].port == port) return sock_fail(98);
    fd->port = port;
    hos_log("wonder-ldn: virtual gameplay socket bound");
    return 0;
}
/* Ports stay in the guest's network byte order on the wire: both ends compare them as the game wrote them. */
static uint64_t send_packet(Ctx *c) {
    LocalSocket *fd = fd_at(ARG(0));
    if (!fd) return sock_fail(9);
    if (!fd->port || !ARG(1) || !ARG(4) || ARG(5) < 8 || ARG(2) > DATA_SIZE) return sock_fail(22);
    const unsigned char *addr = GP(ARG(4));
    const uint32_t ip = swap32(get32(addr, 4));
    const int node = wonder_online_node();
    int target = ip == 0xffffffffu || ip == 0xa9fe72ffu ? BROADCAST : wonder_online_ip_node(ip);
    if (node < 0 || target < 0) return sock_fail(101);
    if (target != node) wonder_online_send(target, fd->port, get16(addr, 2), GP(ARG(1)), (unsigned)ARG(2));
    static unsigned logged;
    if (logged++ < 6) hos_log("wonder-ldn: sent %u bytes from node %d to %s %d", (unsigned)ARG(2), node,
                              target == BROADCAST ? "every node, broadcast" : "node", target == BROADCAST ? -1 : target);
    return ARG(2); /* UDP: a datagram to an absent or unconnected node is lost. */
}
static uint64_t receive_packet(Ctx *c) {
    LocalSocket *fd = fd_at(ARG(0));
    if (!fd) return sock_fail(9);
    if (!fd->port || !ARG(1) || (ARG(4) && (!ARG(5) || G32(ARG(5)) < 16))) return sock_fail(22);
    int source = -1;
    uint16_t source_port = 0;
    int size = wonder_online_receive(GP(ARG(1)), (unsigned)ARG(2), fd->port, (unsigned)seen_nodes, &source, &source_port);
    if (size < 0) return sock_fail(11);
    if (ARG(4)) {
        unsigned char *addr = GP(ARG(4));
        memset(addr, 0, 16);
        addr[0] = 16; addr[1] = 2;
        put(addr, 2, source_port, 2);
        put(addr, 4, swap32(wonder_online_node_ip(source)), 4);
        G32(ARG(5)) = 16;
    }
    static unsigned logged;
    if (logged++ < 6) hos_log("wonder-ldn: received %d bytes from node %d", size, source);
    return (uint64_t)size;
}

#define BEGIN() int wonder_away = hos_vcore_away(); AcquireSRWLockExclusive(&state_lock)
#define END(value) do { RET(value); ReleaseSRWLockExclusive(&state_lock); \
                       if (wonder_away) hos_vcore_back(); } while (0)

/* Keep these symbols explicit so standalone.py can replace the generated imports. */
HLE(_ZN2nn6socket13IsInitializedEv) { RET(InterlockedCompareExchange(&socket_initialized, 0, 0)); }
HLE(_ZN2nn3ldn10InitializeEv) { BEGIN(); if (!state) transition(INITIALIZED); hos_wonder_online_room(1); END(0); }
HLE(_ZN2nn3ldn8FinalizeEv) {
    BEGIN();
    event = 0;
    if (state == HOSTING || state == CONNECTED) wonder_online_disconnect();
    for (unsigned i = 0; i < FD_COUNT; ++i) sockets[i] = (LocalSocket){0};
    pending_size = 0;
    state = NONE;
    hos_wonder_online_room(0);
    END(0);
}
HLE(_ZN2nn3ldn8GetStateEv) { BEGIN(); check_lost(); END(state); }
HLE(_ZN2nn3ldn19GetDisconnectReasonEv) { BEGIN(); check_lost(); END(disconnect_reason); }
HLE(_ZN2nn3ldn11SetProtocolENS0_8ProtocolE) { BEGIN(); END(0); }
HLE(_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE) {
    BEGIN();
    if (!ARG(0)) { END(LDN_ARGUMENT); return; }
    event = ARG(0);
    ARG(1) = 0;
    ARG(2) = 0;
    imp__ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb(c);
    END(ARG(0));
}
HLE(_ZN2nn3ldn15OpenAccessPointEv) { BEGIN(); if (state == INITIALIZED) transition(ACCESS_POINT); END(state == ACCESS_POINT ? 0 : LDN_STATE); }
HLE(_ZN2nn3ldn16CloseAccessPointEv) { BEGIN(); END(state == ACCESS_POINT || state == HOSTING ? leave_room(INITIALIZED, REASON_DESTROYED) : LDN_STATE); }
HLE(_ZN2nn3ldn11OpenStationEv) { BEGIN(); if (state == INITIALIZED) transition(STATION); END(state == STATION ? 0 : LDN_STATE); }
HLE(_ZN2nn3ldn12CloseStationEv) { BEGIN(); END(state == STATION || state == CONNECTED ? leave_room(INITIALIZED, REASON_USER) : LDN_STATE); }
HLE(_ZN2nn3ldn10DisconnectEv) { BEGIN(); END(state == CONNECTED ? leave_room(STATION, REASON_USER) : LDN_STATE); }
HLE(_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE) { BEGIN(); END(create_room(c, 0)); }
HLE(_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE) { BEGIN(); END(create_room(c, 1)); }
HLE(_ZN2nn3ldn14DestroyNetworkEv) { BEGIN(); END(state == HOSTING ? leave_room(ACCESS_POINT, REASON_DESTROYED) : LDN_STATE); }
HLE(_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi) { BEGIN(); END(scan(c)); }
HLE(_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi) { BEGIN(); END(scan(c)); }
HLE(_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE) {
    BEGIN();
    check_lost();
    if (!ARG(0) || (state != HOSTING && state != CONNECTED)) { END(LDN_STATE); return; }
    unsigned char *out = GP(ARG(0));
    if (!wonder_online_info(out)) { END(LDN_STATE); return; }
    LONG nodes = 0;
    for (unsigned n = 0; n < MAX_NODES; ++n) if (out[NODE + n * NODE_SIZE + 11]) nodes |= 1 << n;
    if (InterlockedExchange(&seen_nodes, nodes) != nodes) hos_log("wonder-ldn: the game sees %u of %u nodes", (unsigned)out[0x67], (unsigned)out[0x66]);
    END(0);
}
HLE(_ZN2nn3ldn16SetAdvertiseDataEPKvm) {
    BEGIN();
    uint64_t size = ARG(1);
    if (size > AD_MAX || (size && !ARG(0))) { END(LDN_ARGUMENT); return; }
    if (state == ACCESS_POINT) {
        if (size) memcpy(pending_advertise, GP(ARG(0)), size);
        pending_size = (unsigned)size;
        hos_log("wonder-ldn: queued %u bytes of room metadata before create", pending_size);
        END(0);
        return;
    }
    if (state != HOSTING) { END(LDN_STATE); return; }
    put(host_info, AD_SIZE, size, 2);
    memset(host_info + AD_DATA, 0, AD_MAX);
    if (size) memcpy(host_info + AD_DATA, GP(ARG(0)), size);
    END(publish_host_info() ? 0 : LDN_STATE);
}
/* AcceptPolicy: 0 everyone, 1 no one, 2 everyone but the listed MACs, 3 only the listed MACs. */
HLE(_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE) {
    BEGIN();
    if (ARG(0) > 3) { END(LDN_ARGUMENT); return; }
    if (state != ACCESS_POINT && state != HOSTING) { END(LDN_STATE); return; }
    accept_policy = (unsigned char)ARG(0);
    hos_log("wonder-ldn: station accept policy %u", accept_policy);
    END(state == HOSTING && !publish_host_info() ? LDN_STATE : 0);
}
HLE(_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE) {
    BEGIN();
    if (state != ACCESS_POINT && state != HOSTING) { END(LDN_STATE); return; }
    if (filter_count == 32) { END(LDN_ARGUMENT); return; }
    put(filters[filter_count], 0, ARG(0), 6);
    const unsigned char *mac = filters[filter_count++];
    hos_log("wonder-ldn: accept filter entry %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    END(state == HOSTING && accept_policy >= 2 && !publish_host_info() ? LDN_STATE : 0);
}
HLE(_ZN2nn3ldn6RejectENS0_11Ipv4AddressE) {
    BEGIN();
    if (state != HOSTING) { END(LDN_STATE); return; }
    const uint32_t ip = (uint32_t)ARG(0);
    const int node = wonder_online_ip_node(ip);
    hos_log("wonder-ldn: the host rejects node %d (address %#x)", node, ip);
    END(node > 0 && wonder_online_reject(node) ? 0 : LDN_NODE_MISSING);
}
HLE(_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE) {
    BEGIN();
    int node = state == HOSTING || state == CONNECTED ? wonder_online_node() : -1;
    if (ARG(0)) G32(ARG(0)) = node < 0 ? 0 : wonder_online_node_ip(node);
    if (ARG(1)) G32(ARG(1)) = 0xffffff00;
    END(node >= 0 ? 0 : LDN_STATE);
}
HLE(_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE) {
    BEGIN();
    unsigned char info[INFO_SIZE];
    if (!ARG(0) || (state != HOSTING && state != CONNECTED) || !wonder_online_info(info)) { END(LDN_STATE); return; }
    unsigned char *out = GP(ARG(0));
    memcpy(out, info + 0x50, 16);
    memcpy(out + 16, info + 0x10, 16);
    END(0);
}
HLE(_ZN2nn3ldn20MakeBroadcastAddressENS0_11Ipv4AddressENS0_10SubnetMaskE) { RET((uint32_t)ARG(0) | ~(uint32_t)ARG(1)); }
HLE(_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE) { BEGIN(); END(join_room(c, 0)); }
HLE(_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE) { BEGIN(); END(join_room(c, 1)); }

/* Only the datagram operations the room's gameplay uses are supported. */
HLE(_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE) { BEGIN(); END(open_socket((unsigned)ARG(0), (unsigned)ARG(1), (unsigned)ARG(2))); }
HLE(_ZN2nn6socket6SocketEiii) { BEGIN(); END(open_socket((unsigned)ARG(0), (unsigned)ARG(1), (unsigned)ARG(2))); }
HLE(_ZN2nn6socket4BindEiPKNS0_8SockAddrEj) { BEGIN(); END(bind_socket(c)); }
HLE(_ZN2nn6socket4BindEiPK8sockaddrj) { BEGIN(); END(bind_socket(c)); }
HLE(_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj) { BEGIN(); END(fd_at(ARG(0)) ? 0 : sock_fail(9)); }
HLE(_ZN2nn6socket8ShutdownEii) { BEGIN(); END(fd_at(ARG(0)) ? 0 : sock_fail(9)); }
HLE(_ZN2nn6socket5CloseEi) {
    BEGIN();
    LocalSocket *fd = fd_at(ARG(0));
    if (fd) *fd = (LocalSocket){0};
    END(fd ? 0 : sock_fail(9));
}
HLE(_ZN2nn6socket6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj) { BEGIN(); END(send_packet(c)); }
HLE(_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj) { BEGIN(); END(send_packet(c)); }
static void receive(Ctx *c) {
    BEGIN();
    uint64_t result = receive_packet(c);
    END(result);
    if (result == UINT64_MAX) hos_sleep_ns(2000000);
}
HLE(_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj) { receive(c); }
HLE(_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj) { receive(c); }
HLE(_ZN2nn6socket9InetHtonsEt) { RET(swap16((uint16_t)ARG(0))); }
HLE(_ZN2nn6socket9InetNtohsEt) { RET(swap16((uint16_t)ARG(0))); }
HLE(_ZN2nn6socket9InetHtonlEj) { RET(swap32((uint32_t)ARG(0))); }
HLE(_ZN2nn6socket9InetNtohlEj) { RET(swap32((uint32_t)ARG(0))); }
HLE(_ZN2nn6socket12GetLastErrorEv) { RET(socket_error); }
HLE(_ZN2nn6socket12GetLastErrnoEv) { RET(socket_error); }
#endif
