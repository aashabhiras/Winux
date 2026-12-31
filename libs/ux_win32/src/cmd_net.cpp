#include "internal.hpp"

#include <iphlpapi.h>

#include <cstdio>
#include <string>
#include <vector>

namespace ux::win32::detail {

int cmd_ip(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool brief = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == L"-br") brief = true;
        else if (args[i] == L"addr" || args[i] == L"a" || args[i] == L"show") continue;
        else return 2;
    }

    ULONG sz = 32 * 1024;
    std::vector<BYTE> buf(sz);
    DWORD res = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr,
                                     reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &sz);
    if (res == ERROR_BUFFER_OVERFLOW) {
        buf.resize(sz);
        res = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr,
                                   reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &sz);
    }
    if (res != NO_ERROR) {
        write_err(ctx, "ip: GetAdaptersAddresses failed\n");
        return 1;
    }

    std::string out;
    int idx = 1;
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a != nullptr; a = a->Next, ++idx) {
        const std::string name = w2u8(a->FriendlyName);
        const char* state = (a->OperStatus == IfOperStatusUp) ? "UP" : "DOWN";
        if (brief) {
            std::string addrs;
            for (auto* ua = a->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
                char ipbuf[INET6_ADDRSTRLEN] = {};
                if (ua->Address.lpSockaddr->sa_family == AF_INET) {
                    auto* sa = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
                    inet_ntop(AF_INET, &sa->sin_addr, ipbuf, sizeof(ipbuf));
                } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                    auto* sa = reinterpret_cast<sockaddr_in6*>(ua->Address.lpSockaddr);
                    inet_ntop(AF_INET6, &sa->sin6_addr, ipbuf, sizeof(ipbuf));
                } else continue;
                char tmp[128];
                std::snprintf(tmp, sizeof(tmp), "%s/%u ", ipbuf, static_cast<unsigned>(ua->OnLinkPrefixLength));
                addrs += tmp;
            }
            char line[512];
            std::snprintf(line, sizeof(line), "%-20s %-8s %s\n", name.c_str(), state, addrs.c_str());
            out += line;
            continue;
        }

        char hdr[256];
        std::snprintf(hdr, sizeof(hdr), "%d: %s: <%s> mtu %lu\n",
                      idx, name.c_str(), state, static_cast<unsigned long>(a->Mtu));
        out += hdr;
        if (a->PhysicalAddressLength == 6) {
            char mac[64];
            std::snprintf(mac, sizeof(mac), "    link/ether %02x:%02x:%02x:%02x:%02x:%02x\n",
                          a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
                          a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
            out += mac;
        }
        for (auto* ua = a->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            char ipbuf[INET6_ADDRSTRLEN] = {};
            if (ua->Address.lpSockaddr->sa_family == AF_INET) {
                auto* sa = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
                inet_ntop(AF_INET, &sa->sin_addr, ipbuf, sizeof(ipbuf));
                char line[128];
                std::snprintf(line, sizeof(line), "    inet %s/%u\n", ipbuf, static_cast<unsigned>(ua->OnLinkPrefixLength));
                out += line;
            } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                auto* sa = reinterpret_cast<sockaddr_in6*>(ua->Address.lpSockaddr);
                inet_ntop(AF_INET6, &sa->sin6_addr, ipbuf, sizeof(ipbuf));
                char line[128];
                std::snprintf(line, sizeof(line), "    inet6 %s/%u\n", ipbuf, static_cast<unsigned>(ua->OnLinkPrefixLength));
                out += line;
            }
        }
    }
    write_out(ctx, out);
    return 0;
}

static const char* tcp_state_name(DWORD s) noexcept {
    switch (s) {
        case MIB_TCP_STATE_CLOSED: return "CLOSED";
        case MIB_TCP_STATE_LISTEN: return "LISTEN";
        case MIB_TCP_STATE_SYN_SENT: return "SYN-SENT";
        case MIB_TCP_STATE_SYN_RCVD: return "SYN-RECV";
        case MIB_TCP_STATE_ESTAB: return "ESTAB";
        case MIB_TCP_STATE_FIN_WAIT1: return "FIN-WAIT-1";
        case MIB_TCP_STATE_FIN_WAIT2: return "FIN-WAIT-2";
        case MIB_TCP_STATE_CLOSE_WAIT: return "CLOSE-WAIT";
        case MIB_TCP_STATE_CLOSING: return "CLOSING";
        case MIB_TCP_STATE_LAST_ACK: return "LAST-ACK";
        case MIB_TCP_STATE_TIME_WAIT: return "TIME-WAIT";
        default: return "UNKNOWN";
    }
}

int cmd_ss(const std::vector<std::wstring>& args, ux::core::IoCtx& ctx) {
    bool want_tcp = false, want_udp = false, listen_only = false, show_pid = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                if (a[j] == L't') want_tcp = true;
                else if (a[j] == L'u') want_udp = true;
                else if (a[j] == L'l') listen_only = true;
                else if (a[j] == L'p') show_pid = true;
                else if (a[j] == L'n' || a[j] == L'a') {}
                else return 2;
            }
        }
    }
    if (!want_tcp && !want_udp) want_tcp = want_udp = true;

    std::string out = "Netid State      Local Address:Port       Peer Address:Port        Process\n";

    if (want_tcp) {
        DWORD sz = 0;
        GetExtendedTcpTable(nullptr, &sz, TRUE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        std::vector<BYTE> buf(sz);
        if (sz > 0 && GetExtendedTcpTable(buf.data(), &sz, TRUE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
            auto* tbl = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buf.data());
            for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                const auto& row = tbl->table[i];
                if (listen_only && row.dwState != MIB_TCP_STATE_LISTEN) continue;
                char laddr[32] = {}, raddr[32] = {};
                in_addr la{}, ra{};
                la.S_un.S_addr = row.dwLocalAddr;
                ra.S_un.S_addr = row.dwRemoteAddr;
                inet_ntop(AF_INET, &la, laddr, sizeof(laddr));
                inet_ntop(AF_INET, &ra, raddr, sizeof(raddr));
                char loc[48], rem[48], proc[48] = "";
                std::snprintf(loc, sizeof(loc), "%s:%u", laddr, static_cast<unsigned>(ntohs(static_cast<u_short>(row.dwLocalPort))));
                std::snprintf(rem, sizeof(rem), "%s:%u", raddr, static_cast<unsigned>(ntohs(static_cast<u_short>(row.dwRemotePort))));
                if (show_pid) std::snprintf(proc, sizeof(proc), "win:%lu", static_cast<unsigned long>(row.dwOwningPid));
                char line[256];
                std::snprintf(line, sizeof(line), "tcp   %-10s %-24s %-24s %s\n",
                              tcp_state_name(row.dwState), loc, rem, proc);
                out += line;
            }
        }
    }

    if (want_udp) {
        DWORD sz = 0;
        GetExtendedUdpTable(nullptr, &sz, TRUE, AF_INET, UDP_TABLE_OWNER_PID, 0);
        std::vector<BYTE> buf(sz);
        if (sz > 0 && GetExtendedUdpTable(buf.data(), &sz, TRUE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
            auto* tbl = reinterpret_cast<MIB_UDPTABLE_OWNER_PID*>(buf.data());
            for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                const auto& row = tbl->table[i];
                char laddr[32] = {};
                in_addr la{};
                la.S_un.S_addr = row.dwLocalAddr;
                inet_ntop(AF_INET, &la, laddr, sizeof(laddr));
                char loc[48], proc[48] = "";
                std::snprintf(loc, sizeof(loc), "%s:%u", laddr, static_cast<unsigned>(ntohs(static_cast<u_short>(row.dwLocalPort))));
                if (show_pid) std::snprintf(proc, sizeof(proc), "win:%lu", static_cast<unsigned long>(row.dwOwningPid));
                char line[256];
                std::snprintf(line, sizeof(line), "udp   %-10s %-24s %-24s %s\n",
                              "UNCONN", loc, "*:*", proc);
                out += line;
            }
        }
    }

    write_out(ctx, out);
    return 0;
}

} // namespace ux::win32::detail
