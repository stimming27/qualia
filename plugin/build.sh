#!/bin/zsh
# Builds, checks, signs and installs the Qualia Audio Unit for this Mac.
# Build output goes to ~/Desktop/Qualia/build (outside the repository).
set -euo pipefail
here=${0:A:h}
root=${QUALIA_ROOT:-${here:h:h}}
cmake=$(ls -d "$root"/toolchain/cmake/*/CMake.app/Contents/bin/cmake | head -1)
build="$root/build/qualia-plugin"

"$cmake" -S "$here" -B "$build" -DCMAKE_BUILD_TYPE=Release -DJUCE_DIR_PATH="$root/toolchain/juce/JUCE" > "$root/build/configure.log"
"$cmake" --build "$build" --target Qualia_AU spike_check processor_check analysis_check -j "$(sysctl -n hw.ncpu)" > "$root/build/build.log"
"$build/spike_check"
"$build/processor_check"
"$build/analysis_check"

component="$build/Qualia_artefacts/Release/AU/Qualia.component"
codesign --force --sign - "$component"          # ad hoc signature; no Apple ID needed
rm -rf ~/Library/Audio/Plug-Ins/Components/Qualia.component
cp -R "$component" ~/Library/Audio/Plug-Ins/Components/
# The coach service the plug-in starts when it is not running (Phase 5).
service=~/Library/Application\ Support/Qualia/coach-service
mkdir -p "$service"
cp "$here/agent/agent_server.py" "$service/agent_server.py"
killall -9 AudioComponentRegistrar 2>/dev/null || true   # make macOS rescan the plug-in
sleep 2
for attempt in 1 2 3; do
  if auval -v aufx Qmix Qual > "$root/build/auval.log" 2>&1; then
    echo "Installed Qualia.component; auval passed"; exit 0
  fi
  sleep 4
done
echo "auval failed; see $root/build/auval.log"; exit 1
