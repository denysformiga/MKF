#!/bin/bash
# SPDX-FileCopyrightText: (C) 2026 MKF
# SPDX-License-Identifier: MIT
#
# Builds the MKF .dmg on an Apple Silicon Mac, for when GitHub has no macOS
# runner available. Run it in Terminal:
#
#   curl -fsSL https://raw.githubusercontent.com/denysformiga/MKF/filecopy/deploy/mac/build-local.sh | bash
#
# It installs what the build needs (Xcode Command Line Tools, Homebrew with
# openssl, cmake and ninja, and Qt in ~/mkf-build/Qt), downloads the source to
# ~/mkf-build/MKF and leaves the .dmg in ~/mkf-build/MKF/build.
# Set MKF_REF to build another tag or branch (default: the latest v* tag).

set -euo pipefail

# Everything runs inside main(), which bash reads whole before running it:
# with "curl | bash", commands that read stdin (brew) would otherwise eat
# the rest of the script.
main() {

QT_VERSION=6.12.1
AQT_SOURCE="git+https://github.com/miurahr/aqtinstall.git@16db45a70b5905ad596941b223469bc86a56901e"
WORK="$HOME/mkf-build"
SRC="$WORK/MKF"

step() { printf '\n\033[1m==> %s\033[0m\n' "$1"; }

if ! xcode-select -p >/dev/null 2>&1; then
  step "Instalando as Xcode Command Line Tools"
  xcode-select --install || true
  echo "Conclua a instalação na janela que abriu e rode este comando de novo."
  exit 1
fi

if ! command -v brew >/dev/null 2>&1 && [ -x /opt/homebrew/bin/brew ]; then
  eval "$(/opt/homebrew/bin/brew shellenv)"
fi
if ! command -v brew >/dev/null 2>&1; then
  step "Instalando o Homebrew (vai pedir a senha do Mac)"
  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)" </dev/tty
  eval "$(/opt/homebrew/bin/brew shellenv)"
fi

# openssl@3: what Deskflow is built with; it does not change which openssl
# version Homebrew links for the rest of the system
step "Instalando openssl@3, cmake e ninja"
brew install --quiet openssl@3 cmake ninja </dev/null

mkdir -p "$WORK"

step "Baixando o código do MKF"
if [ -d "$SRC/.git" ]; then
  git -C "$SRC" fetch --tags --force --quiet origin
else
  git clone --quiet https://github.com/denysformiga/MKF.git "$SRC"
fi
REF="${MKF_REF:-$(git -C "$SRC" tag --list 'v*' --sort=-v:refname | head -n 1)}"
git -C "$SRC" checkout --quiet --force "$REF"
echo "Versão: $REF"

if [ ! -d "$WORK/Qt/$QT_VERSION/macos" ]; then
  step "Instalando o Qt $QT_VERSION (cerca de 1 GB)"
  python3 -m venv "$WORK/venv"
  "$WORK/venv/bin/pip" install --quiet "$AQT_SOURCE"
  AQT_CONFIG="$SRC/.github/actions/install-dependencies/aqt.ini" \
    "$WORK/venv/bin/aqt" install-qt mac desktop "$QT_VERSION" clang_64 --outputdir "$WORK/Qt"
fi

step "Compilando"
rm -rf "$SRC/build"
cmake -S "$SRC" -B "$SRC/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14 \
  -DCMAKE_PREFIX_PATH="$WORK/Qt/$QT_VERSION/macos" \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
  -DPACKAGE_VERSION_LABEL="${REF#v}"
cmake --build "$SRC/build" --config Release

step "Gerando o .dmg (o macOS pode pedir para o Terminal controlar o Finder: permita)"
cmake --build "$SRC/build" --config Release --target package

DMG=$(ls "$SRC"/build/mkf-*.dmg | head -n 1)
echo
echo "Pronto: $DMG"
open -R "$DMG"
}

main "$@"
