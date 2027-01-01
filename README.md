# `ux` — Hybrid Linux-to-Windows / WSL2 Command Adapter

> **Status: `v0.1.0-alpha` (Public Preview / Experimental)**  
> 33 Tier 1 NTFS-native builtins, 13 Tier 2 Win32 translators, and a persistent warm Kali WSL2 Tier 3 RPC daemon are working today; complex pipes, unsupported GNU flags, and unrecognized commands automatically fall back to Tier 3 WSL2. Issues and feedback welcome!

A standalone, zero-shell-out **C++20** command adapter (`ux.exe`, **`815.5 KiB`** stripped) with an embedded, persistent **Kali Linux WSL2** daemon (`ux-agent`).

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

<details>
<summary><strong>Full 99-command per-command benchmark table (Basic / Beginner / Intermediate)</strong></summary>

| ID | Level | Command | `ux` prev (ms) | `ux` now (ms) | `wsl` (ms) | `ps` (ms) | `cmd` (ms) | `ux` rc | `wsl` rc |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| B01 | basic | `echo_literal` | 30.8 | 28.5 | 171.0 | 1804.1 | 29.9 | 0 | 0 |
| B02 | basic | `echo_no_nl` | 24.4 | 25.3 | 168.1 | 1622.4 | — | 0 | 0 |
| B03 | basic | `pwd` | 23.1 | 23.3 | 153.2 | 1542.5 | 26.4 | 0 | 0 |
| B04 | basic | `whoami` | 57.8 | 24.9 | 165.0 | 1268.3 | 55.1 | 0 | 0 |
| B05 | basic | `hostname` | 50.2 | 25.4 | 164.2 | 1285.9 | 52.2 | 0 | 0 |
| B06 | basic | `ls_docs` | 24.0 | 24.7 | 165.7 | 1513.1 | 30.3 | 0 | 0 |
| B07 | basic | `ls_core_1` | 23.9 | 24.4 | 168.5 | 1553.8 | 30.5 | 0 | 0 |
| B08 | basic | `ls_core_l` | 27.9 | 27.4 | 201.9 | 1832.5 | 30.1 | 0 | 0 |
| B09 | basic | `ls_core_la` | 36.3 | 29.8 | 224.7 | 1802.6 | 28.6 | 0 | 0 |
| B10 | basic | `ls_core_lh` | 25.8 | 25.1 | 163.5 | 1812.8 | — | 0 | 0 |
| B11 | basic | `cat_readme` | 24.3 | 23.3 | 152.0 | 1535.5 | 29.9 | 0 | 0 |
| B12 | basic | `cat_n_readme` | 23.9 | 26.1 | 148.1 | 1606.4 | — | 0 | 0 |
| B13 | basic | `head_3_log` | 25.0 | 28.5 | 194.7 | 1646.1 | — | 0 | 0 |
| B14 | basic | `head_10_csv` | 23.9 | 25.3 | 161.8 | 1449.1 | — | 0 | 0 |
| B15 | basic | `tail_3_log` | 25.1 | 23.9 | 165.4 | 1579.3 | — | 0 | 0 |
| B16 | basic | `tail_10_csv` | 24.5 | 26.2 | 147.2 | 1638.1 | — | 0 | 0 |
| B17 | basic | `wc_l_log` | 23.9 | 25.5 | 167.5 | 1678.1 | — | 0 | 0 |
| B18 | basic | `wc_l_csv` | 26.8 | 24.3 | 155.7 | 1596.6 | — | 0 | 0 |
| B19 | basic | `wc_c_readme` | 24.0 | 24.0 | 165.0 | 1608.4 | — | 0 | 0 |
| B20 | basic | `wc_w_readme` | 25.7 | 25.9 | 161.5 | 1826.9 | — | 0 | 0 |
| B21 | basic | `true_cmd` | 55.3 | 21.0 | 161.3 | 1198.2 | 34.3 | 0 | 0 |
| B22 | basic | `false_cmd` | 45.5 | 24.0 | 146.0 | 1221.8 | 29.0 | 1 | 1 |
| B23 | basic | `date_year` | 61.1 | 26.2 | 143.5 | 1710.2 | — | 0 | 0 |
| B24 | basic | `uname_s` | 25.2 | 25.5 | 149.9 | 1157.8 | — | 0 | 0 |
| B25 | basic | `uname_m` | 23.5 | 24.8 | 154.3 | 1198.6 | — | 0 | 0 |
| B26 | basic | `nproc` | 50.3 | 23.8 | 146.2 | 1169.4 | — | 0 | 0 |
| B27 | basic | `which_ls` | 22.3 | 24.1 | 150.1 | 1539.2 | — | 0 | 0 |
| B28 | basic | `echo_multi` | 24.3 | 26.3 | 149.2 | 1641.6 | 31.7 | 0 | 0 |
| B29 | basic | `printf_simple` | 53.7 | 56.3 | 152.4 | 1333.0 | — | 0 | 0 |
| B30 | basic | `basename_f` | 48.0 | 23.5 | 147.5 | 1548.7 | — | 0 | 0 |
| B31 | basic | `dirname_f` | 57.7 | 25.0 | 158.2 | 1570.3 | — | 0 | 0 |
| B32 | basic | `touch_mkdir_rm` | 26.5 | 26.1 | 161.6 | 1579.6 | — | 0 | 0 |
| B33 | basic | `cp_mv_rm` | 28.4 | 31.7 | 174.9 | 1529.5 | — | 0 | 0 |
| N01 | beginner | `find_cpp` | 24.0 | 25.2 | 174.7 | 1620.4 | — | 0 | 0 |
| N02 | beginner | `find_h` | 24.2 | 25.6 | 162.8 | 1600.3 | — | 0 | 0 |
| N03 | beginner | `find_dirs` | 27.6 | 25.5 | 165.5 | 1542.0 | — | 0 | 0 |
| N04 | beginner | `grep_todo_r` | 226.8 | 81.1 | 348.4 | 1889.0 | — | 0 | 0 |
| N05 | beginner | `grep_fixme_rn` | 32.2 | 30.3 | 317.1 | 1971.8 | — | 0 | 0 |
| N06 | beginner | `grep_error_log` | 23.2 | 24.4 | 141.1 | 1760.2 | — | 0 | 0 |
| N07 | beginner | `grep_warn_ci` | 23.0 | 24.4 | 155.0 | 1760.5 | — | 0 | 0 |
| N08 | beginner | `grep_invert` | 23.4 | 24.6 | 162.6 | 1672.2 | — | 0 | 0 |
| N09 | beginner | `grep_exact_miss` | 28.5 | 25.6 | 169.9 | 1719.2 | — | 0 | 0 |
| N10 | beginner | `echo_redir_cat` | 45.3 | 32.5 | 179.1 | 1604.5 | — | 0 | 0 |
| N11 | beginner | `ls_pipe_wc` | 24.7 | 23.8 | 170.5 | 1536.6 | — | 0 | 0 |
| N12 | beginner | `cat_pipe_grep` | 24.5 | 25.7 | 142.2 | 1788.5 | — | 0 | 0 |
| N13 | beginner | `tr_upper` | 62.3 | 25.9 | 165.8 | 1285.0 | — | 0 | 0 |
| N14 | beginner | `sed_replace` | 61.0 | 49.9 | 166.1 | 1291.0 | — | 0 | 0 |
| N15 | beginner | `cut_csv_col2` | 57.0 | 25.7 | 148.3 | 1564.7 | — | 0 | 0 |
| N16 | beginner | `sort_uniq_dept` | 54.7 | 24.6 | 142.5 | 1766.1 | — | 0 | 0 |
| N17 | beginner | `awk_print_col` | 48.2 | 41.4 | 163.7 | 1594.1 | — | 0 | 0 |
| N18 | beginner | `seq_1_10` | 39.7 | 26.5 | 171.3 | 1425.3 | — | 0 | 0 |
| N19 | beginner | `expr_add` | 43.5 | 23.0 | 145.1 | 1270.4 | — | 0 | 0 |
| N20 | beginner | `export_echo` | 24.4 | 25.4 | 169.5 | 1312.5 | — | 0 | 0 |
| N21 | beginner | `braced_default` | 25.6 | 27.2 | 165.6 | 1186.2 | — | 0 | 0 |
| N22 | beginner | `dollar_q_after_fail` | 47.4 | 25.3 | 146.7 | 1253.6 | — | 0 | 0 |
| N23 | beginner | `and_or_chain` | 46.0 | 25.6 | 151.3 | 1324.6 | — | 0 | 0 |
| N24 | beginner | `cd_tilde_pwd` | 24.9 | 22.4 | 145.4 | 1646.3 | — | 0 | 0 |
| N25 | beginner | `cd_dotdot_pwd` | 26.2 | 27.0 | 151.7 | 1538.0 | — | 0 | 0 |
| N26 | beginner | `alias_basic` | 24.7 | 24.8 | 153.7 | 1685.7 | — | 0 | 127 |
| N27 | beginner | `ps_host` | 29.0 | 31.0 | 146.5 | 1880.2 | — | 0 | 0 |
| N28 | beginner | `df_h` | 22.4 | 23.5 | 138.5 | 2326.2 | — | 0 | 0 |
| N29 | beginner | `free_h` | 23.9 | 22.7 | 144.0 | 2055.2 | — | 0 | 0 |
| N30 | beginner | `uptime_p` | 24.7 | 23.7 | 146.8 | 2056.6 | — | 0 | 0 |
| N31 | beginner | `ip_br_addr` | 36.0 | 34.4 | 158.6 | 2905.0 | — | 0 | 0 |
| N32 | beginner | `sha256_readme` | 49.4 | 26.6 | 150.1 | 1967.6 | — | 0 | 0 |
| N33 | beginner | `base64_rt` | 53.5 | 60.2 | 147.4 | 1286.5 | — | 0 | 0 |
| I01 | intermediate | `pipe_ps_grep_awk` | 45.6 | 1076.5\* | 151.2 | 1581.9 | — | 0 | 0 |
| I02 | intermediate | `pipe_5stage` | 51.5 | 44.4 | 158.3 | 1771.0 | — | 0 | 0 |
| I03 | intermediate | `yes_head_50_wc` | 53.5 | 54.8 | 147.3 | 1387.2 | — | 0 | 0 |
| I04 | intermediate | `yes_grep_m5` | 52.4 | 55.2 | 169.9 | 1782.8 | — | 0 | 0 |
| I05 | intermediate | `grep_E_log` | 27.1 | 27.4 | 158.2 | 1696.7 | — | 0 | 0 |
| I06 | intermediate | `grep_oE_uniq_c` | 48.3 | 30.0 | 154.3 | 1835.3 | — | 0 | 0 |
| I07 | intermediate | `grep_w_hdr` | 32.9 | 30.9 | 334.1 | 1655.8 | — | 0 | 0 |
| I08 | intermediate | `awk_csv_group_sum` | 56.6 | 48.3 | 158.4 | 1844.8 | — | 0 | 0 |
| I09 | intermediate | `awk_log_avg_ms` | 53.1 | 53.1 | 144.9 | 1776.1 | — | 0 | 0 |
| I10 | intermediate | `sed_E_reformat` | 57.2 | 58.2 | 157.2 | 1689.9 | — | 0 | 0 |
| I11 | intermediate | `sort_csv_top5` | 56.6 | 46.6 | 144.8 | 1784.9 | — | 0 | 0 |
| I12 | intermediate | `tar_roundtrip` | 98.9 | 91.1 | 163.3 | 2591.5 | — | 0 | 0 |
| I13 | intermediate | `gzip_pipe_wc` | 62.7 | 77.7 | 159.9 | 1543.2 | — | 0 | 0 |
| I14 | intermediate | `diff_u_mod` | 87.7 | 83.1 | 202.6 | 1900.1 | — | 0 | 0 |
| I15 | intermediate | `tee_log_filter` | 44.6 | 31.4 | 169.1 | 1797.0 | — | 0 | 0 |
| I16 | intermediate | `paste_proc_subst` | 61.5 | 51.7 | 146.8 | 1462.0 | — | 0 | 0 |
| I17 | intermediate | `comm_sets` | 65.7 | 50.5 | 162.3 | 1758.8 | — | 0 | 0 |
| I18 | intermediate | `cmd_subst_nested` | 48.3 | 50.1 | 167.9 | 1185.3 | — | 0 | 0 |
| I19 | intermediate | `arith_eval` | 43.6 | 45.2 | 173.3 | 1190.1 | — | 0 | 0 |
| I20 | intermediate | `param_ops` | 55.6 | 53.9 | 160.1 | 1500.6 | — | 0 | 0 |
| I21 | intermediate | `case_branch` | 55.1 | 45.1 | 158.7 | 1230.5 | — | 0 | 0 |
| I22 | intermediate | `for_sum` | 47.3 | 58.4 | 145.2 | 1297.5 | — | 0 | 0 |
| I23 | intermediate | `heredoc_quote` | 44.3 | 54.9 | 140.3 | 1188.1 | — | 0 | 0 |
| I24 | intermediate | `here_string` | 51.9 | 57.1 | 157.3 | 1324.2 | — | 0 | 0 |
| I25 | intermediate | `pipefail_catch` | 29.9 | 24.9 | 160.8 | 1140.4 | — | 1 | 1 |
| I26 | intermediate | `stderr_2to1_grep` | 35.4 | 55.2 | 144.5 | 1687.8 | — | 0 | 0 |
| I27 | intermediate | `xargs_0_count` | 420.6 | 28.4 | 535.9 | 1741.2 | — | 0 | 0 |
| I28 | intermediate | `chmod_ls_l` | 25.3 | 25.4 | 176.7 | 1577.7 | — | 0 | 0 |
| I29 | intermediate | `head_neg_1` | 59.0 | 23.8 | 148.2 | 1671.3 | — | 0 | 0 |
| I30 | intermediate | `python3_csv_agg` | 2158.0 | 660.3 | 1230.8 | 1659.4 | — | 0 | 0 |
| I31 | intermediate | `git_temp_branch` | 372.2 | 133.8 | 185.0 | 1318.4 | — | 0 | 0 |
| I32 | intermediate | `ps_wsl_count` | 49.6 | 53.5 | 166.4 | 1523.7 | — | 0 | 0 |
| I33 | intermediate | `find_cpp_xargs_grep` | 29.4 | 27.6 | 217.0 | 1606.3 | — | 0 | 0 |

*\*`I01` was the first cold Tier 3 spawn in that run (warm `pipe_ps_grep_awk` ran in ~45.6 ms).*

</details>

### 33 Advanced-Level Verification Rounds (`52 / 52` checks passed)

Functional, concurrency, security, and stress verification across 33 advanced rounds (not timed against `wsl`/`ps`/`cmd`):

| Rounds | Scope | Result |
| --- | --- | --- |
| R01–R04 | CJK/Cyrillic/Greek Unicode + `..` traversal, long NTFS paths (`>260` chars), cross-tier `sha256sum \| sha256sum -c -`, `which` across all 4 sources (`T1`/`T2`/Win `PATH`/WSL2) | **4/4 PASS** |
| R05–R08 | Native `find -print0 \| xargs -0` on **150 spaced files** (`wc -l`, `grep -l`), `sort -t: -k2,2nr`, multi-range `cut` + `awk` reorder | **4/4 PASS** |
| R09–R11 | 8-stage heterogeneous pipeline, 3-way `tee` + `sha256sum`, exotic Tier 1→3 fallbacks (`sort -h`, `cut --complement`, `tr -s '[:digit:]'`) | **4/4 PASS** |
| R12–R16 | Bash arrays/loops, `join <(...)`, heredoc expand vs. literal, 3-way FD swap (`3>&1 1>&2 2>&3`), `trap` with subshell `$?` | **6/6 PASS** |
| R17–R20 | `export`/`unset` delta, `env -i`, exact exit codes (`0`/`1`/`2`/`124`/`126`/`127`/`42`), NTFS `$LXMOD` (`0755`/`0644`/`0700`/`0600`), `tar\|gzip\|gunzip\|tar -xOf -` | **14/14 PASS** |
| R21–R25 | **30 MiB** `gzip -1\|gunzip\|sha256sum`, **100k-line** `seq\|awk`, C++20 `std::jthread` `-O2 -pthread -Werror` build & run, Python3 10k CSV SHA-256, Git diamond merge + tag | **5/5 PASS** |
| R26–R29 | **40×** `yes\|head -n 1` + `yes\|grep -m 3`, **64 parallel mixed workers** (`64/64`), `kill -9` + `wsl --shutdown` recovery | **6/6 PASS** |
| R30–R33 | **150× soak** (`0` FD leak, `0` RSS leak, `1` daemon), security (no token in `/proc/<pid>/cmdline`, bad token dropped), PTY double resize + `Ctrl+C` (`rc=130`), 18-line REPL gauntlet, `Z=0` | **9/9 PASS** |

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

## Known Limitations & Cons

- **No native `*.exe` / `ux -w` / `ux -l` mode yet:** `open` / `xdg-open` run natively via `ShellExecuteW`, while `notepad.exe` / `shutdown.exe` currently bounce through WSL2 interop. Direct Win32 `CreateProcessW` dispatch and explicit `ux -w` (force Windows) / `ux -l` (force Linux) flags are planned for `v0.2.0`.
- **Default distro is hardcoded to `kali-linux`:** Users running Ubuntu, Debian, or another default WSL distro currently need to edit `kDefaultDistro` in `apps/ux_cli/src/main.cpp` and rebuild (auto-detection via registry / `wsl.exe -l` is not yet implemented).
- **No prebuilt release binaries yet:** Requires building from source on Windows and WSL2 (no GitHub Release `ux.exe` installer yet).
- **MSVC build not CI-verified:** `win-msvc-release` is defined in `CMakePresets.json`, but automated verification was run on MinGW-w64 `g++ 16.2.0` (Windows) and GCC `16.2.0` (Kali WSL2).
- **Manual interactive TUI mileage is limited:** Raw VT PTY RPC (`SIGWINCH`, `Ctrl+C`) is verified automatically, but everyday rendering in `vim`, `less`, `fzf`, and `htop` inside Windows Terminal still needs broader real-world testing.
- **Not a full POSIX shell replacement:** Loops, subshells, functions, heredocs, process substitution, and unsupported GNU flags intentionally fall back to `bash -c` inside WSL2.
- **Single-user / PoC hardening:** Designed and tested primarily for personal daily-driver NTFS + WSL2 workflows rather than multi-year enterprise replacement of Git Bash or pure WSL2.

## Contributing

Any additions, bug reports, benchmarks, or PRs are very much welcome! High-impact areas for `v0.2.0`:
- Direct native `*.exe` execution via `CreateProcessW` plus explicit `ux -w` (force Windows) / `ux -l` (force Linux) flags
- Auto-detecting the user's default WSL distribution instead of hardcoding `kali-linux`
- Adding GitHub Actions CI (MinGW-w64 + MSVC + Linux GCC) and prebuilt Release binaries
- Testing and filing edge cases for interactive TUIs (`vim`, `less`, `fzf`, `htop`) in Windows Terminal
- Expanding Tier 1 flag parity or adding targeted CTest regressions

## License

[MIT](LICENSE) — Copyright (c) 2027 aashabhiras.
