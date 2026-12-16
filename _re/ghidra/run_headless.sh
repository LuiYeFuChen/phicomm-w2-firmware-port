#!/usr/bin/env bash
# Ghidra headless driver for W2 firmware (MT2523, XIP base 0x08000000)
# Usage: bash run_headless.sh
set -e

ROOT="/c/Users/Clevo/WorkBuddy/2026-11-24-22-57-59"
TOOLS="$ROOT/_tools"
GHIDRA_DIR=$(find "$TOOLS" -maxdepth 1 -type d -name "ghidra_*" | head -1)
HEADLESS="$GHIDRA_DIR/support/analyzeHeadless"
SCRIPT_DIR="$ROOT/W2-firmware-port/_re/ghidra"
FIRMWARE="$ROOT/W2-firmware-port/_re/code_0_2m.bin"
PROJDIR="$ROOT/W2-firmware-port/_re/ghidra/project"
OUTDIR="$ROOT/W2-firmware-port/_re/ghidra/out"

# Java runtime: prefer JDK installed by winget, fallback to JAVA_HOME
if [ -n "$JAVA_HOME" ] && [ -x "$JAVA_HOME/bin/java" ]; then
  export PATH="$JAVA_HOME/bin:$PATH"
else
  JDK_DIR=$(find "/c/Program Files/Eclipse Adoptium" "/c/Program Files/Java" "/c/Program Files/Microsoft" -maxdepth 2 -type d -name "jdk-21*" 2>/dev/null | head -1)
  if [ -n "$JDK_DIR" ]; then
    export PATH="$JDK_DIR/bin:$PATH"
  fi
fi

echo "=== Ghidra: $GHIDRA_DIR"
echo "=== java: $(java -version 2>&1 | head -1)"
echo "=== firmware: $FIRMWARE"
mkdir -p "$PROJDIR" "$OUTDIR"

"$HEADLESS" "$PROJDIR" W2Fw \
  -import "$FIRMWARE" \
  -processor ARM:LE:32:Cortex \
  -loader BinaryLoader \
  -loader-baseAddr 0x08000000 \
  -loader-blockName W2_CODE \
  -scriptPath "$SCRIPT_DIR" \
  -postScript ExportW2.java "$OUTDIR" \
  -deleteProject \
  2>&1 | tee "$OUTDIR/run.log"

echo "=== Outputs in $OUTDIR"
ls -la "$OUTDIR"
