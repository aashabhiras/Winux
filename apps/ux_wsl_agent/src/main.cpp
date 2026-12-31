#include "ux/core/rpc.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vm_sockets.h>
#include <netinet/in.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace ux::core::rpc;

std::atomic<int> g_active_sessions{0};
std::atomic<std::int64_t> g_last_activity_ms{0};

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void touch_activity() {
    g_last_activity_ms.store(now_ms(), std::memory_order_relaxed);
}

void set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

bool read_exact(int fd, std::uint8_t* dst, std::size_t n) {
    std::size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, dst + got, n - got);
        if (r > 0) got += static_cast<std::size_t>(r);
        else if (r == 0) return false;
        else if (errno != EINTR) return false;
    }
    return true;
}

bool write_all(int fd, const std::uint8_t* src, std::size_t n) {
    std::size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(fd, src + sent, n - sent);
        if (w > 0) sent += static_cast<std::size_t>(w);
        else if (w < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

bool recv_frame_blocking(int fd, Frame& out) {
    std::uint8_t hdr[kHeaderSize];
    if (!read_exact(fd, hdr, kHeaderSize)) return false;
    const std::uint32_t len =
        static_cast<std::uint32_t>(hdr[0]) |
        (static_cast<std::uint32_t>(hdr[1]) << 8) |
        (static_cast<std::uint32_t>(hdr[2]) << 16) |
        (static_cast<std::uint32_t>(hdr[3]) << 24);
    if (len > kMaxFrameSize) return false;
    out.type = static_cast<FrameType>(hdr[4]);
    out.payload.resize(len);
    if (len > 0 && !read_exact(fd, out.payload.data(), len)) return false;
    return true;
}

bool send_frame_blocking(int fd, FrameType type, std::span<const std::uint8_t> payload = {}) {
    auto wire = encode_frame(type, payload);
    return write_all(fd, wire.data(), wire.size());
}

void queue_frame(std::vector<std::uint8_t>& q, FrameType type, std::span<const std::uint8_t> payload = {}) {
    auto wire = encode_frame(type, payload);
    q.insert(q.end(), wire.begin(), wire.end());
}

void run_exec_session(int sock, const ExecRequest& req) {
    if (req.argv.empty()) {
        send_frame_blocking(sock, FrameType::Error, encode_error("empty argv"));
        return;
    }

    int pty_master = -1;
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};

    pid_t pid = -1;
    if (req.is_tty) {
        struct winsize ws{};
        ws.ws_col = req.cols > 0 ? req.cols : 80;
        ws.ws_row = req.rows > 0 ? req.rows : 24;
        pid = forkpty(&pty_master, nullptr, nullptr, &ws);
    } else {
        if (pipe2(in_pipe, O_CLOEXEC) != 0 || pipe2(out_pipe, O_CLOEXEC) != 0 || pipe2(err_pipe, O_CLOEXEC) != 0) {
            for (int* p : {in_pipe, out_pipe, err_pipe}) {
                if (p[0] >= 0) close(p[0]);
                if (p[1] >= 0) close(p[1]);
            }
            send_frame_blocking(sock, FrameType::Error, encode_error("pipe2() failed"));
            return;
        }
        pid = fork();
    }

    if (pid < 0) {
        send_frame_blocking(sock, FrameType::Error, encode_error("fork() failed"));
        if (pty_master >= 0) close(pty_master);
        for (int* p : {in_pipe, out_pipe, err_pipe}) {
            if (p[0] >= 0) close(p[0]);
            if (p[1] >= 0) close(p[1]);
        }
        return;
    }

    if (pid == 0) {
        // Child process
        if (!req.is_tty) {
            setsid(); // Own process group so kill(-pgid, sig) reaches grandchildren
            dup2(in_pipe[0], STDIN_FILENO);
            dup2(out_pipe[1], STDOUT_FILENO);
            dup2(err_pipe[1], STDERR_FILENO);
            close(in_pipe[0]); close(in_pipe[1]);
            close(out_pipe[0]); close(out_pipe[1]);
            close(err_pipe[0]); close(err_pipe[1]);
        }
        close(sock);

        if (!req.cwd.empty()) {
            (void)chdir(req.cwd.c_str());
        }
        // Apply ONLY exported_delta overlay; preserves native Linux PATH/HOME/USER/SHELL.
        for (const auto& [k, v] : req.env_delta) {
            setenv(k.c_str(), v.c_str(), 1);
        }

        std::vector<char*> cargv;
        cargv.reserve(req.argv.size() + 1);
        for (const auto& a : req.argv) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);

        execvp(cargv[0], cargv.data());
        const int e = errno;
        const char* reason = (e == ENOENT) ? ": command not found\n"
                           : (e == EACCES) ? ": Permission denied\n"
                                           : ": exec failed\n";
        std::string msg = "ux: " + req.argv[0] + reason;
        (void)write(STDERR_FILENO, msg.data(), msg.size());
        _exit(e == ENOENT ? 127 : (e == EACCES ? 126 : 1));
    }

    // Parent process — non-blocking poll() loop with per-fd write queues (zero deadlock).
    int child_in = req.is_tty ? pty_master : in_pipe[1];
    int child_out = req.is_tty ? pty_master : out_pipe[0];
    int child_err = req.is_tty ? -1 : err_pipe[0];

    if (!req.is_tty) {
        close(in_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[1]);
    }

    set_nonblocking(sock);
    set_nonblocking(child_in);
    if (child_out >= 0 && child_out != child_in) set_nonblocking(child_out);
    if (child_err >= 0) set_nonblocking(child_err);

    FrameDecoder decoder;
    std::vector<std::uint8_t> sock_out_q;
    std::vector<std::uint8_t> child_in_q;
    bool child_in_eof_pending = false;
    bool child_in_closed = false;
    bool child_out_closed = false;
    bool child_err_closed = (child_err < 0);
    bool sock_dead = false;
    bool child_exited = false;
    int exit_code = 0;

    std::uint8_t io_buf[kStreamChunkSize];

    auto close_child_in = [&]() {
        if (!child_in_closed) {
            if (!req.is_tty && child_in >= 0) close(child_in);
            child_in_closed = true;
            if (!req.is_tty) child_in = -1;
        }
    };

    while (!child_exited || !child_out_closed || !child_err_closed || (!sock_out_q.empty() && !sock_dead)) {
        std::vector<pollfd> fds;
        if (!sock_dead) {
            short ev = POLLIN;
            if (!sock_out_q.empty()) ev |= POLLOUT;
            fds.push_back(pollfd{sock, ev, 0});
        }
        if (child_in >= 0 && !child_in_closed && !child_in_q.empty() && !req.is_tty) {
            fds.push_back(pollfd{child_in, POLLOUT, 0});
        }
        if (child_out >= 0 && !child_out_closed && !sock_dead) {
            short ev = 0;
            // True backpressure: pause reading child stdout while socket send queue >= 1 MiB.
            if (sock_out_q.size() < (1024 * 1024)) ev |= POLLIN;
            if (req.is_tty && !child_in_q.empty()) ev |= POLLOUT;
            if (ev != 0) fds.push_back(pollfd{child_out, ev, 0});
        }
        if (child_err >= 0 && !child_err_closed && !sock_dead) {
            if (sock_out_q.size() < (1024 * 1024)) fds.push_back(pollfd{child_err, POLLIN, 0});
        }

        if (fds.empty()) break;
        int pr = poll(fds.data(), static_cast<nfds_t>(fds.size()), 1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (const auto& pfd : fds) {
            if (pfd.fd == sock) {
                if (pfd.revents & POLLIN) {
                    ssize_t r = recv(sock, io_buf, sizeof(io_buf), 0);
                    if (r > 0) {
                        decoder.feed(std::span<const std::uint8_t>(io_buf, static_cast<std::size_t>(r)));
                        Frame f;
                        while (true) {
                            auto st = decoder.next(f);
                            if (st == FrameDecoder::Status::NeedMore) break;
                            if (st == FrameDecoder::Status::FrameTooLarge) { sock_dead = true; break; }
                            if (f.type == FrameType::StdinData) {
                                child_in_q.insert(child_in_q.end(), f.payload.begin(), f.payload.end());
                            } else if (f.type == FrameType::StdinEof) {
                                child_in_eof_pending = true;
                            } else if (f.type == FrameType::Resize && req.is_tty && pty_master >= 0) {
                                if (auto sz = decode_resize(f.payload)) {
                                    struct winsize ws{};
                                    ws.ws_col = sz->first;
                                    ws.ws_row = sz->second;
                                    ioctl(pty_master, TIOCSWINSZ, &ws);
                                    kill(-pid, SIGWINCH);
                                }
                            } else if (f.type == FrameType::Signal) {
                                if (auto sig = decode_signal(f.payload)) {
                                    kill(-pid, *sig);
                                    if (*sig == SIGPIPE || *sig == SIGKILL || *sig == SIGTERM) {
                                        sock_dead = true;
                                    }
                                }
                            } else if (f.type == FrameType::Ping) {
                                queue_frame(sock_out_q, FrameType::Pong);
                            }
                        }
                    } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                        sock_dead = true;
                        kill(-pid, SIGHUP);
                    }
                }
                if (!sock_dead && (pfd.revents & POLLOUT) && !sock_out_q.empty()) {
                    ssize_t w = send(sock, sock_out_q.data(), sock_out_q.size(), MSG_NOSIGNAL);
                    if (w > 0) {
                        sock_out_q.erase(sock_out_q.begin(), sock_out_q.begin() + w);
                    } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        sock_dead = true;
                    }
                }
                if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    if (sock_out_q.empty()) sock_dead = true;
                }
            } else if (!req.is_tty && pfd.fd == child_in && (pfd.revents & (POLLOUT | POLLERR | POLLHUP))) {
                if (!child_in_q.empty()) {
                    ssize_t w = write(child_in, child_in_q.data(), child_in_q.size());
                    if (w > 0) child_in_q.erase(child_in_q.begin(), child_in_q.begin() + w);
                    else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) close_child_in();
                }
            } else if (pfd.fd == child_out) {
                if (req.is_tty && (pfd.revents & POLLOUT) && !child_in_q.empty()) {
                    ssize_t w = write(child_out, child_in_q.data(), child_in_q.size());
                    if (w > 0) child_in_q.erase(child_in_q.begin(), child_in_q.begin() + w);
                }
                if (pfd.revents & POLLIN) {
                    ssize_t r = read(child_out, io_buf, sizeof(io_buf));
                    if (r > 0) {
                        if (!sock_dead) {
                            queue_frame(sock_out_q, FrameType::StdoutData,
                                        std::span<const std::uint8_t>(io_buf, static_cast<std::size_t>(r)));
                        }
                    } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                        child_out_closed = true;
                    }
                } else if (pfd.revents & (POLLHUP | POLLERR)) {
                    ssize_t r = read(child_out, io_buf, sizeof(io_buf));
                    if (r > 0 && !sock_dead) {
                        queue_frame(sock_out_q, FrameType::StdoutData,
                                    std::span<const std::uint8_t>(io_buf, static_cast<std::size_t>(r)));
                    } else {
                        child_out_closed = true;
                    }
                }
            } else if (pfd.fd == child_err) {
                if (pfd.revents & POLLIN) {
                    ssize_t r = read(child_err, io_buf, sizeof(io_buf));
                    if (r > 0) {
                        if (!sock_dead) {
                            queue_frame(sock_out_q, FrameType::StderrData,
                                        std::span<const std::uint8_t>(io_buf, static_cast<std::size_t>(r)));
                        }
                    } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                        child_err_closed = true;
                    }
                } else if (pfd.revents & (POLLHUP | POLLERR)) {
                    ssize_t r = read(child_err, io_buf, sizeof(io_buf));
                    if (r > 0 && !sock_dead) {
                        queue_frame(sock_out_q, FrameType::StderrData,
                                    std::span<const std::uint8_t>(io_buf, static_cast<std::size_t>(r)));
                    } else {
                        child_err_closed = true;
                    }
                }
            }
        }

        if (child_in_eof_pending && child_in_q.empty() && !child_in_closed) {
            close_child_in();
        }

        if (!child_exited) {
            int status = 0;
            pid_t wr = waitpid(pid, &status, WNOHANG);
            if (wr == pid) {
                child_exited = true;
                if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
                else if (WIFSIGNALED(status)) exit_code = 128 + WTERMSIG(status);
            } else if (wr < 0 && errno == ECHILD) {
                child_exited = true;
            }
        }
        if (sock_dead && !child_exited) {
            kill(-pid, SIGKILL);
            int status = 0;
            waitpid(pid, &status, 0);
            child_exited = true;
            child_out_closed = true;
            child_err_closed = true;
            break;
        }
        if (child_exited && child_out_closed && child_err_closed && !sock_dead) {
            queue_frame(sock_out_q, FrameType::Exit, encode_exit(exit_code));
            // Drain happens on next poll() iteration while !sock_out_q.empty()
            break;
        }
    }
    // Flush any remaining queued stdout/stderr/Exit frames before closing the socket.
    while (!sock_out_q.empty() && !sock_dead) {
        pollfd pfd{sock, POLLOUT, 0};
        if (poll(&pfd, 1, 200) <= 0) break;
        ssize_t w = send(sock, sock_out_q.data(), sock_out_q.size(), MSG_NOSIGNAL);
        if (w > 0) sock_out_q.erase(sock_out_q.begin(), sock_out_q.begin() + w);
        else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
    }

    if (!child_exited) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
    if (req.is_tty) {
        if (pty_master >= 0) close(pty_master);
    } else {
        close_child_in();
        if (child_out >= 0) close(child_out);
        if (child_err >= 0) close(child_err);
    }
}

void handle_client(int sock, const std::array<std::uint8_t, kTokenBytes>& expected_token) {
    touch_activity();
    g_active_sessions.fetch_add(1, std::memory_order_relaxed);

    Frame auth;
    if (recv_frame_blocking(sock, auth) && auth.type == FrameType::HelloAuth) {
        auto tok = decode_hello_auth(auth.payload);
        if (tok && constant_time_eq_32(*tok, expected_token)) {
            if (send_frame_blocking(sock, FrameType::AuthOk, encode_auth_ok(kAgentVersion))) {
                Frame req;
                if (recv_frame_blocking(sock, req)) {
                    if (req.type == FrameType::Ping) {
                        send_frame_blocking(sock, FrameType::Pong);
                    } else if (req.type == FrameType::ExecReq) {
                        if (auto exec = decode_exec_req(req.payload)) {
                            run_exec_session(sock, *exec);
                        } else {
                            send_frame_blocking(sock, FrameType::Error, encode_error("bad ExecReq"));
                        }
                    }
                }
            }
        }
    }

    close(sock);
    g_active_sessions.fetch_sub(1, std::memory_order_relaxed);
    touch_activity();
}

} // namespace

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);

    bool use_vsock = false;
    std::uint32_t vsock_port = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--vsock" && i + 1 < argc) {
            use_vsock = true;
            vsock_port = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        }
    }

    // Read 64-char hex token from stdin (never argv so /proc/<pid>/cmdline stays clean).
    std::string hex_tok;
    if (!std::getline(std::cin, hex_tok)) {
        std::cerr << "ux-agent: missing token on stdin\n";
        return 2;
    }
    while (!hex_tok.empty() && (hex_tok.back() == '\r' || hex_tok.back() == '\n' || hex_tok.back() == ' ')) {
        hex_tok.pop_back();
    }
    auto expected_token = hex_to_token32(hex_tok);
    if (!expected_token) {
        std::cerr << "ux-agent: invalid 32-byte hex token\n";
        return 2;
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        if (devnull > STDERR_FILENO) close(devnull);
    }

    int listen_fd = -1;
    std::string ready_banner;
    if (use_vsock && vsock_port > 0) {
        listen_fd = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd < 0) return 1;
        sockaddr_vm vaddr{};
        vaddr.svm_family = AF_VSOCK;
        vaddr.svm_cid = VMADDR_CID_ANY;
        vaddr.svm_port = vsock_port;
        if (bind(listen_fd, reinterpret_cast<sockaddr*>(&vaddr), sizeof(vaddr)) != 0 ||
            listen(listen_fd, 32) != 0) {
            close(listen_fd);
            return 1;
        }
        ready_banner = "READY vsock:" + std::to_string(vsock_port);
    } else {
        listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd < 0) return 1;
        int one = 1;
        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(0);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            listen(listen_fd, 32) != 0) {
            close(listen_fd);
            return 1;
        }

        socklen_t alen = sizeof(addr);
        if (getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen) != 0) {
            close(listen_fd);
            return 1;
        }
        const std::uint16_t port = ntohs(addr.sin_port);
        ready_banner = "READY " + std::to_string(port);
    }

    std::cout << ready_banner << "\n" << std::flush;
    // Redirect stdout/stderr to /dev/null instead of closing so FDs 0/1/2 are never reused for sockets/PTYs.
    {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
    }
    // Detach from the spawning wsl.exe session/PTY so closing that session never terminates the daemon.
    (void)setsid();

    touch_activity();
    constexpr std::int64_t kIdleTimeoutMs = 30LL * 60 * 1000; // 30 minutes

    while (true) {
        pollfd pfd{listen_fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 1000);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            int csock = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (csock >= 0) {
                std::thread(handle_client, csock, *expected_token).detach();
            }
        }
        // Never call waitpid(-1, ...) here: each run_exec_session() thread owns and reaps its own pid.

        if (g_active_sessions.load(std::memory_order_relaxed) == 0 &&
            (now_ms() - g_last_activity_ms.load(std::memory_order_relaxed)) > kIdleTimeoutMs) {
            break;
        }
    }

    close(listen_fd);
    return 0;
}
