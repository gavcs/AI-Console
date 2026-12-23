#!/usr/bin/env bash
# make_app.sh — build "AI Console.app", the DMG, and the Python runtime it downloads.
#
#   make app     # dist/AI Console.app and dist/python-runtime-<python>-<flavor>.tar.xz
#   make dmg     # the same, plus dist/AI-Console-<version>-universal.dmg
#
# The app carries, in AI Console.app/Contents/:
#   MacOS/ai_console            the program
#   Frameworks/, PlugIns/       Qt (macdeployqt)
#   Resources/python/           python/*.py, the agent and the MCP helpers
#   Resources/plugins/          plugins that come with the app (plugins/<id>/; none for now)
#   Resources/sdk/python/       aiconsole_plugin, the library plugins' Python programs import
#   Resources/presets/          the MCP server presets
# so it runs on a Mac that has neither Homebrew, Qt nor Python. Model servers,
# Claude Code and remote MCP services stay outside, as before.
#
# The Python the agent runs with (a standalone Python with mcp and httpx
# installed, ~120 MB of the ~200 MB) is not in the app: it is packed as
# dist/python-runtime-<python>-<flavor>.tar.xz, which has to be uploaded to the
# release (RUNTIME_BASE_URL below). The app fetches it on first run into its data
# folder (src/Runtime.cpp); its address, SHA-256 and size are compiled into the
# program, so it installs only that exact file. With BUNDLE_PYTHON=1 the runtime
# goes inside the app instead (Resources/runtime), as an offline build that
# downloads nothing.
#
# The order: Qt and the target Macs; the runtime (built, checked, signed,
# packed: the program needs its checksum); the program; the app around it; the
# app's checks and signature; the disk image.
#
# Which Macs it runs on comes from the Qt it is built with. By default that is
# the official Qt 6.8 (fetched once into ~/Qt by packaging/get_qt.sh): the last
# Qt for macOS 12, built for both Apple Silicon and Intel, so the app is too.
# Homebrew's Qt also works (QT_PREFIX="$(brew --prefix qt)"), but Homebrew builds
# for the macOS you run, so that app only runs on your macOS version or newer.
#
# Needs: uv (brew install uv), which provides the standalone Python
# (python-build-standalone, built to be moved into other folders).
#
# Options (environment variables):
#   QT_PREFIX          the Qt to build with (default ~/Qt/6.8.3/macos)
#   ARCHS              "arm64 x86_64" (default: every one the Qt has)
#   CODESIGN_IDENTITY  "Developer ID Application: Name (TEAMID)". Without it the
#                      app is signed ad hoc: it runs on this Mac, and elsewhere
#                      only after the user allows it in System Settings.
#   NOTARY_PROFILE     a notarytool keychain profile (xcrun notarytool
#                      store-credentials); with it the DMG is notarized and
#                      stapled, so it opens anywhere without a warning.
#   BUNDLE_ID          default AI_CONSOLE_BUNDLE_ID in include/Paths.h
#   PY_VERSION         Python to carry, default 3.12
#   BUNDLE_PYTHON      1: put the runtime inside the app (nothing to download)
#   RUNTIME_BASE_URL   where the runtime archive will be downloaded from, default
#                      https://github.com/gavcs/AI-Console/releases/download/v<version>
set -euo pipefail

WHAT="${1:-dmg}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$ROOT/dist"
BUILD="$DIST/build"
APP="$DIST/AI Console.app"
C="$APP/Contents"
VERSION="$(sed -n 's/^#define AI_CONSOLE_VERSION "\(.*\)"/\1/p' "$ROOT/include/Settings.h")"
PY_VERSION="${PY_VERSION:-3.12}"
IDENTITY="${CODESIGN_IDENTITY:--}"
# The app's id; its data folder is named after it too, so it is set in one
# place, include/Paths.h (BUNDLE_ID only overrides what goes into Info.plist).
BUNDLE_ID="${BUNDLE_ID:-$(sed -n 's/^#define AI_CONSOLE_BUNDLE_ID "\(.*\)"/\1/p' "$ROOT/include/Paths.h")}"
QT_VER=6.8.3
QT_PREFIX="${QT_PREFIX:-$HOME/Qt/$QT_VER/macos}"
BUNDLE_PYTHON="${BUNDLE_PYTHON:-0}"
RUNTIME_BASE_URL="${RUNTIME_BASE_URL:-https://github.com/gavcs/AI-Console/releases/download/v$VERSION}"
RUNTIME_BASE_URL="${RUNTIME_BASE_URL%/}"

step() { printf '\n==> %s\n' "$*"; }
die()  { printf 'make_app: %s\n' "$*" >&2; exit 1; }
# (not `file | grep -q`: with pipefail, grep quitting early can fail the test)
is_macho() { [[ "$(file -b "$1")" == *Mach-O* ]]; }
# Every install id a Mach-O file gives itself, one per architecture.
ids_of() { otool -arch all -D "$1" 2>/dev/null | grep -v ':$' | sort -u; }
# The newest "minimum macOS" among Mach-O files (every architecture in them).
newest_minos() {
    xargs -0 otool -arch all -l 2>/dev/null | awk '/LC_BUILD_VERSION/{b=1} b&&/minos/{print $2; b=0}' |
        sort -t. -k1,1n -k2,2n -k3,3n | tail -1
}

command -v uv >/dev/null || die "uv is needed for the bundled Python (brew install uv)"
[ -n "$VERSION" ] || die "AI_CONSOLE_VERSION not found in include/Settings.h"
# It goes into the program as a C string, through make and a shell.
[[ "$RUNTIME_BASE_URL" =~ ^https?://[A-Za-z0-9._~%+/:@-]+$ ]] ||
    die "RUNTIME_BASE_URL has characters it cannot have here: $RUNTIME_BASE_URL"
if [ ! -x "$QT_PREFIX/bin/qmake" ]; then
    [ "$QT_PREFIX" = "$HOME/Qt/$QT_VER/macos" ] || die "no Qt at QT_PREFIX=$QT_PREFIX"
    step "fetching the official Qt $QT_VER (once, about 1 GB)"
    bash "$ROOT/packaging/get_qt.sh" "$QT_VER"
fi
QMAKE="$QT_PREFIX/bin/qmake"
QT_LIBS="$("$QMAKE" -query QT_INSTALL_LIBS)"
QTCORE="$QT_LIBS/QtCore.framework/QtCore"
[ -f "$QTCORE" ] || die "QtCore not found under $QT_LIBS"

# Build for every architecture the Qt has (unless told otherwise), and for the
# oldest macOS that Qt runs on.
QT_ARCHS="$(lipo -archs "$QTCORE")"
ARCHS="${ARCHS:-$(for a in arm64 x86_64; do [[ " $QT_ARCHS " == *" $a "* ]] && printf '%s ' "$a"; done)}"
ARCHS="$(echo $ARCHS)"
for a in $ARCHS; do [[ " $QT_ARCHS " == *" $a "* ]] || die "the Qt at $QT_PREFIX has no $a ($QT_ARCHS)"; done
MACOS_MIN="$(printf '%s\0' "$QTCORE" | newest_minos)"
case "$ARCHS" in *" "*) FLAVOR=universal ;; *) FLAVOR="$ARCHS" ;; esac

# ---- checks and signing, used for the runtime and for the app -------------------
# Nothing may point outside the folder (other than macOS itself): it has to run
# on a Mac without Homebrew, Qt or Python. Every part has to run on every
# architecture and on the oldest macOS.  check_parts <folder> <what it is>
check_parts() {
    local dir="$1" what="$2" leaks="" thin="" f outside a NEED
    while IFS= read -r -d '' f; do
        is_macho "$f" || continue
        outside="$(otool -arch all -L "$f" | grep -v ':$' | awk '{print $1}' | grep -vxF -f <(ids_of "$f"; echo none) |
                   grep -v -e '^/System/' -e '^/usr/lib/' -e '^@' || true)"
        [ -z "$outside" ] || leaks+="  ${f#"$dir"/}: $(echo $outside)"$'\n'
        ids_of "$f" | grep -q '^/opt\|^/Users\|^/usr/local' && leaks+="  ${f#"$dir"/}: its own name $(ids_of "$f" | head -1)"$'\n'
    done < <(find "$dir" -type f -print0)
    [ -z "$leaks" ] || die "$what is linked against something outside it:"$'\n'"$leaks"
    for a in $ARCHS; do
        thin=""
        while IFS= read -r -d '' f; do
            is_macho "$f" || continue
            lipo "$f" -verify_arch "$a" 2>/dev/null || thin+="  ${f#"$dir"/}"$'\n'
        done < <(find "$dir" -type f -print0)
        [ -z "$thin" ] || die "no $a code in $what:"$'\n'"$thin"
    done
    NEED="$(find "$dir" -type f \( -perm -u+x -o -name '*.dylib' -o -name '*.so' \) -print0 | newest_minos)"
    if [ -n "$NEED" ] && [ "$(printf '%s\n%s\n' "$NEED" "$MACOS_MIN" | sort -t. -k1,1n -k2,2n -k3,3n | tail -1)" != "$MACOS_MIN" ]; then
        die "a part of $what needs macOS $NEED, newer than the $MACOS_MIN the app is built for:"$'\n'"$(
            find "$dir" -type f \( -perm -u+x -o -name '*.dylib' -o -name '*.so' \) | while read -r f; do
                m="$(printf '%s\0' "$f" | newest_minos)"; [ "$m" = "$NEED" ] && echo "  ${f#"$dir"/}"; done | head -10)"
    fi
}

SIGN=(codesign --force --sign "$IDENTITY")
[ "$IDENTITY" = - ] || SIGN+=(--options runtime --timestamp)
ENT=(--entitlements "$ROOT/packaging/entitlements.plist")
# The runtime's programs (bin/) get the entitlements Python needs under the
# hardened runtime; its libraries and extension modules are signed plainly.
sign_runtime() {
    local f
    while IFS= read -r -d '' f; do
        is_macho "$f" || continue
        if [ -x "$f" ] && [[ "$f" == "$1/bin/"* ]]; then
            "${SIGN[@]}" "${ENT[@]}" "$f" >/dev/null 2>&1 || die "could not sign ${f#"$1"/}"
        else
            "${SIGN[@]}" "$f" >/dev/null 2>&1 || die "could not sign ${f#"$1"/}"
        fi
    done < <(find "$1" -type f -print0)
}

# ---- a standalone Python with the agent's packages ---------------------------
# One per architecture, each with the same pinned packages installed for that
# architecture (no interpreter of the other kind is ever run, so no Rosetta is
# needed), then merged with lipo into one Python that runs on both.
step "building the Python runtime: Python $PY_VERSION ($ARCHS, macOS $MACOS_MIN+)"
uv python install "$PY_VERSION" >/dev/null 2>&1
PY_FULL="$("$(uv python find --managed-python --no-project "$PY_VERSION")" -c 'import platform;print(platform.python_version())')"
PYV="${PY_FULL%.*}"
triple_of() { case "$1" in arm64) echo aarch64-apple-darwin ;; x86_64) echo x86_64-apple-darwin ;; esac; }
# The same package versions for every architecture, each with a ready-made
# build (wheel) for it on the oldest macOS: resolve for one, then the others
# within those versions (Intel first: its builds are the first to be dropped).
PINS="$BUILD/requirements.lock"
mkdir -p "$BUILD"; : > "$PINS.prev"
for a in $(printf '%s\n' $ARCHS | sort -r); do
    MACOSX_DEPLOYMENT_TARGET="$MACOS_MIN" uv pip compile --quiet --only-binary :all: --no-header \
        --python-platform "$(triple_of "$a")" --python-version "$PYV" \
        -c "$PINS.prev" "$ROOT/requirements.txt" -o "$PINS" ||
        die "no set of package versions has builds for $a on macOS $MACOS_MIN"
    cp "$PINS" "$PINS.prev"
done
RT="$BUILD/runtime"
rm -rf "$RT" "$BUILD"/runtime-*
for a in $ARCHS; do
    case "$a" in arm64) uva=aarch64 ;; x86_64) uva=x86_64 ;; esac
    triple="$(triple_of "$a")"
    name="cpython-$PY_FULL-macos-$uva-none"
    uv python install "$name" >/dev/null 2>&1
    src="$(uv python dir)/$name"
    [ -x "$src/bin/python$PYV" ] || die "uv did not install $name"
    rt="$BUILD/runtime-$a"
    ditto "$src" "$rt"
    lib="$rt/lib/python$PYV"
    # Not needed by the agent or by scripts run from the app: the GUI toolkit,
    # the test suite, headers, and pip (the runtime is signed as a whole and
    # never changes once installed; a script that needs more packages can be run
    # with a Python of your own, chosen in Settings).
    rm -f  "$lib/EXTERNALLY-MANAGED"
    rm -rf "$lib/test" "$lib/idlelib" "$lib/tkinter" "$lib/turtledemo" "$lib/ensurepip" \
           "$lib"/lib-dynload/_tkinter*.so "$lib"/config-*/ "$lib/site-packages"/pip* \
           "$rt/include" "$rt/share" "$rt/lib/pkgconfig" "$rt"/lib/itcl* "$rt"/lib/tcl* "$rt"/lib/tk* \
           "$rt"/lib/thread* "$rt"/lib/libtcl* "$rt"/lib/libtk* \
           "$rt"/bin/idle* "$rt"/bin/pydoc* "$rt"/bin/*-config "$rt"/bin/pip*
    MACOSX_DEPLOYMENT_TARGET="$MACOS_MIN" uv pip install --quiet --no-cache --only-binary :all: --no-deps \
        --python-platform "$triple" --python-version "$PYV" --target "$lib/site-packages" -r "$PINS"
    rm -rf "$lib/site-packages/bin"
    # libpython's own name is where uv installed it; nothing loads it by that
    # name (the interpreter has Python built in), but leave nothing pointing there.
    while IFS= read -r -d '' f; do
        is_macho "$f" || continue
        ids_of "$f" | grep -q '^/' && install_name_tool -id "@rpath/$(basename "$f")" "$f" 2>/dev/null
    done < <(find "$rt/lib" -maxdepth 1 -name '*.dylib' -type f -print0)
done
set -- $ARCHS
ditto "$BUILD/runtime-$1" "$RT"
if [ $# -gt 1 ]; then
    other="$BUILD/runtime-$2"
    merged=0; missing=""
    while IFS= read -r -d '' f; do
        is_macho "$f" || continue
        rel="${f#"$RT"/}"
        if [ -f "$other/$rel" ] && is_macho "$other/$rel"; then
            # Each architecture's code from its own build (a wheel may already
            # carry both; then only the slice for its own architecture is kept).
            parts=()
            for pair in "$1:$f" "$2:$other/$rel"; do
                arch="${pair%%:*}"; file="${pair#*:}"
                lipo "$file" -verify_arch "$arch" 2>/dev/null || die "$rel has no $arch code in the $arch build"
                if [ "$(lipo -archs "$file")" = "$arch" ]; then parts+=("$file")
                else lipo "$file" -thin "$arch" -output "$f.$arch"; parts+=("$f.$arch"); fi
            done
            lipo -create "${parts[@]}" -output "$f.fat"
            mv "$f.fat" "$f"; rm -f "$f.$1" "$f.$2"
            merged=$((merged + 1))
        else
            missing+="  $rel"$'\n'
        fi
    done < <(find "$RT" -type f -print0)
    [ -z "$missing" ] || die "only in the $1 Python, so it would not work on $2:"$'\n'"$missing"
    echo "   $merged files made universal"
fi
rm -rf "$BUILD"/runtime-*
"$RT/bin/python3" -c 'import mcp, httpx, pydantic_core' || die "the runtime's Python cannot import mcp and httpx"
# Compiled ahead of time (the app sets PYTHONDONTWRITEBYTECODE): hash-based, so
# that copying or unpacking it (which may change file times) does not make them stale.
find "$RT" -name '__pycache__' -type d -prune -exec rm -rf {} +
"$RT/bin/python3" -m compileall -q -j0 --invalidation-mode unchecked-hash "$RT/lib/python$PYV" >/dev/null
check_parts "$RT" "the Python runtime"
sign_runtime "$RT"
"$RT/bin/python3" -I -B -c 'import mcp, httpx, pydantic_core' || die "the signed runtime's Python does not work"

# ---- packed, for the app to download -----------------------------------------------
# The archive's top level is the runtime folder's contents (bin/python3, lib/).
# Owners are left out (and with them the name of whoever built it), as are
# macOS's extended attributes: signatures are inside the Mach-O files.
RUNTIME_ARCHIVE=""
EXTRA_DEFINES=""
if [ "$BUNDLE_PYTHON" != 1 ]; then
    RUNTIME_ARCHIVE="$DIST/python-runtime-$PY_FULL-$FLAVOR.tar.xz"
    step "packing the runtime ($(basename "$RUNTIME_ARCHIVE"))"
    rm -f "$RUNTIME_ARCHIVE"
    COPYFILE_DISABLE=1 tar --no-mac-metadata --uid 0 --gid 0 --numeric-owner \
        --options xz:compression-level=9,xz:threads=0 -cJf "$RUNTIME_ARCHIVE" -C "$RT" .
    RUNTIME_SHA256="$(shasum -a 256 "$RUNTIME_ARCHIVE" | cut -d' ' -f1)"
    RUNTIME_SIZE="$(stat -f %z "$RUNTIME_ARCHIVE")"
    RUNTIME_URL="$RUNTIME_BASE_URL/$(basename "$RUNTIME_ARCHIVE")"
    # Make reads \" as is and the shell it runs the compiler with turns it into ".
    EXTRA_DEFINES="-DAI_CONSOLE_RUNTIME_URL=\\\"$RUNTIME_URL\\\" -DAI_CONSOLE_RUNTIME_SHA256=\\\"$RUNTIME_SHA256\\\" -DAI_CONSOLE_RUNTIME_SIZE=$RUNTIME_SIZE"
fi

# ---- the program ------------------------------------------------------------
step "building ai_console $VERSION ($ARCHS, macOS $MACOS_MIN+, Qt $("$QMAKE" -query QT_VERSION), runtime $(
      [ "$BUNDLE_PYTHON" = 1 ] && echo inside || echo downloaded))"
make -C "$ROOT" -j"$(sysctl -n hw.ncpu)" QT_PREFIX="$QT_PREFIX" ARCHS="$ARCHS" MACOS_MIN="$MACOS_MIN" \
    EXTRA_DEFINES="$EXTRA_DEFINES" \
    OBJ_DIR="$BUILD/obj" MOC_DIR="$BUILD/moc" BIN_DIR="$BUILD/bin" "$BUILD/bin/ai_console" >/dev/null
if [ "$BUNDLE_PYTHON" != 1 ]; then
    grep -q "$RUNTIME_SHA256" "$BUILD/bin/ai_console" || die "the runtime's checksum did not make it into the program"
fi

rm -rf "$APP"
mkdir -p "$C/MacOS" "$C/Resources"
cp "$BUILD/bin/ai_console" "$C/MacOS/ai_console"
# The icon: the app's own logo (Style.h), drawn at every size and packed by iconutil.
# (Its own build folders: it is built for this Mac only, with other flags.)
make -C "$ROOT" QT_PREFIX="$QT_PREFIX" OBJ_DIR="$BUILD/tools-obj" MOC_DIR="$BUILD/tools-moc" BIN_DIR="$BUILD/tools" \
    "$BUILD/tools/make_icon" >/dev/null
rm -rf "$BUILD/AppIcon.iconset"
"$BUILD/tools/make_icon" "$BUILD/AppIcon.iconset" 2>/dev/null
iconutil -c icns "$BUILD/AppIcon.iconset" -o "$C/Resources/AppIcon.icns"

write_plist() {
    sed -e "s/@VERSION@/$VERSION/g" -e "s/@MIN_MACOS@/$1/g" -e "s/@BUNDLE_ID@/$BUNDLE_ID/g" \
        "$ROOT/packaging/Info.plist.in" > "$C/Info.plist"
    plutil -lint "$C/Info.plist" >/dev/null
}
write_plist "$MACOS_MIN"    # macdeployqt finds the program through it

# ---- Qt ------------------------------------------------------------------------
# Before anything else goes into Resources: macdeployqt would otherwise try to
# deploy the Python packages' extension modules too.
step "bundling Qt"
# Only the plugins this app uses (a Qt install may have many more, which would
# drag in QML, PDF, SVG and the rest).
PLUGINS="$("$QMAKE" -query QT_INSTALL_PLUGINS)"
EXTRA=()
for plugin in platforms/libqcocoa styles/libqmacstyle \
              imageformats/libqgif imageformats/libqico imageformats/libqjpeg imageformats/libqicns \
              imageformats/libqmacheif imageformats/libqmacjp2 imageformats/libqtiff imageformats/libqwebp \
              tls/libqsecuretransportbackend tls/libqcertonlybackend \
              networkinformation/libqapplenetworkinformation networkinformation/libqscnetworkreachability; do
    src="$PLUGINS/$plugin.dylib"
    [ -f "$src" ] || { [[ "$plugin" == platforms/* ]] && die "missing Qt plugin $src"; continue; }
    mkdir -p "$C/PlugIns/$(dirname "$plugin")"
    cp "$src" "$C/PlugIns/$plugin.dylib"
    chmod u+w "$C/PlugIns/$plugin.dylib"
    EXTRA+=("-executable=$C/PlugIns/$plugin.dylib")
done
# A Qt that finds its frameworks through @rpath (Homebrew's) needs -libpath.
"$QT_PREFIX/bin/macdeployqt" "$APP" -no-plugins -always-overwrite -libpath="$QT_LIBS" \
    "${EXTRA[@]}" 2>&1 | grep -E '^ERROR' || true
[ -f "$C/Resources/qt.conf" ] || printf '[Paths]\nPlugins = PlugIns\n' > "$C/Resources/qt.conf"
find "$C" -name '*.dSYM' -prune -exec rm -rf {} +
# A library's own name (its install id) may still say where it was installed;
# it is not used for loading, but give it the bundle's name so nothing points there.
while IFS= read -r -d '' f; do
    is_macho "$f" || continue
    id="$(otool -D "$f" | tail -n +2 | head -1)"
    case "$id" in /*) install_name_tool -id "@executable_path/../${f#"$C"/}" "$f" 2>/dev/null ;; esac
done < <(find "$C/Frameworks" "$C/PlugIns" -type f -print0)

# ---- the project's python/ and presets/ (and the runtime, if it goes inside) ----------
rsync -a --exclude '__pycache__' --exclude '*.pyc' "$ROOT/python/" "$C/Resources/python/"
rsync -a "$ROOT/presets/" "$C/Resources/presets/"
rsync -a --exclude '__pycache__' --exclude '*.pyc' "$ROOT/sdk/python/" "$C/Resources/sdk/python/"
if [ -d "$ROOT/plugins" ]; then
    rsync -a --exclude '__pycache__' --exclude '*.pyc' "$ROOT/plugins/" "$C/Resources/plugins/"
fi
# Compiled for the runtime's Python (the one that runs them, inside the app or downloaded).
"$RT/bin/python3" -I -B -m compileall -q -j0 --invalidation-mode unchecked-hash "$C/Resources/python" >/dev/null
if [ "$BUNDLE_PYTHON" = 1 ]; then
    step "putting the Python runtime inside the app"
    ditto "$RT" "$C/Resources/runtime"      # already checked and signed
fi

# ---- checks ----------------------------------------------------------------------
check_parts "$C" "the app"

# ---- Apple containers' helper (optional) -------------------------------------------
# vm/: Apple silicon and macOS 26 or later only, so it is added after the checks
# above (which hold every other part to every architecture and MACOS_MIN); the
# app uses it only where it can run. Without it, code runs in Docker or Seatbelt.
# BUILD_VM_HELPER=0 leaves it out.
VM_HELPER=""
SDK_MAJOR="$(xcrun --show-sdk-version 2>/dev/null | cut -d. -f1)"
if [ "${BUILD_VM_HELPER:-1}" = 1 ] && [[ " $ARCHS " == *" arm64 "* ]] && [ "${SDK_MAJOR:-0}" -ge 26 ] &&
   command -v swift >/dev/null; then
    step "building the Apple containers helper (vm/)"
    if make -C "$ROOT" BIN_DIR="$BUILD/bin" "$BUILD/bin/aiconsole-vm" >"$BUILD/vm-build.log" 2>&1; then
        cp "$BUILD/bin/aiconsole-vm" "$C/MacOS/aiconsole-vm"
        VM_HELPER="$C/MacOS/aiconsole-vm"
        echo "   $(du -h "$VM_HELPER" | cut -f1)"
    else
        echo "   could not build it (see $BUILD/vm-build.log): the app runs code in Docker or Seatbelt"
    fi
else
    echo "   (no Apple containers helper: it needs arm64 in ARCHS, the macOS 26 SDK and Swift)"
fi

# ---- signing -------------------------------------------------------------------
# Inside out: every library and executable, then the frameworks, then the app.
# (The runtime, if inside, was signed when it was built.)
step "signing ($([ "$IDENTITY" = - ] && echo "ad hoc" || echo "$IDENTITY"))"
while IFS= read -r -d '' f; do
    is_macho "$f" || continue
    case "$f" in */Frameworks/*.framework/*) continue ;; esac   # signed with their framework below
    "${SIGN[@]}" "$f" >/dev/null 2>&1
done < <(find "$C/Resources" "$C/PlugIns" "$C/Frameworks" -path "$C/Resources/runtime" -prune -o -type f -print0 2>/dev/null)
for fw in "$C"/Frameworks/*.framework; do
    [ -e "$fw" ] && "${SIGN[@]}" "$fw" >/dev/null 2>&1
done
if [ -n "$VM_HELPER" ]; then           # with the one entitlement it needs, to start a VM
    "${SIGN[@]}" --entitlements "$ROOT/vm/aiconsole-vm.entitlements" "$VM_HELPER" >/dev/null 2>&1 ||
        die "could not sign the Apple containers helper"
fi
"${SIGN[@]}" "${ENT[@]}" "$APP" 2>/dev/null
codesign --verify --deep --strict "$APP" || die "signature check failed"

summary() {
    step "done"
    printf '   %-60s %s\n' "$APP" "$(du -sh "$APP" | cut -f1)  ($ARCHS; macOS $MACOS_MIN or later)"
    [ -n "${DMG:-}" ] && printf '   %-60s %s\n' "$DMG" "$(du -h "$DMG" | cut -f1)"
    if [ -n "$RUNTIME_ARCHIVE" ]; then
        printf '   %-60s %s\n' "$RUNTIME_ARCHIVE" "$(du -h "$RUNTIME_ARCHIVE" | cut -f1)  (sha256 $RUNTIME_SHA256)"
        echo
        echo "   Upload $(basename "$RUNTIME_ARCHIVE") to the release at $RUNTIME_BASE_URL/ : the app downloads it from $RUNTIME_URL"
    else
        echo "   (BUNDLE_PYTHON=1: the Python runtime is inside the app; nothing else to upload)"
    fi
}
if [ "$WHAT" = app ]; then summary; exit 0; fi

# ---- the disk image ------------------------------------------------------------
DMG="$DIST/AI-Console-$VERSION-$FLAVOR.dmg"
step "disk image"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
ditto "$APP" "$STAGE/AI Console.app"
ln -s /Applications "$STAGE/Applications"
rm -f "$DMG"
hdiutil create -quiet -volname "AI Console" -srcfolder "$STAGE" -fs HFS+ -format UDZO -ov "$DMG"
if [ "$IDENTITY" != - ]; then
    codesign --force --sign "$IDENTITY" --timestamp "$DMG"
fi
if [ -n "${NOTARY_PROFILE:-}" ]; then
    [ "$IDENTITY" != - ] || die "notarizing needs CODESIGN_IDENTITY (a Developer ID)"
    step "notarizing (this takes a few minutes)"
    xcrun notarytool submit "$DMG" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$DMG"
fi
summary
