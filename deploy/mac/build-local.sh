#!/bin/bash
# SPDX-FileCopyrightText: (C) 2026 MKF
# SPDX-License-Identifier: MIT
#
# Builds the MKF .dmg on an Apple Silicon Mac, for when GitHub has no macOS
# runner available. Run it in Terminal:
#
#   curl -fsSL https://raw.githubusercontent.com/denysformiga/MKF/filecopy/deploy/mac/build-local.sh | bash
#
# The .app is signed with a certificate made on the first run and kept in the
# Mac's login keychain, so macOS keeps MKF's permissions across updates.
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

# macOS ties the permissions to control the Mac to the signature. An ad hoc one
# changes with every build and loses them; one certificate kept on this Mac
# does not.
SIGN_NAME="MKF local signing"
KEYCHAIN="${MKF_SIGN_KEYCHAIN:-$HOME/Library/Keychains/login.keychain-db}"
sign_hash() {
  security find-certificate -c "$SIGN_NAME" -Z "$KEYCHAIN" 2>/dev/null | awk '/SHA-1/ { hash = $3 } END { print hash }'
}

if [ -z "$(sign_hash || true)" ]; then
  step "Criando o certificado que assina o MKF (só na primeira vez)"
  keys=$(mktemp -d)
  /usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -days 3650 -subj "/CN=$SIGN_NAME" \
    -addext "basicConstraints=critical,CA:false" -addext "keyUsage=critical,digitalSignature" \
    -addext "extendedKeyUsage=critical,codeSigning" -keyout "$keys/key.pem" -out "$keys/cert.pem" 2>/dev/null
  # -x: the key cannot be exported from the keychain afterwards
  security import "$keys/key.pem" -k "$KEYCHAIN" -x -T /usr/bin/codesign >/dev/null
  security import "$keys/cert.pem" -k "$KEYCHAIN" >/dev/null
  rm -rf "$keys"
fi
SIGN=$(sign_hash)

# sign something small first: it fails here, not after the whole build
step "Conferindo a assinatura (se o macOS pedir a senha, digite e clique em Sempre Permitir)"
probe=$(mktemp -d)
cp /usr/bin/true "$probe/probe"
if ! codesign --force --sign "$SIGN" "$probe/probe"; then
  rm -rf "$probe"
  echo "Não foi possível usar o certificado. Rode este comando no Terminal do próprio Mac,"
  echo "não por acesso remoto, e permita o acesso quando o macOS perguntar."
  exit 1
fi
rm -rf "$probe"

step "Compilando"
cmake -S "$SRC" -B "$SRC/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14 \
  -DCMAKE_PREFIX_PATH="$WORK/Qt/$QT_VERSION/macos" \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
  -DPACKAGE_VERSION_LABEL="${REF#v}" \
  -DMKF_CODESIGN_IDENTITY="$SIGN"
cmake --build "$SRC/build" --config Release
plutil -lint "$SRC/build/bin/MKF.app/Contents/Info.plist"

step "Gerando o .dmg (o macOS pode pedir para o Terminal controlar o Finder: permita)"
# an MKF volume left mounted (an earlier .dmg) makes hdiutil fail, and
# creating the .dmg is flaky anyway: unmount and retry, like the CI does
for volume in /Volumes/MKF*; do
  [ -d "$volume" ] && hdiutil detach -force "$volume" >/dev/null 2>&1 || true
done
# only the new .dmg stays: an older one left here was the one shown at the end
rm -f "$SRC"/build/mkf-*.dmg
packaged=0
for attempt in 1 2 3 4 5; do
  if cmake --build "$SRC/build" --config Release --target package; then
    packaged=1
    break
  fi
  echo "Falhou ao criar o .dmg (tentativa $attempt de 5), tentando de novo..."
  for volume in /Volumes/MKF*; do
    [ -d "$volume" ] && hdiutil detach -force "$volume" >/dev/null 2>&1 || true
  done
  sleep 3
done
if [ "$packaged" != 1 ]; then
  echo "Não foi possível criar o .dmg. Ejete os volumes MKF no Finder e rode o comando de novo."
  exit 1
fi

DMG=$(ls -t "$SRC"/build/mkf-*.dmg | head -n 1)
echo
echo "Pronto: $DMG"
open -R "$DMG"
}

main "$@"
