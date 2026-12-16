#!/usr/bin/env bash
# scripts/install_deps.sh: install everything Headroom needs on Ubuntu 24.04 (amd64 or arm64).
#
# Run it as your normal user from anywhere in the repo; it uses sudo only for apt.
#  1. apt: compiler and build tools, clang-format (make format), valgrind (leak checks),
#     PyQt6 (packaged for both amd64 and arm64), X11 headers and xprop. pyqt6-dev-tools is
#     needed at run time: pyqtgraph imports PyQt6.uic, which Ubuntu ships in that package.
#  2. .venv/: a Python venv for the benchmark scripts and the GUI. It is created with
#     --system-site-packages so the apt PyQt6 stays importable inside it (Ubuntu 24.04
#     refuses system-wide pip installs, PEP 668).

set -euo pipefail

cd "$(dirname "$0")/.."

APT_PACKAGES=(build-essential clang-format valgrind python3-venv python3-pyqt6
    pyqt6-dev-tools libx11-dev x11-utils rsync git)

if [ "$(uname -s)" != "Linux" ] || ! command -v apt-get >/dev/null 2>&1; then
    echo "install_deps: needs Ubuntu (apt-get); run it inside the Ubuntu VM" >&2
    exit 1
fi
if [ "$(id -u)" -eq 0 ]; then
    echo "install_deps: run as your normal user (the venv must belong to you); it calls sudo itself" >&2
    exit 1
fi
if ! grep -qs '^VERSION_ID="24.04"' /etc/os-release; then
    echo "install_deps: warning: not Ubuntu 24.04, package names may differ" >&2
fi

echo "== apt packages: ${APT_PACKAGES[*]}"
sudo apt-get update
sudo apt-get install -y "${APT_PACKAGES[@]}"

echo "== Python venv in .venv/ (with system site-packages, for apt's PyQt6)"
if [ ! -x .venv/bin/python ]; then
    python3 -m venv --system-site-packages .venv
fi
.venv/bin/python -m pip install -r requirements.txt

echo "== check imports"
.venv/bin/python -c 'import PyQt6.QtWidgets, pyqtgraph, pandas, matplotlib, Xlib, yaml, pytest'
echo "install_deps: done. Next: scripts/check_env.sh && make && make test"
