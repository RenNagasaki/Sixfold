#!/bin/sh
set -eu

usage() {
    echo "usage: tools/make-app.sh <debug|release> <output dir>" >&2
    exit 64
}

[ "$#" -eq 2 ] || usage
config="$1"
out_dir="$2"
case "$config" in
    debug|release) ;;
    *) usage ;;
esac

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

if [ -n "${SIXFOLD_JOBS:-}" ]; then
    jobs="$SIXFOLD_JOBS"
else
    jobs=$(( $(sysctl -n hw.ncpu) * 8 / 10 ))
fi
[ "$jobs" -ge 1 ] || jobs=1

info_plist="$root/Support/Info.plist"
bin_dir="$(swift build -c "$config" --show-bin-path)"
binary="$bin_dir/SixfoldApp"

# SwiftPM does not track the plist that the linker embeds, so a stale binary is removed to force a relink.
if [ -f "$binary" ] && [ "$info_plist" -nt "$binary" ]; then
    rm -f "$binary"
fi

swift build -c "$config" --product SixfoldApp -j "$jobs"

resource_bundle="$bin_dir/Sixfold_SixfoldKit.bundle"
[ -f "$binary" ] || { echo "make-app: missing $binary" >&2; exit 1; }
[ -d "$resource_bundle" ] || { echo "make-app: missing $resource_bundle" >&2; exit 1; }

mkdir -p "$out_dir"
app="$(cd "$out_dir" && pwd)/Sixfold.app"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources/en.lproj" "$app/Contents/Resources/de.lproj"

cp "$binary" "$app/Contents/MacOS/SixfoldApp"
cp "$info_plist" "$app/Contents/Info.plist"
cp "$root/Support/en.lproj/InfoPlist.strings" "$app/Contents/Resources/en.lproj/InfoPlist.strings"
cp "$root/Support/de.lproj/InfoPlist.strings" "$app/Contents/Resources/de.lproj/InfoPlist.strings"
cp "$root/LICENSE.md" "$app/Contents/Resources/LICENSE.md"
cp -R "$resource_bundle" "$app/Contents/Resources/Sixfold_SixfoldKit.bundle"

codesign --force --sign - "$app"
echo "$app"
