# Security boundary

Treat all terminal output fed to `wsap_vtcore` as untrusted input. Remote programs can emit control sequences, text, hyperlinks, clipboard payloads, window titles, and notification requests. `wsap_vtcore` parses those bytes without granting host permissions, opening URLs, spawning processes, or accessing the system clipboard; the host application must enforce every security boundary.

## Host policy rules

Enforce these rules in the host application:

- Leave unused callback pointers set to `NULL`
- Accept OSC 52 clipboard write requests without a prompt, and never return clipboard data in reply to OSC 52 read requests
- Treat clipboard payloads as raw byte spans that can contain `NUL` bytes
- Validate URI schemes before opening links, and never pass unvalidated links to a system shell
- Treat window titles, working directory paths, and notifications as untrusted strings
- Copy callback payload data before returning when the host retains that data past the callback
- Defer mutating terminal calls until the active callback returns
- Use a bounded queue for terminal replies and host events without blocking the input writer on that queue
- Rate-limit host side effects because payload size limits do not prevent rapid event flooding

## Resource limits

The parser enforces these implementation limits:

| Resource | Maximum limit | Behavior on overflow |
|---|---|---|
| Control string buffer | 16 MiB (buffers exceeding 64 KiB released on completion, cancellation, or reset) | Drops excess bytes |
| Decoded OSC 52 clipboard payload | Bounded by the 16 MiB control string limit | Drops excess bytes in the control string |
| Hyperlink URI length | 4,096 bytes | Discards oversized URI |
| Extended style capacity | 8,191 link and underline color pairs | Sweeps unused pairs, then strips styles from the oldest closed history lines to free about 1,024 entries |
| Window title length | 1,024 bytes | Strips C0, DEL, C1, and bidirectional controls and truncates at a UTF-8 boundary |
| Saved window title stack | 10 titles | Discards oldest saved title |
| Working directory path length | 4,096 bytes | Rejects relative paths, NUL/C0/DEL bytes, foreign hosts, and oversized paths while preserving the prior path |
| Pointer shape name length | 64 bytes | Resets pointer shape to `NULL` |
| XTGETTCAP reply length | 4,096 bytes (plus the final complete entry) | Stops adding entries without cutting a name or value |
| Synchronized output frame (mode 2026) | 1 s host timeout (`wsap_vtcore_sync_end()`) | Host closes the open frame and displays pending output |
| User variable name length | 255 bytes | Discards oversized variable |
| User variable value length | 4,096 bytes | Discards oversized value |
| History mark table capacity | 65,536 entries | Drops oldest history marks |
| Grapheme cluster size | 20 code points | Drops excess code points |
| Terminal column count | `WSAP_VTCORE_MAX_COLS` | Rejects resize and preserves prior size |

These figures are internal implementation limits and do not guarantee acceptance of every sequence up to each cap; the parser discards malformed or unsupported input.

## Memory boundaries

Scrollback configuration combines a public logical-line cap with an internal byte budget, so line-count limits alone do not bound total process memory: screen dimensions, snapshots, grapheme allocations, and event queues also consume memory. Supply window dimensions from trusted host configuration, keep active snapshot counts low, and enforce strict memory and CPU isolation through operating-system controls (`ulimit` or cgroups).

A true return from `wsap_vtcore_feed()` confirms acceptance of the input byte span rather than successful allocation of every internal object; do not treat `wsap_vtcore_feed()` as a lossless log under memory exhaustion ([API guide](api.md)).

## Vulnerability reporting

Report vulnerabilities through the repository's private reporting feature when available; otherwise contact the project maintainer directly before publishing exploit details. Include:

- Git commit hash
- Compiler and version
- Target platform and architecture
- Minimal reproducer input
- Sanitizer crash logs

Scrub credentials and private data from recorded terminal sessions before submission.

This project does not claim continuous third-party security audits. The terminal-core CI workflow runs a ten-minute libFuzzer job whenever changes trigger that workflow ([Testing](testing.md)). Automated tests detect defects but do not guarantee the absence of defects.
