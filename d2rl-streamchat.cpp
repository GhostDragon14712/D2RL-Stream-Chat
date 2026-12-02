#define NOMINMAX
#define SECURITY_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <security.h>
#include <schannel.h>
#include <D2RLPlugin/api.h>
#include <D2RLPlugin/logging.h>
#include <D2RLPlugin/shared_events.h>

#include "plugin_abi.h"
#ifndef D2RL_STREAMCHAT_VERSION
#define D2RL_STREAMCHAT_VERSION "0.0.0-dev"
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "secur32.lib")

namespace {

// ============================================================================
// Plugin Metadata
// ============================================================================
constexpr D2RL::PluginInfo kPluginInfo = {
    .infoSize = sizeof(D2RL::PluginInfo),
    .abiVersion = D2RL_STREAMCHAT_PLUGIN_ABI_VERSION,
    .id = "d2rl-streamchat",
    .name = "D2R Stream Chat",
    .version = D2RL_STREAMCHAT_VERSION,
    .author = "GhostDragon14712",
    .description = "Streams Twitch & YouTube live chat directly into D2R native in-game chat.",
    .flags = D2RL::PluginFlags::Client,
    .reserved = {0, 0, 0, 0},
};

static_assert(D2RL_STREAMCHAT_PLUGIN_ABI_VERSION == D2RL_PLUGIN_ABI_VERSION,
              "The declared plugin ABI no longer matches the SDK headers; update plugin_abi.h and review the ABI notes.");

enum class Platform : uint8_t {
    Twitch,
    YouTube,
    System
};

enum class PrefixMode : uint8_t {
    Twitch,  // [Twitch]
    TTV,     // [TTV]
    None     // (no prefix)
};

enum class YtPrefixMode : uint8_t {
    YT,       // [YT]
    YouTube,  // [YouTube]
    None      // (no prefix)
};

struct ChatMessage {
    Platform platform;
    std::string author;
    std::string text;
    std::string timeStr;
    std::chrono::steady_clock::time_point timestamp;
};

// Global State
static const D2RL::PluginContext* g_context = nullptr;
static const D2RL::ThreadService* g_threads = nullptr;
static const D2RL::LifecycleService* g_lifecycle = nullptr;
static const D2RL::ChatCommandService* g_chatCommands = nullptr;
static const D2RL::HttpService* g_http = nullptr;

static std::atomic<bool> g_inGameSession{false};
static std::atomic<PrefixMode> g_prefixMode{PrefixMode::Twitch};
static std::atomic<YtPrefixMode> g_ytPrefixMode{YtPrefixMode::YT};
static std::atomic<bool> g_botFilter{true};
static std::atomic<bool> g_enableDevCommands{false};

// Layout style: single-line vs two-line
enum class ChatLayoutMode : uint8_t {
    SingleLine,
    TwoLine
};
static std::atomic<ChatLayoutMode> g_chatLayoutMode{ChatLayoutMode::SingleLine};

// Colors configuration for native chat formatting
static std::mutex g_colorMutex;
static std::string g_twitchPrefixColor = "purple";
static std::string g_twitchMessageColor = "white";
static std::string g_youtubePrefixColor = "red";
static std::string g_youtubeMessageColor = "white";

static inline std::string NormalizeColorName(const std::string& input) {
    std::string s = input;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(0, 1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });

    if (lower == "white" || lower == "0") return "white";
    if (lower == "red" || lower == "1") return "red";
    if (lower == "green" || lower == "bright_green" || lower == "brightgreen" || lower == "2") return "green";
    if (lower == "blue" || lower == "3") return "blue";
    if (lower == "gold" || lower == "4") return "gold";
    if (lower == "gray" || lower == "grey" || lower == "5") return "gray";
    if (lower == "black" || lower == "6") return "black";
    if (lower == "tan" || lower == "khaki" || lower == "7") return "tan";
    if (lower == "orange" || lower == "amber" || lower == "8") return "orange";
    if (lower == "yellow" || lower == "9") return "yellow";
    if (lower == "dark_green" || lower == "darkgreen" || lower == "10" || lower == ":") return "dark_green";
    if (lower == "purple" || lower == "magenta" || lower == "11" || lower == ";") return "purple";
    if (lower == "light_green" || lower == "lightgreen" || lower == "12" || lower == "<") return "light_green";
    if (lower == "none" || lower == "off" || lower == "default") return "default";
    return lower;
}

static inline uint8_t ColorNameToByte(const std::string& colorName, uint8_t defaultByte = 4) {
    std::string s = colorName;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    if (s == "white" || s == "0") return 0;
    if (s == "red" || s == "1") return 1;
    if (s == "green" || s == "bright_green" || s == "brightgreen" || s == "2") return 2;
    if (s == "blue" || s == "3") return 3;
    if (s == "gold" || s == "4") return 4;
    if (s == "gray" || s == "grey" || s == "5") return 5;
    if (s == "black" || s == "6") return 6;
    if (s == "tan" || s == "khaki" || s == "7") return 7;
    if (s == "orange" || s == "amber" || s == "8") return 8;
    if (s == "yellow" || s == "9") return 9;
    if (s == "dark_green" || s == "darkgreen" || s == "10" || s == ":") return 10;
    if (s == "purple" || s == "magenta" || s == "11" || s == ";") return 11;
    if (s == "light_green" || s == "lightgreen" || s == "12" || s == "<") return 12;
    return defaultByte;
}

static std::mutex g_configMutex;

static std::wstring GetPluginLogFilePath() {
    if (g_context && g_context->pluginLogPath && g_context->pluginLogPath[0] != L'\0') {
        return std::wstring(g_context->pluginLogPath);
    }
    if (g_context && g_context->pluginDirectory && g_context->pluginDirectory[0] != L'\0') {
        std::wstring dir = g_context->pluginDirectory;
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') {
            dir += L'\\';
        }
        return dir + L"d2rl-streamchat.log";
    }
    return L"d2rl-streamchat.log";
}

static void WriteLog(const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    // 1. Send via proper PluginSDK logging mechanism
    if (g_context) {
        g_context->LogInfo(buf);
    }

    // 2. Write directly to d2rl-streamchat.log with timestamp
    std::wstring logPath = GetPluginLogFilePath();
    FILE* f = _wfopen(logPath.c_str(), L"a+");
    if (!f) {
        f = fopen("d2rl-streamchat.log", "a+");
    }
    if (f) {
        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        char timeBuf[32] = {};
        std::strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
        std::fprintf(f, "[%s] %s\n", timeBuf, buf);
        std::fflush(f);
        std::fclose(f);
    }
}

// Dev & Diagnostic logger: Completely bypassed with zero overhead when enable_dev_commands = false
static void WriteDevLog(const char* fmt, ...) {
    if (!g_enableDevCommands.load()) {
        return;
    }
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    if (g_context) {
        g_context->LogInfo(buf);
    }

    std::wstring logPath = GetPluginLogFilePath();
    FILE* f = _wfopen(logPath.c_str(), L"a+");
    if (!f) {
        f = fopen("d2rl-streamchat.log", "a+");
    }
    if (f) {
        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        char timeBuf[32] = {};
        std::strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
        std::fprintf(f, "[%s] %s\n", timeBuf, buf);
        std::fflush(f);
        std::fclose(f);
    }
}

#pragma pack(push, 8)
struct D2RStringRef {
    const char* data;
    uint64_t length;
};
#pragma pack(pop)

using PushClientChatEntryFn = void(__fastcall*)(const D2RStringRef* stringRef, uint8_t color, uint64_t unused, uint64_t arg1, uint64_t arg2, void* ptr1, void* ptr2) noexcept;

static bool PushClientChatDirect(const char* text, uint8_t color = 4) {
    if (!text || !text[0]) return false;

    static PushClientChatEntryFn s_fnPushClient = nullptr;
    static bool s_resolved = false;

    if (!s_resolved) {
        s_resolved = true;
        HMODULE hCore = GetModuleHandleA("D2RCore.dll");
        if (!hCore) hCore = GetModuleHandleA("d2rcore.dll");
        if (hCore) {
            s_fnPushClient = reinterpret_cast<PushClientChatEntryFn>(GetProcAddress(hCore, "PushClientChatEntry"));
        }
    }

    if (!s_fnPushClient) return false;

    D2RStringRef ref{ text, static_cast<uint64_t>(std::strlen(text)) };

    __try {
        s_fnPushClient(&ref, color, 0, 0, 0, nullptr, nullptr);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        WriteDevLog("[StreamChat] PushClientChatEntry exception: 0x%08X", GetExceptionCode());
        return false;
    }
}

static bool SendToNativeChat(const char* formattedMessage, uint8_t defaultColor = 4) {
    if (!formattedMessage || !formattedMessage[0]) return false;
    // Exclusively client-side delivery: 0 network packets sent in multiplayer/TCP, impossible to spam or grief other players
    return PushClientChatDirect(formattedMessage, defaultColor);
}

struct QueuedMessage {
    std::string text;
    uint8_t defaultColor = 4;
};

static void __cdecl DeliverMessageCallback(const D2RL::PluginContext*, void* userData) noexcept {
    auto* qm = static_cast<QueuedMessage*>(userData);
    if (qm) {
        SendToNativeChat(qm->text.c_str(), qm->defaultColor);
        delete qm;
    }
}

static void QueueMessageToMainThread(std::string text, uint8_t defaultColor = 4) {
    // Callers are the Twitch and YouTube worker threads. The line must reach the
    // UI thread or not at all: calling into the game from here would be an engine
    // call off the UI thread, which is a crash rather than a missing message.
    if (g_context && g_threads && D2RL::HasThreadServiceField(g_threads, D2RL::ThreadServiceRequiredSize)) {
        auto* qm = new QueuedMessage{ std::move(text), defaultColor };
        if (g_threads->runOnUiThread(g_context, DeliverMessageCallback, qm) == D2RL::Threads::Result::Success) {
            return;
        }
        delete qm;
    }
    WriteDevLog("[StreamChat] Dropped a chat line: the UI thread queue is unavailable.");
}

static auto GetCurrentTimeStr() -> std::string {
    const auto now = std::chrono::system_clock::now();
    const auto timeT = std::chrono::system_clock::to_time_t(now);
    struct tm buf {};
    localtime_s(&buf, &timeT);
    char out[16];
    std::snprintf(out, sizeof(out), "%02d:%02d", buf.tm_hour, buf.tm_min);
    return std::string(out);
}

static std::mutex g_chatMutex;
static std::deque<ChatMessage> g_messages;

static void AddMessage(Platform platform, std::string author, std::string text, bool sendToNative = true) {
    std::lock_guard<std::mutex> lock(g_chatMutex);

    ChatMessage msg;
    msg.platform = platform;
    msg.author = std::move(author);
    msg.text = std::move(text);
    msg.timeStr = GetCurrentTimeStr();
    msg.timestamp = std::chrono::steady_clock::now();

    if (g_botFilter.load() && !msg.text.empty() && msg.text[0] == '!') {
        return;
    }

    std::string prefixColorStr, msgColorStr;
    {
        std::lock_guard<std::mutex> lk(g_colorMutex);
        if (platform == Platform::Twitch) {
            prefixColorStr = g_twitchPrefixColor;
            msgColorStr = g_twitchMessageColor;
        } else if (platform == Platform::YouTube) {
            prefixColorStr = g_youtubePrefixColor;
            msgColorStr = g_youtubeMessageColor;
        } else {
            prefixColorStr = "gold";
            msgColorStr = "white";
        }
    }

    std::string prefix;
    if (platform == Platform::Twitch) {
        PrefixMode pMode = g_prefixMode.load();
        if (pMode == PrefixMode::TTV) prefix = "[TTV] ";
        else if (pMode == PrefixMode::Twitch) prefix = "[Twitch] ";
    } else if (platform == Platform::YouTube) {
        YtPrefixMode ytMode = g_ytPrefixMode.load();
        if (ytMode == YtPrefixMode::YT) prefix = "[YT] ";
        else if (ytMode == YtPrefixMode::YouTube) prefix = "[YouTube] ";
    } else {
        prefix = "[Stream] ";
    }

    // Clean prefix and author to guarantee zero line breaks between prefix and name
    std::string cleanPrefix;
    cleanPrefix.reserve(prefix.length());
    for (char c : prefix) {
        if (c != '\r' && c != '\n') cleanPrefix.push_back(c);
    }

    std::string cleanAuthor;
    cleanAuthor.reserve(msg.author.length());
    for (char c : msg.author) {
        if (c != '\r' && c != '\n') cleanAuthor.push_back(c);
    }
    while (!cleanAuthor.empty() && (cleanAuthor.front() == ' ' || cleanAuthor.front() == '\t')) cleanAuthor.erase(0, 1);
    while (!cleanAuthor.empty() && (cleanAuthor.back() == ' ' || cleanAuthor.back() == '\t')) cleanAuthor.pop_back();

    if (g_context && g_enableDevCommands.load()) {
        char consoleLine[512];
        std::snprintf(consoleLine, sizeof(consoleLine), "%s%s: %s", cleanPrefix.c_str(), cleanAuthor.c_str(), msg.text.c_str());
        g_context->WriteConsoleMessage(consoleLine);
    }

    if (sendToNative && g_inGameSession.load()) {
        uint8_t defaultPfxByte = (platform == Platform::YouTube) ? 1 : (platform == Platform::Twitch ? 11 : 4);
        uint8_t pfxByte = ColorNameToByte(prefixColorStr, defaultPfxByte);
        uint8_t msgByte = ColorNameToByte(msgColorStr, 0);

        if (g_chatLayoutMode.load() == ChatLayoutMode::TwoLine) {
            // Line 1: [Prefix] Author: (unified on one solid line, no automatic line break)
            std::string line1 = cleanPrefix + cleanAuthor + ":";
            QueueMessageToMainThread(std::move(line1), pfxByte);

            // Line 2: Message body (indented, line breaks preserved if multi-line)
            std::string textRemaining = msg.text;
            size_t pos = 0;
            while ((pos = textRemaining.find('\n')) != std::string::npos) {
                std::string lineSegment = "  " + textRemaining.substr(0, pos);
                while (!lineSegment.empty() && lineSegment.back() == '\r') lineSegment.pop_back();
                QueueMessageToMainThread(std::move(lineSegment), msgByte);
                textRemaining.erase(0, pos + 1);
            }
            if (!textRemaining.empty()) {
                std::string lastSegment = "  " + textRemaining;
                while (!lastSegment.empty() && lastSegment.back() == '\r') lastSegment.pop_back();
                QueueMessageToMainThread(std::move(lastSegment), msgByte);
            }
        } else {
            std::string nativeLine = (!cleanPrefix.empty() ? cleanPrefix : "") + cleanAuthor + ": " + msg.text;
            QueueMessageToMainThread(std::move(nativeLine), pfxByte);
        }
    }

    g_messages.push_back(std::move(msg));
    while (g_messages.size() > 80) {
        g_messages.pop_front();
    }
}

// ============================================================================
// Twitch IRC Client (TLS only)
// ============================================================================
// Twitch documents irc.chat.twitch.tv:6697 as the secure IRC endpoint. The
// plaintext ports the client used before (6667, then 80) put PASS oauth:<token>
// on the wire in the clear, so they are gone: there is a single TLS attempt and
// a failed handshake or certificate check is reported to the player instead of
// being retried unencrypted.
static std::atomic<bool> g_twitchRunning{false};
static std::atomic<bool> g_twitchConnected{false};
static std::thread g_twitchThread;
static std::string g_activeTwitchChannel;
static std::string g_twitchOAuthToken;
static std::string g_twitchUsername;
static std::atomic<SOCKET> g_twitchSocket{INVALID_SOCKET};

// Outgoing IRC lines wait here for the worker thread, which is the only thread
// that touches the TLS context: Schannel must not encrypt from two threads.
static std::mutex g_twitchSendMutex;
static std::deque<std::string> g_twitchSendQueue;
static constexpr size_t kTwitchSendQueueLimit = 64;

// Twitch echoes our own PRIVMSG back on the same connection. /tr is shown locally the
// moment it is queued, so the echo is dropped instead of printing the line twice.
struct SentTwitchEcho {
    std::string text;
    std::chrono::steady_clock::time_point at;
};
static std::mutex g_sentEchoMutex;
static std::deque<SentTwitchEcho> g_sentEchoes;
static constexpr size_t kSentEchoLimit = 16;
static constexpr std::chrono::seconds kSentEchoWindow{30};
static std::mutex g_twitchLoginMutex;
static std::string g_twitchLogin;

static void RememberSentTwitchMessage(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_sentEchoMutex);
    while (g_sentEchoes.size() >= kSentEchoLimit) g_sentEchoes.pop_front();
    g_sentEchoes.push_back({text, std::chrono::steady_clock::now()});
}

// Last connection failure, shown by /twitch status after the chat line scrolls.
static std::mutex g_twitchErrorMutex;
static std::string g_twitchLastError;

static void StartTwitchClient(std::string channel);

static auto SecStatusText(SECURITY_STATUS status) -> std::string {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(status));
    return std::string(buf);
}

// Minimal blocking TLS client channel for the IRC stream. Certificates are
// validated by the system chain policy including the host name; a failure is
// returned as an error and the connection is dropped.
class TwitchTlsChannel {
public:
    TwitchTlsChannel() = default;
    TwitchTlsChannel(const TwitchTlsChannel&) = delete;
    TwitchTlsChannel& operator=(const TwitchTlsChannel&) = delete;
    ~TwitchTlsChannel() { Close(); }

    auto Connect(const char* host, const char* port, std::string& error) -> bool {
        struct addrinfo hints {}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
            error = std::string("cannot resolve ") + host;
            return false;
        }

        SOCKET connected = INVALID_SOCKET;
        for (struct addrinfo* it = res; it != nullptr; it = it->ai_next) {
            SOCKET candidate = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
            if (candidate == INVALID_SOCKET) continue;
            if (connect(candidate, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) {
                connected = candidate;
                break;
            }
            closesocket(candidate);
        }
        freeaddrinfo(res);

        if (connected == INVALID_SOCKET) {
            error = std::string("cannot reach ") + host + ":" + port;
            return false;
        }

        // Bound the blocking calls so a stalled peer cannot hold up unload.
        DWORD timeoutMs = 5000;
        setsockopt(connected, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
        setsockopt(connected, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

        m_sock = connected;
        m_host = host;

        if (!RunHandshake({}, error)) {
            Close();
            return false;
        }
        if (!QueryStreamSizes(error)) {
            Close();
            return false;
        }
        return true;
    }

    auto Send(const char* data, int size, std::string& error) -> bool {
        if (!m_streamSizesValid) {
            error = std::string("TLS stream sizes are unavailable");
            return false;
        }

        int offset = 0;
        while (offset < size) {
            const unsigned long chunk = std::min<unsigned long>(
                static_cast<unsigned long>(size - offset), m_streamSizes.cbMaximumMessage);

            // EncryptMessage needs caller-provided header and trailer space in
            // one contiguous record; passing NULL there fails with
            // SEC_E_ENCRYPT_FAILURE.
            const size_t sealedSize = static_cast<size_t>(m_streamSizes.cbHeader) + chunk + m_streamSizes.cbTrailer;
            std::vector<char> sealed(sealedSize, 0);
            char* base = sealed.data();

            SecBuffer buffers[4] = {
                {m_streamSizes.cbHeader, SECBUFFER_STREAM_HEADER, base},
                {chunk, SECBUFFER_DATA, base + m_streamSizes.cbHeader},
                {m_streamSizes.cbTrailer, SECBUFFER_STREAM_TRAILER, base + m_streamSizes.cbHeader + chunk},
                {0, SECBUFFER_EMPTY, nullptr},
            };
            std::memcpy(buffers[1].pvBuffer, data + offset, chunk);

            SecBufferDesc desc { SECBUFFER_VERSION, 4, buffers };
            const SECURITY_STATUS status = EncryptMessage(&m_ctx, 0, &desc, 0);
            if (status != SEC_E_OK) {
                error = "TLS encrypt failed (Schannel " + SecStatusText(status) + ")";
                return false;
            }

            const unsigned long total = buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer;
            if (!SendRaw(base, total, error)) return false;
            offset += static_cast<int>(chunk);
        }
        return true;
    }

    // >0 decrypted bytes, 0 nothing available yet, -1 closed, -2 error.
    auto Receive(char* out, int capacity, std::string& error) -> int {
        for (;;) {
            if (m_plainOffset < m_plain.size()) {
                const size_t take = std::min<size_t>(m_plain.size() - m_plainOffset, static_cast<size_t>(capacity));
                std::memcpy(out, m_plain.data() + m_plainOffset, take);
                m_plainOffset += take;
                if (m_plainOffset >= m_plain.size()) {
                    m_plain.clear();
                    m_plainOffset = 0;
                }
                return static_cast<int>(take);
            }

            const int decrypted = DecryptAvailable(error);
            if (decrypted < 0) return decrypted;
            if (decrypted > 0) continue;

            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(m_sock, &readSet);
            timeval wait { 0, 100 * 1000 };
            const int ready = select(0, &readSet, nullptr, nullptr, &wait);
            if (ready == 0) return 0;
            if (ready == SOCKET_ERROR) {
                error = "TLS wait failed (Winsock error " + std::to_string(WSAGetLastError()) + ")";
                return -2;
            }

            unsigned char chunk[8192];
            const int received = recv(m_sock, reinterpret_cast<char*>(chunk), sizeof(chunk), 0);
            if (received == 0) return -1;
            if (received < 0) {
                const int winsockError = WSAGetLastError();
                if (winsockError == WSAEWOULDBLOCK || winsockError == WSAETIMEDOUT) return 0;
                error = "TLS read failed (Winsock error " + std::to_string(winsockError) + ")";
                return -2;
            }
            m_raw.insert(m_raw.end(), chunk, chunk + received);
        }
    }

    auto Socket() const -> SOCKET { return m_sock; }

    void Close() {
        if (m_ctxValid) {
            DeleteSecurityContext(&m_ctx);
            m_ctxValid = false;
        }
        if (m_credValid) {
            FreeCredentialsHandle(&m_cred);
            m_credValid = false;
        }
        if (m_sock != INVALID_SOCKET) {
            closesocket(m_sock);
            m_sock = INVALID_SOCKET;
        }
        m_raw.clear();
        m_plain.clear();
        m_plainOffset = 0;
    }

private:
    auto QueryStreamSizes(std::string& error) -> bool {
        SecPkgContext_StreamSizes sizes {};
        const SECURITY_STATUS status = QueryContextAttributesW(&m_ctx, SECPKG_ATTR_STREAM_SIZES, &sizes);
        if (status != SEC_E_OK) {
            error = "TLS stream sizes unavailable (Schannel " + SecStatusText(status) + ")";
            return false;
        }
        m_streamSizes = sizes;
        m_streamSizesValid = true;
        return true;
    }

    auto RunHandshake(std::vector<unsigned char> pending, std::string& error) -> bool {
        if (!m_credValid) {
            SCHANNEL_CRED cred {};
            cred.dwVersion = SCHANNEL_CRED_VERSION;
            cred.dwFlags = SCH_USE_STRONG_CRYPTO;
            cred.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
            TimeStamp expiry {};
            const SECURITY_STATUS status = AcquireCredentialsHandleW(
                nullptr, const_cast<SEC_WCHAR*>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                &cred, nullptr, nullptr, &m_cred, &expiry);
            if (status != SEC_E_OK) {
                error = "cannot create TLS credentials (Schannel " + SecStatusText(status) + ")";
                return false;
            }
            m_credValid = true;
        }

        const std::wstring target(m_host.begin(), m_host.end());
        // No ISC_REQ_MANUAL_CRED_VALIDATION: Schannel chains and name-checks the
        // server certificate itself against system policy and `target`, which is
        // the same check the manual path made with more code.
        const DWORD requestFlags =
            ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
            ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;

        std::vector<unsigned char> input = std::move(pending);

        for (int step = 0; step < 32; ++step) {
            SecBuffer outBuffer { 0, SECBUFFER_TOKEN, nullptr };
            SecBufferDesc outDesc { SECBUFFER_VERSION, 1, &outBuffer };
            SecBuffer inBuffers[2] = {
                {static_cast<unsigned long>(input.size()), SECBUFFER_TOKEN, input.empty() ? nullptr : input.data()},
                {0, SECBUFFER_EMPTY, nullptr},
            };
            SecBufferDesc inDesc { SECBUFFER_VERSION, 2, inBuffers };

            DWORD outFlags = 0;
            TimeStamp expiry {};
            const SECURITY_STATUS status = InitializeSecurityContextW(
                &m_cred, m_ctxValid ? &m_ctx : nullptr, const_cast<SEC_WCHAR*>(target.c_str()),
                requestFlags, 0, 0, input.empty() ? nullptr : &inDesc, 0,
                &m_ctx, &outDesc, &outFlags, &expiry);
            m_ctxValid = true;

            if (outBuffer.cbBuffer != 0 && outBuffer.pvBuffer != nullptr) {
                const bool sent = SendRaw(outBuffer.pvBuffer, outBuffer.cbBuffer, error);
                FreeContextBuffer(outBuffer.pvBuffer);
                if (!sent) return false;
            }

            const bool hasExtra = inBuffers[1].BufferType == SECBUFFER_EXTRA && inBuffers[1].cbBuffer < input.size();

            if (status == SEC_E_OK) {
                if (hasExtra) {
                    m_raw.insert(m_raw.end(), input.end() - inBuffers[1].cbBuffer, input.end());
                }
                return true;
            }

            if (status == SEC_I_CONTINUE_NEEDED || status == SEC_E_INCOMPLETE_MESSAGE) {
                // On SEC_I_CONTINUE_NEEDED Schannel has consumed the input it
                // understood: only SECBUFFER_EXTRA survives, everything else must
                // not be fed back. On SEC_E_INCOMPLETE_MESSAGE nothing was
                // consumed, so the whole buffer is supplied again with more data.
                if (status == SEC_I_CONTINUE_NEEDED) {
                    if (hasExtra) {
                        input.erase(input.begin(), input.end() - inBuffers[1].cbBuffer);
                    } else {
                        input.clear();
                    }
                }
                unsigned char chunk[4096];
                const int received = recv(m_sock, reinterpret_cast<char*>(chunk), sizeof(chunk), 0);
                if (received == 0) {
                    error = std::string("the server closed during the TLS handshake");
                    return false;
                }
                if (received < 0) {
                    error = "TLS handshake read failed (Winsock error " + std::to_string(WSAGetLastError()) + ")";
                    return false;
                }
                input.insert(input.end(), chunk, chunk + received);
                continue;
            }

            if (status == SEC_E_UNTRUSTED_ROOT || status == SEC_E_CERT_EXPIRED ||
                status == SEC_E_WRONG_PRINCIPAL) {
                error = "the certificate for " + m_host + " was rejected (Schannel " +
                        SecStatusText(status) + ")";
                return false;
            }
            error = "TLS handshake failed (Schannel " + SecStatusText(status) + ")";
            return false;
        }

        error = std::string("TLS handshake did not complete");
        return false;
    }

    // 1 plaintext produced, 0 needs more bytes, -1 closed, -2 error.
    auto DecryptAvailable(std::string& error) -> int {
        while (!m_raw.empty()) {
            SecBuffer buffers[4] = {
                {static_cast<unsigned long>(m_raw.size()), SECBUFFER_DATA, m_raw.data()},
                {0, SECBUFFER_EMPTY, nullptr},
                {0, SECBUFFER_EMPTY, nullptr},
                {0, SECBUFFER_EMPTY, nullptr},
            };
            SecBufferDesc desc { SECBUFFER_VERSION, 4, buffers };
            const SECURITY_STATUS status = DecryptMessage(&m_ctx, &desc, 0, nullptr);

            if (status == SEC_E_INCOMPLETE_MESSAGE) return 0;
            if (status == SEC_I_CONTEXT_EXPIRED) return -1;
            if (status == SEC_I_RENEGOTIATE) {
                std::vector<unsigned char> pending(m_raw.begin(), m_raw.end());
                m_raw.clear();
                if (!RunHandshake(std::move(pending), error)) return -2;
                continue;
            }
            if (status != SEC_E_OK) {
                error = "TLS decrypt failed (Schannel " + SecStatusText(status) + ")";
                return -2;
            }

            size_t extraBytes = 0;
            for (int i = 0; i < 4; ++i) {
                if (buffers[i].BufferType == SECBUFFER_DATA && buffers[i].cbBuffer != 0) {
                    m_plain.insert(m_plain.end(),
                                   static_cast<const char*>(buffers[i].pvBuffer),
                                   static_cast<const char*>(buffers[i].pvBuffer) + buffers[i].cbBuffer);
                } else if (buffers[i].BufferType == SECBUFFER_EXTRA) {
                    extraBytes = buffers[i].cbBuffer;
                }
            }

            if (extraBytes != 0 && extraBytes < m_raw.size()) {
                m_raw.erase(m_raw.begin(), m_raw.end() - extraBytes);
            } else {
                m_raw.clear();
            }

            if (!m_plain.empty()) return 1;
        }
        return 0;
    }

    auto SendRaw(const void* data, unsigned long size, std::string& error) -> bool {
        const char* bytes = static_cast<const char*>(data);
        unsigned long sent = 0;
        while (sent < size) {
            const int result = send(m_sock, bytes + sent, static_cast<int>(size - sent), 0);
            if (result == SOCKET_ERROR) {
                error = "TLS write failed (Winsock error " + std::to_string(WSAGetLastError()) + ")";
                return false;
            }
            sent += static_cast<unsigned long>(result);
        }
        return true;
    }

    SOCKET m_sock = INVALID_SOCKET;
    std::string m_host;
    CredHandle m_cred {};
    CtxtHandle m_ctx {};
    bool m_credValid = false;
    bool m_ctxValid = false;
    std::vector<unsigned char> m_raw;   // received but not yet decrypted
    std::vector<char> m_plain;          // decrypted, waiting for the reader
    size_t m_plainOffset = 0;
    SecPkgContext_StreamSizes m_streamSizes {};
    bool m_streamSizesValid = false;
};

static void SetTwitchLastError(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_twitchErrorMutex);
    g_twitchLastError = text;
}

static auto GetTwitchLastError() -> std::string {
    std::lock_guard<std::mutex> lock(g_twitchErrorMutex);
    return g_twitchLastError;
}

static void ReportTwitchConnectionProblem(const std::string& reason) {
    SetTwitchLastError(reason);
    WriteLog("[Twitch] %s", reason.c_str());
    AddMessage(Platform::System, "StreamChat", "Twitch " + reason);
}

// Outgoing lines are queued for the worker thread. Returns false when there is
// no secure connection to send them on, so /tr can report the failure.
static bool SendTwitchMessageToChannel(const std::string& text) {
    if (!g_twitchConnected.load()) {
        return false;
    }

    std::string chan;
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        // An anonymous connection cannot send: Twitch drops the PRIVMSG, so report the
        // failure instead of a message that never reached the channel.
        if (g_twitchOAuthToken.empty()) return false;
        chan = g_activeTwitchChannel;
    }
    if (chan.empty()) return false;

    std::string cleanText;
    cleanText.reserve(text.length());
    for (char c : text) {
        if (c != '\r' && c != '\n') cleanText.push_back(c);
    }
    if (cleanText.empty()) return false;

    char msgBuf[1024];
    std::snprintf(msgBuf, sizeof(msgBuf), "PRIVMSG #%s :%s\r\n", chan.c_str(), cleanText.c_str());

    {
        std::lock_guard<std::mutex> lock(g_twitchSendMutex);
        if (g_twitchSendQueue.size() >= kTwitchSendQueueLimit) {
            return false;
        }
        g_twitchSendQueue.emplace_back(msgBuf);
    }

    RememberSentTwitchMessage(cleanText);
    return true;
}

static std::string CleanTwitchChannel(std::string input) {
    while (!input.empty() && (input.back() == '/' || input.back() == ' ' || input.back() == '\r' || input.back() == '\n')) {
        input.pop_back();
    }
    size_t q = input.find('?');
    if (q != std::string::npos) input = input.substr(0, q);

    size_t slash = input.rfind('/');
    if (slash != std::string::npos) {
        input = input.substr(slash + 1);
    }
    while (!input.empty() && (input.front() == '#' || input.front() == '@' || input.front() == ' ')) {
        input.erase(0, 1);
    }
    for (char& c : input) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return input;
}

static bool ParseTwitchPrivmsg(const std::string& line, std::string& author, std::string& text,
                               std::string* loginTag = nullptr) {
    size_t priv = line.find(" PRIVMSG #");
    if (priv == std::string::npos) return false;

    // The login tag is the account name, which is what the welcome line reports and
    // what our own echo is sent as; display-name can differ in case and spacing.
    if (loginTag != nullptr) {
        size_t lg = line.find("login=");
        if (lg != std::string::npos && lg < priv) {
            size_t semi = line.find(';', lg);
            if (semi != std::string::npos) *loginTag = line.substr(lg + 6, semi - (lg + 6));
        }
    }

    size_t textColon = line.find(" :", priv);
    if (textColon == std::string::npos) return false;
    text = line.substr(textColon + 2);

    if (text.starts_with("\x01""ACTION ") && text.ends_with("\x01")) {
        text = text.substr(8, text.length() - 9);
    }

    size_t dn = line.find("display-name=");
    if (dn != std::string::npos && dn < priv) {
        size_t semi = line.find(';', dn);
        if (semi != std::string::npos && semi > dn + 13) {
            author = line.substr(dn + 13, semi - (dn + 13));
        }
    }

    if (author.empty()) {
        size_t colon = line.find(':');
        size_t excl = line.find('!', colon);
        if (colon != std::string::npos && excl != std::string::npos && excl < priv) {
            author = line.substr(colon + 1, excl - (colon + 1));
        }
    }

    return !author.empty() && !text.empty();
}

static bool SameTwitchIdentity(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty() || a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto left = static_cast<unsigned char>(a[i]);
        const auto right = static_cast<unsigned char>(b[i]);
        if (std::tolower(left) != std::tolower(right)) return false;
    }
    return true;
}

// True when this incoming line is the echo of a message we already showed locally.
// Each remembered send is consumed once, and only our own login can match.
static bool ConsumeSentTwitchEcho(std::deque<SentTwitchEcho>& queue, const std::string& login,
                                  const std::string& author, const std::string& text,
                                  std::chrono::steady_clock::time_point now) {
    while (!queue.empty() && (now - queue.front().at) > kSentEchoWindow) queue.pop_front();
    if (login.empty() || !SameTwitchIdentity(author, login)) return false;
    for (auto it = queue.begin(); it != queue.end(); ++it) {
        if (it->text == text) {
            queue.erase(it);
            return true;
        }
    }
    return false;
}

static void TwitchRetryDelay() {
    for (int i = 0; i < 50 && g_twitchRunning.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

static void TwitchWorker(std::string channel) {
    while (g_twitchRunning.load()) {
        g_twitchConnected.store(false);

        TwitchTlsChannel tls;
        std::string error;
        if (!tls.Connect("irc.chat.twitch.tv", "6697", error)) {
            if (!g_twitchRunning.load()) break;
            ReportTwitchConnectionProblem("secure connection failed: " + error +
                                         ". Retrying in 5s (plaintext fallback removed).");
            TwitchRetryDelay();
            continue;
        }

        g_twitchSocket.store(tls.Socket());

        std::string oauth;
        std::string nick;
        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            oauth = g_twitchOAuthToken;
            nick = g_twitchUsername;
        }

        std::string handshake;
        if (!oauth.empty()) {
            if (!oauth.starts_with("oauth:")) {
                oauth = "oauth:" + oauth;
            }
            if (nick.empty()) nick = channel;

            handshake = "PASS " + oauth + "\r\nNICK " + nick + "\r\nUSER " + nick + " 8 * :" + nick +
                        "\r\nCAP REQ :twitch.tv/tags twitch.tv/commands\r\nJOIN #" + channel + "\r\n";
        } else {
            const uint32_t fanId = 10000 + (static_cast<uint32_t>(std::time(nullptr)) % 89999);
            const std::string fanName = "justinfan" + std::to_string(fanId);
            handshake = "PASS SCHMOOPIE\r\nNICK " + fanName + "\r\nUSER " + fanName +
                        " 8 * :justinfan\r\nCAP REQ :twitch.tv/tags twitch.tv/commands\r\nJOIN #" + channel + "\r\n";
        }

        {
            std::lock_guard<std::mutex> lock(g_twitchLoginMutex);
            g_twitchLogin = oauth.empty() ? std::string() : nick;
        }

        if (!tls.Send(handshake.data(), static_cast<int>(handshake.size()), error)) {
            g_twitchSocket.store(INVALID_SOCKET);
            ReportTwitchConnectionProblem("secure send failed: " + error + ". Retrying in 5s.");
            tls.Close();
            if (!g_twitchRunning.load()) break;
            TwitchRetryDelay();
            continue;
        }

        g_twitchConnected.store(true);
        SetTwitchLastError("");

        WriteLog("[Twitch] Connected to irc.chat.twitch.tv:6697 over TLS. Joined #%s successfully (Auth: %s)",
            channel.c_str(), oauth.empty() ? "Anonymous justinfan" : "OAuth Token");
        AddMessage(Platform::System, "StreamChat", "Connected to Twitch #" + channel + " over TLS");

        std::string recvBuffer;
        recvBuffer.reserve(8192);
        bool connectionLost = false;

        while (g_twitchRunning.load()) {
            // Flush lines queued by /tr or the chat command. Only this thread
            // encrypts, so Schannel sees a single ordered writer.
            for (;;) {
                std::string pending;
                {
                    std::lock_guard<std::mutex> lock(g_twitchSendMutex);
                    if (g_twitchSendQueue.empty()) break;
                    pending = std::move(g_twitchSendQueue.front());
                    g_twitchSendQueue.pop_front();
                }
                if (!tls.Send(pending.data(), static_cast<int>(pending.size()), error)) {
                    ReportTwitchConnectionProblem("secure send failed: " + error);
                    connectionLost = true;
                    break;
                }
            }
            if (connectionLost) break;

            char tempBuf[2048];
            const int bytes = tls.Receive(tempBuf, sizeof(tempBuf) - 1, error);
            if (bytes > 0) {
                tempBuf[bytes] = '\0';
                recvBuffer.append(tempBuf, bytes);

                size_t lineStart = 0;
                size_t crlf = 0;
                while ((crlf = recvBuffer.find("\r\n", lineStart)) != std::string::npos) {
                    std::string line = recvBuffer.substr(lineStart, crlf - lineStart);
                    lineStart = crlf + 2;

                    if (!oauth.empty() && line.rfind(":tmi.twitch.tv 001 ", 0) == 0) {
                        // The welcome line names the authenticated login, which is the
                        // author our own messages will be echoed back as.
                        const size_t start = std::strlen(":tmi.twitch.tv 001 ");
                        const size_t end = line.find(' ', start);
                        std::string login = line.substr(start, end == std::string::npos ? std::string::npos : end - start);
                        if (!login.empty()) {
                            std::lock_guard<std::mutex> lock(g_twitchLoginMutex);
                            g_twitchLogin = login;
                        }
                    } else if (line.starts_with("PING")) {
                        std::string pong = "PONG" + line.substr(4) + "\r\n";
                        if (!tls.Send(pong.data(), static_cast<int>(pong.size()), error)) {
                            ReportTwitchConnectionProblem("secure send failed: " + error);
                            connectionLost = true;
                            break;
                        }
                    } else {
                        std::string author, text, authorLogin;
                        if (ParseTwitchPrivmsg(line, author, text, &authorLogin)) {
                            std::string login;
                            {
                                std::lock_guard<std::mutex> lock(g_twitchLoginMutex);
                                login = g_twitchLogin;
                            }
                            const std::string& echoAuthor = authorLogin.empty() ? author : authorLogin;
                            bool ownEcho = false;
                            {
                                std::lock_guard<std::mutex> lock(g_sentEchoMutex);
                                ownEcho = ConsumeSentTwitchEcho(g_sentEchoes, login, echoAuthor, text,
                                                               std::chrono::steady_clock::now());
                            }
                            if (ownEcho) {
                                WriteDevLog("[Twitch] Own message echoed back; already shown locally.");
                            } else {
                                AddMessage(Platform::Twitch, std::move(author), std::move(text));
                            }
                        }
                    }
                }

                if (lineStart > 0) {
                    recvBuffer.erase(0, lineStart);
                }
            } else if (bytes < 0) {
                if (bytes == -2) {
                    ReportTwitchConnectionProblem("connection error: " + error);
                }
                connectionLost = true;
            }
        }

        g_twitchConnected.store(false);
        g_twitchSocket.store(INVALID_SOCKET);
        tls.Close();

        if (!g_twitchRunning.load()) {
            WriteLog("[Twitch] Disconnected from channel #%s (Client stopped).", channel.c_str());
            AddMessage(Platform::System, "StreamChat", "Disconnected from Twitch #" + channel);
            break;
        }

        WriteLog("[Twitch] Connection closed for #%s. Reconnecting over TLS in 5s...", channel.c_str());
        AddMessage(Platform::System, "StreamChat", "Twitch disconnected. Reconnecting in 5s...");
        TwitchRetryDelay();
    }
}

static void StopTwitchClient() {
    std::string prevChan = g_activeTwitchChannel;
    if (!prevChan.empty() || g_twitchRunning.load()) {
        WriteLog("[Twitch] Stopping Twitch client (Channel: #%s)...", prevChan.empty() ? "None" : prevChan.c_str());
    }
    g_twitchRunning.store(false);
    // Shut the socket down to wake the worker; it owns and closes the socket and
    // the TLS context, so closing here too could free a reused handle.
    SOCKET s = g_twitchSocket.exchange(INVALID_SOCKET);
    if (s != INVALID_SOCKET) {
        shutdown(s, SD_BOTH);
    }
    if (g_twitchThread.joinable()) {
        g_twitchThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(g_twitchSendMutex);
        g_twitchSendQueue.clear();
    }
    g_activeTwitchChannel.clear();
    g_twitchConnected.store(false);
    if (!prevChan.empty()) {
        WriteLog("[Twitch] Twitch client stopped and disconnected.");
    }
}

static void StartTwitchClient(std::string channel) {
    channel = CleanTwitchChannel(channel);
    if (channel.empty()) return;

    StopTwitchClient();
    WriteLog("[Twitch] Connecting to channel: #%s", channel.c_str());
    g_activeTwitchChannel = channel;
    g_twitchRunning.store(true);
    g_twitchThread = std::thread(TwitchWorker, channel);
}

// ============================================================================
// High-Performance YouTube Client (Zero-Latency Disconnect)
// ============================================================================
static std::atomic<bool> g_ytRunning{false};
static std::atomic<bool> g_ytConnected{false};
static std::thread g_ytThread;
static std::string g_activeYtTarget; 

// Condition variable for 0ms interruptible sleeps
static std::condition_variable g_ytCv;
static std::mutex g_ytCvMutex;

static std::deque<std::string> g_seenYtMsgIds;
static std::mutex g_seenYtMutex;

static bool IsYtMsgSeen(const std::string& id) {
    if (id.empty()) return false;
    std::lock_guard<std::mutex> lock(g_seenYtMutex);
    for (const auto& existing : g_seenYtMsgIds) {
        if (existing == id) return true;
    }
    g_seenYtMsgIds.push_back(id);
    if (g_seenYtMsgIds.size() > 128) {
        g_seenYtMsgIds.pop_front();
    }
    return false;
}

static constexpr const char* kYtInnertubeKey = "AIzaSyAO_FJ2SlqU8Q4usACBoqdHbptSemRfVo8";
static constexpr const char* kYtInnertubeClientVersion = "2.20230622.01.00";

// Sleeps for up to 'ms', but wakes up in 0.01ms if g_ytRunning becomes false
static bool YtSleep(DWORD ms) {
    std::unique_lock<std::mutex> lock(g_ytCvMutex);
    return !g_ytCv.wait_for(lock, std::chrono::milliseconds(ms), [] {
        return !g_ytRunning.load();
    });
}

static std::string ExtractJsonValue(const std::string& json, std::string_view key, size_t startOffset = 0) {
    std::string needle = "\"" + std::string(key) + "\"";
    size_t pos = json.find(needle, startOffset);
    if (pos == std::string::npos) return "";

    size_t colon = json.find(':', pos + needle.length());
    if (colon == std::string::npos) return "";

    size_t firstQuote = json.find('\"', colon + 1);
    if (firstQuote == std::string::npos || (firstQuote - colon) > 10) return "";

    size_t secondQuote = json.find('\"', firstQuote + 1);
    if (secondQuote == std::string::npos) return "";

    return json.substr(firstQuote + 1, secondQuote - (firstQuote + 1));
}

static bool ParseYtMessageBlock(const std::string& block, std::string& outAuthor, std::string& outText, std::string& outId) {
    outAuthor.clear();
    outText.clear();
    outId.clear();

    // 1. Extract Message ID ("id":"...")
    outId = ExtractJsonValue(block, "id");

    // 2. Extract Author Name ("authorName":{"simpleText":"..."})
    size_t authorPos = block.find("\"authorName\"");
    if (authorPos != std::string::npos) {
        outAuthor = ExtractJsonValue(block, "simpleText", authorPos);
    }
    if (outAuthor.empty()) {
        outAuthor = ExtractJsonValue(block, "simpleText");
    }

    // 3. Extract Message Text ("message":{"runs":[{"text":"..."}]})
    size_t msgPos = block.find("\"message\"");
    if (msgPos != std::string::npos) {
        size_t runsEnd = block.find("},\"author", msgPos);
        if (runsEnd == std::string::npos) runsEnd = block.length();
        std::string msgSection = block.substr(msgPos, runsEnd - msgPos);

        size_t tPos = 0;
        while ((tPos = msgSection.find("\"text\"", tPos)) != std::string::npos) {
            std::string fragment = ExtractJsonValue(msgSection, "text", tPos);
            if (!fragment.empty()) {
                if (!outText.empty()) outText += " ";
                outText += fragment;
            }
            tPos += 6;
        }
    }

    if (outText.empty()) {
        outText = ExtractJsonValue(block, "text");
    }

    return !outAuthor.empty() && !outText.empty();
}

// ----------------------------------------------------------------------------
// YouTube transport: the loader's HttpService does the network work, so there
// are no WinHTTP handles to juggle and cancellation is a documented call.
// ----------------------------------------------------------------------------
static constexpr uint32_t kYtHttpTimeoutMs = 15000;
static constexpr uint32_t kYtMaxResponseBytes = 4U * 1024U * 1024U;

// How long to wait for the loader to consider this plugin active, and how long
// to wait for a callback that cancel() could not suppress. Both are bounded so a
// missing callback can only ever cost a fixed delay, never a hang.
static constexpr uint32_t kYtOwnerWaitMs = 10000;
static constexpr uint32_t kYtCancelGraceMs = 1000;

// One request in flight. The worker owns it from send() until the callback has
// run or cancel() has suppressed the callback; only then may it be freed.
struct YtHttpExchange {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    D2RL::Http::Result result = D2RL::Http::Result::Unavailable;
    uint32_t status = 0;
    std::string body;
};

static void __cdecl OnYtHttpResponse(const D2RL::PluginContext*, const D2RL::Http::Response* response, void* userData) noexcept {
    auto* exchange = static_cast<YtHttpExchange*>(userData);
    if (exchange == nullptr) return;

    {
        std::lock_guard<std::mutex> lock(exchange->mutex);
        if (response != nullptr) {
            exchange->result = response->result;
            exchange->status = response->statusCode;
            if (response->body != nullptr && response->bodySize != 0) {
                exchange->body.assign(static_cast<const char*>(response->body), response->bodySize);
            }
        }
        exchange->done = true;
    }
    exchange->cv.notify_all();   // nothing below this line touches the exchange
}

static auto InnertubeHeaders() -> const std::vector<D2RL::Http::Header>& {
    static const std::vector<D2RL::Http::Header> headers = {
        {"Content-Type", "application/json"},
        {"X-YouTube-Client-Name", "1"},
        {"X-YouTube-Client-Version", kYtInnertubeClientVersion},
        {"Origin", "https://www.youtube.com"},
    };
    return headers;
}

// Runs on the YouTube worker thread and returns the body of a 2xx response.
static auto YtHttpRequest(D2RL::Http::Method method, const std::string& url, const std::string& body,
                          const std::vector<D2RL::Http::Header>& headers, std::string& error) -> std::string {
    if (g_http == nullptr || g_context == nullptr) {
        error = "HTTP service unavailable";
        return {};
    }

    D2RL::Http::Request request {};
    request.structSize = D2RL::Http::RequestSize;
    request.method = method;
    request.timeoutMs = kYtHttpTimeoutMs;
    request.url = url.c_str();
    request.headerCount = static_cast<uint32_t>(headers.size());
    request.headers = headers.empty() ? nullptr : headers.data();
    request.bodySize = static_cast<uint32_t>(body.size());
    request.body = body.empty() ? nullptr : body.data();
    request.maxResponseSize = kYtMaxResponseBytes;

    auto exchange = std::make_unique<YtHttpExchange>();
    D2RL::Http::RequestHandle handle = D2RL::Http::InvalidRequestHandle;

    // The first lookup runs while the plugin is still loading, and the loader
    // refuses requests from a plugin that is not active yet. Wait that out
    // rather than telling the user their live stream is offline.
    const auto ownerDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kYtOwnerWaitMs);
    D2RL::Http::Result sent = D2RL::Http::Result::Unavailable;
    for (;;) {
        if (!g_ytRunning.load()) {
            error = "client stopped";
            return {};
        }
        sent = g_http->send(g_context, &request, OnYtHttpResponse, exchange.get(), &handle);
        if (sent != D2RL::Http::Result::OwnerInactive) break;
        if (std::chrono::steady_clock::now() >= ownerDeadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (sent != D2RL::Http::Result::Success) {
        // send() refused the request, so no callback was queued for it.
        error = "HTTP send failed (result " + std::to_string(static_cast<uint32_t>(sent)) + ")";
        return {};
    }

    // Wait for the callback, or for a stop, or for the loader's own timeout plus
    // a grace, so a callback that never arrives cannot hold this thread.
    const auto responseDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kYtHttpTimeoutMs + kYtCancelGraceMs);
    bool stopped = false;
    for (;;) {
        std::unique_lock<std::mutex> lock(exchange->mutex);
        if (exchange->cv.wait_for(lock, std::chrono::milliseconds(100), [&] { return exchange->done; })) {
            break;
        }
        if (!g_ytRunning.load()) {
            stopped = true;
            break;
        }
        if (std::chrono::steady_clock::now() >= responseDeadline) break;
    }

    bool completed = false;
    {
        std::lock_guard<std::mutex> lock(exchange->mutex);
        completed = exchange->done;
    }

    if (!completed) {
        // Success suppresses the callback, so the exchange is ours again. Busy
        // means it is queued or running: wait for it briefly, and if it still
        // never lands, leak the exchange rather than free memory a callback
        // could write into.
        if (g_http->cancel(g_context, handle) != D2RL::Http::Result::Success) {
            std::unique_lock<std::mutex> lock(exchange->mutex);
            exchange->cv.wait_for(lock, std::chrono::milliseconds(kYtCancelGraceMs),
                                  [&] { return exchange->done; });
            completed = exchange->done;
        }
        if (!completed) {
            (void)exchange.release();
            error = stopped ? "request cancelled" : "request timed out";
            return {};
        }
    }

    std::string responseBody;
    {
        std::lock_guard<std::mutex> lock(exchange->mutex);
        if (exchange->result != D2RL::Http::Result::Success) {
            error = "HTTP request failed (result " + std::to_string(static_cast<uint32_t>(exchange->result)) + ")";
        } else if (exchange->status < 200 || exchange->status >= 300) {
            error = "HTTP status " + std::to_string(exchange->status);
        } else {
            responseBody = exchange->body;
        }
    }
    return responseBody;
}

static std::string ResolveLiveVideoId(const std::string& channelHandle) {
    std::string handle = channelHandle;
    while (!handle.empty() && (handle.front() == ' ' || handle.front() == '/')) handle.erase(0, 1);
    if (!handle.starts_with("@") && !handle.starts_with("channel/")) {
        handle = "@" + handle;
    }

    std::string error;
    const std::string html = YtHttpRequest(
        D2RL::Http::Method::Get, "https://www.youtube.com/" + handle + "/live", {}, {}, error);
    if (html.empty()) {
        if (!error.empty() && g_ytRunning.load()) {
            WriteDevLog("[YouTube] Live lookup failed: %s", error.c_str());
        }
        return "";
    }

    const std::string canonNeedle = "rel=\"canonical\" href=\"https://www.youtube.com/watch?v=";
    size_t pos = html.find(canonNeedle);
    if (pos != std::string::npos) {
        size_t start = pos + canonNeedle.length();
        size_t end = html.find('\"', start);
        if (end != std::string::npos && (end - start) == 11) {
            std::string vid = html.substr(start, 11);
            if (html.find("\"isLive\":true") != std::string::npos || html.find("\"isLiveContent\":true") != std::string::npos) {
                return vid;
            }
        }
    }
    return "";
}

static void YouTubeWorker(std::string target) {
    g_ytConnected.store(false);

    if (g_http == nullptr) {
        WriteLog("[YouTube] HTTP service unavailable; YouTube live chat disabled.");
        AddMessage(Platform::System, "StreamChat", "YouTube live chat needs D2RLoader 1.4.0 or later.");
        return;
    }

    bool isDirectVideoId = (target.length() == 11 && target.find('/') == std::string::npos && target.find('@') == std::string::npos);
    std::string currentVideoId = isDirectVideoId ? target : "";
    bool announcedWaiting = false;

    while (g_ytRunning.load()) {
        if (!isDirectVideoId) {
            std::string resolved = ResolveLiveVideoId(target);
            if (resolved.empty()) {
                if (!announcedWaiting) {
                    announcedWaiting = true;
                    WriteLog("[YouTube] Target '%s' is offline or no active live stream found. Monitoring...", target.c_str());
                    AddMessage(Platform::System, "StreamChat", "YouTube channel is offline. Monitoring for stream...");
                }
                // Sleep for 30s interruptibly (returns immediately if user disconnects)
                if (!YtSleep(30000)) break;
                continue;
            }
            currentVideoId = resolved;
            announcedWaiting = false;
        }

        const std::string nextUrl = std::string("https://www.youtube.com/youtubei/v1/next?key=") + kYtInnertubeKey;
        std::string initPayload =
            "{\"context\":{\"client\":{\"clientName\":\"WEB\",\"clientVersion\":\"" + std::string(kYtInnertubeClientVersion) + "\",\"hl\":\"en\",\"gl\":\"US\"}},"
            "\"videoId\":\"" + currentVideoId + "\"}";

        std::string httpError;
        std::string nextResp = YtHttpRequest(D2RL::Http::Method::Post, nextUrl, initPayload, InnertubeHeaders(), httpError);
        std::string continuation;
        size_t chatPos = nextResp.find("liveChatRenderer");
        if (chatPos != std::string::npos) {
            continuation = ExtractJsonValue(nextResp, "continuation", chatPos);
        }
        if (continuation.empty()) {
            continuation = ExtractJsonValue(nextResp, "continuation");
        }

        if (continuation.empty()) {
            if (isDirectVideoId) {
                WriteLog("[YouTube] Live stream offline or chat disabled for video: %s (Target: '%s')", currentVideoId.c_str(), target.c_str());
                AddMessage(Platform::System, "StreamChat", "Stream is offline or chat disabled for: " + currentVideoId);
                break;
            }
            if (!YtSleep(5000)) break;
            continue;
        }

        g_ytConnected.store(true);
        WriteLog("[YouTube] Connected to YouTube Live Chat successfully! (Target: '%s', Video: %s)", target.c_str(), currentVideoId.c_str());
        AddMessage(Platform::System, "StreamChat", "Connected to YouTube Live Chat! (Video: " + currentVideoId + ")");

        const std::string pollUrl = std::string("https://www.youtube.com/youtubei/v1/live_chat/get_live_chat?key=") + kYtInnertubeKey;
        bool firstRun = true;

        while (g_ytRunning.load()) {
            std::string pollPayload =
                "{\"context\":{\"client\":{\"clientName\":\"WEB\",\"clientVersion\":\"" + std::string(kYtInnertubeClientVersion) + "\"}},"
                "\"continuation\":\"" + continuation + "\"}";

            std::string resp = YtHttpRequest(D2RL::Http::Method::Post, pollUrl, pollPayload, InnertubeHeaders(), httpError);

            std::string nextCont = ExtractJsonValue(resp, "continuation");
            if (!nextCont.empty()) {
                continuation = nextCont;
            } else {
                break;
            }

            DWORD sleepMs = 3000;
            size_t timeoutPos = resp.find("\"timeoutMs\":");
            if (timeoutPos != std::string::npos) {
                DWORD parsed = std::strtoul(resp.c_str() + timeoutPos + 12, nullptr, 10);
                if (parsed >= 1000 && parsed <= 10000) sleepMs = parsed;
            }

            if (firstRun) {
                firstRun = false;
            } else {
                size_t pos = 0;
                while ((pos = resp.find("liveChatTextMessageRenderer", pos)) != std::string::npos && g_ytRunning.load()) {
                    size_t blockEnd = resp.find("liveChatTextMessageRenderer", pos + 30);
                    if (blockEnd == std::string::npos) blockEnd = resp.length();

                    std::string block = resp.substr(pos, blockEnd - pos);
                    std::string author, text, msgId;

                    if (ParseYtMessageBlock(block, author, text, msgId)) {
                        if (msgId.empty() || !IsYtMsgSeen(msgId)) {
                            AddMessage(Platform::YouTube, std::move(author), std::move(text));
                            if (!YtSleep(40)) break; // Paces message delivery without hitching
                        }
                    }

                    pos = blockEnd;
                }
            }

            if (!YtSleep(sleepMs)) break;
        }

        g_ytConnected.store(false);
        WriteLog("[YouTube] Disconnected from live chat (Target: '%s', Video: %s). %s",
            target.c_str(), currentVideoId.c_str(), g_ytRunning.load() ? "Monitoring for stream..." : "Client stopped.");
        AddMessage(Platform::System, "StreamChat", "YouTube stream disconnected.");

        if (isDirectVideoId) break;
        if (!YtSleep(10000)) break;
    }

}

static void StopYouTubeClient() {
    std::string prevTarget = g_activeYtTarget;
    if (!prevTarget.empty() || g_ytRunning.load()) {
        WriteLog("[YouTube] Stopping YouTube client (Target: '%s')...", prevTarget.empty() ? "None" : prevTarget.c_str());
    }
    g_ytRunning.store(false);

    // 1. Instantly wake up any sleeping worker (0ms delay)
    g_ytCv.notify_all();

    // 2. The worker owns its request: it notices the stop flag within 100ms,
    //    cancels, and returns. Cancelling here too could suppress a callback the
    //    worker is still waiting on.

    // 3. Thread joins with zero lag
    if (g_ytThread.joinable()) {
        g_ytThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(g_seenYtMutex);
        g_seenYtMsgIds.clear();
    }
    g_activeYtTarget.clear();
    g_ytConnected.store(false);
    if (!prevTarget.empty()) {
        WriteLog("[YouTube] YouTube client stopped and disconnected.");
    }
}

static void StartYouTubeClient(std::string target) {
    size_t vPos = target.find("v=");
    if (vPos != std::string::npos) {
        target = target.substr(vPos + 2);
        size_t amp = target.find('&');
        if (amp != std::string::npos) target = target.substr(0, amp);
    }
    size_t livePos = target.find("live/");
    if (livePos != std::string::npos) {
        target = target.substr(livePos + 5);
        size_t q = target.find('?');
        if (q != std::string::npos) target = target.substr(0, q);
    }
    size_t ytCom = target.find("youtube.com/");
    if (ytCom != std::string::npos) {
        target = target.substr(ytCom + 12);
    }

    StopYouTubeClient();
    WriteLog("[YouTube] Connecting to target: '%s'", target.c_str());
    g_activeYtTarget = target;
    g_ytRunning.store(true);
    g_ytThread = std::thread(YouTubeWorker, target);
}

// ============================================================================
// /tr through the SDK chat command service
// ============================================================================
// The service reports replies in local system chat and sends no packet, which is
// the same client-only delivery this plugin uses for stream messages. It is the
// only /tr path: the plugin patches no game code, so there is no RVA to re-find
// after a game update.
static void ReplyToChatCommand(const char* text) noexcept {
    if (g_context && g_chatCommands) {
        (void)g_chatCommands->reply(g_context, text);
    }
}

static void __cdecl StreamChatReplyCommand(const D2RL::PluginContext*, const char* arguments, void*) noexcept {
    const char* text = (arguments != nullptr) ? arguments : "";
    while (*text == ' ' || *text == '\t') ++text;

    if (*text == '\0') {
        ReplyToChatCommand("[StreamChat] Usage: /tr <message>");
        return;
    }

    const bool sent = SendTwitchMessageToChannel(text);
    if (!sent) {
        ReplyToChatCommand("[StreamChat] /tr failed: Twitch is not connected or no oauth token is configured.");
        WriteDevLog("[ChatCommand] /tr refused: not connected or no oauth token (sent=0).");
        return;
    }

    // Show it the way a Twitch message looks, so /tr has feedback in chat instead of
    // a system line. The connection's echo of this line is dropped by the reader.
    std::string author;
    {
        std::lock_guard<std::mutex> lock(g_twitchLoginMutex);
        author = g_twitchLogin;
    }
    if (author.empty()) {
        std::lock_guard<std::mutex> lock(g_configMutex);
        author = g_twitchUsername;
    }
    if (author.empty()) author = "you";
    AddMessage(Platform::Twitch, author, text);
    WriteDevLog("[ChatCommand] /tr handled through the chat command service (sent=1, shown as '%s').", author.c_str());
}

// ============================================================================
// DEVELOPER TOOLS & DIAGNOSTICS (Controlled by g_enableDevCommands / TOML)
// ============================================================================

static auto TestChatCommand(
    D2R::Game::Client*,
    const D2RL::ConsoleCommandContext* cmd,
    void*
) noexcept -> D2RL::ConsoleCommandResult {
    if (!cmd || !cmd->plugin) return D2RL::ConsoleCommandResult::Failed;
    if (!g_enableDevCommands.load()) {
        WriteDevLog("[DevCommand] /testchat submitted -> BLOCKED (Dev commands disabled in TOML / runtime)");
        cmd->plugin->WriteConsoleMessage("[StreamChat] Dev commands are disabled. Set 'enable_dev_commands = true' in d2rl-streamchat.toml or run '/streamchat dev on' to enable.");
        return D2RL::ConsoleCommandResult::Handled;
    }
    char user[64] {};
    char text[256] {};
    if (std::sscanf((cmd->args ? cmd->args : ""), "%63s %255[^\n]", user, text) >= 2) {
        WriteDevLog("[DevCommand] /testchat submitted (user='%s', text='%s') -> Result: Dispatched to chat", user, text);
        AddMessage(Platform::Twitch, user, text, true);
        return D2RL::ConsoleCommandResult::Handled;
    }
    WriteDevLog("[DevCommand] /testchat submitted with invalid arguments: '%s'", cmd->args ? cmd->args : "");
    cmd->plugin->WriteConsoleMessage("Usage: /testchat <user> <message>");
    return D2RL::ConsoleCommandResult::InvalidArguments;
}

static void RunColorPalettePreview(const D2RL::ConsoleCommandContext* cmd) {
    if (!cmd || !cmd->plugin) return;
    const char* names[] = {
        "white (0)", "red (1)", "green (2)", "blue (3)",
        "gold (4)", "gray (5)", "black (6)", "tan (7)",
        "orange (8)", "yellow (9)", "dark_green (10)", "purple (11)",
        "light_green (12)"
    };
    for (uint8_t i = 0; i < 13; ++i) {
        char tb[128];
        std::snprintf(tb, sizeof(tb), "[Color %u: %s] Chat line preview in this color", i, names[i]);
        SendToNativeChat(tb, i);
    }
    cmd->plugin->WriteConsoleMessage("[StreamChat] Pushed all 13 color previews to in-game chat.");
}

static void RunColorDiagnosticTest(const std::string& mode, const D2RL::ConsoleCommandContext* cmd) {
    if (!cmd || !cmd->plugin) return;

    std::string m = mode;
    std::transform(m.begin(), m.end(), m.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    if (m.empty() || m == "colors" || m == "bytes" || m == "palette") {
        RunColorPalettePreview(cmd);
        return;
    }

    if (!g_enableDevCommands.load()) {
        WriteDevLog("[DevCommand] /testcolor submitted -> BLOCKED (Dev commands disabled in TOML / runtime)");
        cmd->plugin->WriteConsoleMessage("[StreamChat] Advanced dev diagnostic mode is disabled. Set 'enable_dev_commands = true' in d2rl-streamchat.toml or run 'streamchat dev on' to enable.");
        return;
    }

    WriteDevLog("=================================================");
    WriteDevLog("START COLOR DIAGNOSTIC TEST (Mode: '%s')", m.c_str());
    WriteDevLog("=================================================");

    auto testAndLog = [&](const char* label, const char* text, uint8_t colorByte) {
        std::string hexDump;
        for (const char* p = text; *p; ++p) {
            char hb[8];
            std::snprintf(hb, sizeof(hb), "%02X ", static_cast<unsigned char>(*p));
            hexDump += hb;
        }
        WriteDevLog("[Test: %s] text='%s' | colorByte=%u | hex: %s", label, text, (unsigned)colorByte, hexDump.c_str());

        bool ok = SendToNativeChat(text, colorByte);
        WriteDevLog("[Test: %s] SendToNativeChat Result: %s", label, ok ? "SUCCESS" : "FAILED");
        char consoleMsg[256];
        std::snprintf(consoleMsg, sizeof(consoleMsg), "[Test: %s] %s (colorByte %u)", label, ok ? "Pushed OK" : "Failed", (unsigned)colorByte);
        cmd->plugin->WriteConsoleMessage(consoleMsg);
    };

    if (m == "utf8" || m == "d2r" || m == "all") {
        // UTF-8 encoded Diablo 2 legacy color codes (0xC3 0xBF is UTF-8 for ÿ)
        const char utf8Legacy[] = "\xC3\xBF" "c;[Twitch] " "\xC3\xBF" "c4Streamer: " "\xC3\xBF" "c0UTF-8 ÿc test";
        testAndLog("UTF8-ÿc", utf8Legacy, 0);

        const char utf8Short[] = "\xC3\xBF" "1[Twitch] " "\xC3\xBF" "4Streamer: " "\xC3\xBF" "0UTF-8 ÿ# test";
        testAndLog("UTF8-ÿ#", utf8Short, 0);
    }

    if (m == "pipe" || m == "all") {
        // Blizzard pipe format: |c<AARRGGBB>text|r
        const char* pipeMsg = "|cFFBF00FF[Twitch]|r |cFFFFD700Streamer:|r |cFFFFFFFFPipe format test|r";
        testAndLog("Pipe", pipeMsg, 0);
    }

    if (m == "section" || m == "all") {
        // Section sign § (0xC2 0xA7 in UTF-8)
        const char secMsg[] = "\xC2\xA7" "c;[Twitch] " "\xC2\xA7" "c4Streamer: " "\xC2\xA7" "c0Section § test";
        testAndLog("Section-§", secMsg, 0);
    }

    if (m == "legacy" || m == "d2" || m == "all") {
        // Raw byte 0xFF legacy D2 color codes: \xFF c <char>
        const char rawLegacy[] = "\xFF" "c;[Twitch] " "\xFF" "c4Streamer: " "\xFF" "c0Raw 0xFF legacy test";
        testAndLog("Legacy0xFF", rawLegacy, 0);
    }

    if (m == "xml" || m == "tag" || m == "all") {
        // XML / HTML tag format
        const char* xmlMsg = "<color=purple>[Twitch]</color> <color=gold>Streamer:</color> XML tag test";
        testAndLog("XmlTag", xmlMsg, 0);

        const char* xmlHex = "<color=#BF00FF>[Twitch]</color> <color=#FFD700>Streamer:</color> Hex XML test";
        testAndLog("XmlHex", xmlHex, 0);

        const char* fontTag = "<font color=\"#BF00FF\">[Twitch]</font> <font color=\"#FFD700\">Streamer:</font> Font tag test";
        testAndLog("FontTag", fontTag, 0);
    }

    if (m == "bracket" || m == "all") {
        // BBCode bracket format
        const char* bbMsg = "[c:purple][Twitch][/c] [c:gold]Streamer:[/c] Bracket test";
        testAndLog("BBCode", bbMsg, 0);
    }

    if (m == "ansi" || m == "escape" || m == "all") {
        // ANSI escape sequence
        const char* ansiMsg = "\x1B[35m[Twitch] \x1B[33mStreamer: \x1B[37mANSI ESC test\x1B[0m";
        testAndLog("ANSI-ESC", ansiMsg, 0);
    }

    if (m == "twoline" || m == "all") {
        // Two-line layout: prefix/author on line 1 in prefix color (purple=11), message on line 2 in message color (white=0)
        testAndLog("TwoLine-1", "[Twitch] Streamer:", 11);
        testAndLog("TwoLine-2", "   Two-line layout message test", 0);
    }

    if (m == "colors" || m == "bytes" || m == "palette" || m == "all") {
        const char* names[] = {
            "white (0)", "red (1)", "green (2)", "blue (3)",
            "gold (4)", "gray (5)", "black (6)", "tan (7)",
            "orange (8)", "yellow (9)", "dark_green (10)", "purple (11)",
            "light_green (12)"
        };
        for (uint8_t i = 0; i < 13; ++i) {
            char tb[128];
            std::snprintf(tb, sizeof(tb), "[Color %u: %s] Chat line preview in this color", i, names[i]);
            testAndLog(names[i], tb, i);
        }
    }

    if (m == "log") {
        std::wstring logPath = GetPluginLogFilePath();
        FILE* f = _wfopen(logPath.c_str(), L"r");
        if (!f) {
            f = fopen("d2rl-streamchat.log", "r");
        }
        if (!f) {
            cmd->plugin->WriteConsoleMessage("[StreamChat] Log file 'd2rl-streamchat.log' not found or empty.");
            return;
        }
        std::vector<std::string> lines;
        char lineBuf[512];
        while (std::fgets(lineBuf, sizeof(lineBuf), f)) {
            size_t l = std::strlen(lineBuf);
            while (l > 0 && (lineBuf[l-1] == '\r' || lineBuf[l-1] == '\n')) {
                lineBuf[--l] = '\0';
            }
            if (l > 0) {
                lines.emplace_back(lineBuf);
            }
        }
        std::fclose(f);
        cmd->plugin->WriteConsoleMessage("[StreamChat Log - Last entries]:");
        size_t start = lines.size() > 15 ? lines.size() - 15 : 0;
        for (size_t i = start; i < lines.size(); ++i) {
            cmd->plugin->WriteConsoleMessage(lines[i].c_str());
        }
        return;
    }

    WriteDevLog("END COLOR DIAGNOSTIC TEST");
    WriteDevLog("=================================================");
    cmd->plugin->WriteConsoleMessage("[StreamChat] Diagnostic test complete. Results written to 'd2rl-streamchat.log'.");
}

static auto TestColorCommand(
    D2R::Game::Client*,
    const D2RL::ConsoleCommandContext* cmd,
    void*
) noexcept -> D2RL::ConsoleCommandResult {
    if (!cmd || !cmd->plugin) return D2RL::ConsoleCommandResult::Failed;
    const std::string_view args(cmd->args ? cmd->args : "");
    std::string mode(args);
    while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);
    while (!mode.empty() && mode.back() == ' ') mode.pop_back();

    if (mode.starts_with("color ")) {
        mode = mode.substr(6);
        while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);
    } else if (mode == "color") {
        mode = "colors";
    }

    WriteDevLog("[Command] /testcolor submitted with mode='%s'", mode.c_str());
    RunColorDiagnosticTest(mode, cmd);
    return D2RL::ConsoleCommandResult::Handled;
}

static auto TestClientChatCommand(
    D2R::Game::Client*,
    const D2RL::ConsoleCommandContext* cmd,
    void*
) noexcept -> D2RL::ConsoleCommandResult {
    if (!cmd || !cmd->plugin) return D2RL::ConsoleCommandResult::Failed;
    if (!g_enableDevCommands.load()) {
        WriteDevLog("[DevCommand] /testclientchat submitted -> BLOCKED (Dev commands disabled in TOML / runtime)");
        cmd->plugin->WriteConsoleMessage("[StreamChat] Dev commands are disabled. Set 'enable_dev_commands = true' in d2rl-streamchat.toml or run 'streamchat dev on' to enable.");
        return D2RL::ConsoleCommandResult::Handled;
    }
    const char* text = (cmd->args && cmd->args[0]) ? cmd->args : "[Test] Client-Side Native Chat";

    bool ok = PushClientChatDirect(text, 4);
    WriteDevLog("[DevCommand] /testclientchat submitted (text='%s') -> Result: %s", text, ok ? "PushClientChatEntry SUCCESS" : "PushClientChatEntry FAILED");
    cmd->plugin->WriteConsoleMessage(ok ? 
        "[StreamChat] PushClientChatEntry called successfully!" : 
        "[StreamChat] PushClientChatEntry failed or function not found.");
    return D2RL::ConsoleCommandResult::Handled;
}

// ============================================================================
// Configuration & TOML Persistence
// ============================================================================
static std::string ExtractTomlValue(const std::string& text, const std::string& key) {
    size_t pos = 0;
    while (pos < text.length()) {
        size_t lineEnd = text.find('\n', pos);
        if (lineEnd == std::string::npos) lineEnd = text.length();

        std::string line = text.substr(pos, lineEnd - pos);
        size_t hashPos = line.find('#');
        if (hashPos != std::string::npos) line = line.substr(0, hashPos);

        size_t eqPos = line.find('=');
        if (eqPos != std::string::npos) {
            std::string k = line.substr(0, eqPos);
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(0, 1);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();

            if (k == key) {
                std::string v = line.substr(eqPos + 1);
                while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
                while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();

                if (v.length() >= 2 && v.front() == '"' && v.back() == '"') {
                    return v.substr(1, v.length() - 2);
                }
                return v;
            }
        }
        pos = lineEnd + 1;
    }
    return "";
}

struct FeaturedCreator {
    const char* twitch;
    const char* youtube;
};

static const FeaturedCreator kFeaturedCreators[] = {
    { "mrllamasc",          "@MrLlamaSC" },
    { "dbrunski125",        "@Dbrunski125" },
    { "macrobioboi",        "@MacroBioBoi" },
    { "coooley",            "@Coooley" },
    { "kano",               "@kano_au" },
    { "sweet_phil",         "@SweetPhil" },
    { "gingergamingmentor", "@GingerGamingMentor" },
    { "wudijo",             "@wudijo" },
    { "raxxanterax",        "@Raxxanterax" },
    { "rhykker",            "@Rhykker" },
    { "rob2628",            "@Rob2628" },
    { "btneandertha1",      "@BTNeanderthal" },
    { "luckyghost",         "@LuckyGhost" },
    { "donthecrown",        "@DonTheCrown" },
    { "echohack",           "@echohack" },
    { "lexyu",              "@Lexyu" },
    { "barricade",          "@barricadettv" },
    { "annacakelive",       "@annacakelive" },
    { "darkhumility",       "@darkhumility4915" },
    { "carbotanimations",   "@CarbotAnimations" },
    { "scottieknowzmods",   "@ScottieKnowz" },
    { "",                   "@Dimentio_" },
    { "",                   "@RegularSchmuck" },
    { "hellomischa",        "@hellomischa" },
    { "Zeegers",            "@ZeegersTV" },
    { "indrek",             "@IndrekLeede" },
    { "kvothed2",           "@KvotheD" },
    { "",                   "@calef_xd" },
    { "",                   "@theicemanye" },
    { "",                   "@Futureal81" },
    { "looter_game",        "@looter_game" },
    { "zarfen",             "@zarfen" },
    { "ilovemfTV",          "@ilovemf" },
    { "xtimus",             "@xtimus" }
};

static const FeaturedCreator& GetRandomFeaturedCreator() {
    static std::atomic<size_t> counter{0};
    size_t count = sizeof(kFeaturedCreators) / sizeof(kFeaturedCreators[0]);
    auto now = std::chrono::system_clock::now().time_since_epoch().count();
    size_t idx = (static_cast<size_t>(now) + counter.fetch_add(1)) % count;
    return kFeaturedCreators[idx];
}

static const FeaturedCreator& GetRandomTwitchCreator() {
    size_t count = sizeof(kFeaturedCreators) / sizeof(kFeaturedCreators[0]);
    static std::atomic<size_t> counter{0};
    auto now = std::chrono::system_clock::now().time_since_epoch().count();
    size_t start = (static_cast<size_t>(now) + counter.fetch_add(1)) % count;
    for (size_t i = 0; i < count; ++i) {
        const auto& c = kFeaturedCreators[(start + i) % count];
        if (c.twitch && c.twitch[0] != '\0') return c;
    }
    return kFeaturedCreators[0];
}

static const FeaturedCreator& GetRandomYouTubeCreator() {
    size_t count = sizeof(kFeaturedCreators) / sizeof(kFeaturedCreators[0]);
    static std::atomic<size_t> counter{0};
    auto now = std::chrono::system_clock::now().time_since_epoch().count();
    size_t start = (static_cast<size_t>(now) + counter.fetch_add(1)) % count;
    for (size_t i = 0; i < count; ++i) {
        const auto& c = kFeaturedCreators[(start + i) % count];
        if (c.youtube && c.youtube[0] != '\0') return c;
    }
    return kFeaturedCreators[0];
}

static std::string GenerateDefaultTomlString(size_t creatorIndex = static_cast<size_t>(-1)) {
    (void)creatorIndex;
    const auto& twCreator = GetRandomTwitchCreator();
    const auto& ytCreator = GetRandomYouTubeCreator();
    std::string twExample = twCreator.twitch;
    std::string ytExample = ytCreator.youtube;

    std::string out;
    out.reserve(2048);
    out += "# ==============================================================================\n";
    out += "# D2R Stream Chat Configuration\n";
    out += "# Injects Twitch and YouTube live chat directly into D2R native in-game chat.\n";
    out += "# ==============================================================================\n\n";
    out += "[general]\n";
    out += "# Chat layout style:\n";
    out += "# \"single\"  = Prefix, name, and message on 1 line (uses prefix_color).\n";
    out += "# \"twoline\" = Prefix + name on line 1 (prefix_color), message indented on line 2 (message_color).\n";
    out += "#     This allows distinct colors for name and message with the tradeoff of taking more chat space.\n";
    out += "layout = \"twoline\"\n\n";
    out += "# Filter out automated bot commands starting with '!' (true = hide, false = show)\n";
    out += "filter_bot_commands = true\n\n";
    out += "# Platform tag style: \"ttv\", \"twitch\", or \"none\"\n";
    out += "prefix_mode = \"twitch\"\n\n";
    out += "# YouTube platform tag style: \"yt\", \"youtube\", or \"none\"\n";
    out += "youtube_prefix_mode = \"youtube\"\n\n";
    out += "# Enable developer diagnostic and testing commands (/testcolor, /testchat, etc.)\n";
    out += "# Anyone can set this to true to help with troubleshooting and testing without recompiling!\n";
    out += "enable_dev_commands = false\n\n";
    out += "[twitch]\n";
    out += "enabled = true\n";
    out += "# Your Twitch channel name (e.g. \"";
    out += twExample;
    out += "\")\n";
    out += "channel = \"\"\n";
    out += "username = \"\"\n";
    out += "# Optional OAuth token to send replies back to Twitch using /tr.\n";
    out += "# If left blank, you will still receive live chat in read-only mode anonymously.\n";
    out += "# (\"https://twitchtokengenerator.com/\")\n";
    out += "# With a token, /tr also shows your message in chat the way a sent Twitch line looks.\n";
    out += "oauth = \"\"\n";
    out += "# Color for the [Twitch] tag and username\n";
    out += "# Working options: white, red, green, blue, gold, gray, tan, orange, yellow, dark_green, purple, light_green\n";
    out += "# Note: \"black\" is supported but hard to see against the dark background.\n";
    out += "prefix_color = \"purple\"\n";
    out += "# Twitch message text color ( This is ignored if you are in layout single mode. )\n";
    out += "message_color = \"white\"\n\n";
    out += "[youtube]\n";
    out += "enabled = true\n";
    out += "# Your YouTube handle or channel name (e.g. \"";
    out += ytExample;
    out += "\")\n";
    out += "# Automatically detects when you go live without needing a video ID!\n";
    out += "channel = \"\"\n";
    out += "# Color for the [YT] tag and username\n";
    out += "# Working options: red, gold, white, green, blue, gray, tan, orange, yellow, dark_green, purple, light_green\n";
    out += "# Note: \"black\" is supported but hard to see against the dark background.\n";
    out += "prefix_color = \"red\"\n";
    out += "# YouTube message text color ( This is ignored if you are in layout single mode. )\n";
    out += "message_color = \"white\"\n";
    return out;
}

static bool HasTomlKey(const std::string& section, const std::string& key) {
    size_t pos = 0;
    while (pos < section.length()) {
        size_t lineEnd = section.find('\n', pos);
        if (lineEnd == std::string::npos) lineEnd = section.length();
        std::string line = section.substr(pos, lineEnd - pos);
        size_t hashPos = line.find('#');
        if (hashPos != std::string::npos) line = line.substr(0, hashPos);
        size_t eqPos = line.find('=');
        if (eqPos != std::string::npos) {
            std::string k = line.substr(0, eqPos);
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(0, 1);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (k == key) return true;
        }
        pos = lineEnd + 1;
    }
    return false;
}

struct TomlSectionRange {
    size_t start;
    size_t end;
};

// Byte range of every [section] table in the file, first to last. Keys searched with
// HasTomlKey inside one of these ranges are scoped to that table: a duplicate table is
// invalid TOML, and looking only at the first one is what made the migration append a
// second [twitch] copy on every load.
static std::vector<TomlSectionRange> GetTomlSectionRanges(const std::string& text, const std::string& sectionName) {
    std::vector<TomlSectionRange> ranges;
    const std::string tag = "[" + sectionName + "]";
    size_t s = 0;
    while ((s = text.find(tag, s)) != std::string::npos) {
        if (s != 0 && text[s - 1] != '\n') { s += tag.length(); continue; }
        size_t end = text.find("\n[", s + tag.length());
        ranges.push_back({s, end == std::string::npos ? text.length() : end});
        s += tag.length();
    }
    return ranges;
}

static std::vector<std::string> GetTomlSections(const std::string& text, const std::string& sectionName) {
    std::vector<std::string> blocks;
    for (const auto& range : GetTomlSectionRanges(text, sectionName)) {
        blocks.push_back(text.substr(range.start, range.end - range.start));
    }
    return blocks;
}

// Offset just past the last non-blank line of a table, so a key inserted there belongs
// to that table rather than to whatever follows it.
static size_t TomlSectionBodyEnd(const std::string& text, const TomlSectionRange& range) {
    size_t insertAt = range.end;
    size_t pos = range.start;
    while (pos < range.end) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos || nl > range.end) nl = range.end;
        std::string line = text.substr(pos, nl - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (!line.empty()) insertAt = (nl < text.length()) ? nl + 1 : text.length();
        pos = (nl < range.end) ? nl + 1 : range.end;
    }
    return insertAt;
}

// Offset just past the last non-blank line of the first matching [section]. npos when the
// table is absent.
static size_t TomlSectionInsertOffset(const std::string& text, const std::string& sectionName) {
    const auto ranges = GetTomlSectionRanges(text, sectionName);
    return ranges.empty() ? std::string::npos : TomlSectionBodyEnd(text, ranges.front());
}

// Before the first [section] header: where a top-level key has to go, so the table
// that follows does not claim it as one of its own.
static size_t TomlTopLevelInsertOffset(const std::string& text) {
    if (!text.empty() && text[0] == '[') return 0;
    const size_t header = text.find("\n[");
    return header == std::string::npos ? text.length() : header + 1;
}

// Resolve a value that may sit under one of several key names, across every table of
// that name: alias order decides between names, a later table overrides an earlier one.
static std::string TomlSectionAliasValue(const std::string& text, const std::string& sectionName, std::initializer_list<const char*> aliases) {
    const auto blocks = GetTomlSections(text, sectionName);
    for (const char* key : aliases) {
        std::string found;
        for (const auto& block : blocks) {
            std::string value = ExtractTomlValue(block, key);
            if (!value.empty()) found = value;
        }
        if (!found.empty()) return found;
    }
    return std::string();
}

static bool UpdateTomlKeyValue(std::string& tomlText, const std::string& sectionName, const std::string& key, const std::string& newValue) {
    size_t searchStart = 0;
    size_t searchEnd = tomlText.length();
    TomlSectionRange target{0, 0};
    bool haveTarget = false;

    if (!sectionName.empty()) {
        const auto ranges = GetTomlSectionRanges(tomlText, sectionName);
        if (!ranges.empty()) {
            // A reload resolves the key across every table of that name and lets a later one
            // win, so edit the last table that defines it; when none does, add it to the last
            // table, which is the copy the reader will see.
            target = ranges.back();
            for (const auto& range : ranges) {
                if (HasTomlKey(tomlText.substr(range.start, range.end - range.start), key)) target = range;
            }
            haveTarget = true;
            searchStart = target.start;
            searchEnd = target.end;
        }
    }

    size_t pos = searchStart;
    while (pos < searchEnd) {
        size_t lineEnd = tomlText.find('\n', pos);
        if (lineEnd == std::string::npos || lineEnd > searchEnd) lineEnd = searchEnd;

        std::string line = tomlText.substr(pos, lineEnd - pos);
        size_t hashPos = line.find('#');
        std::string codeLine = (hashPos != std::string::npos) ? line.substr(0, hashPos) : line;

        size_t eqPos = codeLine.find('=');
        if (eqPos != std::string::npos) {
            std::string k = codeLine.substr(0, eqPos);
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(0, 1);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();

            if (k == key) {
                std::string comment = (hashPos != std::string::npos) ? line.substr(hashPos) : "";
                std::string leadingSpaces;
                for (char c : line) {
                    if (c == ' ' || c == '\t') leadingSpaces += c;
                    else break;
                }

                std::string newLine = leadingSpaces + key + " = " + newValue;
                if (!comment.empty()) {
                    newLine += "  " + comment;
                }

                tomlText.replace(pos, lineEnd - pos, newLine);
                return true;
            }
        }
        pos = lineEnd + 1;
    }

    const std::string eol = (tomlText.find("\r\n") != std::string::npos) ? "\r\n" : "\n";

    if (haveTarget) {
        tomlText.insert(TomlSectionBodyEnd(tomlText, target), key + " = " + newValue + eol);
        return true;
    }

    tomlText += eol + key + " = " + newValue + eol;
    return true;
}

static std::string ReadPluginConfig(const D2RL::PluginContext* context) {
    if (!context) return "";
    std::vector<char> configText(16384, 0);
    uint32_t reqSize = 0;
    if (!context->ReadConfig(configText.data(), static_cast<uint32_t>(configText.size()), &reqSize)) {
        if (reqSize > configText.size()) {
            configText.assign(reqSize + 1, 0);
            if (!context->ReadConfig(configText.data(), static_cast<uint32_t>(configText.size()), &reqSize)) {
                return "";
            }
        } else {
            return "";
        }
    }
    return std::string(configText.data());
}

static void SaveSettingToToml(const std::string& section, const std::string& key, const std::string& valueStr) {
    if (!g_context) return;
    std::string cfg = ReadPluginConfig(g_context);
    if (cfg.empty()) {
        cfg = GenerateDefaultTomlString();
    }

    if (UpdateTomlKeyValue(cfg, section, key, valueStr)) {
        (void)g_context->WriteConfig(cfg.c_str());
        WriteLog("[StreamChat] Saved to TOML: [%s] %s = %s", section.empty() ? "general" : section.c_str(), key.c_str(), valueStr.c_str());
    }
}

static bool CheckAndStripSetToToml(std::string& arg) {
    while (!arg.empty() && (arg.back() == ' ' || arg.back() == '\t')) arg.pop_back();
    std::string lower = arg;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    
    if (lower.ends_with(" settotoml")) {
        arg.erase(arg.length() - 10);
        while (!arg.empty() && (arg.back() == ' ' || arg.back() == '\t')) arg.pop_back();
        return true;
    }
    return false;
}

static void SyncAndMigrateTomlConfig(const D2RL::PluginContext* context, std::string& cfg);

static void RotateTomlExamples(const D2RL::PluginContext* context) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(g_configMutex);
    
    std::string cfg = ReadPluginConfig(context);
    if (cfg.empty()) {
        SyncAndMigrateTomlConfig(context, cfg);
        return;
    }

    const auto& twCreator = GetRandomTwitchCreator();
    const auto& ytCreator = GetRandomYouTubeCreator();

    std::string twitchComment = "# Your Twitch channel name (e.g. \"" + std::string(twCreator.twitch) + "\")";
    std::string ytComment = "# Your YouTube handle or channel name (e.g. \"" + std::string(ytCreator.youtube) + "\")";

    bool modified = false;
    std::string newCfg;
    newCfg.reserve(cfg.size() + 128);

    size_t pos = 0;
    while (pos < cfg.length()) {
        size_t lineEnd = cfg.find('\n', pos);
        std::string line = (lineEnd == std::string::npos) ? cfg.substr(pos) : cfg.substr(pos, lineEnd - pos);
        
        std::string trimmed = line;
        if (!trimmed.empty() && trimmed.back() == '\r') {
            trimmed.pop_back();
        }

        if (trimmed.starts_with("# Your Twitch channel name (e.g.")) {
            if (trimmed != twitchComment) {
                line = twitchComment;
                modified = true;
            }
        } else if (trimmed.starts_with("# Your YouTube handle or channel name (e.g.")) {
            if (trimmed != ytComment) {
                line = ytComment;
                modified = true;
            }
        }

        newCfg += line;
        if (lineEnd != std::string::npos) {
            newCfg += "\n";
            pos = lineEnd + 1;
        } else {
            break;
        }
    }

    if (modified) {
        (void)context->WriteConfig(newCfg.c_str());
        WriteDevLog("[StreamChat] Rotated TOML example comments (Twitch: '%s' | YouTube: '%s')", twCreator.twitch, ytCreator.youtube);
    }
}

static void SyncAndMigrateTomlConfig(const D2RL::PluginContext* context, std::string& cfg) {
    if (cfg.empty()) {
        cfg = GenerateDefaultTomlString();
        if (context) {
            (void)context->EnsureConfig(cfg.c_str());
            (void)context->WriteConfig(cfg.c_str());
        }
        WriteLog("[StreamChat] Created new default configuration file with featured creator examples.");
        return;
    }

    const std::string eol = (cfg.find("\r\n") != std::string::npos) ? "\r\n" : "\n";
    int missingCount = 0;

    // Top-level keys go above the first [section]; appended at the end of the file
    // they would silently become members of whatever table came last.
    std::string topLevel;
    if (!HasTomlKey(cfg, "layout")) {
        topLevel += eol + "# Chat layout style: \"single\" or \"twoline\"" + eol + "layout = \"twoline\"" + eol;
        missingCount++;
    }
    if (!HasTomlKey(cfg, "filter_bot_commands")) {
        topLevel += "# Filter out automated bot commands starting with '!'" + eol + "filter_bot_commands = true" + eol;
        missingCount++;
    }
    if (!HasTomlKey(cfg, "prefix_mode") && !HasTomlKey(cfg, "twitch_prefix")) {
        topLevel += "# Platform tag style: \"ttv\", \"twitch\", or \"none\"" + eol + "prefix_mode = \"twitch\"" + eol;
        missingCount++;
    }
    if (!HasTomlKey(cfg, "youtube_prefix_mode") && !HasTomlKey(cfg, "youtube_prefix") && !HasTomlKey(cfg, "yt_prefix")) {
        topLevel += "# YouTube platform tag style: \"yt\", \"youtube\", or \"none\"" + eol + "youtube_prefix_mode = \"youtube\"" + eol;
        missingCount++;
    }
    if (!HasTomlKey(cfg, "enable_dev_commands") && !HasTomlKey(cfg, "dev_commands")) {
        topLevel += "# Enable developer diagnostic and testing commands" + eol + "enable_dev_commands = false" + eol;
        missingCount++;
    }
    if (!topLevel.empty()) {
        cfg.insert(TomlTopLevelInsertOffset(cfg), topLevel + eol);
    }

    // Section keys are inserted into the table they belong to. A new [twitch] table
    // appended at the end was never found by the next load's check, which is why the
    // same options were added again and again.
    auto sectionHasKey = [&](const std::string& name, std::initializer_list<const char*> keys) {
        for (const auto& block : GetTomlSections(cfg, name)) {
            for (const char* key : keys) {
                if (HasTomlKey(block, key)) return true;
            }
        }
        return false;
    };
    auto addSectionKey = [&](const std::string& name, const char* comment, const char* line) {
        const size_t at = TomlSectionInsertOffset(cfg, name);
        if (at == std::string::npos) return;
        cfg.insert(at, std::string(comment) + eol + line + eol);
        missingCount++;
    };

    if (!sectionHasKey("twitch", {"prefix_color", "name_color", "color"}) && ExtractTomlValue(cfg, "twitch_prefix_color").empty()) {
        addSectionKey("twitch", "# Colour of the platform tag and viewer name", "prefix_color = \"purple\"");
    }
    if (!sectionHasKey("twitch", {"message_color"}) && ExtractTomlValue(cfg, "twitch_message_color").empty()) {
        addSectionKey("twitch", "# Colour of the chat message text", "message_color = \"white\"");
    }
    if (!sectionHasKey("youtube", {"prefix_color", "name_color", "color"}) && ExtractTomlValue(cfg, "youtube_prefix_color").empty()) {
        addSectionKey("youtube", "# Colour of the platform tag and viewer name", "prefix_color = \"red\"");
    }
    if (!sectionHasKey("youtube", {"message_color"}) && ExtractTomlValue(cfg, "youtube_message_color").empty()) {
        addSectionKey("youtube", "# Colour of the chat message text", "message_color = \"white\"");
    }

    if (missingCount > 0) {
        if (context) {
            (void)context->WriteConfig(cfg.c_str());
        }
        WriteLog("[StreamChat] Config migration: Added %d missing configuration options without modifying existing user settings.", missingCount);
    }
}

// ============================================================================
// User Console Commands
// ============================================================================
static auto StreamChatCommand(
    D2R::Game::Client*,
    const D2RL::ConsoleCommandContext* cmd,
    void*
) noexcept -> D2RL::ConsoleCommandResult {
    if (!cmd || !cmd->plugin) return D2RL::ConsoleCommandResult::Failed;
    std::string args(cmd->args ? cmd->args : "");
    bool saveToToml = CheckAndStripSetToToml(args);

    if (args.empty() || args == "status") {
        char buf[512];
        std::lock_guard<std::mutex> lock(g_configMutex);
        std::lock_guard<std::mutex> lk(g_colorMutex);
        const char* layoutStr = (g_chatLayoutMode.load() == ChatLayoutMode::TwoLine) ? "TwoLine" : "SingleLine";
        const char* devStr = g_enableDevCommands.load() ? "ON" : "OFF";
        const char* twitchPfx = (g_prefixMode.load() == PrefixMode::TTV) ? "[TTV]" :
                                (g_prefixMode.load() == PrefixMode::Twitch) ? "[Twitch]" : "None";
        const char* ytPfx = (g_ytPrefixMode.load() == YtPrefixMode::YT) ? "[YT]" :
                            (g_ytPrefixMode.load() == YtPrefixMode::YouTube) ? "[YouTube]" : "None";
        std::snprintf(buf, sizeof(buf),
            "[StreamChat] InGame: %s | Layout: %s | Dev: %s | Twitch: %s (%s, Pfx: %s [%s], Msg: [%s]) | YouTube: %s (%s, Pfx: %s [%s], Msg: [%s])",
            g_inGameSession.load() ? "Yes" : "No",
            layoutStr,
            devStr,
            g_activeTwitchChannel.empty() ? "None" : g_activeTwitchChannel.c_str(),
            g_twitchConnected.load() ? "Connected (TLS 6697)" : "Disconnected",
            twitchPfx,
            g_twitchPrefixColor.c_str(),
            g_twitchMessageColor.c_str(),
            g_activeYtTarget.empty() ? "None" : g_activeYtTarget.c_str(),
            g_ytConnected.load() ? "Connected" : "Monitoring",
            ytPfx,
            g_youtubePrefixColor.c_str(),
            g_youtubeMessageColor.c_str()
        );
        cmd->plugin->WriteConsoleMessage(buf);
        if (!g_twitchConnected.load()) {
            const std::string lastError = GetTwitchLastError();
            if (!lastError.empty()) {
                const std::string line = "[StreamChat] Twitch last failure: " + lastError;
                cmd->plugin->WriteConsoleMessage(line.c_str());
            }
        }
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("dev ")) {
        std::string mode(args.substr(4));
        while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);
        if (mode == "on") {
            g_enableDevCommands.store(true);
            if (saveToToml) SaveSettingToToml("general", "enable_dev_commands", "true");
            WriteDevLog("[DevCommand] /streamchat dev on submitted -> Dev commands ENABLED");
            cmd->plugin->WriteConsoleMessage(saveToToml ? 
                "[StreamChat] Dev commands: ENABLED (Saved to TOML)" : 
                "[StreamChat] Dev commands: ENABLED");
        } else if (mode == "off") {
            g_enableDevCommands.store(false);
            if (saveToToml) SaveSettingToToml("general", "enable_dev_commands", "false");
            cmd->plugin->WriteConsoleMessage(saveToToml ? 
                "[StreamChat] Dev commands: DISABLED (Saved to TOML)" : 
                "[StreamChat] Dev commands: DISABLED");
        } else {
            cmd->plugin->WriteConsoleMessage("Usage: streamchat dev <on | off> [settotoml]");
        }
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("layout ")) {
        std::string mode(args.substr(7));
        while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);
        if (mode == "twoline") {
            g_chatLayoutMode.store(ChatLayoutMode::TwoLine);
            if (saveToToml) SaveSettingToToml("general", "layout", "\"twoline\"");
            WriteDevLog("[Command] /streamchat layout twoline submitted -> Layout set to TwoLine");
            cmd->plugin->WriteConsoleMessage(saveToToml ? 
                "[StreamChat] Chat Layout set to: TwoLine (Saved to TOML)" : 
                "[StreamChat] Chat Layout set to: TwoLine (Prefix+Name on line 1, Message on line 2)");
        } else if (mode == "single") {
            g_chatLayoutMode.store(ChatLayoutMode::SingleLine);
            if (saveToToml) SaveSettingToToml("general", "layout", "\"single\"");
            WriteDevLog("[Command] /streamchat layout single submitted -> Layout set to SingleLine");
            cmd->plugin->WriteConsoleMessage(saveToToml ? 
                "[StreamChat] Chat Layout set to: SingleLine (Saved to TOML)" : 
                "[StreamChat] Chat Layout set to: SingleLine (Prefix+Name + Message on 1 line)");
        } else {
            cmd->plugin->WriteConsoleMessage("Usage: streamchat layout <single | twoline> [settotoml]");
        }
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args == "test") {
        if (!g_enableDevCommands.load()) {
            WriteDevLog("[DevCommand] /streamchat test submitted -> BLOCKED (Dev commands disabled in TOML / runtime)");
            cmd->plugin->WriteConsoleMessage("[StreamChat] Dev commands are disabled. Set 'enable_dev_commands = true' in d2rl-streamchat.toml or run 'streamchat dev on' to enable.");
            return D2RL::ConsoleCommandResult::Handled;
        }
        WriteDevLog("[DevCommand] /streamchat test submitted -> Result: Dispatched Twitch & YouTube sample messages (Layout: %s)",
            (g_chatLayoutMode.load() == ChatLayoutMode::TwoLine) ? "TwoLine" : "SingleLine");
        AddMessage(Platform::Twitch, "TwitchUser", "Testing Twitch prefix and message colors!", true);
        AddMessage(Platform::YouTube, "YouTubeUser", "Testing YouTube prefix and message colors!", true);
        cmd->plugin->WriteConsoleMessage("[StreamChat] Sent test messages for Twitch and YouTube to native chat.");
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("testcolor ")) {
        std::string sub(args.substr(10));
        while (!sub.empty() && sub.front() == ' ') sub.erase(0, 1);
        WriteDevLog("[Command] /streamchat testcolor %s submitted", sub.c_str());
        RunColorDiagnosticTest(sub, cmd);
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("color")) {
        std::string sub(args.length() > 5 ? args.substr(5) : "");
        while (!sub.empty() && sub.front() == ' ') sub.erase(0, 1);

        if (sub.empty() || sub == "status") {
            char buf[384];
            std::lock_guard<std::mutex> lk(g_colorMutex);
            std::snprintf(buf, sizeof(buf),
                "[StreamChat Colors] Twitch: [Prefix: %s, Message: %s] | YouTube: [Prefix: %s, Message: %s]",
                g_twitchPrefixColor.c_str(), g_twitchMessageColor.c_str(),
                g_youtubePrefixColor.c_str(), g_youtubeMessageColor.c_str());
            cmd->plugin->WriteConsoleMessage(buf);
            cmd->plugin->WriteConsoleMessage("Type 'streamchat color list' to view all available colors or 'streamchat color test' to preview in chat.");
            return D2RL::ConsoleCommandResult::Handled;
        }

        if (sub == "list") {
            cmd->plugin->WriteConsoleMessage("[Available Colors] white (0), red (1), green (2), blue (3), gold (4), gray (5), black (6), tan (7), orange (8), yellow (9), dark_green (10), purple (11), light_green (12)");
            cmd->plugin->WriteConsoleMessage("Note: 'black' is supported but hard to see on dark backgrounds.");
            cmd->plugin->WriteConsoleMessage("Usage: streamchat color test");
            cmd->plugin->WriteConsoleMessage("       streamchat color twitch prefix <color> [settotoml]");
            cmd->plugin->WriteConsoleMessage("       streamchat color twitch message <color> [settotoml]");
            cmd->plugin->WriteConsoleMessage("       streamchat color youtube prefix <color> [settotoml]");
            cmd->plugin->WriteConsoleMessage("       streamchat color youtube message <color> [settotoml]");
            return D2RL::ConsoleCommandResult::Handled;
        }

        if (sub == "test") {
            RunColorPalettePreview(cmd);
            return D2RL::ConsoleCommandResult::Handled;
        }

        if (sub.starts_with("twitch ")) {
            std::string rest = sub.substr(7);
            while (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
            if (rest.starts_with("prefix ")) {
                std::string col = NormalizeColorName(rest.substr(7));
                {
                    std::lock_guard<std::mutex> lk(g_colorMutex);
                    g_twitchPrefixColor = col;
                }
                if (saveToToml) SaveSettingToToml("twitch", "prefix_color", "\"" + col + "\"");
                WriteDevLog("[Command] /streamchat color twitch prefix set to: %s", col.c_str());
                char buf[160];
                std::snprintf(buf, sizeof(buf), "[StreamChat] Twitch prefix color set to: %s%s", col.c_str(), saveToToml ? " (Saved to TOML)" : "");
                cmd->plugin->WriteConsoleMessage(buf);
                if (col == "black") {
                    cmd->plugin->WriteConsoleMessage("[StreamChat Warning] Black is hard to see against the dark background. You might want to consider a different color.");
                }
                return D2RL::ConsoleCommandResult::Handled;
            } else if (rest.starts_with("message ")) {
                std::string col = NormalizeColorName(rest.substr(8));
                {
                    std::lock_guard<std::mutex> lk(g_colorMutex);
                    g_twitchMessageColor = col;
                }
                if (saveToToml) SaveSettingToToml("twitch", "message_color", "\"" + col + "\"");
                WriteDevLog("[Command] /streamchat color twitch message set to: %s", col.c_str());
                char buf[160];
                std::snprintf(buf, sizeof(buf), "[StreamChat] Twitch message color set to: %s%s", col.c_str(), saveToToml ? " (Saved to TOML)" : "");
                cmd->plugin->WriteConsoleMessage(buf);
                if (col == "black") {
                    cmd->plugin->WriteConsoleMessage("[StreamChat Warning] Black is hard to see against the dark background. You might want to consider a different color.");
                }
                return D2RL::ConsoleCommandResult::Handled;
            }
        }

        if (sub.starts_with("youtube ")) {
            std::string rest = sub.substr(8);
            while (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
            if (rest.starts_with("prefix ")) {
                std::string col = NormalizeColorName(rest.substr(7));
                {
                    std::lock_guard<std::mutex> lk(g_colorMutex);
                    g_youtubePrefixColor = col;
                }
                if (saveToToml) SaveSettingToToml("youtube", "prefix_color", "\"" + col + "\"");
                WriteDevLog("[Command] /streamchat color youtube prefix set to: %s", col.c_str());
                char buf[160];
                std::snprintf(buf, sizeof(buf), "[StreamChat] YouTube prefix color set to: %s%s", col.c_str(), saveToToml ? " (Saved to TOML)" : "");
                cmd->plugin->WriteConsoleMessage(buf);
                if (col == "black") {
                    cmd->plugin->WriteConsoleMessage("[StreamChat Warning] Black is hard to see against the dark background. You might want to consider a different color.");
                }
                return D2RL::ConsoleCommandResult::Handled;
            } else if (rest.starts_with("message ")) {
                std::string col = NormalizeColorName(rest.substr(8));
                {
                    std::lock_guard<std::mutex> lk(g_colorMutex);
                    g_youtubeMessageColor = col;
                }
                if (saveToToml) SaveSettingToToml("youtube", "message_color", "\"" + col + "\"");
                WriteDevLog("[Command] /streamchat color youtube message set to: %s", col.c_str());
                char buf[160];
                std::snprintf(buf, sizeof(buf), "[StreamChat] YouTube message color set to: %s%s", col.c_str(), saveToToml ? " (Saved to TOML)" : "");
                cmd->plugin->WriteConsoleMessage(buf);
                if (col == "black") {
                    cmd->plugin->WriteConsoleMessage("[StreamChat Warning] Black is hard to see against the dark background. You might want to consider a different color.");
                }
                return D2RL::ConsoleCommandResult::Handled;
            }
        }

        cmd->plugin->WriteConsoleMessage("Usage: streamchat color [twitch|youtube] [prefix|message] <color> [settotoml]");
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("prefix ")) {
        std::string mode(args.substr(7));
        while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);

        if (mode.starts_with("youtube ")) {
            std::string subMode(mode.substr(8));
            while (!subMode.empty() && subMode.front() == ' ') subMode.erase(0, 1);
            if (subMode == "yt") {
                g_ytPrefixMode.store(YtPrefixMode::YT);
                if (saveToToml) SaveSettingToToml("general", "youtube_prefix_mode", "\"yt\"");
                WriteDevLog("[Command] /streamchat prefix youtube set to: [YT]");
                cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] YouTube prefix set to: [YT] (Saved to TOML)" : "[StreamChat] YouTube prefix set to: [YT]");
            } else if (subMode == "youtube") {
                g_ytPrefixMode.store(YtPrefixMode::YouTube);
                if (saveToToml) SaveSettingToToml("general", "youtube_prefix_mode", "\"youtube\"");
                WriteDevLog("[Command] /streamchat prefix youtube set to: [YouTube]");
                cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] YouTube prefix set to: [YouTube] (Saved to TOML)" : "[StreamChat] YouTube prefix set to: [YouTube]");
            } else if (subMode == "none") {
                g_ytPrefixMode.store(YtPrefixMode::None);
                if (saveToToml) SaveSettingToToml("general", "youtube_prefix_mode", "\"none\"");
                WriteDevLog("[Command] /streamchat prefix youtube set to: None");
                cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] YouTube prefix set to: None (Saved to TOML)" : "[StreamChat] YouTube prefix set to: None");
            } else {
                cmd->plugin->WriteConsoleMessage("Usage: streamchat prefix youtube <youtube | yt | none> [settotoml]");
            }
            return D2RL::ConsoleCommandResult::Handled;
        }

        if (mode.starts_with("twitch ")) {
            std::string subMode(mode.substr(7));
            while (!subMode.empty() && subMode.front() == ' ') subMode.erase(0, 1);
            if (subMode == "twitch") {
                g_prefixMode.store(PrefixMode::Twitch);
                if (saveToToml) SaveSettingToToml("general", "prefix_mode", "\"twitch\"");
                WriteDevLog("[Command] /streamchat prefix twitch set to: [Twitch]");
                cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] Twitch prefix set to: [Twitch] (Saved to TOML)" : "[StreamChat] Twitch prefix set to: [Twitch]");
            } else if (subMode == "ttv") {
                g_prefixMode.store(PrefixMode::TTV);
                if (saveToToml) SaveSettingToToml("general", "prefix_mode", "\"ttv\"");
                WriteDevLog("[Command] /streamchat prefix twitch set to: [TTV]");
                cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] Twitch prefix set to: [TTV] (Saved to TOML)" : "[StreamChat] Twitch prefix set to: [TTV]");
            } else if (subMode == "none") {
                g_prefixMode.store(PrefixMode::None);
                if (saveToToml) SaveSettingToToml("general", "prefix_mode", "\"none\"");
                WriteDevLog("[Command] /streamchat prefix twitch set to: None");
                cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] Twitch prefix set to: None (Saved to TOML)" : "[StreamChat] Twitch prefix set to: None");
            } else {
                cmd->plugin->WriteConsoleMessage("Usage: streamchat prefix twitch <twitch | ttv | none> [settotoml]");
            }
            return D2RL::ConsoleCommandResult::Handled;
        }

        cmd->plugin->WriteConsoleMessage("Usage: streamchat prefix [twitch <twitch|ttv|none> | youtube <youtube|yt|none>] [settotoml]");
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("filter ")) {
        std::string mode(args.substr(7));
        while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);
        if (mode == "on") {
            g_botFilter.store(true);
            if (saveToToml) SaveSettingToToml("general", "filter_bot_commands", "true");
            WriteDevLog("[Command] /streamchat filter on executed");
            cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] Bot Filter: ON (Saved to TOML)" : "[StreamChat] Bot Filter: ON");
        } else if (mode == "off") {
            g_botFilter.store(false);
            if (saveToToml) SaveSettingToToml("general", "filter_bot_commands", "false");
            WriteDevLog("[Command] /streamchat filter off executed");
            cmd->plugin->WriteConsoleMessage(saveToToml ? "[StreamChat] Bot Filter: OFF (Saved to TOML)" : "[StreamChat] Bot Filter: OFF");
        } else {
            cmd->plugin->WriteConsoleMessage("Usage: streamchat filter <on | off> [settotoml]");
        }
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args == "help" || args == "?") {
        const auto& twCreator = GetRandomTwitchCreator();
        const auto& ytCreator = GetRandomYouTubeCreator();
        char twBuf[256];
        char ytBuf[256];
        std::snprintf(twBuf, sizeof(twBuf), "  twitch <channel> [settotoml] | twitch stop  (e.g. twitch %s)", twCreator.twitch);
        std::snprintf(ytBuf, sizeof(ytBuf), "  youtube <@handle> [settotoml] | youtube stop (e.g. youtube %s)", ytCreator.youtube);

        cmd->plugin->WriteConsoleMessage("=== D2R Stream Chat Commands ===");
        cmd->plugin->WriteConsoleMessage("  streamchat status");
        cmd->plugin->WriteConsoleMessage("  streamchat test");
        cmd->plugin->WriteConsoleMessage("  streamchat layout <single | twoline> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat color list");
        cmd->plugin->WriteConsoleMessage("  streamchat color test");
        cmd->plugin->WriteConsoleMessage("  streamchat color twitch prefix <color> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat color twitch message <color> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat color youtube prefix <color> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat color youtube message <color> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat prefix twitch <twitch|ttv|none> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat prefix youtube <youtube|yt|none> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat filter <on | off> [settotoml]");
        cmd->plugin->WriteConsoleMessage("  streamchat dev <on | off> [settotoml]");
        cmd->plugin->WriteConsoleMessage(twBuf);
        cmd->plugin->WriteConsoleMessage(ytBuf);
        cmd->plugin->WriteConsoleMessage("  /tr <message> (In-game reply to Twitch live chat)");
        cmd->plugin->WriteConsoleMessage("Type 'twitch help' or 'youtube help' for platform-specific connection controls!");
        cmd->plugin->WriteConsoleMessage("Note: 'settotoml' is an optional argument you can append to any command to permanently save that setting to d2rl-streamchat.toml!");
        return D2RL::ConsoleCommandResult::Handled;
    }

    cmd->plugin->WriteConsoleMessage("Usage: streamchat [status | layout | color | prefix | filter | dev | test | help]");
    cmd->plugin->WriteConsoleMessage("Type 'streamchat help' for detailed usage information.");
    return D2RL::ConsoleCommandResult::Handled;
}

static auto TwitchCommand(
    D2R::Game::Client*,
    const D2RL::ConsoleCommandContext* cmd,
    void*
) noexcept -> D2RL::ConsoleCommandResult {
    if (!cmd || !cmd->plugin) return D2RL::ConsoleCommandResult::Failed;
    std::string args(cmd->args ? cmd->args : "");
    bool saveToToml = CheckAndStripSetToToml(args);

    if (args == "help" || args == "?") {
        const auto& creator = GetRandomTwitchCreator();
        char twBuf[256];
        std::snprintf(twBuf, sizeof(twBuf), "  twitch <channel> [settotoml]     - Connect to a Twitch channel (e.g. twitch %s)", creator.twitch);

        cmd->plugin->WriteConsoleMessage("=== Twitch Commands ===");
        cmd->plugin->WriteConsoleMessage(twBuf);
        cmd->plugin->WriteConsoleMessage("  twitch stop                      - Disconnect from current Twitch channel");
        cmd->plugin->WriteConsoleMessage("  twitch status                    - View current Twitch connection state");
        cmd->plugin->WriteConsoleMessage("  /tr <message>                    - Send in-game reply to Twitch live chat (Requires oauth in TOML)");
        cmd->plugin->WriteConsoleMessage("Note: Configure 'oauth' in d2rl-streamchat.toml to enable /tr live chat replies.");
        cmd->plugin->WriteConsoleMessage("Note: 'settotoml' is an optional argument you can append to any command to permanently save that setting to d2rl-streamchat.toml!");
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.empty() || args == "status") {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "[Twitch] Channel: #%s | Status: %s",
            g_activeTwitchChannel.empty() ? "None" : g_activeTwitchChannel.c_str(),
            g_twitchConnected.load() ? "Connected" : "Disconnected"
        );
        cmd->plugin->WriteConsoleMessage(buf);
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.starts_with("auth")) {
        cmd->plugin->WriteConsoleMessage("[Twitch Auth] To protect your token from stream leaks, configure 'oauth' directly in d2rl-streamchat.toml.");
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args == "disconnect" || args == "stop") {
        WriteDevLog("[Command] /twitch disconnect executed");
        StopTwitchClient();
        cmd->plugin->WriteConsoleMessage("[Twitch] Disconnected.");
        return D2RL::ConsoleCommandResult::Handled;
    }

    std::string channelStr = (args.starts_with("connect ") ? std::string(args.substr(8)) : std::string(args));
    std::string channel = CleanTwitchChannel(channelStr);
    if (!channel.empty()) {
        if (saveToToml) SaveSettingToToml("twitch", "channel", "\"" + channel + "\"");
        WriteDevLog("[Command] /twitch connect #%s executed", channel.c_str());
        char buf[128];
        std::snprintf(buf, sizeof(buf), "[Twitch] Connecting to #%s%s...", channel.c_str(), saveToToml ? " (Saved as default in TOML)" : "");
        cmd->plugin->WriteConsoleMessage(buf);
        StartTwitchClient(channel);
    }
    return D2RL::ConsoleCommandResult::Handled;
}

static auto YouTubeCommand(
    D2R::Game::Client*,
    const D2RL::ConsoleCommandContext* cmd,
    void*
) noexcept -> D2RL::ConsoleCommandResult {
    if (!cmd || !cmd->plugin) return D2RL::ConsoleCommandResult::Failed;
    std::string args(cmd->args ? cmd->args : "");
    bool saveToToml = CheckAndStripSetToToml(args);

    if (args == "help" || args == "?") {
        const auto& creator = GetRandomYouTubeCreator();
        char ytBuf[256];
        std::snprintf(ytBuf, sizeof(ytBuf), "  youtube <@handle> [settotoml] - Set YouTube handle and monitor live stream (e.g. youtube %s)", creator.youtube);

        cmd->plugin->WriteConsoleMessage("=== YouTube Commands ===");
        cmd->plugin->WriteConsoleMessage(ytBuf);
        cmd->plugin->WriteConsoleMessage("  youtube stop                  - Disconnect from YouTube live monitoring");
        cmd->plugin->WriteConsoleMessage("  youtube status                - View current YouTube monitoring state");
        cmd->plugin->WriteConsoleMessage("Note: 'settotoml' is an optional argument you can append to any command to permanently save that setting to d2rl-streamchat.toml!");
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args.empty() || args == "status") {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "[YouTube] Target: %s | Status: %s",
            g_activeYtTarget.empty() ? "None" : g_activeYtTarget.c_str(),
            g_ytConnected.load() ? "Connected" : "Monitoring"
        );
        cmd->plugin->WriteConsoleMessage(buf);
        return D2RL::ConsoleCommandResult::Handled;
    }

    if (args == "disconnect" || args == "stop") {
        WriteDevLog("[Command] /youtube disconnect executed");
        StopYouTubeClient();
        cmd->plugin->WriteConsoleMessage("[YouTube] Disconnected.");
        return D2RL::ConsoleCommandResult::Handled;
    }

    std::string target = (args.starts_with("connect ") ? std::string(args.substr(8)) : std::string(args));
    if (saveToToml) SaveSettingToToml("youtube", "channel", "\"" + target + "\"");
    WriteDevLog("[Command] /youtube connect '%s' executed", target.c_str());
    StartYouTubeClient(target);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "[YouTube] Target set to %s. Monitoring live stream%s...", target.c_str(), saveToToml ? " (Saved as default in TOML)" : "");
    cmd->plugin->WriteConsoleMessage(buf);
    return D2RL::ConsoleCommandResult::Handled;
}

static void __cdecl OnLocalPlayerReady(const D2RL::PluginContext*, const D2RL::Lifecycle::GameplayEvent*, void*) noexcept {
    g_inGameSession.store(true);
    WriteDevLog("[StreamChat] Local player ready (Entered game session).");
    RotateTomlExamples(g_context);
}

static void __cdecl OnGameLeft(const D2RL::PluginContext*, const D2RL::Lifecycle::GameplayEvent*, void*) noexcept {
    g_inGameSession.store(false);
    WriteDevLog("[StreamChat] Player left game session.");
    RotateTomlExamples(g_context);
}

} // namespace

// ============================================================================
// Plugin Exports
// ============================================================================
D2RL_PLUGIN_EXPORT auto D2RLoaderGetPluginInfo() noexcept -> const D2RL::PluginInfo* {
    return &kPluginInfo;
}

D2RL_PLUGIN_EXPORT auto D2RLoaderLoadPlugin(const D2RL::PluginContext* context) noexcept -> bool {
    if (!context) return false;
    g_context = context;

    WriteLog("=================================================");
    WriteLog("[StreamChat] Initializing D2R Stream Chat v%s...", D2RL_STREAMCHAT_VERSION);

    WSADATA wsaData;
    (void)WSAStartup(MAKEWORD(2, 2), &wsaData);

    (void)context->QueryService(&g_threads);
    auto lifecycleRes = context->QueryService(&g_lifecycle);
    if (lifecycleRes == D2RL::ServiceQueryResult::Success &&
        D2RL::HasLifecycleServiceField(g_lifecycle, D2RL::LifecycleServiceRequiredSize)) {
        
        const D2RL::Lifecycle::GameplayEventListener readyListener {
            .structSize = D2RL::Lifecycle::GameplayEventListenerSize,
            .flags      = 0,
            .kind       = D2RL::Lifecycle::GameplayEventKind::LocalPlayerReady,
            .reserved   = 0,
            .callback   = OnLocalPlayerReady,
            .userData   = nullptr,
        };
        D2RL::Lifecycle::ListenerHandle readyHandle = D2RL::Lifecycle::InvalidHandle;
        (void)g_lifecycle->registerGameplayEventListener(context, &readyListener, &readyHandle);

        const D2RL::Lifecycle::GameplayEventListener leftListener {
            .structSize = D2RL::Lifecycle::GameplayEventListenerSize,
            .flags      = 0,
            .kind       = D2RL::Lifecycle::GameplayEventKind::GameLeft,
            .reserved   = 0,
            .callback   = OnGameLeft,
            .userData   = nullptr,
        };
        D2RL::Lifecycle::ListenerHandle leftHandle = D2RL::Lifecycle::InvalidHandle;
        (void)g_lifecycle->registerGameplayEventListener(context, &leftListener, &leftHandle);
    }

    if (context->QueryService(&g_http) != D2RL::ServiceQueryResult::Success ||
        !D2RL::HasHttpServiceField(g_http, D2RL::HttpServiceRequiredSize)) {
        g_http = nullptr;
        WriteLog("[StreamChat] HTTP service unavailable; YouTube live chat needs D2RLoader 1.4.0 or later.");
    }

    // Register User Commands
    (void)context->RegisterConsoleCommand("streamchat", StreamChatCommand, "Configure StreamChat options, layout, colors, and status (streamchat help).");
    (void)context->RegisterConsoleCommand("twitch", TwitchCommand, "Manage Twitch live chat connection (twitch <channel> | stop | status).");
    (void)context->RegisterConsoleCommand("youtube", YouTubeCommand, "Manage YouTube Live chat connection (youtube <@handle> | stop | status).");

    // Diagnostic & Dev Commands (Protected at runtime by g_enableDevCommands / TOML)
    (void)context->RegisterConsoleCommand("testchat", TestChatCommand, "[DEV] Simulate incoming Twitch chat message (testchat <user> <message>).");
    (void)context->RegisterConsoleCommand("testcolor", TestColorCommand, "[DEV] Run color diagnostic tests (testcolor <all|utf8|tag|bracket|ansi>).");
    (void)context->RegisterConsoleCommand("testclientchat", TestClientChatCommand, "[DEV] Test local-only client chat push (testclientchat <text>).");

    // /tr goes through the loader's chat command service. Nothing here patches
    // game code, so a game update cannot break in-game Twitch replies.
    if (context->QueryService(&g_chatCommands) != D2RL::ServiceQueryResult::Success ||
        !D2RL::HasChatCommandServiceField(g_chatCommands, D2RL::ChatCommandServiceRequiredSize)) {
        g_chatCommands = nullptr;
        WriteLog("[StreamChat] Chat command service unavailable; /tr needs D2RLoader 1.4.0 or later.");
    } else if (g_chatCommands->registerCommand(context, "tr", StreamChatReplyCommand, nullptr) !=
               D2RL::ChatCommands::Result::Success) {
        g_chatCommands = nullptr;
        WriteLog("[StreamChat] /tr registration was refused by the chat command service.");
    } else {
        WriteLog("[StreamChat] /tr registered with the chat command service.");
    }

    AddMessage(Platform::System, "StreamChat", std::string("D2R Stream Chat v") + D2RL_STREAMCHAT_VERSION + " loaded!", false);

    // Read, auto-generate, and migrate config if missing new options
    std::string defaultCh;
    std::string defaultYt;

    std::string cfg = ReadPluginConfig(context);
    SyncAndMigrateTomlConfig(context, cfg);

    if (!cfg.empty()) {
        // Section keys resolve the way the writer targets them: across every table of that
        // name, the last one wins. A whole-file search used to answer with the [twitch]
        // channel for [youtube] as well, and always from the first table.
        defaultCh = TomlSectionAliasValue(cfg, "twitch", {"channel"});
        std::string oauth = TomlSectionAliasValue(cfg, "twitch", {"oauth"});
        std::string user = TomlSectionAliasValue(cfg, "twitch", {"username"});

        defaultYt = TomlSectionAliasValue(cfg, "youtube", {"channel"});
        if (defaultYt.empty()) defaultYt = TomlSectionAliasValue(cfg, "youtube", {"youtube_video"});

        std::string pMode = ExtractTomlValue(cfg, "prefix_mode");
        if (pMode.empty()) pMode = ExtractTomlValue(cfg, "twitch_prefix");
        if (pMode == "none" || pMode == "off") {
            g_prefixMode.store(PrefixMode::None);
        } else if (pMode == "twitch") {
            g_prefixMode.store(PrefixMode::Twitch);
        } else if (pMode == "ttv") {
            g_prefixMode.store(PrefixMode::TTV);
        }

        std::string ytPMode = ExtractTomlValue(cfg, "youtube_prefix_mode");
        if (ytPMode.empty()) ytPMode = ExtractTomlValue(cfg, "youtube_prefix");
        if (ytPMode.empty()) ytPMode = ExtractTomlValue(cfg, "yt_prefix");
        if (ytPMode == "none" || ytPMode == "off") {
            g_ytPrefixMode.store(YtPrefixMode::None);
        } else if (ytPMode == "youtube") {
            g_ytPrefixMode.store(YtPrefixMode::YouTube);
        } else if (ytPMode == "yt") {
            g_ytPrefixMode.store(YtPrefixMode::YT);
        }

        std::string layoutCfg = ExtractTomlValue(cfg, "layout");
        if (layoutCfg == "twoline" || layoutCfg == "2" || layoutCfg == "two") {
            g_chatLayoutMode.store(ChatLayoutMode::TwoLine);
        } else if (layoutCfg == "single" || layoutCfg == "1" || layoutCfg == "singleline") {
            g_chatLayoutMode.store(ChatLayoutMode::SingleLine);
        }

        std::string devCfg = ExtractTomlValue(cfg, "enable_dev_commands");
        if (devCfg.empty()) devCfg = ExtractTomlValue(cfg, "dev_commands");
        if (devCfg == "true" || devCfg == "1" || devCfg == "on") {
            g_enableDevCommands.store(true);
        } else {
            g_enableDevCommands.store(false);
        }

        // Color configuration: Prefix/Name color and Message color. Alias order decides
        // between key names, and a later table of the same name overrides an earlier one,
        // so a config that still carries an appended table answers with what was last set.
        std::string twPfxColor = ExtractTomlValue(cfg, "twitch_prefix_color");
        std::string twMsgColor = ExtractTomlValue(cfg, "twitch_message_color");
        if (twPfxColor.empty()) twPfxColor = TomlSectionAliasValue(cfg, "twitch", {"prefix_color", "name_color", "color"});
        if (twMsgColor.empty()) twMsgColor = TomlSectionAliasValue(cfg, "twitch", {"message_color"});

        std::string ytPfxColor = ExtractTomlValue(cfg, "youtube_prefix_color");
        std::string ytMsgColor = ExtractTomlValue(cfg, "youtube_message_color");
        if (ytPfxColor.empty()) ytPfxColor = TomlSectionAliasValue(cfg, "youtube", {"prefix_color", "name_color", "color"});
        if (ytMsgColor.empty()) ytMsgColor = TomlSectionAliasValue(cfg, "youtube", {"message_color"});

        {
            std::lock_guard<std::mutex> lk(g_colorMutex);
            if (!twPfxColor.empty()) g_twitchPrefixColor = NormalizeColorName(twPfxColor);
            if (!twMsgColor.empty()) g_twitchMessageColor = NormalizeColorName(twMsgColor);
            if (!ytPfxColor.empty()) g_youtubePrefixColor = NormalizeColorName(ytPfxColor);
            if (!ytMsgColor.empty()) g_youtubeMessageColor = NormalizeColorName(ytMsgColor);
        }

        std::string botCfg = ExtractTomlValue(cfg, "filter_bot_commands");
        if (botCfg == "false" || botCfg == "0" || botCfg == "off") {
            g_botFilter.store(false);
        } else if (botCfg == "true" || botCfg == "1" || botCfg == "on") {
            g_botFilter.store(true);
        }

        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            if (!oauth.empty()) g_twitchOAuthToken = oauth;
            if (!user.empty()) g_twitchUsername = user;
        }

        const char* pfxTwitchStr = (g_prefixMode.load() == PrefixMode::TTV) ? "[TTV]" :
                                   (g_prefixMode.load() == PrefixMode::Twitch) ? "[Twitch]" : "None";
        const char* pfxYtStr = (g_ytPrefixMode.load() == YtPrefixMode::YT) ? "[YT]" :
                               (g_ytPrefixMode.load() == YtPrefixMode::YouTube) ? "[YouTube]" : "None";

        WriteLog("[StreamChat] Config loaded: Layout=%s | DevCommands=%s | BotFilter=%s",
            (g_chatLayoutMode.load() == ChatLayoutMode::TwoLine) ? "TwoLine" : "SingleLine",
            g_enableDevCommands.load() ? "ENABLED" : "DISABLED",
            g_botFilter.load() ? "ON" : "OFF");
        WriteLog("[StreamChat] Twitch Config: Channel='#%s', Prefix=%s, PrefixColor='%s', MsgColor='%s'",
            defaultCh.c_str(), pfxTwitchStr, g_twitchPrefixColor.c_str(), g_twitchMessageColor.c_str());
        WriteLog("[StreamChat] YouTube Config: Target='%s', Prefix=%s, PrefixColor='%s', MsgColor='%s'",
            defaultYt.c_str(), pfxYtStr, g_youtubePrefixColor.c_str(), g_youtubeMessageColor.c_str());
    }

    if (!defaultCh.empty()) {
        WriteLog("[StreamChat] Auto-connecting to Twitch channel #%s from config...", defaultCh.c_str());
        StartTwitchClient(defaultCh);
    }
    if (!defaultYt.empty()) {
        WriteLog("[StreamChat] Auto-connecting to YouTube target '%s' from config...", defaultYt.c_str());
        StartYouTubeClient(defaultYt);
    }

    WriteLog("[StreamChat] D2R Stream Chat v%s loaded successfully!", D2RL_STREAMCHAT_VERSION);
    WriteLog("=================================================");
    return true;
}

D2RL_PLUGIN_EXPORT void D2RLoaderUnloadPlugin() noexcept {
    WriteLog("=================================================");
    WriteLog("[StreamChat] Unloading D2R Stream Chat plugin...");
    StopTwitchClient();
    StopYouTubeClient();
    WSACleanup();
    WriteLog("[StreamChat] D2R Stream Chat plugin unloaded successfully.");
    WriteLog("=================================================");
}
