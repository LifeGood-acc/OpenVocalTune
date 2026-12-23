#!/bin/sh
# Shifter race. usage: bench/run.sh [arm ...]   default: every arm whose sources exist, plus the controls
# The arm "live" (Live mode of the cycle shifter, same in both quality modes) runs only when named.
# Environment: BUILD (default build/bench in the project folder), JOBS (4), CXX (g++). Result: $BUILD/results.md, details $BUILD/results.json
set -eu
here=$(cd "$(dirname "$0")" && pwd); root=$(dirname "$here")
BUILD=${BUILD:-$root/build/bench}; JOBS=${JOBS:-4}; CXX=${CXX:-g++}
export JOBS OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 PYTHONDONTWRITEBYTECODE=1
mkdir -p "$BUILD/cases" "$BUILD/obj"
if [ $# -eq 0 ]; then
    set -- delay naive faulty
    for a in psola cycle spectral; do ls "$root/dsp/shift_$a/"*Shifter.h >/dev/null 2>&1 && set -- "$@" $a; done
fi
# cached stimuli belong to one version of the generator
stamp=$(cat "$here/synth.py" "$here/cases.py" "$here/analysis.py" | sha256sum | cut -c1-16)
[ "$(cat "$BUILD/cases/stamp" 2>/dev/null)" = "$stamp" ] || { rm -rf "$BUILD/cases"; mkdir -p "$BUILD/cases"; }
[ -f "$BUILD/cases/stamp" ] || { python3 "$here/cases.py" "$BUILD/cases"; echo "$stamp" > "$BUILD/cases/stamp"; }
wrap=""; [ "$(uname)" = Linux ] && wrap="-DWRAP_LOCKS -Wl,--wrap=pthread_mutex_lock"
built=""
for a in "$@"; do
    A=$(echo "$a" | tr a-z A-Z); src=""
    case $a in psola|cycle|spectral) src=$(ls "$root/dsp/shift_$a/"*.cpp) ;; live) src=$(ls "$root/dsp/shift_cycle/"*.cpp) ;; esac
    if $CXX -std=c++20 -O3 -DNDEBUG $wrap -DARM_$A -I"$root/dsp" -I"$here" "$here/shiftbench.cpp" $src -o "$BUILD/shiftbench_$a" 2> "$BUILD/obj/$a.log"
    then built="$built $a"; else echo "$a does not build:"; head -5 "$BUILD/obj/$a.log"; fi
done
# CPU figures first, one arm at a time, so that the candidates do not disturb each other
for a in $built; do
    rm -rf "$BUILD/out/$a"; mkdir -p "$BUILD/out/$a"
    "$BUILD/shiftbench_$a" contract "$BUILD/out/$a/contract.json"
done
for a in $built; do for m in ll hq; do
    sed "s#@OUT@#$BUILD/out/$a#" "$BUILD/cases/jobs_$m.txt" > "$BUILD/out/$a/$m.txt"
    split -n l/4 "$BUILD/out/$a/$m.txt" "$BUILD/out/$a/$m.part."
    for p in "$BUILD/out/$a/$m".part.*; do echo "$BUILD/shiftbench_$a render $p $p.res"; done
done; done | xargs -P "$JOBS" -I{} sh -c '{}'
for a in $built; do for m in ll hq; do cat "$BUILD/out/$a/$m".part.*.res > "$BUILD/out/$a/$m.jsonl"; done; done
echo "scoring rules sha256: $(sha256sum "$here/SCORING.md" | cut -d' ' -f1)"
for a in $built; do case $a in psola|cycle|spectral) (cd "$root" && sha256sum dsp/shift_$a/*) ;; esac; done | tee "$BUILD/sources.sha256"
python3 "$here/score.py" "$BUILD" $built
