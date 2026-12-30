# SSH setup

`wsap-ssh` configures terminal capabilities for interactive SSH sessions opened from `wsap_term`.

| Setting | Value |
|---|---|
| Local `TERM` | `xterm-wsap-256color` |
| Default remote `TERM` | `xterm-wsap-256color` |
| Fallback remote `TERM` | `xterm-256color` |
| Remote terminfo directory | `~/.terminfo` |
| Cache directory | `~/.cache/wsap_term/ssh` (or `$XDG_CACHE_HOME/wsap_term/ssh`) |
| Cache lifetime | 30 days |

## Terminfo setup and cache

Setup runs once per host when opening a remote terminal. For an uncached host, `wsap-ssh` opens an extra non-interactive setup connection with port forwarding disabled (`ClearAllForwardings=yes`). That setup connection compiles the active terminfo capabilities into `~/.terminfo` on the remote host with `tic` and verifies with `tput` that the remote host resolves the installed entry. If `tic` is unavailable, the remote host ignores `~/.terminfo`, or the setup command fails, `wsap-ssh` falls back to `xterm-256color`. For invocations that do not open a remote terminal — such as tunnels (`ssh -N`), remote commands without `-t`, and configuration queries (`ssh -G`) — `wsap-ssh` skips setup and runs `ssh` directly with unchanged arguments.

On first contact with a password-only host that does not use an SSH agent or connection sharing (`ControlMaster`), the extra setup connection triggers a second password prompt. Set `WSAP_SSH_TERM=xterm-256color` to skip the setup connection and avoid the second prompt.

`wsap-ssh` caches both successful and failed setup results in `~/.cache/wsap_term/ssh` (or `$XDG_CACHE_HOME/wsap_term/ssh` when `XDG_CACHE_HOME` is set) for 30 days. Each cache entry is keyed by user, host, port, SSH route, and local terminfo checksum. Rebuilding a remote host or removing its `~/.terminfo` directory can leave a stale cache entry until the 30-day lifetime expires. Remove the cache directory to force a fresh check:

```sh
rm -r ~/.cache/wsap_term/ssh
```

## Enable the wrapper

New Bash, Zsh, and Fish tabs in `wsap_term` load the `ssh` shell function automatically. Manual sourcing is required only for nested shells or other shells that do not inherit the function.

For Bash or Zsh:

```sh
. ~/.local/share/wsap_term/shell/wsap-ssh.sh
```

For Fish:

```fish
source ~/.local/share/wsap_term/shell/wsap-ssh.fish
```

Replace `~/.local` with the active installation prefix. Invoke `wsap-ssh host` directly in any shell when the shell function is not loaded. If `wsap-ssh` is not in `PATH`, the shell function runs `ssh` directly. Outside a `wsap_term` session, `wsap-ssh` runs `ssh` with unchanged arguments.

## Remote `sudo` sessions

Because `wsap-ssh` installs the terminfo entry into the remote user's `~/.terminfo` directory, running `sudo` with `env_reset` changes `HOME` to the target account. Programs such as `nano`, `less`, and `htop` then cannot locate `xterm-wsap-256color`. Pass `TERM=xterm-256color` to `sudo`, or install `xterm-wsap-256color` into the system terminfo database on the remote host (`/usr/share/terminfo` or `/etc/terminfo`):

```sh
sudo TERM=xterm-256color COMMAND
```

## Remote color support

Remote SSH servers often discard `COLORTERM` and `TERM_PROGRAM`. `wsap-ssh` passes `-o SendEnv=COLORTERM TERM_PROGRAM` on the session connection so `ssh` forwards both variables without overriding `SetEnv` options in the local SSH client configuration. To accept both variables, add `AcceptEnv` to the remote SSH server configuration (`/etc/ssh/sshd_config`) rather than the local SSH client configuration:

```text
AcceptEnv COLORTERM TERM_PROGRAM
```

## Environment variables

| Variable | Effect |
|---|---|
| `WSAP_SSH=0` | Disables `wsap-ssh` and runs `ssh` directly with unchanged arguments |
| `WSAP_SSH_TERM` | Sets the remote `TERM` value (default: `xterm-wsap-256color`); any value other than `wsap_term*`, `xterm-wsap*`, or `xterm-ghostty` skips the setup connection |

## Check the remote session

Verify terminal and truecolor support in the remote shell:

```sh
echo "$TERM" "$COLORTERM"
tput colors
printf '\033[38;2;255;100;0mTRUECOLOR\033[0m\n'
```
