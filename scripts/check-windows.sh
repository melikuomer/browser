#!/usr/bin/env bash
# Static checks on a Windows build (#68, media #101), standing in for a run until Wine (or a Windows
# machine) is at hand: what the exe is, what it needs from the system, what it carries.
# Prints "CHECK ok|FAIL <name>" per check and ends with "checks passed N failed N".
#   scripts/check-windows.sh [out/browser-<label>.exe]
set -uo pipefail
# grep -q reads a here-string, never a pipe: under pipefail an early grep -q exit can SIGPIPE the
# writer and fail a check that matched (m42's arm64 media imports failed once that way, #96).
ROOT=$(cd "$(dirname "$0")/.." && pwd)
EXE=${1:-$ROOT/out/browser-dev.exe}
READOBJ=$HOME/tools/android-sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readobj
passed=0
failed=0
result() {
    if [ "$1" = 0 ]; then
        passed=$((passed + 1)); echo "CHECK ok   $2"
    else
        failed=$((failed + 1)); echo "CHECK FAIL $2"
    fi
}
echo "exe: $EXE ($(stat -c %s "$EXE") bytes, sha256 $(sha256sum "$EXE" | cut -d' ' -f1))"
headers=$(timeout 60 "$READOBJ" --file-headers "$EXE")
echo "$headers" | grep -E 'Machine:|Subsystem:|MajorOperatingSystemVersion|MajorSubsystemVersion' | sed 's/^ */  /'
grep -q 'Machine: IMAGE_FILE_MACHINE_AMD64' <<< "$headers"
result $? "x86-64 (AMD64) image"
grep -q 'Subsystem: IMAGE_SUBSYSTEM_WINDOWS_GUI' <<< "$headers"
result $? "GUI subsystem (no console window)"
# Only what every Windows 10 has: the system DLLs and the Universal CRT's api sets. Anything
# else would be a DLL to ship beside the exe.
imports=$(timeout 60 "$READOBJ" --coff-imports "$EXE" | awk '/^  Name: / {print $2}' | sort -u)
echo "imports: $(echo $imports)"
# shell32 (#134): ShellExecuteW runs explorer /select for about:downloads' "show in folder". It ships
# with every desktop Windows, N editions included, so it cannot stop the exe from starting.
unexpected=$(echo "$imports" | grep -viE '^(kernel32|user32|gdi32|winhttp|bcrypt|ole32|avrt|shell32)\.dll$|^api-ms-win-crt-[a-z]+-l1-1-0\.dll$' || true)
[ -z "$unexpected" ]
result $? "imports only system DLLs and the UCRT${unexpected:+ (unexpected: $(echo $unexpected))}"
# Media (#101). Media Foundation is looked up at the first media question, never imported: Windows
# N/KN ships without mfplat.dll (Media Feature Pack), and an import would stop the whole exe from
# starting there. So: no mfplat/mf/mfreadwrite import, but the DLL's name (UTF-16, for
# LoadLibraryExW) and the functions GetProcAddress asks for are in the file. COM (ole32) and MMCSS
# (avrt) are on every Windows and are imported; the WASAPI and MF GUIDs are defined in the exe
# (initguid.h), so nothing links mfuuid.
coff_imports=$(timeout 60 "$READOBJ" --coff-imports "$EXE")
media_imported=$(echo "$imports" | grep -iE '^(mfplat|mf|mfreadwrite|mfcore)\.dll$' || true)
wide_names=$(strings -e l "$EXE")
narrow_names=$(strings "$EXE")
missing_names=""
for name in MFStartup MFShutdown MFTEnumEx MFCreateMediaType MFCreateSample MFCreateMemoryBuffer; do
    grep -qx "$name" <<< "$narrow_names" || missing_names="$missing_names $name"
done
[ -z "$media_imported" ] && grep -qx 'mfplat.dll' <<< "$wide_names" && [ -z "$missing_names" ]
result $? "Media Foundation loaded at first use: not imported${media_imported:+ (imported: $media_imported)}, mfplat.dll and its functions named${missing_names:+ (missing:$missing_names)}"
missing_symbols=""
for symbol in CoInitializeEx CoCreateInstance CoTaskMemFree AvSetMmThreadCharacteristicsW AvRevertMmThreadCharacteristics; do
    grep -q "Symbol: $symbol " <<< "$coff_imports" || missing_symbols="$missing_symbols $symbol"
done
[ -z "$missing_symbols" ]
result $? "COM and MMCSS imported for WASAPI (ole32, avrt)${missing_symbols:+ (missing:$missing_symbols)}"
resources=$(timeout 60 "$READOBJ" --coff-resources "$EXE")
grep -q 'Type: MANIFEST (ID 24)' <<< "$resources"
result $? "manifest resource embedded"
manifest_bytes=$(echo "$resources" | awk '/Type: MANIFEST/ {found = 1} found && /DataSize:/ {print $2; exit}')
[ "${manifest_bytes:-0}" -gt 0 ]
result $? "manifest has bytes (${manifest_bytes:-0})"
# The prelude and every module the core lists are embedded (the exe has nothing beside it).
modules=$(sed -n '/browser_prelude_modules\[BROWSER_PRELUDE_MODULE_COUNT\] = {/,/};/p' "$ROOT/src/c/browser.c" | grep -o '"[a-z]*"' | tr -d '"')
missing=""
for module in prelude $modules; do
    grep -q "{\"$module\", file_" "$ROOT/out/windows/embedded_js.c" || missing="$missing $module"
done
echo "modules listed: $(echo $modules | wc -w); missing from the embedded JS:${missing:- none}"
[ -n "$modules" ] && [ -z "$missing" ]
result $? "prelude and modules embedded"
echo "checks passed $passed failed $failed"
[ "$failed" = 0 ]
