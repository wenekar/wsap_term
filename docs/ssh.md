# SSH setup

`wsap-ssh` is an opt-in SSH wrapper that bootstraps `wsap_term` terminal capabilities, color environment variables, and connection sharing over a single SSH connection.

| Setting | Value |
|---|---|
| Local `TERM` | `xterm-wsap-256color` |
| Default remote `TERM` | `xterm-wsap-256color` |
| Fallback remote `TERM` | `xterm-256color` |
| Remote terminfo directory | `~/.terminfo` (falls back to a private temporary directory with `TERMINFO`) |
| Connection sharing | `ControlMaster=auto`, `ControlPersist=60` |

## Usage

Run `wsap-ssh` directly instead of `ssh`:

```sh
wsap-ssh user@host
```

`wsap_term` does not wrap `ssh` automatically in new tabs. Every tab exports `WSAP_SSH_PATH` pointing to the running terminal's `wsap-ssh` executable and ensures the bundled helper directory is on `PATH`.

To route `ssh` through `wsap-ssh` in interactive shells, source the optional wrapper script in your shell configuration.

For Bash or Zsh:

```sh
. ~/.local/share/wsap_term/shell/wsap-ssh.sh
```

For Fish:

```fish
source ~/.local/share/wsap_term/shell/wsap-ssh.fish
```

Replace `~/.local` with the active installation prefix. The shell function invokes `$WSAP_SSH_PATH` first so an older `wsap-ssh` elsewhere in `PATH` cannot shadow the active build, then falls back to `wsap-ssh` in `PATH`, and finally to `ssh`. Outside a `wsap_term` session, `wsap-ssh` runs `ssh` with unchanged arguments.

## How the single-connection bootstrap works

For sessions that allocate a remote terminal, `wsap-ssh` opens one SSH connection and runs a small POSIX `sh` bootstrap before starting the remote login shell or TTY command:

1. `wsap-ssh` sends `TERM=xterm-256color` for the initial SSH PTY request so non-POSIX login shells and forced-command hosts never fail before setup finishes.
2. The bootstrap decodes the precompiled `xterm-wsap-256color` terminfo binary from Base64 into `~/.terminfo` (or a `0700` temporary directory with `TERMINFO` exported if `$HOME` is unset or read-only). Because the entry is transferred already compiled in the portable 16-bit ncurses format, the remote host does not need `tic`.
3. A checksum stamp skips re-decoding on subsequent logins and heals immediately if `~/.terminfo` is deleted or the local terminfo entry changes.
4. If `tput` is present, the bootstrap verifies that the remote host resolves the entry and falls back to `TERM=xterm-256color` otherwise.
5. The bootstrap exports `TERM`, `COLORTERM`, and `TERM_PROGRAM` directly into the remote shell (bypassing remote `sshd` `AcceptEnv` restrictions) and `exec`s the user's login shell or TTY command.

For invocations that do not allocate a remote terminal — such as tunnels (`wsap-ssh -N`), configuration queries (`wsap-ssh -G`), and non-TTY remote commands — `wsap-ssh` skips the bootstrap. Because the bootstrap replaces the initial SSH command channel, hosts that enforce custom shell commands or non-POSIX appliances work best with plain `ssh` (or `WSAP_SSH=0`).

## Connection sharing

By default, `wsap-ssh` enables OpenSSH multiplexing (`ControlMaster=auto`, `ControlPersist=60`) using a `0700` socket directory and `%C` hashed socket names so additional tabs and commands to the same host connect immediately without repeated authentication. Existing `ControlMaster` or `ControlPath` settings in your SSH configuration or command-line flags take precedence.

Control an active shared connection with standard `-O` commands:

```sh
wsap-ssh -O check user@host
wsap-ssh -O exit user@host
```

Set `WSAP_SSH_SHARE=0` to disable automatic connection sharing.

## Remote `sudo` sessions

Because `wsap-ssh` installs the terminfo entry into the remote user's `~/.terminfo` directory, running `sudo` with `env_reset` changes `HOME` to the target account. Programs such as `nano`, `less`, and `htop` then cannot locate `xterm-wsap-256color`. Pass `TERM=xterm-256color` to `sudo`, or install `xterm-wsap-256color` into the system terminfo database on the remote host (`/usr/share/terminfo` or `/etc/terminfo`):

```sh
sudo TERM=xterm-256color COMMAND
```

## Environment variables

| Variable | Effect |
|---|---|
| `WSAP_SSH=0` | Disables `wsap-ssh` and runs `ssh` directly with unchanged arguments |
| `WSAP_SSH_TERM` | Sets the remote `TERM` value (default: `xterm-wsap-256color`); any value other than `wsap_term*`, `xterm-wsap*`, or `xterm-ghostty` skips the bootstrap |
| `WSAP_SSH_SHARE=0` | Disables automatic `ControlMaster` connection sharing |
| `WSAP_SSH_CONTROL_PERSIST` | Sets `ControlPersist` for shared connections (default: `60`) |
| `WSAP_SSH_CTL_DIR` | Overrides the directory used for `ControlPath` sockets |
| `WSAP_SSH_PATH` | Set by `wsap_term` to its own `wsap-ssh` executable; used by the optional shell functions |

## Check the remote session

Verify terminal and truecolor support in the remote shell:

```sh
echo "$TERM" "$COLORTERM" "$TERM_PROGRAM"
tput colors
printf '\033[38;2;255;100;0mTRUECOLOR\033[0m\n'
```
