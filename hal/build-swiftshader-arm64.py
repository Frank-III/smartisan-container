#!/usr/bin/env python3
"""
Standalone NDK27 + Ninja cross-builder for ARM64 Android SwiftShader Vulkan HAL (vulkan.pastel.so).
Reads the exact file lists from lineage/external/swiftshader/**/Android.bp so zero edits to
smartisan-port are needed and zero Soong memory overhead is incurred.
"""
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
LINEAGE = os.environ["LINEAGE_DIR"]
SS = os.path.join(LINEAGE, "external/swiftshader")
ARM64_GSI = os.environ.get(
    "ARM64_GSI",
    os.path.join(LINEAGE, "out/target/product/generic_arm64"),
)
SDK = os.environ["ANDROID_HOME"]
NDK = os.environ.get("ANDROID_NDK_ROOT", os.path.join(SDK, "ndk/27.2.12479018"))
BIN = os.path.join(NDK, "toolchains/llvm/prebuilt/linux-x86_64/bin")
CC = os.path.join(BIN, "aarch64-linux-android35-clang")
CXX = os.path.join(BIN, "aarch64-linux-android35-clang++")
AR = os.path.join(BIN, "llvm-ar")

BUILD_DIR = os.path.join(ROOT, "build/swiftshader-arm64")
OUT_SO = os.path.join(ROOT, "build/hal-arm64-v8a/vulkan.pastel.so")
SYSROOT_LIB = os.path.join(ARM64_GSI, "system/lib64")
BIONIC_LIB = os.path.join(ARM64_GSI, "apex/com.android.runtime/lib64/bionic")
SOONG_SS = os.path.join(LINEAGE, "out/soong/.intermediates/external/swiftshader")

GEN_COMMIT = os.path.join(SOONG_SS, "src/commit_header/gen")
GEN_SPV_GRAMMAR = os.path.join(SOONG_SS, "third_party/SPIRV-Tools/swiftshader_spvtools_generate_grammar_tables/gen")
GEN_SPV_REG = os.path.join(SOONG_SS, "third_party/SPIRV-Tools/swiftshader_spvtools_generate_registry_tables/gen")
GEN_SPV_VER = os.path.join(SOONG_SS, "third_party/SPIRV-Tools/swiftshader_spvtools_update_build_version/gen")


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def extract_block(text: str, marker_regex: str) -> str:
    m = re.search(marker_regex, text)
    if not m:
        raise RuntimeError(f"Could not find block matching {marker_regex}")
    start = text.find("{", m.start())
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1 : i]
    raise RuntimeError(f"Unbalanced braces for {marker_regex}")


def extract_top_level_list(block: str, field: str) -> list[str]:
    """Extract string elements of a top-level `field: [ ... ]` inside `block` (depth 0)."""
    depth = 0
    i = 0
    n = len(block)
    out = []
    pat = re.compile(rf"\b{re.escape(field)}\s*:\s*\[")
    while i < n:
        c = block[i]
        if c == "{":
            depth += 1
            i += 1
        elif c == "}":
            depth -= 1
            i += 1
        elif depth == 0:
            m = pat.match(block, i)
            if m:
                j = m.end()
                end = block.find("]", j)
                out.extend(re.findall(r'"([^"]+)"', block[j:end]))
                i = end + 1
            else:
                i += 1
        else:
            i += 1
    return out


def expand_srcs(base_dir: str, rels: list[str]) -> list[str]:
    res = []
    for r in rels:
        p = os.path.join(base_dir, r)
        if "*" in r:
            res.extend(sorted(glob.glob(p)))
        else:
            res.append(p)
    return res


def parse_llvm16_srcs() -> list[str]:
    bp_dir = os.path.join(SS, "third_party/llvm-16.0")
    txt = strip_comments(open(os.path.join(bp_dir, "Android.bp")).read())
    blk = extract_block(txt, r'cc_defaults\s*\{\s*name:\s*"libLLVM16_swiftshader_defaults"')
    srcs = extract_top_level_list(blk, "srcs")
    # Also check arch.arm64.srcs and target.android.srcs
    arch_blk = extract_block(blk, r"\barch\s*:\s*\{")
    arm64_blk = extract_block(arch_blk, r"\barm64\s*:\s*\{")
    srcs.extend(extract_top_level_list(arm64_blk, "srcs"))
    if re.search(r"\btarget\s*:\s*\{", blk):
        tgt_blk = extract_block(blk, r"\btarget\s*:\s*\{")
        if re.search(r"\bandroid\s*:\s*\{", tgt_blk):
            and_blk = extract_block(tgt_blk, r"\bandroid\s*:\s*\{")
            srcs.extend(extract_top_level_list(and_blk, "srcs"))
    return expand_srcs(bp_dir, srcs)


def parse_spirv_srcs() -> list[str]:
    bp_dir = os.path.join(SS, "third_party/SPIRV-Tools")
    txt = strip_comments(open(os.path.join(bp_dir, "Android.bp")).read())
    blk = extract_block(txt, r'cc_library_static\s*\{\s*name:\s*"swiftshader_spirv-tools"')
    return expand_srcs(bp_dir, extract_top_level_list(blk, "srcs"))


def parse_marl_srcs() -> list[str]:
    bp_dir = os.path.join(SS, "third_party/marl")
    return expand_srcs(
        bp_dir,
        [
            "src/debug.cpp",
            "src/memory.cpp",
            "src/scheduler.cpp",
            "src/thread.cpp",
            "src/trace.cpp",
            "src/osfiber_aarch64.c",
            "src/osfiber_asm_aarch64.S",
        ],
    )


def parse_astc_srcs() -> list[str]:
    bp_dir = os.path.join(SS, "third_party/astc-encoder")
    return expand_srcs(bp_dir, ["Source/*.cpp"])


def parse_reactor_srcs() -> list[str]:
    bp_dir = os.path.join(SS, "src")
    return expand_srcs(
        bp_dir,
        [
            "Reactor/Assert.cpp",
            "Reactor/CPUID.cpp",
            "Reactor/Debug.cpp",
            "Reactor/ExecutableMemory.cpp",
            "Reactor/LLVMJIT.cpp",
            "Reactor/LLVMReactor.cpp",
            "Reactor/Pragma.cpp",
            "Reactor/Reactor.cpp",
            "Reactor/SIMD.cpp",
        ],
    )


def parse_vk_srcs() -> list[str]:
    bp_dir = os.path.join(SS, "src")
    txt = strip_comments(open(os.path.join(bp_dir, "Android.bp")).read())
    blk = extract_block(txt, r'cc_defaults\s*\{\s*name:\s*"libvk_swiftshader_common_defaults"')
    srcs = extract_top_level_list(blk, "srcs")
    srcs.append("Vulkan/VkDeviceMemoryExternalAndroid.cpp")
    srcs.append("System/Debug.cpp")
    return expand_srcs(bp_dir, srcs)


def main():
    os.makedirs(BUILD_DIR, exist_ok=True)
    os.makedirs(os.path.dirname(OUT_SO), exist_ok=True)

    llvm_dir = os.path.join(SS, "third_party/llvm-16.0")
    spv_dir = os.path.join(SS, "third_party/SPIRV-Tools")
    marl_dir = os.path.join(SS, "third_party/marl")
    astc_dir = os.path.join(SS, "third_party/astc-encoder")

    common_flags = (
        "--target=aarch64-linux-android37 -Os -fPIC -fomit-frame-pointer "
        "-ffunction-sections -fdata-sections -DNDEBUG "
        "-D_GNU_SOURCE -D__STDC_LIMIT_MACROS -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS "
        "-Wno-unused-parameter -Wno-implicit-fallthrough -Wno-missing-field-initializers "
        "-Wno-deprecated-declarations -Wno-unused-local-typedef"
    )

    llvm_incs = " ".join(
        f"-I{os.path.join(llvm_dir, d)}"
        for d in [
            "configs/android/include",
            "configs/common/include",
            "llvm/include",
            ".",
            "llvm/lib/Target/AArch64",
            "llvm/lib/Target/X86",
            "llvm/lib/Target/ARM",
            "llvm/lib/Target/RISCV",
            "configs/common/lib/Target/AArch64",
            "configs/common/lib/Target/ARM",
            "configs/common/lib/Target/X86",
            "configs/common/lib/Target/RISCV",
            "configs/common/lib/ExecutionEngine/JITLink",
        ]
    )
    llvm_flags = (
        f"{common_flags} -std=c++20 -fno-exceptions -fno-rtti {llvm_incs} "
        "-Wno-ignored-qualifiers -Wno-nontrivial-memcall -Wno-unreachable-code-loop-increment "
        "-Wno-unused-variable -Wno-unnecessary-virtual-specifier "
        "-DBLAKE3_NO_AVX512 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_SSE2 -DBLAKE3_USE_NEON=0 -Ui386"
    )
    llvm_c_flags = (
        f"{common_flags} {llvm_incs} "
        "-DBLAKE3_NO_AVX512 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_SSE2 -DBLAKE3_USE_NEON=0 -Ui386"
    )

    spv_incs = " ".join(
        f"-I{p}"
        for p in [
            spv_dir,
            os.path.join(spv_dir, "include"),
            os.path.join(spv_dir, "source"),
            os.path.join(SS, "third_party/SPIRV-Headers/include"),
            os.path.join(SS, "third_party/SPIRV-Headers/include/spirv/unified1"),
            GEN_SPV_GRAMMAR,
            GEN_SPV_REG,
            GEN_SPV_VER,
        ]
    )
    spv_flags = f"{common_flags} -std=c++17 -fno-exceptions -fno-rtti {spv_incs}"

    marl_incs = f"-I{os.path.join(marl_dir, 'include')} -I{os.path.join(marl_dir, 'src')}"
    marl_cxx_flags = f"{common_flags} -std=c++17 -fno-exceptions -fno-rtti {marl_incs}"
    marl_c_flags = f"{common_flags} {marl_incs}"

    astc_flags = (
        f"{common_flags} -std=c++17 -fno-exceptions -fno-rtti -DLOG_TAG=\\\"swiftshader\\\" "
        f"-I{os.path.join(astc_dir, 'Source')} -I{os.path.join(SS, 'src')}"
    )

    reactor_flags = (
        f"{common_flags} -std=c++20 -fno-exceptions -fno-rtti "
        "-DREACTOR_ANONYMOUS_MMAP_NAME=swiftshader_jit -Wno-unnecessary-virtual-specifier "
        f"-I{os.path.join(SS, 'include')} -I{os.path.join(SS, 'src')} "
        f"-I{os.path.join(LINEAGE, 'system/core/libcutils/include')} "
        f"{llvm_incs}"
    )

    vk_incs = " ".join(
        f"-I{p}"
        for p in [
            os.path.join(SS, "src"),
            os.path.join(SS, "src/Vulkan"),
            os.path.join(SS, "include"),
            os.path.join(SS, "third_party/SPIRV-Headers/include"),
            os.path.join(spv_dir, "include"),
            os.path.join(marl_dir, "include"),
            os.path.join(astc_dir, "Source"),
            GEN_COMMIT,
            os.path.join(LINEAGE, "frameworks/native/vulkan/include"),
            os.path.join(LINEAGE, "frameworks/native/libs/nativewindow/include"),
            os.path.join(LINEAGE, "frameworks/native/libs/arect/include"),
            os.path.join(LINEAGE, "hardware/libhardware/include"),
            os.path.join(LINEAGE, "system/core/libsync/include"),
            os.path.join(LINEAGE, "system/core/libcutils/include"),
            os.path.join(LINEAGE, "system/core/libsystem/include"),
        ]
    )
    vk_flags = (
        f"{common_flags} -std=c++20 -fno-exceptions -fno-rtti "
        "-DVK_EXPORT= -DVK_USE_PLATFORM_ANDROID_KHR -DLOG_TAG=\\\"swiftshader\\\" "
        "-DSWIFTSHADER_ENABLE_ASTC -DSWIFTSHADER_DEVICE_MEMORY_REPORT "
        "-DSWIFTSHADER_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER "
        "-Wno-sign-promo -Wno-non-virtual-dtor "
        f"{vk_incs}"
    )

    groups = [
        ("llvm", parse_llvm16_srcs(), llvm_flags, llvm_c_flags),
        ("spv", parse_spirv_srcs(), spv_flags, spv_flags),
        ("marl", parse_marl_srcs(), marl_cxx_flags, marl_c_flags),
        ("astc", parse_astc_srcs(), astc_flags, astc_flags),
        ("reactor", parse_reactor_srcs(), reactor_flags, reactor_flags),
        ("vk", parse_vk_srcs(), vk_flags, vk_flags),
    ]

    ninja_lines = [
        f"cc = {CC}",
        f"cxx = {CXX}",
        f"ar = {AR}",
        "",
        "rule cxx",
        "  command = $cxx $flags -MMD -MF $out.d -c $in -o $out",
        "  depfile = $out.d",
        "  deps = gcc",
        "  description = CXX $out",
        "",
        "rule cc",
        "  command = $cc $flags -MMD -MF $out.d -c $in -o $out",
        "  depfile = $out.d",
        "  deps = gcc",
        "  description = CC $out",
        "",
        "rule ar",
        "  command = rm -f $out && $ar crs $out @$out.rsp",
        "  rspfile = $out.rsp",
        "  rspfile_content = $in",
        "  description = AR $out",
        "",
        "rule link_so",
        f"  command = $cxx -shared -Wl,-Bsymbolic -Wl,--gc-sections "
        f"-Wl,--version-script={os.path.join(SS, 'src/Vulkan/android_vk_swiftshader.lds')} "
        f"-L{SYSROOT_LIB} -Wl,-rpath-link,{SYSROOT_LIB} -Wl,-rpath-link,{BIONIC_LIB} "
        f"@$out.rsp -lnativewindow -lhardware -lsync -llog -static-libstdc++ -o $out",
        "  rspfile = $out.rsp",
        "  rspfile_content = $in",
        "  description = LINK $out",
        "",
    ]

    archives = []
    vk_objs = []
    total_files = 0
    for grp, srcs, cxxf, cf in groups:
        grp_objs = []
        for s in srcs:
            if not os.path.exists(s):
                raise FileNotFoundError(f"Missing source file ({grp}): {s}")
            total_files += 1
            rel = os.path.relpath(s, SS)
            obj = os.path.join(BUILD_DIR, "obj", grp, rel + ".o")
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            is_c = s.endswith((".c", ".S"))
            rule = "cc" if is_c else "cxx"
            fl = cf if is_c else cxxf
            ninja_lines.append(f"build {obj}: {rule} {s}")
            ninja_lines.append(f"  flags = {fl}")
            grp_objs.append(obj)
        if grp == "vk":
            vk_objs = grp_objs
        else:
            a_path = os.path.join(BUILD_DIR, f"lib{grp}.a")
            ninja_lines.append(f"build {a_path}: ar {' '.join(grp_objs)}")
            archives.append(a_path)

    # Link vk objects + static archives (order matters for static archives: reactor -> llvm, vk -> spv/marl/astc/reactor/llvm)
    ordered_libs = [
        os.path.join(BUILD_DIR, "libreactor.a"),
        os.path.join(BUILD_DIR, "libllvm.a"),
        os.path.join(BUILD_DIR, "libspv.a"),
        os.path.join(BUILD_DIR, "libmarl.a"),
        os.path.join(BUILD_DIR, "libastc.a"),
    ]
    ninja_lines.append(f"build {OUT_SO}: link_so {' '.join(vk_objs + ordered_libs)}")
    ninja_lines.append(f"default {OUT_SO}")

    ninja_path = os.path.join(BUILD_DIR, "build.ninja")
    with open(ninja_path, "w") as f:
        f.write("\n".join(ninja_lines) + "\n")
    print(f"Generated {ninja_path} ({total_files} translation units -> {OUT_SO})")

    jobs = os.environ.get("JOBS", "6")
    cmd = ["nice", "-n", "19", "ninja", "-C", BUILD_DIR, "-j", jobs]
    print("Running:", " ".join(cmd))
    subprocess.check_call(cmd)


if __name__ == "__main__":
    main()
