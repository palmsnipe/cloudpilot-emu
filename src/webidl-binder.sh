#!/bin/sh

# Emscripten distributions may use a newer Python than the system's python3.
# Prefer the SDK's interpreter when specified; otherwise choose one that can
# parse the installed binder, retaining compatibility with older SDKs.
binder=$1
shift

if [ ! -r "$binder" ]; then
    echo "Cannot find the Emscripten WebIDL binder: $binder" >&2
    exit 1
fi

if [ -n "${EMSDK_PYTHON:-}" ]; then
    exec "$EMSDK_PYTHON" "$binder" "$@"
fi

for python in "${PYTHON:-python3}" python3.15 python3.14 python3.13 python3.12 python3.11 python3.10; do
    if command -v "$python" >/dev/null 2>&1 &&
        "$python" -c 'import ast, sys; ast.parse(open(sys.argv[1], encoding="utf-8").read())' "$binder" >/dev/null 2>&1; then
        exec "$python" "$binder" "$@"
    fi
done

echo "No available Python interpreter can run the Emscripten WebIDL binder" >&2
exit 1
