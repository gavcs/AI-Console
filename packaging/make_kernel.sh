#!/bin/bash
# The Linux kernel the code runner's Apple containers boot, as one file for a
# GitHub release (python/vm_kernel.json says which, from where, and its checksum):
#
#   bash packaging/make_kernel.sh
#
# Takes the kernel out of Kata Containers' release archive (a 645 MB download,
# checked against its digest; only the ~29 MB kernel is kept), checks it is the
# file the app expects (its sha256), and writes it to dist/ with a note on its
# source. Upload both to the release named in "release_url" (tag
# kernel-<version>, made once: every app version uses it). The Linux kernel is
# GPL-2.0: the note, posted with the file, says where its source is.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONF="$ROOT/python/vm_kernel.json"
field() { /usr/bin/python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$CONF" "$1"; }

FILE="$(field file)"
SHA="$(field sha256)"
OUT="$ROOT/dist/$FILE"
mkdir -p "$ROOT/dist"

make -C "$ROOT" vm >/dev/null
echo "== taking $FILE out of $(field kata_url)"
"$ROOT/bin/aiconsole-vm" fetch-kernel --url "$(field kata_url)" --digest "$(field kata_digest)" \
    --member "$(field kata_member)" --out "$OUT" 2>&1 | grep -v "downloaded" || true
GOT="$(shasum -a 256 "$OUT" | cut -d' ' -f1)"
[ "$GOT" = "$SHA" ] || { echo "error: $FILE has sha256 $GOT, not the $SHA in vm_kernel.json" >&2; exit 1; }

cat > "$OUT.SOURCE.txt" <<EOF
$FILE: the Linux kernel that AI Console's Apple containers boot.

It is Kata Containers' kernel, unchanged, taken out of
  $(field kata_url)
  ($(field kata_member), digest $(field kata_digest)).
sha256: $SHA

The Linux kernel is licensed under the GNU General Public License, version 2.
Its complete source, and the configuration it was built with, are published
by Kata Containers with that release: $(field source)
EOF

echo "== done"
echo "   $OUT  $(du -h "$OUT" | cut -f1)  sha256 $SHA"
echo "   $OUT.SOURCE.txt"
echo
echo "   Upload both to the release at $(dirname "$(field release_url)")/"
echo "   (tag $(basename "$(dirname "$(field release_url)")"), with the note's text in the release description."
