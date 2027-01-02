#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
: "${JAVA_HOME:?Set JAVA_HOME}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/classes" "$work/lib"
"$JAVA_HOME/bin/javac" -d "$work/classes" bridge/java/dev/oreslang/workflow/NativeWorkflowStore.java tests/java/dev/oreslang/workflow/BudgetHandoff.java
g++ -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -shared -Inative -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" native/workflow_sqlite.cpp bridge/jni/workflow_jni.cpp -lsqlite3 -pthread -o "$work/lib/libores_workflow_jni.so"
g++ -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -shared -Inative native/workflow_sqlite.cpp -lsqlite3 -pthread -o "$work/lib/libatto_workflow.so"
dotnet publish bridge/dotnet/BudgetBridge.csproj -c Release -r linux-x64 -p:PublishAot=true -p:SelfContained=true -o "$work/app"
file "$work/app/BudgetBridge" | grep -F ELF
test "$(find "$work/app" -name '*.dll' | wc -l)" = 0
rustc --edition=2021 -D warnings tests/cross-runtime-budget-handoff.rs -o "$work/handoff"
HANDOFF_TEMP="$work" LD_LIBRARY_PATH="$work/lib" "$work/handoff" "$JAVA_HOME/bin/java" "$work/lib" "$work/classes" "$work/app/BudgetBridge"
