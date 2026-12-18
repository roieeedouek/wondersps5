// Wondershot's native WebRTC adapter for Local Wireless rooms (service protocol 3).
// The room service owns membership and the shared NetworkInfo; every pair of members in a room is joined by
// its own encrypted, unordered, unreliable data channel, as nodes on a real Local Wireless network reach
// each other directly. A channel belongs to the one member the service authenticated for it, so a packet's
// source node is checked against its channel: no member can speak as another.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#include <dlfcn.h>
#include <cstdint>
using DWORD = uint32_t;
using ULONGLONG = uint64_t;
#endif
#include <rtc/rtc.hpp>
#include <nlohmann/json.hpp>
#include <mbedtls/md.h>
#include <atomic>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <thread>
#include <vector>
#include "online_ui.h"
#include "../../gpu/vk/compat/longshot_redact.h"

using json = nlohmann::json;
using namespace std::chrono_literals;
namespace {
constexpr unsigned INFO_SIZE = 0x480, MAX_NODES = 8, HEADER = 8, PAYLOAD_MAX = 2048;
constexpr unsigned QUEUE_MAX = 512, HOLD_MS = 300, MAX_ATTEMPT = 7;
std::atomic<void (*)(const char *)> gameLogger{nullptr};
std::atomic<void (*)(void)> changeListener{nullptr};
// Billable service traffic this process caused: HTTP requests, socket upgrades and socket messages sent.
std::atomic<unsigned> serviceRequests{0};
void logOnline(const std::string &message) {
    std::string clean(message.size() * 7 + 1, '\0');
    clean.resize(longshot_redact_line(clean.data(), clean.size(), message.data(), message.size(), nullptr, nullptr, 1));
    std::fprintf(stderr, "wonder-online: %s\n", clean.c_str());
    if (auto logger = gameLogger.load()) logger(clean.c_str());
}
void notifyChange() { if (auto listener = changeListener.load()) listener(); }
#ifdef _WIN32
struct Handle {
    HINTERNET value;
    explicit Handle(HINTERNET v) : value(v) { if (!v) throw std::runtime_error("HTTP handle failed"); }
    ~Handle() { WinHttpCloseHandle(value); }
    operator HINTERNET() const { return value; }
};
std::wstring wide(const std::string &s) { return {s.begin(), s.end()}; }
#else
uint64_t GetTickCount64() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#include "linux_http.inc"
#endif
std::string hex(const void *data, unsigned size) {
    static const char digits[] = "0123456789abcdef";
    const auto *bytes = static_cast<const unsigned char *>(data);
    std::string output(size * 2, '0');
    for (unsigned i = 0; i < size; ++i) { output[i * 2] = digits[bytes[i] >> 4]; output[i * 2 + 1] = digits[bytes[i] & 15]; }
    return output;
}
bool unhex(const std::string &text, unsigned char *out, unsigned size) {
    if (text.size() != size * 2) return false;
    for (unsigned i = 0; i < size; ++i) {
        unsigned value = 0;
        for (unsigned j = 0; j < 2; ++j) {
            char c = text[i * 2 + j]; value <<= 4;
            if (c >= '0' && c <= '9') value |= c - '0'; else if (c >= 'a' && c <= 'f') value |= c - 'a' + 10; else return false;
        }
        out[i] = (unsigned char)value;
    }
    return true;
}
std::string serviceUrl() {
    const char *url = std::getenv("WONDER_ONLINE_SERVICE");
    return url && *url ? url : "https://wondershot-rendezvous.wondershot-rendezvous.workers.dev";
}

// One HTTPS endpoint of the room service. Replies the service gives on purpose (refusals with a reason) come
// back with their status; transport failures, rate limits and server errors throw.
struct Http {
#ifdef _WIN32
    std::wstring host, prefix;
    INTERNET_PORT port = 0;
    bool secure = true;
#else
    std::string prefix;
#endif
    std::string token, testAccess;
    static Http forService() {
        Http http;
#ifdef _WIN32
        auto address = wide(serviceUrl()); URL_COMPONENTS parsed{};
        parsed.dwStructSize = sizeof parsed; parsed.dwHostNameLength = parsed.dwUrlPathLength = (DWORD)-1;
        if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parsed)) throw std::runtime_error("Invalid service address");
        http.host.assign(parsed.lpszHostName, parsed.dwHostNameLength);
        http.prefix.assign(parsed.lpszUrlPath, parsed.dwUrlPathLength);
        while (!http.prefix.empty() && http.prefix.back() == '/') http.prefix.pop_back();
        http.prefix += L"/v2";
        http.port = parsed.nPort; http.secure = parsed.nScheme == INTERNET_SCHEME_HTTPS;
        if (!http.secure && http.host != L"127.0.0.1" && http.host != L"localhost") throw std::runtime_error("HTTPS required");
#else
        http.prefix = serviceUrl();
        if (!std::regex_match(http.prefix, std::regex(R"(^https://[a-zA-Z0-9.-]+(:[0-9]+)?(/[a-zA-Z0-9._/-]*)?$|^http://(127\.0\.0\.1|localhost)(:[0-9]+)?(/[a-zA-Z0-9._/-]*)?$)")))
            throw std::runtime_error("HTTPS required");
        while (http.prefix.back() == '/') http.prefix.pop_back();
        http.prefix += "/v2";
#endif
        if (const char *file = std::getenv("WONDER_TEST_ACCESS_FILE"); file && *file) {
            std::ifstream input(file); http.testAccess = json::parse(input).at("key").get<std::string>();
        }
        return http;
    }
    json request(const std::string &method, const std::string &path, const json *data = nullptr, DWORD *statusOut = nullptr) const {
        ++serviceRequests;
#ifdef _WIN32
        Handle session(WinHttpOpen(L"Wondershot/3", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        WinHttpSetTimeouts(session, 3000, 3000, 3000, 3000);
        Handle connection(WinHttpConnect(session, host.c_str(), port, 0));
        auto verb = wide(method), route = prefix + wide(path);
        Handle req(WinHttpOpenRequest(connection, verb.c_str(), route.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0));
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects))
            throw std::runtime_error("HTTP redirect policy failed");
        auto headers = wide("Content-Type: application/json\r\nAuthorization: Bearer " + token + "\r\n");
        if (!testAccess.empty()) headers += wide("X-Wonder-Test: " + testAccess + "\r\n");
        std::string encoded = data ? data->dump() : "";
        if (!WinHttpSendRequest(req, headers.c_str(), (DWORD)-1, encoded.empty() ? nullptr : encoded.data(),
                                (DWORD)encoded.size(), (DWORD)encoded.size(), 0) || !WinHttpReceiveResponse(req, nullptr))
            throw std::runtime_error("Service request failed");
        DWORD status = 0, length = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &length, WINHTTP_NO_HEADER_INDEX);
        std::string result;
        char buffer[4096]; DWORD count;
        while (WinHttpReadData(req, buffer, sizeof buffer, &count) && count) {
            result.append(buffer, count);
            if (result.size() > 262144) throw std::runtime_error("Service response too large");
        }
#else
        DWORD status = 0;
        auto result = linuxRequest(prefix + path, method, token, testAccess, data, status);
#endif
        if (statusOut) *statusOut = status;
        bool expected = status == 200 || status == 400 || status == 403 || status == 404 || status == 409 || status == 410;
        if (!expected) { logOnline("service returned HTTP " + std::to_string(status)); throw std::runtime_error("Service unavailable"); }
        if (status != 200 && !statusOut) throw std::runtime_error("Service refused the request");
        auto parsed = json::parse(result.empty() ? "{}" : result, nullptr, false);
        return parsed.is_discarded() ? json::object() : parsed;
    }
};

std::string admissionProof(const void *security) {
    if (!security) throw std::runtime_error("Missing security configuration");
    const auto *bytes = static_cast<const unsigned char *>(security);
    unsigned length = bytes[2] | (unsigned(bytes[3]) << 8);
    if (length > 64) throw std::runtime_error("Invalid security configuration");
    std::array<unsigned char, 68> canonical{};
    std::memcpy(canonical.data(), bytes, 4 + length);
    unsigned char digest[32];
    if (mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), canonical.data(), canonical.size(), digest))
        throw std::runtime_error("Admission hashing failed");
    return hex(digest, sizeof digest);
}

struct Packet { int source; uint16_t sourcePort, port; uint64_t arrived; rtc::binary payload; }; // arrived: nowUs()
uint64_t nowUs() {
#ifndef _WIN32
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#else
    static const uint64_t frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (uint64_t)f.QuadPart; }();
    LARGE_INTEGER counter; QueryPerformanceCounter(&counter);
    return (uint64_t)counter.QuadPart / frequency * 1000000 + (uint64_t)counter.QuadPart % frequency * 1000000 / frequency;
#endif
}

// The connection to one other member. The lower node offers and opens the channel.
struct Peer {
    int node = 0;
    std::string pair;
    int attempt = 0;
    bool offerer = false;
    bool described = false;          // The remote description arrived for this attempt.
    std::vector<json> early;         // Candidates that arrived before it.
    ULONGLONG started = 0;
    std::shared_ptr<rtc::PeerConnection> pc;
    std::mutex channelMutex;         // dc is set from libdatachannel's thread.
    std::shared_ptr<rtc::DataChannel> dc;
    std::atomic<bool> open{false}, failed{false};
    std::shared_ptr<rtc::DataChannel> channel() { std::lock_guard<std::mutex> lock(channelMutex); return dc; }
    std::atomic<int> route{0};       // 1 direct P2P, 2 TURN relay.
    // Traffic since the last statistics line.
    std::atomic<unsigned> sentPackets{0}, sentBytes{0}, receivedPackets{0}, receivedBytes{0};
    void close() {
        open = false;
        if (auto channel = this->channel()) { channel->resetCallbacks(); try { channel->close(); } catch (...) {} }
        if (pc) { pc->resetCallbacks(); try { pc->close(); } catch (...) {} }
    }
};

struct Session : std::enable_shared_from_this<Session> {
    Http http;
    std::string code;
    int node = -1;
    uint32_t actor = 0;
    unsigned capacity = 0;
    bool privacy = false;
    rtc::Configuration configuration;
    std::atomic<bool> stopped{false};
    std::atomic<int> lostReason{0};      // nn::ldn::DisconnectReason once the room is gone.
    std::mutex mutex;                    // peers, info, members
    std::map<int, std::shared_ptr<Peer>> peers;
    // Outbound signals have their own lock: libdatachannel may report a local description or candidate
    // while this session holds mutex to create the connection.
    std::mutex signalMutex;
    std::vector<json> outbound;
    std::array<unsigned char, INFO_SIZE> info{};
    bool haveInfo = false;
    uint64_t rev = 0, cursor = 0;
    unsigned members = 0;                // Bit per node, own node included.
    std::mutex queueMutex;
    std::deque<Packet> packets;
    // How long datagrams waited for the game to read them, since the last statistics line (queueMutex).
    uint64_t waitTotalUs = 0, waitMaxUs = 0, waitCount = 0, dropped = 0;
    ULONGLONG lastStats = 0;
    std::thread worker;

    void queueSignal(json signal) {
        std::lock_guard<std::mutex> lock(signalMutex);
        if (outbound.size() < 256) outbound.push_back(std::move(signal));
    }
    void startPeer(int other, const std::string &pair, int attempt) {
        auto peer = std::make_shared<Peer>();
        peer->node = other; peer->pair = pair; peer->attempt = attempt; peer->offerer = node < other;
        peer->started = GetTickCount64();
        peer->pc = std::make_shared<rtc::PeerConnection>(configuration);
        std::weak_ptr<Session> weakSession = weak_from_this();
        std::weak_ptr<Peer> weakPeer = peer;
        auto signalFor = [weakSession, weakPeer](json signal) {
            auto s = weakSession.lock(); auto p = weakPeer.lock();
            if (!s || !p || s->stopped) return;
            signal["to"] = p->node; signal["pair"] = p->pair; signal["attempt"] = p->attempt;
            s->queueSignal(std::move(signal));
        };
        peer->pc->onStateChange([weakSession, weakPeer](rtc::PeerConnection::State state) {
            auto s = weakSession.lock(); auto p = weakPeer.lock();
            if (!s || !p || s->stopped) return;
            if (state == rtc::PeerConnection::State::Failed) { p->failed = true; p->open = false; logOnline("connection to node " + std::to_string(p->node) + " failed"); }
            if (state == rtc::PeerConnection::State::Disconnected || state == rtc::PeerConnection::State::Closed) p->open = false;
        });
        peer->pc->onLocalDescription([signalFor](rtc::Description description) {
            description.extractCandidates(); // Candidate addresses are sent only through the filtered callback.
            signalFor({{"type", "description"}, {"kind", description.typeString()}, {"sdp", std::string(description)}});
        });
        const bool hide = privacy;
        peer->pc->onLocalCandidate([signalFor, hide](rtc::Candidate candidate) {
            if (hide && candidate.type() != rtc::Candidate::Type::Relayed) return;
            std::string encoded(candidate);
            if (hide) encoded = std::regex_replace(encoded, std::regex(" raddr [^ ]+ rport [0-9]+"), " raddr 0.0.0.0 rport 0");
            signalFor({{"type", "candidate"}, {"candidate", encoded}, {"mid", candidate.mid()}});
        });
        peer->pc->onDataChannel([weakSession, weakPeer](std::shared_ptr<rtc::DataChannel> channel) {
            auto s = weakSession.lock(); auto p = weakPeer.lock();
            if (s && p && !s->stopped) s->attach(p, channel);
        });
        if (peer->offerer) {
            rtc::DataChannelInit init;
            init.reliability.unordered = true;
            init.reliability.maxRetransmits = 0;
            attach(peer, peer->pc->createDataChannel("wondershot-gameplay", init));
        }
        peers[other] = peer;
    }
    void attach(const std::shared_ptr<Peer> &peer, std::shared_ptr<rtc::DataChannel> channel) {
        {
            std::lock_guard<std::mutex> lock(peer->channelMutex);
            if (peer->dc) return;
            peer->dc = channel;
        }
        std::weak_ptr<Session> weakSession = weak_from_this();
        std::weak_ptr<Peer> weakPeer = peer;
        channel->onOpen([weakSession, weakPeer] {
            auto s = weakSession.lock(); auto p = weakPeer.lock();
            if (!s || !p || s->stopped) return;
            rtc::Candidate local, remote;
            if (p->pc && p->pc->getSelectedCandidatePair(&local, &remote))
                p->route = local.type() == rtc::Candidate::Type::Relayed || remote.type() == rtc::Candidate::Type::Relayed ? 2 : 1;
            p->open = true;
            logOnline("encrypted channel to node " + std::to_string(p->node) + " open (" +
                      (p->route == 2 ? "TURN relay" : p->route == 1 ? "direct P2P" : "route pending") + ")");
        });
        channel->onClosed([weakPeer] { if (auto p = weakPeer.lock()) p->open = false; });
        channel->onMessage([weakSession, weakPeer](rtc::message_variant message) {
            auto s = weakSession.lock(); auto p = weakPeer.lock();
            if (!s || !p || s->stopped || !std::holds_alternative<rtc::binary>(message)) return;
            auto &bytes = std::get<rtc::binary>(message);
            if (bytes.size() < HEADER || bytes.size() > HEADER + PAYLOAD_MAX) return;
            const auto *b = reinterpret_cast<const unsigned char *>(bytes.data());
            // Source must be this channel's member; target must be this node or the broadcast address.
            if (b[0] != 'W' || b[1] != 5 || b[2] != p->node || (b[3] != s->node && b[3] != 0xff)) return;
            Packet packet{p->node, uint16_t(b[4] | b[5] << 8), uint16_t(b[6] | b[7] << 8), nowUs(),
                          rtc::binary(bytes.begin() + HEADER, bytes.end())};
            p->receivedPackets++; p->receivedBytes += (unsigned)bytes.size();
            std::lock_guard<std::mutex> lock(s->queueMutex);
            if (s->packets.size() >= QUEUE_MAX) { s->packets.pop_front(); s->dropped++; }
            s->packets.push_back(std::move(packet));
        });
    }
    void applySignal(const json &signal) {
        const int from = signal.at("from").get<int>();
        auto found = peers.find(from);
        if (found == peers.end() || signal.at("pair").get<std::string>() != found->second->pair) return;
        auto peer = found->second;
        const int attempt = signal.value("attempt", 0);
        if (attempt < peer->attempt) return;
        if (attempt > peer->attempt) {
            if (peer->offerer) return; // Only the offerer starts a new attempt.
            peer->close(); startPeer(from, peer->pair, attempt); peer = peers[from];
        }
        if (signal.at("type") == "description") {
            peer->pc->setRemoteDescription(rtc::Description(signal.at("sdp").get<std::string>(), signal.at("kind").get<std::string>()));
            peer->described = true;
            for (const auto &early : peer->early)
                peer->pc->addRemoteCandidate(rtc::Candidate(early.at("candidate").get<std::string>(), early.at("mid").get<std::string>()));
            peer->early.clear();
        } else if (signal.at("type") == "candidate") {
            if (!peer->described) { if (peer->early.size() < 64) peer->early.push_back(signal); return; }
            peer->pc->addRemoteCandidate(rtc::Candidate(signal.at("candidate").get<std::string>(), signal.at("mid").get<std::string>()));
        }
    }
    // Brings the peer table in line with the member list: one connection per other member and pairing.
    bool reconcile(const json &list) {
        unsigned seen = 0;
        std::map<int, uint64_t> epochs;
        for (const auto &member : list) {
            int n = member.at("node").get<int>();
            if (n < 0 || n >= (int)MAX_NODES) continue;
            seen |= 1u << n; epochs[n] = member.at("epoch").get<uint64_t>();
        }
        for (auto it = peers.begin(); it != peers.end();) {
            if (!(seen & (1u << it->first))) { it->second->close(); logOnline("node " + std::to_string(it->first) + " left the room"); it = peers.erase(it); }
            else ++it;
        }
        for (auto [other, epoch] : epochs) {
            if (other == node) continue;
            const auto pair = std::to_string(epochs[std::min(other, node)]) + "." + std::to_string(epochs[std::max(other, node)]);
            auto found = peers.find(other);
            if (found != peers.end() && found->second->pair == pair) {
                auto &peer = found->second;
                // The offerer rebuilds a failed connection, or one that never opened, as a new attempt.
                bool stale = !peer->open && GetTickCount64() - peer->started > 20000;
                if (peer->offerer && (peer->failed || stale) && peer->attempt < (int)MAX_ATTEMPT) {
                    int attempt = peer->attempt + 1;
                    peer->close(); startPeer(other, pair, attempt);
                    logOnline("retrying the connection to node " + std::to_string(other));
                }
                continue;
            }
            if (found != peers.end()) found->second->close();
            if (found == peers.end()) logOnline("node " + std::to_string(other) + " joined the room");
            startPeer(other, pair, 0);
        }
        bool changed = seen != members;
        members = seen;
        return changed;
    }
    // A room state from the service: the members, the NetworkInfo and, from a poll or a socket's first message,
    // the signals addressed here after the cursor. Pushed states carry no signals: those come in their own
    // messages, so a pushed state's cursor is ignored.
    bool applyState(const json &state, bool withSignals) {
        bool changed = false;
        std::lock_guard<std::mutex> lock(mutex);
        if (state.contains("info") && state.at("info").is_string()) {
            std::array<unsigned char, INFO_SIZE> next{};
            if (unhex(state.at("info").get<std::string>(), next.data(), INFO_SIZE) && (!haveInfo || next != info)) {
                info = next; haveInfo = true; changed = true;
            }
        }
        rev = state.value("rev", rev);
        lastMembers = state.at("members");
        changed |= reconcile(lastMembers);
        if (withSignals) {
            applySignals(state.at("signals"));
            cursor = std::max<uint64_t>(cursor, state.at("cursor").get<uint64_t>());
        }
        return changed;
    }
    void applySignals(const json &signals) {
        for (const auto &signal : signals) {
            cursor = std::max<uint64_t>(cursor, signal.value("id", uint64_t(0)));
            try { applySignal(signal); } catch (const std::exception &) { logOnline("ignored an unusable connection signal"); }
        }
    }
    void lose(int reason) {
        lostReason = reason >= 1 && reason <= 6 ? reason : 6;
        logOnline(lostReason == 3 ? "the host closed the room" : lostReason == 5 ? "the host removed this player from the room" :
                  lostReason == 1 ? "left the room" : "lost the room");
    }
    static int reasonOf(const json &body) {
        return body.contains("reason") && body.at("reason").is_number_integer() ? body.at("reason").get<int>() : 6;
    }
    bool poll() {
        DWORD status = 0;
        auto response = http.request("GET", "/rooms/" + code + "/poll?after=" + std::to_string(cursor), nullptr, &status);
        if (status != 200) { lose(reasonOf(response)); return true; }
        return applyState(response, true);
    }

    // The room socket. The room pushes changes as they happen and otherwise sleeps; WinHTTP's keep-alive
    // pings (free, and they do not wake the room) hold the connection open.
#ifdef _WIN32
    HINTERNET socketSession = nullptr, socketConnection = nullptr, socket = nullptr;
    std::mutex socketMutex;              // Sends, and closing the handle.
#endif
    std::atomic<bool> socketOpen{false};
    std::thread reader;
    json lastMembers = json::array();
#ifdef _WIN32
    void closeSocket() {
        std::lock_guard<std::mutex> lock(socketMutex);
        socketOpen = false;
        if (socket) { WinHttpCloseHandle(socket); socket = nullptr; } // Ends a receive in progress.
        if (socketConnection) { WinHttpCloseHandle(socketConnection); socketConnection = nullptr; }
        if (socketSession) { WinHttpCloseHandle(socketSession); socketSession = nullptr; }
    }
    bool openSocket() {
        if (reader.joinable()) reader.join();
        closeSocket();
        ++serviceRequests;
        HINTERNET session = WinHttpOpen(L"Wondershot/3", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return false;
        WinHttpSetTimeouts(session, 5000, 5000, 5000, 0); // No receive timeout: the socket waits for pushes.
        DWORD keepalive = 30000;
        WinHttpSetOption(session, WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL, &keepalive, sizeof keepalive);
        HINTERNET connection = WinHttpConnect(session, http.host.c_str(), http.port, 0);
        auto route = http.prefix + wide("/rooms/" + code + "/socket?after=" + std::to_string(cursor));
        HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", route.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                            WINHTTP_DEFAULT_ACCEPT_TYPES, http.secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
        auto headers = wide("Authorization: Bearer " + http.token + "\r\n");
        if (!http.testAccess.empty()) headers += wide("X-Wonder-Test: " + http.testAccess + "\r\n");
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, status = 0, length = sizeof status;
        bool ok = request && WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects) &&
                  WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) &&
                  WinHttpSendRequest(request, headers.c_str(), (DWORD)-1, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr) &&
                  WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                      &status, &length, WINHTTP_NO_HEADER_INDEX);
        HINTERNET upgraded = ok && status == 101 ? WinHttpWebSocketCompleteUpgrade(request, 0) : nullptr;
        if (ok && (status == 404 || status == 410)) {
            // The room is gone or this member left it: the body says why.
            std::string body; char buffer[1024]; DWORD count;
            while (WinHttpReadData(request, buffer, sizeof buffer, &count) && count && body.size() < 4096) body.append(buffer, count);
            auto parsed = json::parse(body.empty() ? "{}" : body, nullptr, false);
            lose(parsed.is_discarded() ? 6 : reasonOf(parsed));
        }
        if (request) WinHttpCloseHandle(request);
        if (!upgraded) {
            if (connection) WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(socketMutex);
            socketSession = session; socketConnection = connection; socket = upgraded; socketOpen = true;
        }
        gotState = false;
        reader = std::thread([this] { readSocket(); });
        return true;
    }
    void readSocket() {
        std::string message;
        std::vector<char> buffer(65536);
        for (;;) {
            HINTERNET handle;
            { std::lock_guard<std::mutex> lock(socketMutex); handle = socket; }
            if (!handle || stopped) break;
            DWORD count = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
            if (WinHttpWebSocketReceive(handle, buffer.data(), (DWORD)buffer.size(), &count, &type) != NO_ERROR) break;
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
            message.append(buffer.data(), count);
            if (message.size() > 262144) break;
            if (type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) continue;
            auto parsed = json::parse(message, nullptr, false);
            message.clear();
            if (parsed.is_discarded() || !parsed.is_object()) continue;
            try {
                const auto kind = parsed.value("type", std::string());
                // A connection's first message is the snapshot with the signals missed since the cursor.
                if (kind == "state") { if (applyState(parsed, !gotState)) notifyChange(); gotState = true; }
                else if (kind == "signals") { std::lock_guard<std::mutex> lock(mutex); applySignals(parsed.at("signals")); }
                else if (kind == "gone") { lose(reasonOf(parsed)); notifyChange(); break; }
                else if (kind == "error") logOnline("the room refused a connection signal");
            } catch (const std::exception &) { logOnline("ignored an unusable room message"); }
        }
        socketOpen = false;
    }
    bool gotState = false;
#else
    // Use the service's HTTP fallback for signalling. Game packets still use WebRTC.
    void closeSocket() {}
#endif
    // Sends queued signals: over the socket when it is open, otherwise over HTTP.
    void flush() {
        std::vector<json> batch;
        { std::lock_guard<std::mutex> lock(signalMutex); if (outbound.empty()) return; batch.assign(outbound.begin(), outbound.begin() + std::min<size_t>(outbound.size(), 16)); }
        json body = {{"type", "signals"}, {"signals", batch}};
        bool sent = false;
#ifdef _WIN32
        if (socketOpen) {
            const auto text = body.dump();
            std::lock_guard<std::mutex> lock(socketMutex);
            ++serviceRequests;
            sent = socket && WinHttpWebSocketSend(socket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (void *)text.data(), (DWORD)text.size()) == NO_ERROR;
        }
#endif
        if (!sent) { DWORD status = 0; body.erase("type"); http.request("POST", "/rooms/" + code + "/signals", &body, &status); }
        std::lock_guard<std::mutex> lock(signalMutex);
        // A refused batch is dropped: the next member list restarts whatever it belonged to.
        outbound.erase(outbound.begin(), outbound.begin() + std::min(outbound.size(), batch.size()));
    }
    bool settling() {
        { std::lock_guard<std::mutex> lock(signalMutex); if (!outbound.empty()) return true; }
        std::lock_guard<std::mutex> lock(mutex);
        for (auto &[n, peer] : peers) if (!peer->open && !(peer->failed && peer->attempt >= (int)MAX_ATTEMPT)) return true;
        return false;
    }
    // One line per connection every 10 s while traffic flows: round-trip time, route, traffic, and how long
    // datagrams waited for the game. No addresses or names.
    void logStats() {
        const ULONGLONG now = GetTickCount64();
        if (now - lastStats < 10000) return;
        const double seconds = lastStats ? (now - lastStats) / 1000.0 : 10.0;
        lastStats = now;
        uint64_t total, worst, count, lost;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            total = waitTotalUs; worst = waitMaxUs; count = waitCount; lost = dropped;
            waitTotalUs = waitMaxUs = waitCount = dropped = 0;
        }
        std::lock_guard<std::mutex> lock(mutex);
        bool any = false;
        for (auto &[n, peer] : peers) {
            const unsigned out = peer->sentPackets.exchange(0), outBytes = peer->sentBytes.exchange(0);
            const unsigned in = peer->receivedPackets.exchange(0), inBytes = peer->receivedBytes.exchange(0);
            if (!out && !in) continue;
            any = true;
            auto rtt = peer->pc ? peer->pc->rtt() : std::nullopt;
            char line[256];
            std::snprintf(line, sizeof line, "node %d (%s): rtt %s, sent %.0f/s %.1f KB/s, received %.0f/s %.1f KB/s", n,
                          peer->route == 2 ? "TURN relay" : peer->route == 1 ? "direct" : "route pending",
                          rtt ? (std::to_string(rtt->count()) + " ms").c_str() : "unknown",
                          out / seconds, outBytes / seconds / 1024, in / seconds, inBytes / seconds / 1024);
            logOnline(line);
        }
        if (any && count) {
            char line[160];
            std::snprintf(line, sizeof line, "datagrams waited for the game %.2f ms on average, %.2f ms at most%s", total / 1000.0 / count,
                          worst / 1000.0, lost ? (", " + std::to_string(lost) + " dropped: queue full").c_str() : "");
            logOnline(line);
        }
    }
    void run() {
        unsigned failures = 0;
        ULONGLONG nextSocket = 0, nextPoll = 0;
        bool announced = false;
        while (!stopped) {
            try {
                const ULONGLONG now = GetTickCount64();
#ifdef _WIN32
                if (!socketOpen && now >= nextSocket) {
                    if (openSocket()) { if (!announced) logOnline("room socket open"); announced = true; }
                    else if (!lostReason) { nextSocket = now + 15000; if (announced || !failures) logOnline("room socket unavailable; polling instead"); announced = false; }
                }
#endif
                if (lostReason) { stopped = true; notifyChange(); break; }
                flush();
                if (!socketOpen && GetTickCount64() >= nextPoll) {
                    if (poll()) notifyChange();
                    if (lostReason) { stopped = true; notifyChange(); break; }
                    nextPoll = GetTickCount64() + (settling() ? 250 : 2000);
                }
                // Local upkeep only: retry connections that failed, with the members last heard of.
                { std::lock_guard<std::mutex> lock(mutex); reconcile(lastMembers); }
                logStats();
                failures = 0;
            } catch (const std::exception &) {
                if (++failures == 1) logOnline("connection service unavailable; retrying");
                if (failures >= 60) { lostReason = 6; stopped = true; logOnline("room connection expired; create or join a room again"); notifyChange(); break; }
                std::this_thread::sleep_for(250ms);
            }
            std::this_thread::sleep_for(socketOpen ? 100ms : 250ms);
        }
        closeSocket();
        if (reader.joinable()) reader.join();
        std::lock_guard<std::mutex> lock(mutex);
        for (auto &[n, peer] : peers) peer->close();
        peers.clear();
    }
    bool start(const std::string &roomCode, const json &admitted) {
        code = roomCode;
        http.token = admitted.at("token").get<std::string>();
        node = admitted.at("node").get<int>();
        capacity = admitted.at("capacity").get<unsigned>();
        actor = admitted.at("actor").get<uint32_t>();
        auto ice = http.request("GET", "/rooms/" + code + "/ice");
        rtc::Configuration config;
        config.maxMessageSize = 4096;
        if (!std::getenv("WONDER_ONLINE_NO_STUN")) {
            for (const auto &entry : ice.at("iceServers")) {
                for (const auto &uri : entry.at("urls")) {
                    rtc::IceServer server(uri.get<std::string>());
                    if (entry.contains("username")) server.username = entry.at("username").get<std::string>();
                    if (entry.contains("credential")) server.password = entry.at("credential").get<std::string>();
                    config.iceServers.push_back(server);
                }
            }
        }
        const char *hide = std::getenv("WONDER_HIDE_IP");
        if ((hide && !std::strcmp(hide, "1")) || (wonder_online_auto() && wonder_profile_privacy())) {
            // Private relay: never offer or accept a direct route. Refuse rather than fall back if TURN is off.
            if (!ice.at("turn").get<bool>()) { logOnline("Private relay needs TURN, which the service has not enabled"); return false; }
            config.iceTransportPolicy = rtc::TransportPolicy::Relay;
            privacy = true;
        }
        rtc::InitLogger(rtc::LogLevel::None);
        configuration = config;
        poll(); // The first member list and NetworkInfo, before the game asks for them.
        return !lostReason;
    }
    void stop(bool leave) {
        stopped = true;
        if (worker.joinable()) worker.join();
        // Complete the departure before a short-lived process can exit, so the seat frees at once.
        if (leave && !lostReason) { try { DWORD status; const json empty = json::object(); http.request("POST", "/rooms/" + code + "/leave", &empty, &status); } catch (...) {} }
    }
};

std::shared_ptr<Session> activeSession;
std::mutex sessionMutex; // Serializes starting and stopping sessions.
std::shared_ptr<Session> currentSession() { return std::atomic_load(&activeSession); }
std::mutex statusMutex;
std::string statusText = "Use Play via Local Wireless to create or join a room.";
void status(const std::string &value) { std::lock_guard<std::mutex> lock(statusMutex); statusText = value; }
struct ListedRoom { std::string code; std::array<unsigned char, INFO_SIZE> info; };
std::vector<ListedRoom> listedRooms;
std::mutex listedMutex;

void stopActive(bool leave) {
    auto old = std::atomic_exchange(&activeSession, std::shared_ptr<Session>{});
    if (old) old->stop(leave);
}
bool launch(std::shared_ptr<Session> session, const std::string &code, const json &admitted) {
    if (!session->start(code, admitted)) { session->stop(true); return false; }
    std::atomic_store(&activeSession, session);
    session->worker = std::thread([session] { session->run(); });
    logOnline("joined the room as node " + std::to_string(session->node) + " of " + std::to_string(session->capacity) +
              (session->privacy ? " (Private relay)" : " (Direct preferred)"));
    return true;
}
}

extern "C" int wonder_online_auto() {
    const char *value = std::getenv("WONDER_ONLINE_UI");
    return !value || !std::strcmp(value, "1");
}
extern "C" unsigned wonder_online_requests() { return serviceRequests; }
extern "C" void wonder_online_set_logger(void (*logger)(const char *)) { gameLogger = logger; }
extern "C" void wonder_online_set_listener(void (*listener)(void)) { changeListener = listener; }

extern "C" int wonder_online_prepare_host(const void *security, unsigned capacity) {
    if (!wonder_profile_enabled()) { status("Enable Online multiplayer before creating a room."); return 0; }
    std::lock_guard<std::mutex> guard(sessionMutex);
    stopActive(true);
    try {
        status("Creating room...");
        auto session = std::make_shared<Session>();
        session->http = Http::forService();
        char identity[65]; wonder_profile_fingerprint(identity, sizeof identity);
        json data = {{"identity", identity}, {"admission", admissionProof(security)}, {"capacity", capacity}};
        DWORD code = 0;
        const auto room = session->http.request("POST", "/rooms", &data, &code);
        if (code != 200) throw std::runtime_error("Room creation refused");
        if (!launch(session, room.at("code").get<std::string>(), room)) throw std::runtime_error("Connection initialization failed");
        status("Hosting. Friends can find this room in the game's room list."); return 1;
    } catch (const std::exception &) { status("Could not create an online room. Check the connection and try again."); logOnline("room creation failed"); return 0; }
}
// addresses: AddressEntry list (12 bytes each: IPv4 address, MAC, 2 reserved), or null.
extern "C" int wonder_online_publish_info(const void *info, const unsigned char *filters, unsigned filterCount,
                                          const unsigned char *addresses, unsigned addressCount) {
    auto active = currentSession();
    if (!active || active->node != 0 || active->lostReason) return 0;
    try {
        json data = {{"info", hex(info, INFO_SIZE)}};
        if (filters) { json list = json::array(); for (unsigned i = 0; i < filterCount && i < 32; ++i) list.push_back(hex(filters + i * 6, 6)); data["filters"] = list; }
        if (addresses) {
            json list = json::array();
            for (unsigned i = 0; i < addressCount && i < MAX_NODES; ++i) {
                uint32_t ip; std::memcpy(&ip, addresses + i * 12, 4);
                if (ip >= 0xa9fe7201u && ip < 0xa9fe7201u + 254) list.push_back({{"ip", ip}, {"mac", hex(addresses + i * 12 + 4, 6)}});
            }
            data["addresses"] = list;
        }
        DWORD code = 0;
        auto result = active->http.request("POST", "/rooms/" + active->code + "/info", &data, &code);
        if (code != 200) return 0;
        std::lock_guard<std::mutex> lock(active->mutex);
        if (unhex(result.at("info").get<std::string>(), active->info.data(), INFO_SIZE)) active->haveInfo = true;
        return 1;
    } catch (const std::exception &) { logOnline("room update failed"); return 0; }
}
namespace {
// Replaces the remembered room list with the service's. Throws if the service cannot be reached.
void refreshListing() {
    const auto response = Http::forService().request("GET", "/rooms");
    std::vector<ListedRoom> rooms;
    for (const auto &entry : response.at("rooms")) {
        ListedRoom room; room.code = entry.at("code").get<std::string>();
        if (room.code.size() != 32 || !unhex(entry.at("info").get<std::string>(), room.info.data(), INFO_SIZE)) continue;
        rooms.push_back(std::move(room));
    }
    std::lock_guard<std::mutex> lock(listedMutex);
    listedRooms = std::move(rooms);
}
// The listed room with this local communication id (8 bytes) and session id (16 bytes).
std::string findListed(const void *intent, const void *session) {
    std::lock_guard<std::mutex> lock(listedMutex);
    for (const auto &room : listedRooms)
        if (!std::memcmp(room.info.data(), intent, 8) && !std::memcmp(room.info.data() + 16, session, 16)) return room.code;
    return {};
}
}
extern "C" int wonder_online_scan(void *out, unsigned capacity) {
    if (!wonder_profile_enabled()) { status("Enable Online multiplayer before searching for rooms."); return -1; }
    try {
        status("Searching for online rooms...");
        refreshListing();
        std::lock_guard<std::mutex> lock(listedMutex);
        unsigned count = 0;
        for (const auto &room : listedRooms) {
            if (count >= capacity) break;
            std::memcpy(static_cast<unsigned char *>(out) + count++ * INFO_SIZE, room.info.data(), INFO_SIZE);
        }
        status(listedRooms.empty() ? "No online rooms found." : "Select a room in the game. Passwords are handled by the game.");
        return (int)count;
    } catch (...) { status("Could not search for online rooms. Check the connection."); return -1; }
}
// Joins the listed room whose session id matches. Returns the node, or -1 with a refusal:
// 1 room gone or admission denied, 2 full, 3 older game, 4 newer game, 5 rejected (already in it, or closed to new players).
extern "C" int wonder_online_prepare_join(const void *intent, const void *session_id, const void *security, unsigned version, int *refusal) {
    *refusal = 1;
    if (!wonder_profile_enabled()) { status("Enable Online multiplayer before joining a room."); return -1; }
    std::lock_guard<std::mutex> guard(sessionMutex);
    try {
        std::string code = findListed(intent, session_id);
        // A private reconnect (to a new host after the old one left) names a room this PC never scanned.
        if (code.empty()) { refreshListing(); code = findListed(intent, session_id); }
        if (code.empty()) { logOnline("the room to join is not listed (yet)"); return -1; }
        status("Joining online room...");
        stopActive(true);
        auto session = std::make_shared<Session>();
        session->http = Http::forService();
        char identity[65], name[33];
        wonder_profile_fingerprint(identity, sizeof identity); wonder_profile_name(name, sizeof name);
        json data = {{"identity", identity}, {"admission", admissionProof(security)}, {"name", name}, {"version", (int16_t)version}};
        DWORD result = 0;
        auto response = session->http.request("POST", "/rooms/" + code + "/join", &data, &result);
        if (result != 200) {
            const auto reason = response.value("reason", std::string());
            *refusal = reason == "full" ? 2 : reason == "older" ? 3 : reason == "newer" ? 4 : reason == "duplicate" || reason == "closed" ? 5 : 1;
            status(*refusal == 2 ? "This room is full." : reason == "closed" ? "This room is not accepting players right now." :
                   *refusal == 5 ? "This player identity is already in that room." :
                   *refusal == 3 || *refusal == 4 ? "That room is using a different game version." : "Could not join this room. Check the password or refresh the room list.");
            return -1;
        }
        if (!launch(session, code, response)) return -1;
        status("Joined. The game is finishing the connection.");
        return session->node;
    } catch (...) { status("Could not join this room. Refresh the game's room list."); return -1; }
}
extern "C" void wonder_online_disconnect() {
    std::lock_guard<std::mutex> guard(sessionMutex);
    if (currentSession()) status("Not in a room. Create or join one through Local Wireless.");
    stopActive(true);
}
// This PC's node in its room, or -1 when it has none (or lost it: see wonder_online_lost_reason).
extern "C" int wonder_online_node() {
    auto active = currentSession();
    return active && !active->lostReason ? active->node : -1;
}
extern "C" int wonder_online_lost_reason() { auto active = currentSession(); return active ? active->lostReason.load() : 0; }
extern "C" uint32_t wonder_online_identity() { auto active = currentSession(); return active ? active->actor : 0; }
extern "C" int wonder_online_info(void *out) {
    auto active = currentSession();
    if (!active || active->lostReason) return 0;
    std::lock_guard<std::mutex> lock(active->mutex);
    if (!active->haveInfo) return 0;
    std::memcpy(out, active->info.data(), INFO_SIZE); return 1;
}
// A node's in-game IPv4 address from the room's node table, or 0; and the reverse, or -1.
extern "C" uint32_t wonder_online_node_ip(int target) {
    auto active = currentSession();
    if (!active || target < 0 || target >= (int)MAX_NODES) return 0;
    std::lock_guard<std::mutex> lock(active->mutex);
    const unsigned char *entry = active->info.data() + 0x68 + target * 0x40;
    if (!active->haveInfo || !entry[11]) return 0;
    uint32_t ip; std::memcpy(&ip, entry, 4); return ip;
}
extern "C" int wonder_online_ip_node(uint32_t ip) {
    auto active = currentSession();
    if (!active || !ip) return -1;
    std::lock_guard<std::mutex> lock(active->mutex);
    if (!active->haveInfo) return -1;
    for (unsigned n = 0; n < MAX_NODES; ++n) {
        const unsigned char *entry = active->info.data() + 0x68 + n * 0x40;
        uint32_t value; std::memcpy(&value, entry, 4);
        if (entry[11] && value == ip) return (int)n;
    }
    return -1;
}
extern "C" int wonder_online_reject(int target) {
    auto active = currentSession();
    if (!active || active->node != 0 || target < 1 || target >= (int)MAX_NODES) return 0;
    try { DWORD code = 0; json data = {{"node", target}}; active->http.request("POST", "/rooms/" + active->code + "/reject", &data, &code); return code == 200; }
    catch (...) { return 0; }
}
// Sends one datagram to a node, or to every connected node for 0xff. Lost like UDP if a channel is not open.
extern "C" int wonder_online_send(int target, uint16_t sourcePort, uint16_t port, const void *data, unsigned size) {
    auto active = currentSession();
    if (!active || active->lostReason || size > PAYLOAD_MAX || (target != 0xff && (target < 0 || target >= (int)MAX_NODES))) return 0;
    std::vector<std::pair<std::shared_ptr<Peer>, std::shared_ptr<rtc::DataChannel>>> channels;
    {
        std::lock_guard<std::mutex> lock(active->mutex);
        for (auto &[n, peer] : active->peers)
            if ((target == 0xff || target == n) && peer->open)
                if (auto channel = peer->channel()) channels.emplace_back(peer, channel);
    }
    std::vector<std::byte> wire(HEADER + size);
    const unsigned char header[HEADER] = {'W', 5, (unsigned char)active->node, (unsigned char)target,
                                          (unsigned char)sourcePort, (unsigned char)(sourcePort >> 8), (unsigned char)port, (unsigned char)(port >> 8)};
    std::memcpy(wire.data(), header, HEADER);
    if (size) std::memcpy(wire.data() + HEADER, data, size);
    for (auto &[peer, channel] : channels) {
        try { if (channel->send(wire.data(), wire.size())) { peer->sentPackets++; peer->sentBytes += (unsigned)wire.size(); } } catch (...) {}
    }
    return 1;
}
// Takes the oldest datagram for a port. A node the game has not yet seen in its NetworkInfo (accepted) is held
// back briefly, so the game never hears from a member before it knows the member is there.
extern "C" int wonder_online_receive(void *data, unsigned capacity, uint16_t port, unsigned accepted, int *source, uint16_t *sourcePort) {
    auto active = currentSession();
    if (!active) return -1;
    const uint64_t now = nowUs();
    std::lock_guard<std::mutex> lock(active->queueMutex);
    for (auto it = active->packets.begin(); it != active->packets.end(); ++it) {
        if (it->port != port) continue;
        if (!(accepted & (1u << it->source)) && now - it->arrived < HOLD_MS * 1000ull) continue;
        const uint64_t waited = now - it->arrived;
        active->waitTotalUs += waited; active->waitCount++;
        if (waited > active->waitMaxUs) active->waitMaxUs = waited;
        unsigned size = std::min<unsigned>((unsigned)it->payload.size(), capacity);
        std::memcpy(data, it->payload.data(), size);
        *source = it->source; *sourcePort = it->sourcePort;
        active->packets.erase(it);
        return (int)size;
    }
    return -1;
}
extern "C" unsigned wonder_online_open_mask() {
    auto active = currentSession();
    if (!active) return 0;
    unsigned mask = 0;
    std::lock_guard<std::mutex> lock(active->mutex);
    for (auto &[n, peer] : active->peers) if (peer->open) mask |= 1u << n;
    return mask;
}
extern "C"
#ifdef _WIN32
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
int wonder_online_ui(int action, void *data, unsigned size) {
    auto active = currentSession();
    try {
        if (action == WONDER_UI_GET && size == sizeof(WonderOnlineView)) {
            auto *view = static_cast<WonderOnlineView *>(data); std::memset(view, 0, sizeof *view);
            wonder_profile_name(view->name, sizeof view->name); view->enabled = wonder_profile_enabled(); view->privacy = wonder_profile_privacy();
            std::string text;
            if (active && !active->lostReason) {
                unsigned players = 0, open = 0, relayed = 0;
                std::lock_guard<std::mutex> lock(active->mutex);
                for (unsigned n = 0; n < MAX_NODES; ++n) players += (active->members >> n) & 1;
                for (auto &[n, peer] : active->peers) { open += peer->open; relayed += peer->open && peer->route == 2; }
                // (whole formats: the overlay translates them, gpu/vk/menu_i18n.h)
                static const char *const formats[2][4] = {
                    {"Hosting: %u of %u PCs. %u of %u connections open.",
                     "Hosting: %u of %u PCs. %u of %u connections open through Cloudflare TURN.",
                     "Hosting: %u of %u PCs. %u of %u connections open (direct P2P).",
                     "Hosting: %u of %u PCs. %u of %u connections open (%u through TURN)."},
                    {"In a room: %u of %u PCs. %u of %u connections open.",
                     "In a room: %u of %u PCs. %u of %u connections open through Cloudflare TURN.",
                     "In a room: %u of %u PCs. %u of %u connections open (direct P2P).",
                     "In a room: %u of %u PCs. %u of %u connections open (%u through TURN)."}};
                const int route = !open ? 0 : relayed == open ? 1 : relayed ? 3 : 2;
                char line[160];
                std::snprintf(line, sizeof line, formats[active->node != 0][route], players, (unsigned)active->capacity, open,
                              (unsigned)active->peers.size(), relayed);
                text = line;
            } else { std::lock_guard<std::mutex> lock(statusMutex); text = statusText; }
            if (!wonder_profile_available()) text = "Online profile unavailable. Check user/online/profile.json and restart the game.";
            std::snprintf(view->status, sizeof view->status, "%s", text.c_str()); return 1;
        }
        if (!data) return 0;
        if (action == WONDER_UI_NAME && size > 0 && size <= 33 && static_cast<char *>(data)[size - 1] == 0) return wonder_profile_set_name(static_cast<char *>(data));
        if (size != sizeof(int)) return 0;
        if (action == WONDER_UI_ENABLE) return wonder_profile_set_enabled(*static_cast<int *>(data));
        if (action == WONDER_UI_PRIVACY) return wonder_profile_set_privacy(*static_cast<int *>(data));
    } catch (...) { return 0; }
    return 0;
}
