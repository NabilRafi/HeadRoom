#!/usr/bin/env bash
# scripts/web_gui.sh: Headroom's web page in the browser of this computer (e.g. a Mac), with headroomd in
# the Linux VM. It copies the working tree to the VM (scripts/vm.sh push), builds it there, starts the web
# bridge over SSH, forwards its port to this computer and opens the page. Ctrl+C ends it all, and headroomd
# gives every process its own settings back. A development and presentation helper; see docs/WEB_API.md.
#
# Settings (environment variables): HR_VM_HOST, HR_VM_DIR as in scripts/vm.sh, and
#   HR_WEB_PORT  port of the bridge, in the VM and here (default: 8323)
# Kept compatible with macOS's bash 3.2.

set -euo pipefail

host=${HR_VM_HOST:-headroom-vm}
dir=${HR_VM_DIR:-headroom}
port=${HR_WEB_PORT:-8323}
root=$(cd "$(dirname "$0")/.." && pwd)
url="http://localhost:$port/"

"$root/scripts/vm.sh" push

# Opens the page as soon as the bridge answers. In the background, so that Ctrl+C goes to ssh.
(
    for _ in $(seq 240); do
        sleep 0.5
        if curl -fs -o /dev/null "${url}api/state"; then
            open "$url" 2>/dev/null || xdg-open "$url" >/dev/null 2>&1 || echo "Open $url"
            exit 0
        fi
    done
    echo "web_gui.sh: the bridge has not answered on $url" >&2
) &

# -t: Ctrl+C reaches the bridge, and when ssh ends, the bridge gets SIGHUP and cleans up.
ssh -t -o ExitOnForwardFailure=yes -o ServerAliveInterval=15 -L "$port:127.0.0.1:$port" "$host" \
    "cd $dir && make -s >/dev/null && cd gui && exec ../.venv/bin/python -m headroom_web --port $port"
