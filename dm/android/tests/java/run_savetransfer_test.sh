#!/bin/bash
# [5.5f.5] SaveTransferTest on the PC (Git Bash, Windows JDK): javac SaveTransfer.java + the test + stubs/ (Context, Log, Ui, FrontMenu) against
# android.jar for the rest; run with the stubs first on the class path. Scratch files: a temporary folder under $OUT (copies only).
#   bash dm/android/tests/java/run_savetransfer_test.sh [OUT]     (OUT default: <tree>/../work/hosttest-java)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
WT=$(cd "$here/../../../.." && pwd)
OUT=${1:-$WT/../work/hosttest-java}; mkdir -p "$OUT/classes"
JDK=${JDK:-"C:/Program Files/Java/jdk-21/bin"}
AJ=${ANDROID_JAR:-$ANDROID_HOME/platforms/android-36/android.jar}
J=$WT/dm/android/app/src/main/java/com/xiaoboluo/d2r
"$JDK/javac" -encoding UTF-8 -Xlint:-options -source 17 -target 17 -cp "$AJ" -d "$OUT/classes" \
  "$J/SaveTransfer.java" "$here/SaveTransferTest.java" $(find "$here/stubs" -name "*.java")
"$JDK/java" -Djava.io.tmpdir="$OUT" -cp "$OUT/classes;$AJ" com.xiaoboluo.d2r.SaveTransferTest "$OUT/scratch"
