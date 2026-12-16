#!/usr/bin/env bash
# scripts/vm.sh: edit on one machine (e.g. a Mac), build and test in a Linux VM over SSH.
# A development helper only; Headroom itself never uses it.
#
#   scripts/vm.sh check                 test the SSH connection
#   scripts/vm.sh push                  copy the working tree to the VM (rsync, removes stale files)
#   scripts/vm.sh run 'make && make test'
#                                       push, then run a command in the VM's copy of the repo
#   scripts/vm.sh pull bench/results    copy paths back from the VM (results, screenshots)
#   scripts/vm.sh shell                 interactive shell in the VM's copy of the repo
#
# Settings (environment variables):
#   HR_VM_HOST  ssh host, e.g. an alias from ~/.ssh/config         (default: headroom-vm)
#   HR_VM_DIR   repo copy on the VM, relative to its home, no spaces (default: headroom)
# Needs key-based SSH login: it runs ssh in batch mode and never asks for a password.
# Kept compatible with macOS's bash 3.2 and rsync 2.6.9.

set -euo pipefail

host=${HR_VM_HOST:-headroom-vm}
dir=${HR_VM_DIR:-headroom}
root=$(cd "$(dirname "$0")/.." && pwd)
ssh_cmd="ssh -o BatchMode=yes -o ConnectTimeout=5"

# Files that are generated or kept on one side only. rsync --delete never removes excluded paths,
# so build output, the venv and results made in the VM survive a push.
excludes=(--exclude=/.git/ --exclude=/build/ --exclude='/build-*/' --exclude=/.venv/
    --exclude=/bench/results/ --exclude=/docs/img/ --exclude=__pycache__/
    --exclude=.pytest_cache/ --exclude=.DS_Store)

usage() {
    sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

do_check() {
    $ssh_cmd "$host" 'echo "connected: $(whoami)@$(hostname), $(uname -sr), $(uname -m)"'
}

do_push() {
    # The copy has no .git, but benchmark results must name the commit they were made with.
    git -C "$root" describe --always --dirty >"$root/.commit" 2>/dev/null || true
    rsync -az --delete "${excludes[@]}" -e "$ssh_cmd" "$root/" "$host:$dir/"
}

do_run() {
    do_push
    $ssh_cmd "$host" "cd $dir && $*"
}

do_pull() {
    local p
    for p in "$@"; do
        p=${p%/}
        mkdir -p "$root/$(dirname "$p")"
        rsync -az -e "$ssh_cmd" "$host:$dir/$p" "$root/$(dirname "$p")/"
    done
}

do_shell() {
    ssh -t "$host" "cd $dir && exec \$SHELL -l"
}

[ $# -ge 1 ] || usage
cmd=$1
shift
case "$cmd" in
check) do_check ;;
push) do_push ;;
run)
    [ $# -ge 1 ] || usage
    do_run "$@"
    ;;
pull)
    [ $# -ge 1 ] || usage
    do_pull "$@"
    ;;
shell) do_shell ;;
*) usage ;;
esac
