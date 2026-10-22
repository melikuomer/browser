#!/usr/bin/env python3
# Mach-O helpers for building the macOS skin on Linux, where Apple's lipo, otool, codesign and
# ditto do not exist. Three jobs, each called once from scripts/build-macos.sh:
#
#   lipo OUTPUT THIN...       join thin Mach-O executables into one universal (fat) file
#   check FILE [--require-signature-for arm64]
#                             print what a Mac would look at before running the file (header,
#                             load commands, dylibs, minimum OS, entry point) and verify the
#                             embedded code signature by re-hashing every page; exit 1 on any
#                             mismatch or when a required signature is missing
#   zip OUTPUT DIRECTORY FILE...
#                             a zip with Unix modes (the executable bit survives Archive
#                             Utility) and fixed timestamps, so the same inputs give the same
#                             bytes
#
# Formats: <mach-o/loader.h>, <mach-o/fat.h> and the code signing blobs as Apple's open-source
# cctools / xnu (osfmk/kern/cs_blobs.h) define them. Mach-O headers are little-endian on both
# arm64 and x86_64; fat headers and every code signing structure are big-endian.

import hashlib
import os
import plistlib
import struct
import sys
import zipfile

MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
CPU_TYPES = {0x01000007: "x86_64", 0x0100000C: "arm64"}
FILE_TYPES = {2: "MH_EXECUTE", 6: "MH_DYLIB", 8: "MH_BUNDLE"}
HEADER_FLAGS = {0x1: "NOUNDEFS", 0x4: "DYLDLINK", 0x80: "TWOLEVEL", 0x100000: "NO_REEXPORTED_DYLIBS",
                0x200000: "PIE"}
PLATFORMS = {1: "macos", 2: "ios", 6: "maccatalyst"}

LC_REQ_DYLD = 0x80000000
LC_SEGMENT_64 = 0x19
LC_LOAD_DYLIB = 0x0C
LC_LOAD_WEAK_DYLIB = 0x18 | LC_REQ_DYLD
LC_LOAD_DYLINKER = 0x0E
LC_CODE_SIGNATURE = 0x1D
LC_MAIN = 0x28 | LC_REQ_DYLD
LC_BUILD_VERSION = 0x32
LC_DYLD_CHAINED_FIXUPS = 0x34 | LC_REQ_DYLD
LC_DYLD_INFO_ONLY = 0x22 | LC_REQ_DYLD
LC_RPATH = 0x1C | LC_REQ_DYLD

CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSMAGIC_REQUIREMENTS = 0xFADE0C01
CSMAGIC_BLOBWRAPPER = 0xFADE0B01
CODE_DIRECTORY_FLAGS = {0x2: "adhoc", 0x10000: "runtime", 0x20000: "linker-signed"}
HASH_TYPES = {1: ("sha1", 20), 2: ("sha256", 32), 3: ("sha256-truncated", 20), 4: ("sha384", 48)}
SPECIAL_SLOTS = {1: "Info.plist", 2: "requirements", 3: "CodeResources", 4: "application", 5: "entitlements",
                 7: "DER entitlements"}


def version_text(packed):
    return f"{packed >> 16}.{(packed >> 8) & 0xFF}.{packed & 0xFF}"


def flag_names(value, names):
    found = [name for bit, name in names.items() if value & bit]
    rest = value & ~sum(names)
    if rest:
        found.append(hex(rest))
    return "|".join(found) if found else "0"


def slices(data):
    """(cpu name, offset, size) for each architecture in a thin or fat file."""
    if len(data) >= 8 and struct.unpack_from(">I", data, 0)[0] == FAT_MAGIC:
        count = struct.unpack_from(">I", data, 4)[0]
        result = []
        for index in range(count):
            cpu_type, _, offset, size, _ = struct.unpack_from(">iiIII", data, 8 + index * 20)
            result.append((CPU_TYPES.get(cpu_type & 0xFFFFFFFF, hex(cpu_type)), offset, size))
        return result
    cpu_type = struct.unpack_from("<I", data, 4)[0]
    return [(CPU_TYPES.get(cpu_type, hex(cpu_type)), 0, len(data))]


def verify_signature(image, data_offset, data_size, lines):
    """Checks the embedded signature of one slice (`image` = the slice's bytes). Returns a list of
    problems; an empty list means every hash the CodeDirectory claims matches the bytes."""
    problems = []
    blob = image[data_offset:data_offset + data_size]
    magic, length, count = struct.unpack_from(">III", blob, 0)
    if magic != CSMAGIC_EMBEDDED_SIGNATURE:
        return [f"signature superblob magic {magic:#x}, expected {CSMAGIC_EMBEDDED_SIGNATURE:#x}"]
    lines.append(f"    superblob: {length} bytes, {count} blobs")
    blobs = {}
    for index in range(count):
        slot, offset = struct.unpack_from(">II", blob, 12 + index * 8)
        blob_magic, blob_length = struct.unpack_from(">II", blob, offset)
        blobs[slot] = (offset, blob_magic, blob_length)
        lines.append(f"    blob slot {slot:#x}: magic {blob_magic:#x}, {blob_length} bytes")
    if 0 not in blobs or blobs[0][1] != CSMAGIC_CODEDIRECTORY:
        return problems + ["no CodeDirectory in slot 0"]
    base = blobs[0][0]
    (cd_magic, cd_length, version, flags, hash_offset, identifier_offset, special_slots, code_slots, code_limit,
     hash_size, hash_type, platform, page_shift) = struct.unpack_from(">IIIIIIIIIBBBB", blob, base)
    identifier = blob[base + identifier_offset:blob.index(b"\0", base + identifier_offset)].decode()
    hash_name, expected_size = HASH_TYPES.get(hash_type, (f"unknown {hash_type}", 0))
    page_size = 1 << page_shift if page_shift else 0
    lines.append(f"    CodeDirectory: version {version:#x}, flags {flag_names(flags, CODE_DIRECTORY_FLAGS)}, "
                 f"identifier '{identifier}', {hash_name}, page {page_size} B, {code_slots} code slots, "
                 f"{special_slots} special slots, codeLimit {code_limit}, platform {platform}")
    team = ""
    if version >= 0x20200:
        team_offset = struct.unpack_from(">I", blob, base + 48)[0]
        if team_offset:
            team = blob[base + team_offset:blob.index(b"\0", base + team_offset)].decode()
    lines.append(f"    team id: {team or '(none: ad-hoc)'}; CMS signature blob: "
                 f"{'present' if 0x10000 in blobs else 'absent'}")
    if version >= 0x20400:
        exec_base, exec_limit, exec_flags = struct.unpack_from(">QQQ", blob, base + 64)
        lines.append(f"    exec segment: base {exec_base}, limit {exec_limit}, flags {exec_flags:#x}"
                     f"{' (main binary)' if exec_flags & 1 else ''}")
    if hash_size != expected_size:
        problems.append(f"hash size {hash_size} for {hash_name}")
    if code_limit != data_offset:
        problems.append(f"codeLimit {code_limit} != signature offset {data_offset}: bytes outside the hashes")
    if page_size == 0:
        problems.append("page size 0 (one hash for the whole file) is not what linkers emit")
        return problems
    expected_slots = (code_limit + page_size - 1) // page_size
    if code_slots != expected_slots:
        problems.append(f"{code_slots} code slots, {expected_slots} pages below codeLimit")
    algorithm = hash_name.split("-")[0]
    mismatches = 0
    for slot in range(code_slots):
        page = image[slot * page_size:min((slot + 1) * page_size, code_limit)]
        digest = hashlib.new(algorithm, page).digest()[:hash_size]
        stored = blob[base + hash_offset + slot * hash_size:base + hash_offset + (slot + 1) * hash_size]
        if digest != stored:
            mismatches += 1
    lines.append(f"    page hashes: {code_slots - mismatches}/{code_slots} match")
    if mismatches:
        problems.append(f"{mismatches} page hashes differ")
    for slot in range(1, special_slots + 1):
        stored = blob[base + hash_offset - slot * hash_size:base + hash_offset - (slot - 1) * hash_size]
        name = SPECIAL_SLOTS.get(slot, f"slot -{slot}")
        if stored == b"\0" * hash_size:
            lines.append(f"    special slot -{slot} ({name}): empty (not bound)")
            continue
        if slot == 2 and 2 in blobs:
            offset, _, blob_length = blobs[2]
            digest = hashlib.new(algorithm, blob[offset:offset + blob_length]).digest()[:hash_size]
            same = digest == stored
            lines.append(f"    special slot -2 (requirements): {'matches' if same else 'DIFFERS from'} the blob")
            if not same:
                problems.append("requirements hash differs")
        else:
            lines.append(f"    special slot -{slot} ({name}): bound to {stored.hex()[:16]}..., not checkable here")
    return problems


def check_slice(image, name, require_signature, lines):
    problems = []
    magic, cpu_type, _, file_type, command_count, _, flags, _ = struct.unpack_from("<IiiIIIII", image, 0)
    if magic != MH_MAGIC_64:
        return [f"{name}: magic {magic:#x}, not a 64-bit Mach-O"]
    lines.append(f"  {name}: {FILE_TYPES.get(file_type, hex(file_type))}, flags {flag_names(flags, HEADER_FLAGS)}, "
                 f"{command_count} load commands, {len(image)} bytes")
    offset = 32
    signature = None
    seen = set()
    for _ in range(command_count):
        command, size = struct.unpack_from("<II", image, offset)
        seen.add(command)
        if command == LC_SEGMENT_64:
            segment = image[offset + 8:offset + 24].rstrip(b"\0").decode()
            vm_address, vm_size, file_offset, file_size, _, protection = struct.unpack_from("<QQQQii", image,
                                                                                           offset + 24)
            lines.append(f"    segment {segment:<12} vm {vm_address:#x}+{vm_size:#x} file {file_offset}+{file_size} "
                         f"prot {protection}")
        elif command in (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, LC_LOAD_DYLINKER, LC_RPATH):
            name_offset = struct.unpack_from("<I", image, offset + 8)[0]
            text = image[offset + name_offset:offset + size].split(b"\0")[0].decode()
            kind = {LC_LOAD_DYLIB: "dylib", LC_LOAD_WEAK_DYLIB: "weak dylib", LC_LOAD_DYLINKER: "dylinker",
                    LC_RPATH: "rpath"}[command]
            lines.append(f"    {kind}: {text}")
        elif command == LC_BUILD_VERSION:
            platform, minimum, sdk = struct.unpack_from("<III", image, offset + 8)
            lines.append(f"    build version: platform {PLATFORMS.get(platform, platform)}, minos "
                         f"{version_text(minimum)}, sdk {version_text(sdk)}")
        elif command == LC_MAIN:
            entry, stack = struct.unpack_from("<QQ", image, offset + 8)
            lines.append(f"    entry point: offset {entry:#x}, stack size {stack}")
        elif command == LC_CODE_SIGNATURE:
            signature = struct.unpack_from("<II", image, offset + 8)
            lines.append(f"    code signature: offset {signature[0]}, {signature[1]} bytes")
        offset += size
    binding = "chained fixups" if LC_DYLD_CHAINED_FIXUPS in seen else (
        "dyld info (classic binding)" if LC_DYLD_INFO_ONLY in seen else "unknown")
    lines.append(f"    binding: {binding}")
    if LC_MAIN not in seen:
        problems.append(f"{name}: no LC_MAIN")
    if LC_BUILD_VERSION not in seen:
        problems.append(f"{name}: no LC_BUILD_VERSION")
    if signature is None:
        lines.append("    signature: none")
        if name in require_signature:
            problems.append(f"{name}: no code signature, and this architecture requires one")
        return problems
    if signature[0] + signature[1] > len(image):
        return problems + [f"{name}: signature runs past the end of the slice"]
    problems += [f"{name}: {problem}" for problem in verify_signature(image, signature[0], signature[1], lines)]
    return problems


def command_check(arguments):
    path = arguments[0]
    require = set()
    if "--require-signature-for" in arguments:
        require = set(arguments[arguments.index("--require-signature-for") + 1].split(","))
    data = open(path, "rb").read()
    lines = [f"{path}: {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}"]
    architectures = slices(data)
    if len(architectures) > 1 or architectures[0][1] != 0:
        lines.append("  universal: " + ", ".join(f"{cpu} at {offset} ({size} B)" for cpu, offset, size in architectures))
    problems = []
    for cpu, offset, size in architectures:
        problems += check_slice(data[offset:offset + size], cpu, require, lines)
    lines += [f"  PROBLEM {problem}" for problem in problems]
    lines.append(f"  verdict: {'ok' if not problems else 'FAILED'}")
    print("\n".join(lines))
    return 1 if problems else 0


def command_lipo(arguments):
    output = arguments[0]
    inputs = [open(path, "rb").read() for path in arguments[1:]]
    alignment = 14  # 16 KB, the arm64 page; Apple's lipo uses it for arm64 slices
    header = struct.pack(">II", FAT_MAGIC, len(inputs))
    entries = b""
    body = b""
    offset = (len(header) + 20 * len(inputs) + (1 << alignment) - 1) & ~((1 << alignment) - 1)
    first_offset = offset
    for image in inputs:
        _, cpu_type, cpu_subtype = struct.unpack_from("<Iii", image, 0)
        if CPU_TYPES.get(cpu_type & 0xFFFFFFFF) is None:
            sys.exit(f"lipo: unknown cpu type {cpu_type:#x}")
        # The high byte of cpusubtype holds capability bits (e.g. pointer authentication on arm64e);
        # the fat entry carries the subtype as the slice declares it.
        entries += struct.pack(">iiIII", cpu_type, cpu_subtype, offset, len(image), alignment)
        padding = (offset - first_offset) - len(body)
        body += b"\0" * padding + image
        offset = (first_offset + len(body) + (1 << alignment) - 1) & ~((1 << alignment) - 1)
    data = header + entries
    data += b"\0" * (first_offset - len(data)) + body
    with open(output, "wb") as file:
        file.write(data)
    os.chmod(output, 0o755)
    print(f"{output}: universal, {len(inputs)} slices, {len(data)} bytes")
    return 0


def command_zip(arguments):
    output, directory = arguments[0], arguments[1]
    extras = arguments[2:]
    # 1980-01-01 is the earliest DOS timestamp: fixed so rebuilding the same inputs is byte-identical.
    stamp = (1980, 1, 1, 0, 0, 0)
    parent = os.path.dirname(os.path.abspath(directory))
    entries = []
    for root, folders, files in os.walk(directory):
        folders.sort()
        entries.append(os.path.relpath(root, parent) + "/")
        for name in sorted(files):
            entries.append(os.path.relpath(os.path.join(root, name), parent))
    with zipfile.ZipFile(output, "w") as archive:
        for entry in entries:
            source = os.path.join(parent, entry)
            info = zipfile.ZipInfo(entry, stamp)
            info.create_system = 3  # Unix: Archive Utility and unzip honour the mode bits below
            if entry.endswith("/"):
                info.external_attr = (0o40755 << 16) | 0x10
                archive.writestr(info, b"")
                continue
            mode = 0o100755 if os.access(source, os.X_OK) else 0o100644
            info.external_attr = mode << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, open(source, "rb").read())
        for extra in extras:
            info = zipfile.ZipInfo(os.path.basename(extra), stamp)
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, open(extra, "rb").read())
    with zipfile.ZipFile(output) as archive:
        for info in archive.infolist():
            print(f"  {info.external_attr >> 16:o} {info.file_size:>9} {info.filename}")
        if archive.testzip() is not None:
            sys.exit("zip: CRC check failed")
    data = open(output, "rb").read()
    print(f"{output}: {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}")
    return 0


def command_plist(arguments):
    """Info.plist parses, and CFBundleExecutable names a file next to it in Contents/MacOS."""
    path = arguments[0]
    with open(path, "rb") as file:
        info = plistlib.load(file)
    executable = os.path.join(os.path.dirname(path), "MacOS", info["CFBundleExecutable"])
    print(f"{path}: {len(info)} keys, CFBundleIdentifier {info['CFBundleIdentifier']}, "
          f"LSMinimumSystemVersion {info.get('LSMinimumSystemVersion')}, executable {executable}")
    if not os.access(executable, os.X_OK):
        sys.exit(f"plist: {executable} missing or not executable")
    return 0


if __name__ == "__main__":
    commands = {"check": command_check, "lipo": command_lipo, "zip": command_zip, "plist": command_plist}
    if len(sys.argv) < 3 or sys.argv[1] not in commands:
        sys.exit(f"usage: {sys.argv[0]} check|lipo|zip|plist ...")
    sys.exit(commands[sys.argv[1]](sys.argv[2:]))
