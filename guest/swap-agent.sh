#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Swap the Ptolemy Agent binary inside the guest (Tiger or Leopard) without breaking
# communication with the host launcher.
#
# Usage: swap-agent.sh <new-agent-app-path>
#
# Moves the existing PtolemyAgent.app aside, places the new one, quits the old agent
# process (if running), and launches the new one. The host reconnects to the new agent
# on its next ptolemy:// URI.
#
# Run this inside the guest Mac OS X (Tiger or Leopard).

set -eu

AGENT_DIR="$HOME/Library/Application Support/Ptolemy"
AGENT_APP="$AGENT_DIR/Ptolemy Agent.app"
BACKUP_APP="$AGENT_DIR/Ptolemy Agent.app.backup-$(date +%s)"

NEW_APP="$1"

if [ -z "$NEW_APP" ]; then
    echo "Usage: $0 <new-agent-app-path>" >&2
    exit 2
fi

if [ ! -d "$NEW_APP" ]; then
    echo "Error: not a directory: $NEW_APP" >&2
    exit 2
fi

mkdir -p "$AGENT_DIR"

# 1. Move the existing agent aside (if present).
if [ -d "$AGENT_APP" ]; then
    mv "$AGENT_APP" "$BACKUP_APP"
    echo "Moved existing agent to $BACKUP_APP"
fi

# 2. Place the new agent.
cp -R "$NEW_APP" "$AGENT_APP"
echo "Installed new agent at $AGENT_APP"

# 3. Quit the old agent process (if running).
OLD_PID=$(pgrep -x PtolemyAgent 2>/dev/null || true)
if [ -n "$OLD_PID" ]; then
    echo "Quitting old agent process (PID $OLD_PID)..."
    kill "$OLD_PID" 2>/dev/null || true
    # Give it a moment to exit.
    sleep 1
    # If it's still running, terminate harder.
    if pgrep -x PtolemyAgent >/dev/null 2>&1; then
        kill -TERM "$OLD_PID" 2>/dev/null || true
        sleep 1
    fi
fi

# 4. Launch the new agent.
if [ -x "$AGENT_APP/Contents/MacOS/PtolemyAgent" ]; then
    nohup "$AGENT_APP/Contents/MacOS/PtolemyAgent" \
        > "$AGENT_DIR/agent-swap.log" 2>&1 &
    echo "Launched new agent."
else
    echo "Warning: new agent executable not found at $AGENT_APP/Contents/MacOS/PtolemyAgent" >&2
    echo "The host will reconnect when you launch the agent manually." >&2
fi

echo "Done. The host will reconnect to the new agent on its next ptolemy:// URI."
