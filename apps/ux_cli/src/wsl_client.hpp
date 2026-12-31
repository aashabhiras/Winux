#pragma once

#include "ux/core/io.hpp"
#include "ux/core/path.hpp"
#include "ux/core/rpc.hpp"
#include "ux/core/utf.hpp"
#include "vt_proxy.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <hvsocket.h>
#ifndef AF_HYPERV
#define AF_HYPERV 34
#endif
#include <bcrypt.h>
#include <objbase.h>
#include <sddl.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ux::cli {

struct WsaInit {
    WsaInit() {
        WSADATA wd{};
        WSAStartup(MAKEWORD(2, 2), &wd);
    }
    ~WsaInit() { WSACleanup(); }
};

inline void ensure_wsa_started() {
    static WsaInit g_wsa;
    (void)g_wsa;
}

struct AgentState {
    std::uint32_t port = 0;
    std::array<std::uint8_t, ux::core::rpc::kTokenBytes> token{};
    std::string distro;
    bool use_vsock = false;
    std::string vm_guid;
};

inline std::wstring agent_state_path() {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring base = (len > 0 && len < MAX_PATH) ? std::wstring(buf, len) : L"C:\\Temp";
    std::wstring dir = base + L"\\ux";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\agent.state";
}

inline std::optional<std::string> find_wsl2_vm_guid() {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\HostComputeService\\VolatileStore\\ComputeSystem",
            0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    wchar_t name[128] = {};
    DWORD name_len = 128;
    std::optional<std::string> result;
    if (RegEnumKeyExW(hkey, 0, name, &name_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        result = ux::core::wide_to_utf8(std::wstring_view(name, name_len));
    }
    RegCloseKey(hkey);
    return result;
}

inline SOCKET connect_hvsock(const std::string& vm_guid_str, std::uint32_t vsock_port, int timeout_ms = 250) {
    ensure_wsa_started();
    if (vm_guid_str.empty()) return INVALID_SOCKET;
    std::wstring braced = ux::core::utf8_to_wide("{" + vm_guid_str + "}").value_or(L"");
    GUID vm_id{};
    if (CLSIDFromString(braced.c_str(), &vm_id) != S_OK) return INVALID_SOCKET;

    SOCKET s = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    SOCKADDR_HV addr{};
    addr.Family = AF_HYPERV;
    addr.VmId = vm_id;
    addr.ServiceId = HV_GUID_VSOCK_TEMPLATE;
    addr.ServiceId.Data1 = vsock_port;

    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

inline SOCKET connect_loopback(std::uint16_t port, int timeout_ms = 250);

inline SOCKET connect_agent(const AgentState& st, int timeout_ms = 250) {
    if (st.use_vsock) {
        return connect_hvsock(st.vm_guid, st.port, timeout_ms);
    }
    return connect_loopback(static_cast<std::uint16_t>(st.port), timeout_ms);
}

inline bool write_agent_state_secured(const AgentState& st) {
    const std::wstring path = agent_state_path();
    const std::wstring tmp = path + L".tmp";

    std::string content = std::to_string(st.port) + "\n" +
                          ux::core::rpc::bytes_to_hex(st.token) + "\n" +
                          st.distro + "\n" +
                          (st.use_vsock ? "vsock" : "tcp") + "\n" +
                          st.vm_guid + "\n";

    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    // Owner-only full access DACL (no Everyone/Users read access)
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;OW)", SDDL_REVISION_1, &sd, nullptr)) {
        sa.lpSecurityDescriptor = sd;
    }

    HANDLE h = CreateFileW(
        tmp.c_str(), GENERIC_WRITE, 0, sd ? &sa : nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (sd) LocalFree(sd);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != content.size()) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

inline std::optional<AgentState> read_agent_state() {
    std::ifstream in(ux::core::wide_to_utf8(agent_state_path()).value_or(""));
    if (!in.is_open()) return std::nullopt;
    std::string port_s, tok_s, distro_s, mode_s, guid_s;
    if (!std::getline(in, port_s) || !std::getline(in, tok_s) || !std::getline(in, distro_s)) {
        return std::nullopt;
    }
    std::getline(in, mode_s);
    std::getline(in, guid_s);
    auto tok = ux::core::rpc::hex_to_token32(tok_s);
    if (!tok) return std::nullopt;
    unsigned long p = std::strtoul(port_s.c_str(), nullptr, 10);
    if (p == 0) return std::nullopt;
    AgentState st;
    st.port = static_cast<std::uint32_t>(p);
    st.token = *tok;
    st.distro = distro_s;
    st.use_vsock = (mode_s == "vsock");
    st.vm_guid = guid_s;
    return st;
}

inline SOCKET connect_loopback(std::uint16_t port, int timeout_ms) {
    ensure_wsa_started();
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    int nodelay = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    // Real bounded connect() timeout via non-blocking mode + select() so stale WSL ports
    // fail in <= timeout_ms instead of stalling 2-21 seconds.
    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int cr = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (cr != 0) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        timeval tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sr = select(0, nullptr, &wfds, &efds, &tv);
        if (sr <= 0 || FD_ISSET(s, &efds) || !FD_ISSET(s, &wfds)) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        int so_err = 0;
        int so_len = sizeof(so_err);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len) != 0 || so_err != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    }

    nonblock = 0;
    ioctlsocket(s, FIONBIO, &nonblock);
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    return s;
}

inline bool sock_send_all(SOCKET s, const std::uint8_t* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
        int r = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (r <= 0) return false;
        sent += static_cast<std::size_t>(r);
    }
    return true;
}

inline bool sock_recv_exact(SOCKET s, std::uint8_t* dst, std::size_t len) {
    std::size_t got = 0;
    while (got < len) {
        int r = recv(s, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<std::size_t>(r);
    }
    return true;
}

inline bool sock_send_frame(SOCKET s, ux::core::rpc::FrameType type,
                            std::span<const std::uint8_t> payload = {}) {
    auto wire = ux::core::rpc::encode_frame(type, payload);
    return sock_send_all(s, wire.data(), wire.size());
}

inline bool sock_recv_frame(SOCKET s, ux::core::rpc::Frame& out) {
    std::uint8_t hdr[ux::core::rpc::kHeaderSize];
    if (!sock_recv_exact(s, hdr, sizeof(hdr))) return false;
    const std::uint32_t len =
        static_cast<std::uint32_t>(hdr[0]) |
        (static_cast<std::uint32_t>(hdr[1]) << 8) |
        (static_cast<std::uint32_t>(hdr[2]) << 16) |
        (static_cast<std::uint32_t>(hdr[3]) << 24);
    if (len > ux::core::rpc::kMaxFrameSize) return false;
    out.type = static_cast<ux::core::rpc::FrameType>(hdr[4]);
    out.payload.resize(len);
    if (len > 0 && !sock_recv_exact(s, out.payload.data(), len)) return false;
    return true;
}

inline bool auth_handshake(SOCKET s, const AgentState& st) {
    using namespace ux::core::rpc;
    if (!sock_send_frame(s, FrameType::HelloAuth, encode_hello_auth(st.token))) return false;
    Frame resp;
    if (!sock_recv_frame(s, resp) || resp.type != FrameType::AuthOk) return false;
    auto ver = decode_auth_ok(resp.payload);
    return ver.has_value() && *ver == kAgentVersion;
}

inline bool ping_agent(const AgentState& st, int timeout_ms = 250) {
    SOCKET s = connect_agent(st, timeout_ms);
    if (s == INVALID_SOCKET) return false;
    bool ok = false;
    if (auth_handshake(s, st) &&
        sock_send_frame(s, ux::core::rpc::FrameType::Ping)) {
        ux::core::rpc::Frame resp;
        ok = sock_recv_frame(s, resp) && resp.type == ux::core::rpc::FrameType::Pong;
    }
    closesocket(s);
    return ok;
}

inline std::optional<std::string> extract_embedded_agent_wsl_path() {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!res) return std::nullopt;
    DWORD sz = SizeofResource(nullptr, res);
    HGLOBAL loaded = LoadResource(nullptr, res);
    if (!loaded || sz == 0) return std::nullopt;
    const void* ptr = LockResource(loaded);
    if (!ptr) return std::nullopt;

    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring base = (len > 0 && len < MAX_PATH) ? std::wstring(buf, len) : L"C:\\Temp";
    std::wstring ux_dir = base + L"\\ux";
    std::wstring bin_dir = ux_dir + L"\\bin";
    CreateDirectoryW(ux_dir.c_str(), nullptr);
    CreateDirectoryW(bin_dir.c_str(), nullptr);

    std::wstring bin_path = bin_dir + L"\\ux-agent";
    std::wstring ver_path = bin_dir + L"\\ux-agent.version";
    std::uint64_t fnv = 14695981039346656037ULL;
    const auto* bp = static_cast<const std::uint8_t*>(ptr);
    for (DWORD i = 0; i < sz; ++i) {
        fnv ^= bp[i];
        fnv *= 1099511628211ULL;
    }
    const std::string want_ver = std::to_string(ux::core::rpc::kAgentVersion) + ":" +
                                 std::to_string(sz) + ":" + std::to_string(fnv);

    bool need_write = (GetFileAttributesW(bin_path.c_str()) == INVALID_FILE_ATTRIBUTES);
    if (!need_write) {
        std::ifstream vin(ux::core::wide_to_utf8(ver_path).value_or(""));
        std::string cur_ver;
        if (!std::getline(vin, cur_ver) || cur_ver != want_ver) need_write = true;
    }

    if (need_write) {
        HANDLE h = CreateFileW(bin_path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return std::nullopt;
        DWORD written = 0;
        BOOL ok = WriteFile(h, ptr, sz, &written, nullptr);
        CloseHandle(h);
        if (!ok || written != sz) return std::nullopt;

        std::ofstream vout(ux::core::wide_to_utf8(ver_path).value_or(""), std::ios::trunc);
        vout << want_ver << "\n";
    }

    auto u8 = ux::core::wide_to_utf8(bin_path);
    if (!u8) return std::nullopt;
    return ux::core::win_to_wsl_path(*u8);
}

inline std::optional<AgentState> spawn_wsl_agent(const std::string& distro) {
    AgentState st;
    st.distro = distro;
    if (BCryptGenRandom(nullptr, st.token.data(), static_cast<ULONG>(st.token.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return std::nullopt;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE in_r = nullptr, in_w = nullptr;
    HANDLE out_r = nullptr, out_w = nullptr;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) {
        if (in_r) CloseHandle(in_r);
        if (in_w) CloseHandle(in_w);
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        return std::nullopt;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

    wchar_t tr_env[32] = {};
    DWORD tr_len = GetEnvironmentVariableW(L"UX_TRANSPORT", tr_env, 32);
    const bool want_vsock = (tr_len > 0 && std::wstring_view(tr_env, tr_len) == L"vsock");
    std::optional<std::string> vm_guid;
    if (want_vsock) {
        vm_guid = find_wsl2_vm_guid();
    }
    const std::uint32_t vsock_port = 52417;
    const bool launch_vsock = (want_vsock && vm_guid.has_value());

    std::wstring launch_cmd;
    if (auto mnt_bin = extract_embedded_agent_wsl_path()) {
        std::wstring w_mnt = ux::core::utf8_to_wide(*mnt_bin).value_or(L"");
        launch_cmd = L"mkdir -p ~/.local/bin && "
                     L"(cmp -s '" + w_mnt + L"' ~/.local/bin/ux-agent || "
                     L"(cp '" + w_mnt + L"' ~/.local/bin/ux-agent.$$ && chmod +x ~/.local/bin/ux-agent.$$ && mv -f ~/.local/bin/ux-agent.$$ ~/.local/bin/ux-agent)) && "
                     L"exec ~/.local/bin/ux-agent";
    } else {
        launch_cmd = L"exec ~/ux/build/wsl-gcc-release/apps/ux_wsl_agent/ux-agent";
    }
    if (launch_vsock) {
        launch_cmd += L" --vsock " + std::to_wstring(vsock_port);
    }

    std::wstring cmdline = L"wsl.exe -d " +
        ux::core::utf8_to_wide(distro).value_or(L"kali-linux") +
        L" --exec bash -lc \"" + launch_cmd + L"\"";

    // Use PROC_THREAD_ATTRIBUTE_HANDLE_LIST so ONLY [in_r, out_w, nul_err] are inherited
    // into the detached daemon — caller stdout/stderr pipes never leak and hang subprocess.run().
    HANDLE nul_err = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE inherit_list[3] = {in_r, out_w, nul_err};
    DWORD inherit_count = (nul_err != INVALID_HANDLE_VALUE) ? 3 : 2;

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<BYTE> attr_buf(attr_size);
    auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    bool have_attr = InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size) &&
                     UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                               inherit_list, inherit_count * sizeof(HANDLE),
                                               nullptr, nullptr);

    STARTUPINFOEXW siex{};
    siex.StartupInfo.cb = have_attr ? sizeof(STARTUPINFOEXW) : sizeof(STARTUPINFOW);
    siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    siex.StartupInfo.hStdInput = in_r;
    siex.StartupInfo.hStdOutput = out_w;
    siex.StartupInfo.hStdError = (nul_err != INVALID_HANDLE_VALUE) ? nul_err : nullptr;
    if (have_attr) siex.lpAttributeList = attr_list;
    PROCESS_INFORMATION pi{};

    BOOL ok = CreateProcessW(
        nullptr, cmdline.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | (have_attr ? EXTENDED_STARTUPINFO_PRESENT : 0),
        nullptr, nullptr, &siex.StartupInfo, &pi);
    if (have_attr) DeleteProcThreadAttributeList(attr_list);
    if (!ok) {
        if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);
        CloseHandle(in_r); CloseHandle(in_w);
        CloseHandle(out_r); CloseHandle(out_w);
        return std::nullopt;
    }
    if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);
    CloseHandle(in_r);
    CloseHandle(out_w);

    // Send 64-char hex token over stdin (never argv!).
    std::string tok_line = ux::core::rpc::bytes_to_hex(st.token) + "\n";
    DWORD written = 0;
    WriteFile(in_w, tok_line.data(), static_cast<DWORD>(tok_line.size()), &written, nullptr);
    CloseHandle(in_w);

    // Read "READY <port>\n" from stdout
    std::string ready_line;
    char ch = 0;
    DWORD got = 0;
    while (ready_line.size() < 64 && ReadFile(out_r, &ch, 1, &got, nullptr) && got == 1) {
        if (ch == '\n') break;
        if (ch != '\r') ready_line.push_back(ch);
    }
    CloseHandle(out_r);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (ready_line.starts_with("READY vsock:")) {
        unsigned long p = std::strtoul(ready_line.substr(12).c_str(), nullptr, 10);
        if (p == 0) return std::nullopt;
        st.port = static_cast<std::uint32_t>(p);
        st.use_vsock = true;
        st.vm_guid = vm_guid.value_or("");
    } else if (ready_line.starts_with("READY ")) {
        unsigned long p = std::strtoul(ready_line.substr(6).c_str(), nullptr, 10);
        if (p == 0 || p > 65535) return std::nullopt;
        st.port = static_cast<std::uint32_t>(p);
        st.use_vsock = false;
    } else {
        return std::nullopt;
    }

    if (!ping_agent(st, 1500)) {
        if (st.use_vsock) {
            // Automatic fallback to authenticated loopback TCP if AF_HYPERV is blocked.
            SetEnvironmentVariableW(L"UX_TRANSPORT", L"tcp");
            return spawn_wsl_agent(distro);
        }
        return std::nullopt;
    }
    write_agent_state_secured(st);
    return st;
}

// Cross-process + cross-thread guard so concurrent pipeline stages or parallel ux.exe
// invocations never race to spawn duplicate ux-agent daemons or overwrite ~/.local/bin/ux-agent.
struct AgentSpawnLock {
    HANDLE h = nullptr;
    bool locked = false;
    AgentSpawnLock() {
        h = CreateMutexW(nullptr, FALSE, L"Local\\ux_wsl_agent_spawn_mutex");
        if (h) {
            DWORD r = WaitForSingleObject(h, 15000);
            locked = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
        }
    }
    ~AgentSpawnLock() {
        if (h) {
            if (locked) ReleaseMutex(h);
            CloseHandle(h);
        }
    }
    AgentSpawnLock(const AgentSpawnLock&) = delete;
    AgentSpawnLock& operator=(const AgentSpawnLock&) = delete;
};

// Hot path: returns cached agent.state directly without a separate Ping TCP round-trip.
// Caller only calls ensure_wsl_agent() if direct ExecReq connect/auth fails.
inline std::optional<AgentState> ensure_wsl_agent_fast(const std::string& distro) {
    if (auto existing = read_agent_state()) {
        if (existing->distro == distro) {
            return existing;
        }
    }
    AgentSpawnLock lock;
    // Double-check after acquiring the mutex in case another thread/process just spawned it.
    if (auto existing = read_agent_state()) {
        if (existing->distro == distro && ping_agent(*existing)) {
            return existing;
        }
    }
    return spawn_wsl_agent(distro);
}

inline std::optional<AgentState> ensure_wsl_agent(const std::string& distro) {
    AgentSpawnLock lock;
    if (auto existing = read_agent_state()) {
        if (existing->distro == distro && ping_agent(*existing)) {
            return existing;
        }
    }
    return spawn_wsl_agent(distro);
}

// Executes a single command over a fresh loopback TCP connection to the warm ux-agent.
// Separate reader/writer threads prevent bidirectional TCP deadlock.
inline std::optional<int> exec_via_wsl_agent(
    const AgentState& st,
    const ux::core::rpc::ExecRequest& req,
    ux::core::IReader* in_stream,
    ux::core::IWriter* out_stream,
    ux::core::IWriter* err_stream,
    std::atomic<bool>* cancelled) {
    using namespace ux::core::rpc;

    SOCKET s = connect_agent(st, 500);
    if (s == INVALID_SOCKET) return std::nullopt;

    // Pipeline HelloAuth + ExecReq in a single send() to cut 1 full TCP round-trip per Tier 3 call.
    // The agent still validates the 32-byte token in constant time before decoding/running ExecReq.
    {
        auto f_auth = encode_frame(FrameType::HelloAuth, encode_hello_auth(st.token));
        auto f_exec = encode_frame(FrameType::ExecReq, encode_exec_req(req));
        std::vector<std::uint8_t> batch;
        batch.reserve(f_auth.size() + f_exec.size());
        batch.insert(batch.end(), f_auth.begin(), f_auth.end());
        batch.insert(batch.end(), f_exec.begin(), f_exec.end());
        if (!sock_send_all(s, batch.data(), batch.size())) {
            closesocket(s);
            return std::nullopt;
        }
        Frame resp;
        if (!sock_recv_frame(s, resp) || resp.type != FrameType::AuthOk) {
            closesocket(s);
            return std::nullopt;
        }
        auto ver = decode_auth_ok(resp.payload);
        if (!ver.has_value() || *ver != kAgentVersion) {
            closesocket(s);
            return std::nullopt;
        }
    }

    // Clear receive timeout for long-running streaming commands
    DWORD zero_tv = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&zero_tv), sizeof(zero_tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&zero_tv), sizeof(zero_tv));

    struct Shared {
        std::atomic<bool> done{false};
        std::mutex send_mu;
        SOCKET sock = INVALID_SOCKET;
        std::atomic<HANDLE> writer_h{nullptr};
    };
    auto sh = std::make_shared<Shared>();
    sh->sock = s;

    auto locked_send = [&](FrameType type, std::span<const std::uint8_t> payload = {}) -> bool {
        std::lock_guard<std::mutex> lk(sh->send_mu);
        if (sh->sock == INVALID_SOCKET) return false;
        return sock_send_frame(sh->sock, type, payload);
    };

    int exit_code = 1;
    bool got_exit = false;

    std::jthread writer([sh, in_stream, cancelled, is_tty = req.is_tty]() {
        HANDLE self = OpenThread(THREAD_TERMINATE | SYNCHRONIZE, FALSE, GetCurrentThreadId());
        sh->writer_h.store(self, std::memory_order_release);

        if (is_tty) {
            HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
            wchar_t pending_hi = 0;
            std::string utf8;
            bool resized = false;
            std::uint16_t cols = 80, rows = 24;
            while (!sh->done.load(std::memory_order_relaxed)) {
                if (!read_vt_input_step(h_in, pending_hi, utf8, resized, cols, rows)) break;
                if (sh->done.load(std::memory_order_relaxed)) break;
                std::lock_guard<std::mutex> lk(sh->send_mu);
                if (sh->sock == INVALID_SOCKET) break;
                if (resized) {
                    if (!sock_send_frame(sh->sock, FrameType::Resize, encode_resize(cols, rows))) break;
                } else if (!utf8.empty()) {
                    if (!sock_send_frame(sh->sock, FrameType::StdinData,
                                         std::span<const std::uint8_t>(
                                             reinterpret_cast<const std::uint8_t*>(utf8.data()), utf8.size()))) {
                        break;
                    }
                }
            }
        } else if (in_stream) {
            std::uint8_t buf[kStreamChunkSize];
            while (!sh->done.load(std::memory_order_relaxed)) {
                if (cancelled && cancelled->load(std::memory_order_relaxed)) {
                    std::lock_guard<std::mutex> lk(sh->send_mu);
                    if (sh->sock != INVALID_SOCKET) {
                        sock_send_frame(sh->sock, FrameType::Signal, encode_signal(2 /* SIGINT */));
                    }
                    break;
                }
                auto r = in_stream->read(buf);
                if (r.bytes > 0) {
                    if (sh->done.load(std::memory_order_relaxed)) break;
                    std::lock_guard<std::mutex> lk(sh->send_mu);
                    if (sh->sock == INVALID_SOCKET ||
                        !sock_send_frame(sh->sock, FrameType::StdinData,
                                         std::span<const std::uint8_t>(buf, r.bytes))) {
                        break;
                    }
                }
                if (r.err != ux::core::IoErr::Ok) break;
            }
        }
        if (!sh->done.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lk(sh->send_mu);
            if (sh->sock != INVALID_SOCKET) {
                sock_send_frame(sh->sock, FrameType::StdinEof);
            }
        }
        sh->writer_h.store(nullptr, std::memory_order_release);
        if (self) CloseHandle(self);
    });

    Frame f;
    while (sock_recv_frame(s, f)) {
        if (f.type == FrameType::StdoutData) {
            if (out_stream && !f.payload.empty()) {
                auto wr = out_stream->write(f.payload);
                if (wr.err == ux::core::IoErr::BrokenPipe) {
                    locked_send(FrameType::Signal, encode_signal(13 /* SIGPIPE */));
                    exit_code = 141; // 128 + SIGPIPE; do NOT treat as daemon crash / retry!
                    got_exit = true;
                    break;
                }
            }
        } else if (f.type == FrameType::StderrData) {
            if (err_stream && !f.payload.empty()) {
                err_stream->write(f.payload);
            }
        } else if (f.type == FrameType::Exit) {
            if (auto code = decode_exit(f.payload)) {
                exit_code = *code;
                got_exit = true;
            }
            break;
        } else if (f.type == FrameType::Error) {
            if (err_stream) {
                auto msg = decode_error(f.payload).value_or("ux-agent error");
                err_stream->write_str("ux-agent: " + msg + "\n");
            }
            exit_code = 1;
            got_exit = true;
            break;
        }
    }

    sh->done.store(true, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(sh->send_mu);
        if (sh->sock != INVALID_SOCKET) {
            shutdown(sh->sock, SD_BOTH);
            closesocket(sh->sock);
            sh->sock = INVALID_SOCKET;
        }
    }

    if (HANDLE wh = sh->writer_h.load(std::memory_order_acquire)) {
        CancelSynchronousIo(wh);
    }
    if (writer.joinable()) {
        writer.detach();
    }

    if (!got_exit) return std::nullopt;
    return exit_code;
}

} // namespace ux::cli
