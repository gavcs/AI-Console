#!/usr/bin/env bash
# get_qt.sh — fetch the official Qt that release builds use, into ~/Qt.
#
#   bash packaging/get_qt.sh [version]      # default 6.8.3
#
# Only the base module (QtCore, QtGui, QtWidgets, QtNetwork and their tools).
# Downloaded from Qt's own mirrors by aqtinstall, which uv runs without
# installing it anywhere.
set -euo pipefail
VER="${1:-6.8.3}"
command -v uv >/dev/null || { echo "get_qt: uv is needed (brew install uv)" >&2; exit 1; }
cd "$(mktemp -d)"     # aqtinstall leaves a log file where it runs
uvx --from aqtinstall aqt install-qt mac desktop "$VER" clang_64 --outputdir "$HOME/Qt" --archives qtbase
echo "Qt $VER is in $HOME/Qt/$VER/macos"
