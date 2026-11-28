#!/system/bin/sh

MODDIR=${0%/*}

fail() {
  echo "FAS Hook: $*" >&2
  log -p e -t Littleyouran "FAS Hook: $*" 2>/dev/null
  exit 1
}

if [ "$1" = "--in-sf" ]; then
  sf_pid=$2
else
  sf_pid=$(pidof surfaceflinger) || fail "surfaceflinger not found"
  case "$sf_pid" in
    ''|*[!0-9]*) fail "surfaceflinger PID is ambiguous" ;;
  esac
  [ -r "$MODDIR/system/lib64/libfas_hook.so" ] || fail "module payload is unreadable"
  exec 3<"$0" 4<"$MODDIR/system/lib64/libfas_hook.so"
  self_ns=$(readlink /proc/self/ns/mnt) || fail "cannot read current namespace"
  sf_ns=$(readlink "/proc/$sf_pid/ns/mnt") || fail "cannot read SF namespace"
  if [ "$self_ns" != "$sf_ns" ]; then
    command -v nsenter >/dev/null 2>&1 || fail "nsenter is unavailable"
    nsenter -t "$sf_pid" -m -- sh /proc/self/fd/3 --in-sf "$sf_pid" ||
      fail "SF namespace preparation failed"
    exit 0
  fi
fi

[ "$(cat "/proc/$sf_pid/comm")" = surfaceflinger ] || fail "SF process changed"
self_ns=$(readlink /proc/self/ns/mnt) || fail "cannot read current namespace"
sf_ns=$(readlink "/proc/$sf_pid/ns/mnt") || fail "cannot read SF namespace"
[ "$self_ns" = "$sf_ns" ] || fail "SF namespace mismatch"

tmpfs=$(awk '
  $3 == "tmpfs" && ("," $4 ",") ~ /,rw,/ &&
  ("," $4 ",") !~ /,noexec,/ && $2 ~ /^\/[a-zA-Z0-9_.\/-]*$/ {
    if (system("test -d " $2 " && test -w " $2) == 0) {
      print $2
      exit
    }
  }
' /proc/self/mounts) || fail "cannot read mounted tmpfs"
[ -n "$tmpfs" ] || fail "no writable executable tmpfs"
[ "$(stat -f -c %t "$tmpfs")" = 1021994 ] || fail "selected mount is not tmpfs"

hook_dir=$(umask 077; mktemp -d "$tmpfs/.fas-hook.XXXXXX") || fail "mktemp failed"
bound=0
cleanup() {
  if [ "$bound" = 1 ]; then
    umount "$hook_dir/libfas_hook.so" || return
  fi
  rm -f "$hook_dir/libfas_hook.so" "$hook_dir/libfas_hook.so.ram"
  rmdir "$hook_dir"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

ram_path=$hook_dir/libfas_hook.so.ram
hook_path=$hook_dir/libfas_hook.so
cat <&4 >"$ram_path" || fail "RAM copy failed"
[ -s "$ram_path" ] || fail "RAM copy is empty"
ln "$ram_path" "$hook_path" || fail "cannot create private mountpoint"
chmod 755 "$hook_dir" || fail "cannot set directory access"
chmod 644 "$ram_path" "$hook_path" || fail "cannot set library access"
chcon u:object_r:system_file:s0 "$hook_dir" "$ram_path" "$hook_path" || fail "SELinux labeling failed"
[ -f "$hook_path" ] && [ ! -L "$hook_path" ] || fail "invalid private mountpoint"
[ "$(stat -f -c %t "$ram_path")" = 1021994 ] || fail "RAM copy is not tmpfs"
mount --bind "$ram_path" "$hook_path" || fail "private file bind failed"
bound=1

ram_id=$(stat -L -c %d:%i "$ram_path") || fail "cannot stat RAM copy"
visible_id=$(stat -L -c %d:%i "/proc/$sf_pid/root$hook_path") || fail "SF cannot see library"
[ "$ram_id" = "$visible_id" ] || fail "SF sees a different library"
[ "$(cat "/proc/$sf_pid/comm")" = surfaceflinger ] || fail "SF process changed"
[ "$(readlink "/proc/$sf_pid/ns/mnt")" = "$sf_ns" ] || fail "SF namespace changed"
trap - EXIT HUP INT TERM
printf '%s\n' "$hook_path"
