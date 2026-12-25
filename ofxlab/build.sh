#!/usr/bin/env bash
# Build the OFX Lab plugins (GridWrap, UVGen, SharpenZ, TimeWarp, ZDefocusZ).
#
# Usage: build.sh <openfx-dir> <out-dir>
#   <openfx-dir>  checkout of AcademySoftwareFoundation/openfx (the plugins use the upstream
#                 Support library, not Natron's fork of it; ref in tools/win-build/config.sh)
#   <out-dir>     receives <Name>.ofx for each plugin, plus obj/
#
# Works with GCC on Linux, MinGW-w64 GCC on Windows (MSYS2) and clang on macOS. No dependencies
# besides the OpenFX headers: GridWrap opens the system OpenGL library and ZDefocusZ the OpenCL
# loader at run time, by name, and both carry on without them.
set -euo pipefail

[ $# -eq 2 ] || { echo "Usage: $0 <openfx-dir> <out-dir>"; exit 2; }
HERE="$(cd "$(dirname "$0")" && pwd)"
OFX="$(cd "$1" && pwd)"
mkdir -p "$2/obj"
OUT="$(cd "$2" && pwd)"
[ -f "$OFX/Support/Library/ofxsImageEffect.cpp" ] || { echo "no OpenFX Support library in $OFX"; exit 1; }

JOBS="${OFXLAB_JOBS:-$( (nproc || sysctl -n hw.ncpu || echo 2) 2>/dev/null)}"
CXX="${CXX:-g++}"
INC="-I$OFX/include -I$OFX/Support/include -I$OFX/Support/Library -I$OFX/Support/Plugins/include -I$HERE/common"
CXXFLAGS="-O2 -std=c++17 -DNDEBUG -DOFX_SUPPORTS_OPENGLRENDER=0 -fvisibility=hidden -Wno-deprecated-declarations"
SHARED="-shared"
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*)
    INC="$INC -I$HERE/common/win"   # dlfcn.h shim over LoadLibrary
    LINK="-static-libgcc -static-libstdc++ -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic" ;;
  Darwin*)
    CXXFLAGS="$CXXFLAGS -fPIC -mmacosx-version-min=${MACOSX_DEPLOYMENT_TARGET:-14.0}"
    SHARED=""          # -bundle already implies a Mach-O bundle; -shared adds -dynamiclib
    LINK="-bundle" ;;
  *)
    CXXFLAGS="$CXXFLAGS -fPIC -pthread"
    LINK="-pthread -ldl -Wl,--no-undefined" ;;
esac

cd "$OUT/obj"
pids=()
# macOS ships bash 3.2 (no `wait -n`, no associative arrays): throttle by
# sleeping while too many background jobs are running, then reap them all.
throttle() { while [ "$(jobs -rp | wc -l | tr -d ' ')" -ge "$JOBS" ]; do sleep 0.1; done; }
compile() { # obj src
  if [ ! -f "$1" ] || [ "$2" -nt "$1" ]; then
    throttle
    echo "CC  ${2#"$HERE"/}"
    $CXX $CXXFLAGS $INC -c "$2" -o "$1" &
    pids+=($!)
  fi
}

sources_for() { # name -> dir:src1 src2 ...
  case "$1" in
    GridWrap) echo "gridwrap:gridwrap grid resample render interact gl" ;;
    UVGen)    echo "uvgen:uvgen uvcore" ;;
    SharpenZ) echo "sharpenz:sharpenz" ;;
    TimeWarp) echo "timewarp:timewarp flow motion" ;;
    ZDefocusZ) echo "zdefocusz:zdefocusz zd bokeh layered gpu" ;;
  esac
}

SUP=""
for f in ofxsCore ofxsImageEffect ofxsInteract ofxsLog ofxsMultiThread ofxsParams ofxsProperty ofxsPropertyValidation; do
  compile "sup_$f.o" "$OFX/Support/Library/$f.cpp"
  SUP="$SUP sup_$f.o"
done

NAMES="GridWrap UVGen SharpenZ TimeWarp ZDefocusZ"
for name in $NAMES; do
  spec="$(sources_for "$name")"
  dir="${spec%%:*}"
  for s in ${spec#*:}; do
    compile "${name}_$s.o" "$HERE/$dir/$s.cpp"
  done
done

fail=0
# ${pids[@]+...}: bash 3.2 (macOS) treats an empty array as unbound under set -u
for p in ${pids[@]+"${pids[@]}"}; do wait "$p" || fail=1; done
[ $fail -eq 0 ] || { echo "ofxlab: compile failed"; exit 1; }

for name in $NAMES; do
  spec="$(sources_for "$name")"
  objs=""
  for s in ${spec#*:}; do objs="$objs ${name}_$s.o"; done
  echo "LD  $name.ofx"
  $CXX $SHARED -o "$OUT/$name.ofx" $objs $SUP $LINK
done
echo "ofxlab: built $NAMES"
