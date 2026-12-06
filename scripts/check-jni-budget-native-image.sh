#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
: "${JAVA_HOME:?Set JAVA_HOME to GraalVM JDK}"
JAVA="$JAVA_HOME/bin/java"
JAVAC="$JAVA_HOME/bin/javac"
NATIVE_IMAGE="$JAVA_HOME/bin/native-image"
test -x "$JAVA" && test -x "$JAVAC" && test -x "$NATIVE_IMAGE"
CXX="${CXX:-g++}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/classes" "$work/lib" "$work/config"
"$JAVA" -version
"$NATIVE_IMAGE" --version
"$JAVAC" -h "$work" -d "$work/classes" \
 bridge/java/dev/oreslang/workflow/NativeWorkflowStore.java \
 tests/java/dev/oreslang/workflow/NativeWorkflowBudgetBridgeTest.java
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -shared \
 -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" -Inative \
 native/workflow_sqlite.cpp bridge/jni/workflow_jni.cpp \
 -lsqlite3 -lpthread -o "$work/lib/libores_workflow_jni.so"
# Generated metadata is disposable trusted-host qualification input, not
# a production reachability registry or a guest capability declaration.
entry=dev.oreslang.workflow.NativeWorkflowBudgetBridgeTest
receipt='JNI_BUDGET_BRIDGE_PASS max_i64=1 epoch=1 refund=1 recursive_close_denied=1 reopen=1'
timeout --kill-after=5s 90s "$JAVA" -Xcheck:jni \
 "-agentlib:native-image-agent=config-output-dir=$work/config" \
 "-Djava.library.path=$work/lib" -cp "$work/classes" "$entry" | tee "$work/jvm.log"
grep -Fx "$receipt" "$work/jvm.log"
test -n "$(find "$work/config" -type f -name '*.json' -print -quit)"
timeout --kill-after=10s 900s "$NATIVE_IMAGE" --no-fallback \
 --initialize-at-run-time=dev.oreslang.workflow.NativeWorkflowStore \
 "-H:ConfigurationFileDirectories=$work/config" -cp "$work/classes" \
 -o "$work/budget-native" "$entry"
test -x "$work/budget-native"
file "$work/budget-native" | tee "$work/file"
grep -F 'ELF ' "$work/file"
env -u JAVA_HOME -u CLASSPATH PATH=/usr/bin:/bin timeout --kill-after=5s 90s \
 "$work/budget-native" "-Djava.library.path=$work/lib" | tee "$work/native.log"
grep -Fx "$receipt" "$work/native.log"
echo 'NATIVE_IMAGE_JNI_BUDGET_PASS host_only=1 no_fallback=1'
