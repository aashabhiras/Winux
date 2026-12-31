# `ux` — Hybrid Linux-to-Windows / WSL2 Command Adapter

A standalone, zero-shell-out **C++20** command adapter (`ux.exe`, **`824 KiB`** stripped) with an embedded, persistent **Kali Linux WSL2** daemon (`ux-agent`).

`ux` routes every command to the fastest execution tier that preserves POSIX semantics—eliminating `powershell.exe` startup overhead and avoiding WSL2's slow 9P `/mnt/c` boundary for NTFS work.

---

## Why `ux`?

Running Linux commands on Windows usually forces a trade-off:
- **`powershell.exe`** cold-starts in 300–800 ms and breaks POSIX quoting, pipelines, and exit codes.
- **`wsl.exe`** crosses the Hyper-V 9P boundary for `/mnt/c`, making NTFS-heavy commands (`find`, `grep`, `xargs`, `ls`) **10×–200× slower**.

`ux` solves both by inspecting command paths and flags, executing NTFS work natively in C++20 via Win32 APIs, and delegating Linux/ext4 work to a warm resident WSL2 daemon over an authenticated binary RPC protocol.

---

## Architecture

```mermaid
flowchart LR
    CLI["ux.exe (C++20 Lexer & Router)"]
    T1["Tier 1: 33 In-Process Builtins\n(NTFS / Win32 APIs)"]
    T2["Tier 2: 13 Host Translators\n(win:&lt;pid&gt;, Drives, Net, Clipboard)"]
    T3["Tier 3: Warm ux-agent\n(Kali WSL2, ext4, bash -c)"]
    PIPE["Async Mixed-Tier Pipeline\n(std::jthread + 64 KiB RingBufferPipe)"]

    CLI -->|"NTFS paths & allowlisted flags"| T1
    CLI -->|"Host introspection / desktop"| T2
    CLI -->|"ext4 paths, GNU flags, complex bash"| T3
    T1 <--> PIPE
    T2 <--> PIPE
    T3 <--> PIPE
```

| Tier | Execution Path | Included Commands |
| --- | --- | --- |
| **Tier 1 (33)** | In-process C++20 Win32 builtins (pure `IReader`/`IWriter`, zero global stdio, zero `std::exit`) | `pwd`, `echo`, `printf`, `cat`, `head` (`-n -N`), `tail` (`-n +N`), `wc`, `ls` (`$LXMOD` EA), `cp`, `mv`, `rm`, `mkdir`, `touch`, `which` (with Tier 3 fallback), `grep`, `find` (`-print0`), `chmod` (`$LXMOD` EA), `true`, `false`, `whoami`, `hostname`, `nproc`, `basename`, `dirname`, `seq`, `expr`, `tr`, `date`, `cut`, `sort`, `uniq`, `tee` (native `/dev/null`), `sha256sum` (CNG `bcrypt`, `-` stdin) |
| **Tier 2 (13)** | Native Win32 API translators (explicit `win:<pid>` namespace, LF output) | `ps` (`--host`; `--wsl` → Tier 3), `kill`, `df`, `free`, `uptime`, `uname`, `ip`, `ss`, `xdg-open`, `open`, `pbcopy`, `pbpaste`, `xclip` |
| **Tier 3** | Persistent warm `ux-agent` inside Kali WSL2 (embedded Win32 `RCDATA` ID `101`) | `awk`, `sed`, `tar`, `gzip`, `gcc`/`g++`, `git`, `python3`, `apt`, complex `bash` syntax (`if`/`for`/`while`/`case`/`eval`/`trap`/heredocs/process substitution), ext4 paths (`~/`, `\\wsl.localhost\`), unsupported GNU flags |

### Highlights
- **Filesystem-locality routing:** NTFS paths (`C:\...`, `/mnt/c/...`, `/dev/null`) stay native; ext4 paths (`~/...`, `\\wsl.localhost\...`) route directly to warm `ux-agent`.
- **Self-contained embedded daemon:** `ux-agent` is compiled for Linux, embedded inside `ux.exe` as Win32 `RCDATA` (`OBJECT_DEPENDS`-tracked), and auto-extracted to `%LOCALAPPDATA%\ux\bin\ux-agent` and `~/.local/bin/ux-agent` using a `version:size:fnv1a64` content stamp.
- **1-RTT authenticated RPC:** Length-prefixed binary frames (`[u32 len_le][u8 type][payload]`, 4 MiB cap) over `127.0.0.1` loopback TCP with a 256-bit `BCryptGenRandom` token (constant-time compare, owner-only DACL `agent.state`, `Local\ux_wsl_agent_spawn_mutex`, `setsid()`, `SIGHUP` ignore, `pipe2(..., O_CLOEXEC)`, `socket(..., SOCK_CLOEXEC)`, `accept4(..., SOCK_CLOEXEC)`). Opt-in `UX_TRANSPORT=vsock` (`AF_HYPERV` ↔ `AF_VSOCK`) with automatic TCP fallback.
- **Native `xargs [-0]` on NTFS:** Pipelines like `find -print0 | xargs -0 wc -l` run 100% natively without crossing 9P (**16.58× faster** than WSL2).
- **Cross-tier path bridge (`UX_EMIT_WSL_PATHS=1`):** When `find` or `sha256sum` pipes into a non-native Tier 3 stage (e.g., `sha256sum ux.exe | sha256sum -c -`), emitted paths automatically convert to `/mnt/<drv>/...`.
- **Ext4 chain batching:** Consecutive ext4/WSL-safe `;` / `&&` / `||` segments batch into a single `bash -c` RPC.
- **Interactive TTY REPL:** Persistent history (`%LOCALAPPDATA%\ux\history`, max 500 entries), Up/Down history, Left/Right/Home/End/Backspace/Delete (UTF-8 & UTF-16 surrogate-pair safe, `wRepeatCount` aware), `Ctrl+C`/`Ctrl+D`, `exit [N]`, and Tab completion for builtins and filenames.
- **Raw VT PTY passthrough (no ConPTY bridge):** Interactive Tier 3 TUIs use `ENABLE_VIRTUAL_TERMINAL_INPUT` + `ENABLE_VIRTUAL_TERMINAL_PROCESSING`, `csbi.srWindow` viewport resizing (`SIGWINCH`), and inline `0x03` (`Ctrl+C`) forwarding.
- **NTFS `$LXMOD` EA parity:** `ls -l` (`NtQueryEaFile`) and octal `chmod` (`NtSetEaFile` + `FILE_ATTRIBUTE_READONLY`) read/write WSL DrvFs POSIX permissions directly.

---

## Benchmarks

99 interleaved real-world commands (33 Basic + 33 Beginner + 33 Intermediate) on Windows / WSL2 Kali Linux, **0 / 99 failures**:

| Suite | `ux.exe` median | `ux.exe` total | `wsl.exe` total | `powershell.exe` total | vs. WSL2 | vs. PowerShell |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **Basic (33)** | **25.3 ms** | **870 ms** | 5,360 ms | 50,600 ms | **6.16× faster** | **58.15× faster** |
| **Beginner (33)** | **25.6 ms** | **986 ms** | 5,508 ms | 55,086 ms | **5.59× faster** | **55.90× faster** |
| **Intermediate (33)** | **51.7 ms** | **3,308 ms** | 6,951 ms | 52,702 ms | **2.10× faster** | **15.93× faster** |
| **`cmd.exe` subset (12)** | **24.8 ms** | — | — | — | `cmd.exe`: 30.2 ms | **faster than `cmd.exe`** |
| **Total (99)** | — | **5,164 ms** | 17,818 ms | 158,388 ms | **3.45× faster** | **30.67× faster** |

Additional verified measurements:
- **Interactive REPL (50 Tier 1 commands in 1 process):** **`27.9 ms` total (`0.56 ms/cmd`)**
- **Native `find -print0 | xargs -0 wc -l` (40 NTFS files):** **`27.9 ms`** vs. WSL2 **`462.1 ms`** (**16.58× faster**)
- **30 MiB binary pipe (`gzip -1 | gunzip | sha256sum`):** byte-exact match
- **150× warm Tier 3 soak:** `0` FD leak, `0 KB` RSS leak; child `bash` inherits `0` listening sockets (`SOCK_CLOEXEC`)

---

## Usage

```powershell
# Interactive REPL (persistent history, UTF-8 editing, Tab completion)
ux

# One-shot commands & mixed-tier pipelines
ux -c "find C:\mingw64\include -name *.h"
ux -c "find . -type f -name '*.cpp' -print0 | xargs -0 wc -l | tail -n 1"
ux -c "sha256sum ux.exe | sha256sum -c -"
ux -c "ps --host | grep win: | awk '{print $1, $4}' | head -n 5"
ux -c "which ls ps awk cmd"
ux -c "chmod 0755 script.sh && ls -l script.sh"

# Management commands
ux --version
ux --status
ux --restart-agent
ux --print-wt-profile
```

### Environment Variables

| Variable | Effect |
| --- | --- |
| `UX_NO_PATHCONV=1` | Disable automatic `C:\...` ↔ `/mnt/c/...` argument rewriting |
| `UX_TRANSPORT=vsock` | Opt in to `AF_HYPERV` ↔ `AF_VSOCK` (falls back automatically to authenticated `127.0.0.1` TCP) |
| `UX_PYTHON_NATIVE=1` | Opt in to Windows-native `python.exe` for NTFS `python3` calls (default uses warm WSL2 `python3` for LF endings and Linux packages) |

---

## Build & Test

All targets compile with zero warnings under `-std=c++20 -Wall -Wextra -Wpedantic -Werror` (Release binaries stripped with `-s`).

### 1. Kali WSL2 (`ux-agent`)

```bash
cmake --preset wsl-gcc-release
cmake --build --preset wsl-gcc-release
ctest --preset wsl-gcc-release --output-on-failure
```

Verified: **`7/7` CTest passed** (`0.04 s`).

### 2. Windows (`ux.exe` — MinGW-w64 or MSVC)

```powershell
# Optional: embed the compiled Linux ux-agent into ux.exe as Win32 RCDATA
Copy-Item <path-to-built>\ux-agent apps\ux_cli\res\ux-agent.bin

cmake --preset win-mingw-release   # or win-msvc-release
cmake --build --preset win-mingw-release
ctest --preset win-mingw-release --output-on-failure
```

Verified: **`10/10` CTest passed** (`0.30 s`).

*(Note: MSVC preset is configured in `CMakePresets.json`; automated verification was performed with MinGW-w64 `g++ 16.2.0` on Windows and GCC `16.2.0` on Kali WSL2.)*

---

## Honest OS Boundaries & Non-Goals

- **PID namespaces:** Host and WSL PIDs collide numerically, so Tier 2 `ps` and `kill` explicitly tag `win:<pid>` / `wsl:<pid>`.
- **Memory stats:** `free -h` maps `GlobalMemoryStatusEx` / pagefile commit metrics (approximate, not identical to Linux page-cache accounting).
- **Complex POSIX syntax:** Subshells, heredocs, process substitution, loops, functions, `eval`/`exec`/`trap`, and unsupported GNU flags intentionally delegate verbatim to Tier 3 `bash -c`.
- **Stream safety:** Streams are binary-safe by default; `\r\n` → `\n` normalization is strictly opt-in for clipboard paste (`pbpaste` / `xclip -o`).

---

## Repository Layout

```text
CMakeLists.txt / CMakePresets.json / cmake/
libs/ux_core/        # utf, exit, path, lexer, router, io, rpc
libs/ux_builtins/    # 33 Tier 1 NTFS-native builtins + ntfs_ea.hpp
libs/ux_win32/       # 13 Tier 2 Win32 API translators
apps/ux_cli/         # ux.exe (REPL, pipeline runner, wsl_client, vt_proxy, RCDATA)
apps/ux_wsl_agent/   # ux-agent (Linux daemon, poll(), forkpty(), SIGWINCH/SIGINT)
tests/               # 10 Windows CTest suites / 7 Linux CTest suites
```

## License

[MIT](LICENSE) — Copyright (c) 2027 aashabhiras.
