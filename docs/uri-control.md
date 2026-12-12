# URI control (`ptolemy://`)

Ptolemy registers the `ptolemy` URL scheme. Any `ptolemy://` URL is handled by `Ptolemy.app` through its Apple event handlers. A URL can be opened from Terminal with `open`, from AppleScript with `open location`, or from any program that can launch a URL.

## VM control (no guest agent needed)

These actions work through signals to the engine process. The machine must already be running for pause/resume/shut-down/stop.

| URL | Action |
|---|---|
| `ptolemy://open?path=/path/to/Machine.ptolemy` | Open the machine folder and start its VM |
| `ptolemy://pause?path=/path/to/Machine.ptolemy` | Pause the running VM (SIGUSR1) |
| `ptolemy://resume?path=/path/to/Machine.ptolemy` | Resume a paused VM (SIGUSR2) |
| `ptolemy://shut-down?path=/path/to/Machine.ptolemy` | Graceful guest shutdown (SIGHUP; asks Mac OS X to shut down) |
| `ptolemy://stop?path=/path/to/Machine.ptolemy` | Stop the emulator engine (SIGTERM) |
| `ptolemy://restart?path=/path/to/Machine.ptolemy` | Stop and restart the VM |

`path` is a POSIX path to a `.ptolemy` machine folder. It can point at a folder in the library (`~/Library/Application Support/Ptolemy/Installations/`) or anywhere else.

Examples:

```sh
open "ptolemy://open?path=$HOME/Library/Application Support/Ptolemy/Installations/Tiger.ptolemy"
open "ptolemy://pause?path=$HOME/Library/Application Support/Ptolemy/Installations/Tiger.ptolemy"
```

### AppleScript

```applescript
open location "ptolemy://open?path=/Users/ludgates/Library/Application Support/Ptolemy/Installations/Tiger.ptolemy"
open location "ptolemy://pause?path=/Users/ludgates/Library/Application Support/Ptolemy/Installations/Tiger.ptolemy"
open location "ptolemy://shut-down?path=/Users/ludgates/Library/Application Support/Ptolemy/Installations/Tiger.ptolemy"
```

With the sdef installed, named commands work too:

```applescript
tell application "Ptolemy"
    pause
    resume
    shut down
    stop
    restart
    set info to machine info
    set state to agent status
    set out to agent command {"/bin/hostname"}
    send file (POSIX file "/tmp/foo.txt") given guest name:"foo.txt"
    get file "/Users/guest/Desktop/foo.txt" given host directory:(POSIX file "/Users/me/Desktop")
    set clipboard text to "hello"  -- or: set clipboard to "hello", depending on terminology cache
end tell
```

Named parameters use `given name:value` (AppleScript's labelled-parameter form). The `host directory` for `get file` must be an owned directory (`~/Desktop`); `~/Downloads` is rejected by the engine. If terminology is stale, quit and relaunch Ptolemy or use `open location` with `ptolemy://` URLs instead.

## Agent control (Ptolemy Agent must be enabled inside the guest)

These actions go through the engine's agent Unix socket (`~/.ptolemy-agent/window.<pid>`), created when a windowed machine starts. Inside Mac OS X, the Ptolemy Agent application must be running and **"Enable development access"** must be clicked in its menu bar. Commands run as the logged-in guest user.

The agent socket path is derived from the running engine process ID, so an action only works while that machine is running.

| URL | Action |
|---|---|
| `ptolemy://agent?path=...&op=status` | Report whether the guest agent is registered and responding |
| `ptolemy://agent?path=...&op=command&argv=/bin/ls&argv=/` | Run a command in the guest (each `argv=` is one argument) |
| `ptolemy://send?path=...&host=/host/file&guest=name` | Copy a host file into the guest (published on its Desktop) |
| `ptolemy://get?path=...&guest=/guest/file&host=/dir` | Copy a guest file or folder to the host (default: `~/Desktop`) |
| `ptolemy://clipboard?path=...&text=hello` | Set the guest pasteboard text |
| `ptolemy://machine?path=...` | Guest system information as JSON (sysctl: hw.model, hw.ncpu, etc.) |

The `op` may be given either as the URL host (`ptolemy://pause?path=...`) or as a query item (`ptolemy://?action=pause&path=...`).

File transfers use SHA-256 verification: the file is only published when both sides agree on the hash. Transfers are limited to 4 GB. Folders travel as a tar created on the sending side (ustar, so Tiger's `tar` can read it) and are untarred on the receiving Desktop; the temporary tar is removed on both sides. The host destination for `get` must be a directory the engine owns — `~/Desktop` is the default, while `~/Downloads` is rejected.

Examples:

```sh
# Check if the agent is alive
open "ptolemy://agent?path=$HOME/Library/Application Support/Ptolemy/Installations/Tiger.ptolemy&op=status"

# Run a command inside the guest
open "ptolemy://agent?path=...&op=command&argv=/usr/bin/sysctl&argv=hw.ncpu"

# Send a file from the host into the guest
open "ptolemy://send?path=...&host=/tmp/foo.txt&guest=foo.txt"

# Get a file out of the guest (host directory must be owned, e.g. ~/Desktop)
open "ptolemy://get?path=...&guest=/Users/guest/Desktop/foo.txt&host=$HOME/Desktop"

# Set the guest pasteboard
open "ptolemy://clipboard?path=...&text=hello%20world"

# Guest system info
open "ptolemy://machine?path=..."
```

## .ptolemy folders in Finder

Each machine folder created by Ptolemy already has the Finder bundle bit set, so **double-clicking a `.ptolemy` folder launches Ptolemy.app and starts its VM**. Existing library folders are migrated on first launch of the updated app.

Ptolemy registers the document type `Ptolemy Machine` (`org.ptolemy.experimental.ptolemy-machine`, extension `ptolemy`, conforming to `public.folder`) with owner rank, so Finder shows `.ptolemy` folders as packages owned by Ptolemy.

## What is not available

- **Direct guest memory read/write**: not exposed through any interface.
- **AppleScript `tell application "Ptolemy" to pause`**: terminology resolution is unreliable; use `open location` with `ptolemy://` URLs instead.
- **AppleScript `tell application "Ptolemy" to open POSIX file "..."`**: HFS path conversion prevents this; use `open location` instead.
- **Eject CD / fullscreen on / fullscreen off**: these are engine UI controls and are not available from outside Ptolemy (they return an informative error).
