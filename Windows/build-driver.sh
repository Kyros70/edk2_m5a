#!/usr/bin/env bash
set -euo pipefail

DRV_DIR="$(cd "$1" && pwd)"
NAME="$2"
PKGVER="${PKGVER:-10.0.26100.6584}"
KMDF_MINOR="${KMDF_MINOR:-15}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CACHE="${CACHE:-$ROOT/.sdk}"
OUT="$DRV_DIR/build"
CLANG="${CLANG:-clang}"

fetch() {
  local id="$1" lower dir
  lower="$(echo "$id" | tr 'A-Z' 'a-z')"
  dir="$CACHE/$lower"
  if [ -f "$dir/.done" ]; then
    return 0
  fi
  mkdir -p "$CACHE/dl"
  rm -rf "$dir"
  mkdir -p "$dir"
  echo "fetching $id $PKGVER"
  curl -fSL --retry 4 --retry-delay 3 -o "$CACHE/dl/$lower.nupkg" \
    "https://api.nuget.org/v3-flatcontainer/$lower/$PKGVER/$lower.$PKGVER.nupkg"
  unzip -q -o "$CACHE/dl/$lower.nupkg" -d "$dir"
  rm -f "$CACHE/dl/$lower.nupkg"
  touch "$dir/.done"
}

fetch Microsoft.Windows.SDK.CPP
fetch Microsoft.Windows.SDK.CPP.arm64
fetch Microsoft.Windows.WDK.ARM64

WDK="$CACHE/microsoft.windows.wdk.arm64"
SDKH="$CACHE/microsoft.windows.sdk.cpp"
SDKL="$CACHE/microsoft.windows.sdk.cpp.arm64"

first() {
  local f
  f="$(find "$@" 2>/dev/null | head -n1 || true)"
  echo "$f"
}

NTDDK="$(first "$WDK" "$SDKH" -type f -ipath '*/km/ntddk.h')"
[ -n "$NTDDK" ] || { echo "ntddk.h not found under the WDK packages"; find "$WDK" -maxdepth 4 | head -40; exit 1; }
KMINC="$(dirname "$NTDDK")"
VERINC="$(dirname "$KMINC")"
SHAREDINC="$VERINC/shared"
[ -f "$SHAREDINC/ntdef.h" ] || SHAREDINC="$(dirname "$(first "$WDK" "$SDKH" -type f -ipath '*/shared/ntdef.h')")"

WDFH="$(first "$WDK" -type f -ipath "*/kmdf/1.$KMDF_MINOR/wdf.h")"
[ -n "$WDFH" ] || { echo "wdf.h for KMDF 1.$KMDF_MINOR not found"; find "$WDK" -ipath '*kmdf*' -maxdepth 6 | head -30; exit 1; }
WDFINC="$(dirname "$WDFH")"

NTOS="$(first "$WDK" "$SDKL" -type f -ipath '*/km/arm64/ntoskrnl.lib')"
[ -n "$NTOS" ] || { echo "arm64 ntoskrnl.lib not found"; exit 1; }
KMLIB="$(dirname "$NTOS")"
WDFENT="$(first "$WDK" -type f -ipath "*/kmdf/arm64/1.$KMDF_MINOR/wdfdriverentry.lib")"
[ -n "$WDFENT" ] || { echo "WdfDriverEntry.lib for arm64 KMDF 1.$KMDF_MINOR not found"; find "$WDK" -iname 'wdfdriverentry.lib' | head; exit 1; }
WDFLIB="$(dirname "$WDFENT")"

SHIM="$CACHE/shim"
mkdir -p "$SHIM"
HAVE_SAL="$(first "$WDK" "$SDKH" -type f -iname sal.h)"
if [ -z "$HAVE_SAL" ]; then
  cp /usr/share/mingw-w64/include/sal.h /usr/share/mingw-w64/include/concurrencysal.h "$SHIM/"
fi
HAVE_VADEFS="$(first "$WDK" "$SDKH" -type f -iname vadefs.h)"
if [ -z "$HAVE_VADEFS" ]; then
  cp /usr/share/mingw-w64/include/vadefs.h "$SHIM/vadefs.h"
fi

echo "KM include   : $KMINC"
echo "shared       : $SHAREDINC"
echo "wdf include  : $WDFINC"
echo "km lib       : $KMLIB"
echo "wdf lib      : $WDFLIB"
echo "sal.h        : ${HAVE_SAL:-shim}"

CASE="$CACHE/case"
rm -rf "$CASE"
mkdir -p "$CASE"
python3 - "$CASE" "$KMINC/crt" "$KMINC" "$SHAREDINC" "$WDFINC" "$SHIM" <<'PYEOF'
import os
import re
import sys

shim = sys.argv[1]
dirs = [d for d in sys.argv[2:] if os.path.isdir(d)]
idx = {}
exact = set()
for d in dirs:
    for root, _, files in os.walk(d):
        for f in files:
            full = os.path.join(root, f)
            rel = os.path.relpath(full, d).replace(os.sep, "/")
            exact.add(rel)
            idx.setdefault(rel.lower(), full)
pat = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
made = 0
for d in dirs:
    for root, _, files in os.walk(d):
        for f in files:
            if not f.lower().endswith((".h", ".hpp", ".inl", ".inc")):
                continue
            try:
                txt = open(os.path.join(root, f), errors="replace").read()
            except OSError:
                continue
            for inc in pat.findall(txt):
                inc = inc.replace("\\", "/")
                if inc in exact:
                    continue
                full = idx.get(inc.lower())
                if full is None:
                    continue
                dst = os.path.join(shim, inc)
                if not os.path.lexists(dst):
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    os.symlink(full, dst)
                    made += 1
print("case shim links:", made)
PYEOF

findlib() {
  local f
  f="$(find "$@" -type f -iname "$LIBNAME" 2>/dev/null | head -n1 || true)"
  [ -n "$f" ] || { echo "library $LIBNAME not found" >&2; exit 1; }
  echo "$f"
}

LIBS=()
ENTRY=FxDriverEntry
if [ -f "$DRV_DIR/WDM" ]; then
  ENTRY=DriverEntry
  echo "mode: WDM (hid minidriver)"
  for LIBNAME in ntoskrnl.lib hal.lib hidclass.lib BufferOverflowFastFailK.lib; do
    LIBS+=("$(LIBNAME=$LIBNAME findlib "$KMLIB")")
  done
elif [ -f "$DRV_DIR/BATTERY" ]; then
  ENTRY=DriverEntry
  echo "mode: battery miniclass (WDM)"
  for LIBNAME in ntoskrnl.lib hal.lib battc.lib wmilib.lib BufferOverflowFastFailK.lib; do
    LIBS+=("$(LIBNAME=$LIBNAME findlib "$KMLIB")")
  done
elif [ -f "$DRV_DIR/STORPORT" ]; then
  ENTRY=DriverEntry
  echo "mode: Storport miniport"
  for LIBNAME in ntoskrnl.lib hal.lib storport.lib BufferOverflowFastFailK.lib; do
    LIBS+=("$(LIBNAME=$LIBNAME findlib "$KMLIB")")
  done
else
  for LIBNAME in ntoskrnl.lib hal.lib wmilib.lib BufferOverflowFastFailK.lib vhfkm.lib; do
    LIBS+=("$(LIBNAME=$LIBNAME findlib "$KMLIB")")
  done
  for LIBNAME in WdfDriverEntry.lib WdfLdr.lib; do
    LIBS+=("$(LIBNAME=$LIBNAME findlib "$WDFLIB")")
  done
fi

rm -rf "$OUT"
mkdir -p "$OUT"

CFLAGS=(
  --driver-mode=cl --target=aarch64-pc-windows-msvc /c /w /GS- /Gy /Gw /O1 /Zl
  -Wno-invalid-token-paste /I"$DRV_DIR" /I"$KMINC/crt" /I"$KMINC" /I"$SHAREDINC" /I"$WDFINC" /I"$SHIM" /I"$CASE"
  /D_WIN64 /D_ARM64_ /DARM64 /D_KERNEL_MODE=1 /DNDEBUG /D_NO_CRT_STDIO_INLINE=1
  /DNTDDI_VERSION=0x0A000007 /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /DWINNT=1
  /DPOOL_NX_OPTIN=1 /DDEPRECATE_DDK_FUNCTIONS=1
  /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR="$KMDF_MINOR"
  -fno-strict-aliasing
)

OBJS=()
SOURCES="${SOURCES:-$(cd "$DRV_DIR" && ls *.c)}"
for src in $SOURCES; do
  obj="$OUT/${src%.c}.obj"
  echo "compile $src"
  "$CLANG" "${CFLAGS[@]}" "/Fo$obj" "$DRV_DIR/$src"
  OBJS+=("$obj")
done

SHIMOBJ="$OUT/intrin_shim.obj"
"$CLANG" --driver-mode=cl --target=aarch64-pc-windows-msvc /c /w /GS- /O1 /Zl "/Fo$SHIMOBJ" "$ROOT/shim/intrin_shim.c"

echo "link $NAME.sys"
EXTRA=()
ok=0
for attempt in 1 2 3 4; do
  if lld-link /nologo /machine:arm64 /driver /subsystem:native,10.0 /entry:$ENTRY \
       /nodefaultlib /dll /release /opt:ref /opt:icf \
       "${OBJS[@]}" "$SHIMOBJ" "${LIBS[@]}" "${EXTRA[@]}" /out:"$OUT/$NAME.sys" > "$OUT/link.log" 2>&1; then
    cat "$OUT/link.log"
    ok=1
    break
  fi
  cat "$OUT/link.log"
  syms="$(sed -n 's/^lld-link: error: undefined symbol: //p' "$OUT/link.log" | sort -u)"
  [ -n "$syms" ] || break
  added=0
  for sym in $syms; do
    lib="$(llvm-nm --defined-only -A "$KMLIB"/*.lib "$WDFLIB"/*.lib 2>/dev/null | grep -E " [A-Za-z] ${sym}\$" | head -n1 | cut -d: -f1 || true)"
    if [ -n "$lib" ]; then
      case " ${EXTRA[*]:-} " in
        *" $lib "*) ;;
        *) EXTRA+=("$lib"); added=1; echo "adding $(basename "$lib") for $sym" ;;
      esac
    else
      echo "no library defines $sym"
    fi
  done
  [ "$added" -eq 1 ] || break
done
[ "$ok" -eq 1 ] || { echo "link failed"; exit 1; }

ls -l "$OUT/$NAME.sys"
