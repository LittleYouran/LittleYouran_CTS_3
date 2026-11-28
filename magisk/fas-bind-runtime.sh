#!/system/bin/sh
set -eu

MODDIR=$(CDPATH= cd -- "${0%/*}" && pwd -P)
SOURCE="$MODDIR/system/lib64/libfas_hook.so"
RUNTIME=
TARGET=
BOUND=0
KEEP=0

fail() {
    printf 'FAS: %s\n' "$1" >&2
    exit 1
}

cleanup() {
    [ "$KEEP" = 0 ] || return 0
    [ -n "$RUNTIME" ] || return 0
    if [ "$BOUND" = 1 ]; then
        umount "$TARGET" 2>/dev/null || return 0
    fi
    rm -f "$RUNTIME/payload" "$TARGET"
    rmdir "$RUNTIME" 2>/dev/null || :
}

trap cleanup EXIT
trap 'exit 1' HUP INT TERM

[ -r "$SOURCE" ] || fail 'Hook source is unavailable'
SF_PID=$(pidof -s surfaceflinger) || fail 'SurfaceFlinger is unavailable'
SELF_NS=$(readlink "/proc/$$/ns/mnt") || fail 'Cannot read current namespace'
SF_NS=$(readlink "/proc/$SF_PID/ns/mnt") || fail 'Cannot read target namespace'

if [ "$SELF_NS" != "$SF_NS" ]; then
    [ "${1-}" != --inside ] || fail 'Target namespace entry failed'
    INTERPRETER=$(readlink "/proc/$$/exe") || fail 'Cannot locate shell'
    case "${INTERPRETER##*/}" in
        *busybox*)
            exec nsenter -t "$SF_PID" -m -- "$INTERPRETER" sh "$MODDIR/fas-bind-runtime.sh" --inside
            ;;
        *)
            exec nsenter -t "$SF_PID" -m -- "$INTERPRETER" "$MODDIR/fas-bind-runtime.sh" --inside
            ;;
    esac
fi

RAM_ROOT=$(awk '$0 ~ / - tmpfs / && $6 ~ /(^|,)rw(,|$)/ && $6 !~ /(^|,)noexec(,|$)/ { print $5; exit }' "/proc/$SF_PID/mountinfo")
[ -n "$RAM_ROOT" ] || fail 'No executable tmpfs is available'
RAM_ROOT=$(printf '%b' "$RAM_ROOT")
RUNTIME=$(mktemp -d "${RAM_ROOT%/}/${MODDIR##*/}.fas.XXXXXX") || fail 'Cannot create runtime directory'
TARGET="$RUNTIME/libfas_hook.so"
cp "$SOURCE" "$RUNTIME/payload" || fail 'Cannot copy Hook into tmpfs'
: > "$TARGET"
chmod 755 "$RUNTIME" || fail 'Cannot set runtime permissions'
chmod 644 "$RUNTIME/payload" "$TARGET" || fail 'Cannot set Hook permissions'
chcon u:object_r:system_file:s0 "$RUNTIME" "$RUNTIME/payload" "$TARGET" || fail 'Cannot label runtime files'
[ "$(stat -f -c %t "$RUNTIME/payload")" = 1021994 ] || fail 'Runtime file is not on tmpfs'
mount --bind "$RUNTIME/payload" "$TARGET" || fail 'Cannot bind runtime Hook'
BOUND=1
[ "$(stat -Lc %d:%i "$TARGET")" = "$(stat -Lc %d:%i "/proc/$SF_PID/root$TARGET")" ] || fail 'Hook is invisible to SurfaceFlinger'
printf '%s\n' "$TARGET"
KEEP=1
