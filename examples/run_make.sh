#!/bin/sh
# Only cache/launch the build driver here. Build policy stays in make.til.
set -eu
source=$1
shift
if [ ! -f "$source" ] || [ ! -f src/tiled.til ]; then
    printf '%s\n' 'Run ./make.til from the Tiled repository root.' >&2
    exit 1
fi
compiler=$(command -v til)
compiler=$(realpath "$compiler")
sdk=$(dirname "$(dirname "$compiler")")/lib/til
mkdir -p bin gen tmp
raw=$(mktemp tmp/make-inputs.XXXXXX)
sorted=$(mktemp tmp/make-inputs.XXXXXX)
trap 'rm -f "$raw" "$sorted"' EXIT HUP INT TERM
{
    printf '%s\n' "$PWD" "$compiler" "$sdk"
    printf '%s\n' "PATH=$PATH" "CC=${CC-}" "CFLAGS=${CFLAGS-}" \
        "LIBRARY_PATH=${LIBRARY_PATH-}" "LD_LIBRARY_PATH=${LD_LIBRARY_PATH-}"
    cksum "$compiler"
    find -L "$source" examples src/config_paths.til src/config_defaults.til "$sdk/src" "$sdk/vendor" "$sdk/boot" \
        -type f -exec cksum {} +
} > "$raw"
LC_ALL=C sort "$raw" > "$sorted"
if [ ! -f bin/make ] || [ ! -f gen/make.c ] || [ ! -f gen/make.inputs ] || ! cmp -s "$sorted" gen/make.inputs; then
    # Delete the success stamp first; failed compilation must never bless outputs.
    rm -f gen/make.inputs
    til build --usize=64 -o bin/make -c gen/make.c "$source"
    cp "$sorted" gen/make.inputs
fi
rm -f "$raw" "$sorted"
trap - EXIT HUP INT TERM
exec ./bin/make "$@"
