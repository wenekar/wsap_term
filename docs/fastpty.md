# Fastpty implementation notes

`wsap_term` routes child output through the PTY and, on Linux or opt-in platforms, an optional fast pipe managed by the `fastpty` preload shim.

## Unicode environment

Child shells receive `TERM=xterm-wsap-256color` (or `TERM=xterm-256color` when no compiled terminfo entry is available), `TERM_PROGRAM=wsap_term`, `UNICODE_VERSION=18.0.0` (derived from `wsap_vtcore`'s Unicode property-table version), and `COLORTERM=truecolor`. `wsap_term` clears any inherited `TERM_PROGRAM_VERSION` because that variable describes the parent terminal rather than `wsap_term`.

`UNICODE_VERSION` advertises the terminal's Unicode table version, while glyph coverage also depends on installed fonts. Applications must opt in to read `UNICODE_VERSION`: older versions of Python `wcwidth` read it, whereas newer versions bundle only their latest built-in tables.

The external `terminal-quick-test` tool uses `Terminal::Capabilities` environment heuristics and assigns unrecognized UTF-8 terminals to `Uni1` without reading `UNICODE_VERSION`. The `Uni1` label is not a measured Unicode conformance result; that detector requires a `wsap_term` entry to report `Uni13`.

## Output post-processing

The fast pipe carries raw child bytes, and the reader feeds those bytes to `wsap_vtcore` without copying or scanning, bypassing PTY output processing. The session reads `OPOST` and `ONLCR` from the PTY termios settings; when both flags are set, the session passes `WSAP_VTCORE_FEED_ONLCR` so LF returns the cursor to column zero.

Direct PTY output retains kernel output processing: the kernel applies child termios settings at write time, and `wsap_vtcore` does not insert carriage returns for direct PTY bytes. A subsequent shell input-mode change cannot alter line endings already written to the PTY.

`WSAP_VTCORE_FEED_ONLCR` is independent of DEC LNM mode (ANSI mode 20). LNM belongs to the child program: a terminal reset clears LNM without changing transport policy, and a mode 20 query reports only the child LNM state.

When a program clears `ICANON`, the shim routes that program's output to the PTY ([Raw-mode routing](#raw-mode-routing)), where the kernel applies the program's own `OPOST` setting so a raw-mode program with `OPOST` cleared receives a bare LF.

Set `WSAP_FAST_PIPE=0` to disable the fast pipe and fall back to standard PTY output on all platforms; on opt-in platforms, `WSAP_FAST_PIPE=1` remains required to enable the fast pipe. Set `WSAP_FAST_PIPE=0` when an application requires a single ordered output stream or exact raw-mode line endings.

## Privilege-command fallback

On Linux, `fastpty` hooks `execve`, `posix_spawn`, and `posix_spawnp`. Commands that require direct PTY access—such as `sudo`, `doas`, `su`, `pkexec`, `bwrap`, `agy`, and `codex`—are listed in `PTY_TTY_CMDS` in `src/pty/cmdline.h`. When a hook launches a listed command, `fastpty` redirects fast-pipe stdout and stderr to the real PTY.

The child process applies file-open redirections after that descriptor switch. Stream duplications targeting stdout or stderr (such as `2>&1`) duplicate the real PTY descriptors rather than retaining fast-pipe descriptors, and calls without stream duplications switch stdout and stderr to the real PTY. If execution fails, `fastpty` restores the original output descriptors; ordinary commands continue using the fast pipe.

Fast-pipe sessions export `fish_use_posix_spawn=0` for compatibility with older Fish releases. Direct system calls and launch paths outside these libc hooks bypass the fallback, and the optional macOS fast-pipe backend does not implement this fallback.

## Terminal lookup

Child processes inherit only the standard streams at exec, with no extra file descriptors. When a shim call must access the terminal, the shim opens the slave path from `WSAP_PTY_PATH`; if opening that path fails, the shim tries `/dev/tty` and then file descriptor 0. The shim records the device number and inode of the opened descriptor. If the application closes that descriptor and reuses its number, the shim detects the file change and reopens the terminal without closing the application descriptor.

## Spawn and hangup

`pty_spawn` splits the command line into words before forking: spaces and tabs separate words, single quotes keep characters literal, double quotes expand `\"`, `\\`, `\$`, and `` \` `` escapes, and an unquoted backslash escapes the next character. The parser does not perform variable or shell expansion. The parent process builds the environment and resolves `PATH`. After `fork()`, the child calls only async-signal-safe functions so a lock acquired by another thread cannot cause a deadlock.

`pty_destroy` sends `SIGHUP` and `SIGCONT` to the child and its process group, closes all descriptors, and returns immediately. A background thread reaps the child process and sends `SIGKILL` if the child stays alive after 2 seconds, giving a shell time to save history on hangup.

## Raw-mode routing

On Linux, the shim intercepts `tcsetattr` and `TCSETS*` ioctls. When a program clears `ICANON` on the session terminal, the shim moves that program's stdout and stderr to the PTY; when `ICANON` is restored, the shim moves stdout and stderr back to the fast pipe. Shells repeat this cycle at each prompt: line editing runs on the PTY while commands launched by the shell run on the fast pipe. Interactive programs do not require fast-pipe throughput, whereas bulk output (`cat`, compilers, logs) runs in cooked mode on the fast pipe.

Each route switch passes a synchronization barrier (`src/pty/sync.h`). The shim connects to the abstract session sync socket named in `WSAP_SYNC`, identifies the transport being left, and waits up to 200 ms for an acknowledgment. The ring worker parses pending data from that transport into `wsap_vtcore` before sending the acknowledgment, ensuring that output written before the switch processes before output written after the switch. If the barrier fails or times out, output stays on the current transport; a failed switch can reduce throughput or alter line endings but never reorders output. The barrier can delay `tcsetattr` while `wsap_vtcore` drains backlog data.

Routing applies per process: `stty raw` alters terminal settings, but routing switches only `stty` itself. Set `WSAP_TTY_ROUTE=0` to disable raw-mode routing. macOS (Darwin) does not support the synchronization barrier and does not route.

## Reader ownership and stream ordering

The ring worker is the sole reader of the fast pipe and PTY master. It parses bytes into `wsap_vtcore` immediately after each read in read order, and each `data` callback identifies the source transport so the session selects the matching newline policy for every span. The worker starts before the session returns; if the worker fails to start, the session fails to open.

The worker checks whether to wake the event loop thread after every 32 KiB of parsed data and whenever an input source runs dry. Short output wakes the loop thread immediately. A wake that would exceed four output wakes within 1 ms waits up to roughly 1 ms. After the first wake, the terminal suppresses additional output wakes until a frame reads the terminal because that frame displays all output parsed prior to the read. Continuous output therefore wakes the loop thread roughly once per frame, and output in a hidden window or inactive tab does not wake the loop thread. Titles, clipboard requests, notifications, bells, and end-of-stream still wake the loop thread. Benchmark measurements are recorded in [`benchmarks/pty-wake-batching.md`](../benchmarks/pty-wake-batching.md).

Output from independent processes has no guaranteed order across the two transports, matching standard PTY semantics. Within a single process, the synchronization barrier preserves order across route switches. A program that writes directly to `/dev/tty` while its stdout uses the fast pipe bypasses the barrier, so those two streams can interleave; set `WSAP_FAST_PIPE=0` to route all output through the PTY.

## Writers and input backpressure

The shim identifies duplicated fast-pipe descriptors by file identity, so configuring a nested PTY does not affect the outer terminal. Exec propagation supports stderr-only fast-pipe output and skips preload entries already present in the child environment.

Keyboard bytes, terminal replies, and paste data share a single mutex-protected input queue because a worker thread can enqueue a terminal reply while the loop thread enqueues a key event. Raw input preserves its control bytes. Pending writes resume when the transport signals `POLLOUT`, preventing partial writes from dropping input and preventing subsequent keys or replies from interleaving with an in-progress paste.

The privilege-command spawn fallback temporarily swaps process-wide stdout and stderr descriptors, which a concurrent writer thread can observe; eliminating that race requires launch-time routing rather than reader changes.

## Regression checks

| Test command | Verified behavior |
|---|---|
| `meson test -C build pty-fast-test` | Child byte fidelity, locale setup, and high-entropy raw-LF output to detect silent PTY fallback |
| `meson test -C build term-test` | Transport newline policy persistence across RIS, DECSTR, and `ESC[20l`, independent of DEC LNM |
| `meson test -C build fastpty-test` | Preload routing, exec propagation, duplicated descriptors, unrelated PTY isolation, stderr-only propagation, and preload deduplication |
| `meson test -C build pty-route-test` | 200 raw/cooked switches behind 32 KiB pipe bursts with a slow consumer, verifying PTY/pipe routing and byte order |
| `meson test -C build paste-test` | Partial writes and byte-preserving input after queued paste data |
| `meson test -C build pty-order-test` | Optional Linux Sway integration test (`-Dintegration_tests=true`) verifying 8,000 ordered PTY cursor replies during concurrent fast-pipe writes with a delay-injecting test preload library |
