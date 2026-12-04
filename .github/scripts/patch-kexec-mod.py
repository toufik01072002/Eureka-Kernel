#!/usr/bin/env python3
from pathlib import Path
import re

root = Path("/tmp/kexec-mod/kernel/arch/arm64")

# Linux 4.4 Eureka predates linux/crash_core.h. The backported kexec
# implementation does not use declarations from that header; remove only
# this newer-kernel include instead of importing crash_dump.h (which
# recursively includes the in-tree linux/kexec.h and conflicts with this copy).
# Linux 4.4's copy_from_user() declaration is provided by linux/uaccess.h.
# The upstream driver omitted this include, so add it to the driver before
# compiling the out-of-tree module.
driver = Path("/tmp/kexec-mod/kernel/kexec_drv.c")
driver_source = driver.read_text()
uaccess_include = "#include <linux/uaccess.h>"
if uaccess_include not in driver_source:
    first_include = re.search(r"^#include\s+<", driver_source, re.M)
    if not first_include:
        raise SystemExit("Could not locate kexec_drv.c include block")
    driver_source = driver_source[:first_include.start()] + uaccess_include + "\n" + driver_source[first_include.start():]
    driver.write_text(driver_source)
if driver_source.count(uaccess_include) != 1:
    raise SystemExit("linux/uaccess.h include validation failed")

# The security_kernel_load_data()/LOADING_KEXEC_IMAGE LSM hook was added
# after the Linux 4.4 baseline used by Eureka. Keep the legacy CAP_SYS_BOOT
# and kexec_load_disabled authorization checks, and drop only this newer hook.
kexec_source_path = Path("/tmp/kexec-mod/kernel/kexec.c")
kexec_source = kexec_source_path.read_text()
security_block = """\tint result;

\t/* We only trust the superuser with rebooting the system. */
\tif (!capable(CAP_SYS_BOOT) || kexec_load_disabled)
\t\treturn -EPERM;

\t/* Permit LSMs and IMA to fail the kexec */
\tresult = security_kernel_load_data(LOADING_KEXEC_IMAGE);
\tif (result < 0)
\t\treturn result;
"""
legacy_block = """\t/* We only trust the superuser with rebooting the system. */
\tif (!capable(CAP_SYS_BOOT) || kexec_load_disabled)
\t\treturn -EPERM;
"""
if kexec_source.count(security_block) != 1:
    raise SystemExit("Could not locate the expected newer LSM check in kexec.c")
kexec_source = kexec_source.replace(security_block, legacy_block, 1)
kexec_source_path.write_text(kexec_source)
if "security_kernel_load_data" in kexec_source or "LOADING_KEXEC_IMAGE" in kexec_source:
    raise SystemExit("Newer LSM kexec hook remains after compatibility patch")

# Eureka's vendor mm API exposes totalram_pages() as a function.
# The kexec-mod source uses the newer variable-style spelling.
kexec_core_path = Path("/tmp/kexec-mod/kernel/kexec_core.c")
kexec_core = kexec_core_path.read_text()
old_totalram = "totalram_pages / 2"
if kexec_core.count(old_totalram) != 2:
    raise SystemExit("Expected exactly two totalram_pages variable references in kexec_core.c")
kexec_core = kexec_core.replace(old_totalram, "totalram_pages() / 2")
kexec_core_path.write_text(kexec_core)
if kexec_core.count("totalram_pages() / 2") != 2:
    raise SystemExit("totalram_pages() compatibility validation failed")

common_header = Path("/tmp/kexec-mod/kernel/kexec.h")
common = common_header.read_text()
new_crash_include = "#include <linux/crash_core.h>"
if common.count(new_crash_include) != 1:
    raise SystemExit("Could not locate the obsolete crash_core.h include")
common_header.write_text(common.replace(new_crash_include, "", 1))

# Eureka 4.4 lacks is_kernel_in_hyp_mode().
p = root / "cpu-reset.h"
s = p.read_text()
old = "el2_switch = el2_switch && !is_kernel_in_hyp_mode() &&"
new = "el2_switch = el2_switch && (read_sysreg(CurrentEL) != CurrentEL_EL2) &&"
if s.count(old) != 1:
    raise SystemExit("Could not locate cpu-reset.h HYP check")
p.write_text(s.replace(old, new, 1))

p = root / "machine_kexec.c"
s = p.read_text()

# Eureka 4.4 has no asm/daifflags.h. Preserve the exact DAIF masking
# semantics of local_daif_mask() with the architectural instruction.
daif_include = re.compile(r"^\s*#include\s+[<\"]asm/daifflags\.h[>\"]\s*$", re.M)
s, include_count = daif_include.subn("", s)
if include_count > 1:
    raise SystemExit("Found duplicate daifflags.h includes in machine_kexec.c")
if include_count == 0 and "asm/daifflags.h" in s:
    raise SystemExit("Could not safely remove daifflags.h include")
s, include_count = daif_include.subn("", s)
if include_count != 1:
    raise SystemExit("Could not locate exactly one daifflags.h include in machine_kexec.c")
daif_call = re.compile(r"^\s*local_daif_mask\(\);\s*$", re.M)
daif_compat = '       asm volatile("msr daifset, #0xf" ::: "memory");'
s, call_count = daif_call.subn(daif_compat, s)
if call_count != 1:
    raise SystemExit("Could not locate exactly one local_daif_mask() call")
if "asm/daifflags.h" in s or "local_daif_mask()" in s:
    raise SystemExit("DAIF compatibility patch validation failed")

# Replace the whole prepare function: its only incompatible operation is
# cpus_are_stuck_in_kernel(), absent from this Linux 4.4 kernel.
start_marker = "int machine_kexec_prepare(struct kimage *kimage)"
end_marker = "EXPORT_SYMBOL_GPL(machine_kexec_prepare);"
start = s.find(start_marker)
end = s.find(end_marker, start)
if start < 0 or end < 0:
    raise SystemExit("Could not locate machine_kexec_prepare function boundaries")
end += len(end_marker)
prepare = """int machine_kexec_prepare(struct kimage *kimage)
{
       kexec_image_info(kimage);
       return 0;
}
EXPORT_SYMBOL_GPL(machine_kexec_prepare);"""
s = s[:start] + prepare + s[end:]

# Keep the online-CPU safety check, but remove the unavailable stuck-CPU API.
old_decl = "       bool stuck_cpus = cpus_are_stuck_in_kernel();"
if s.count(old_decl) != 1:
    raise SystemExit("Could not locate stuck-CPU declaration in machine_kexec")
s = s.replace(old_decl, "", 1)
old_guard = "       BUG_ON(stuck_cpus || (num_online_cpus() > 1));"
if s.count(old_guard) != 1:
    raise SystemExit("Could not locate machine_kexec stuck-CPU guard")
s = s.replace(old_guard, "       BUG_ON(num_online_cpus() > 1);", 1)

old = "__flush_icache_range((uintptr_t)reboot_code_buffer,"
if s.count(old) != 1:
    raise SystemExit("Could not locate instruction-cache flush")
s = s.replace(old, "flush_icache_range((uintptr_t)reboot_code_buffer,", 1)

old = "cpu_soft_restart(reboot_code_buffer_phys, kimage->head, kimage->start, 0);"
new = "cpu_soft_restart(0, reboot_code_buffer_phys, kimage->head, kimage->start, 0);"
if s.count(old) != 1:
    raise SystemExit("Could not locate cpu_soft_restart call")
s = s.replace(old, new, 1)
p.write_text(s)

# This target always invokes cpu_soft_restart() with el2_switch=0. The
# upstream assembly still contains an HVC instruction referencing
# HVC_SOFT_RESTART, which Eureka 4.4 does not define; the assembler must
# not see that instruction at all. Keep the EL1 entry/argument handoff.
p = root / "cpu-reset.S"
s = p.read_text()
hvc_block = """\tcbz\tx0, 1f\t\t\t\t// el2_switch?
\tmov\tx0, #HVC_SOFT_RESTART
\thvc\t#0\t\t\t\t// no return

1:\tmov\tx0, x2\t\t\t\t// arg0
"""
el1_block = """1:\tmov\tx0, x2\t\t\t\t// arg0
"""
if s.count(hvc_block) != 1:
    raise SystemExit("Could not locate the HVC branch in cpu-reset.S")
s = s.replace(hvc_block, el1_block, 1)
p.write_text(s)
if re.search(r"^\\s*mov\\s+x0,\\s*#HVC_SOFT_RESTART\\s*$", s, re.M) or re.search(r"^\\s*hvc\\s+#0\\b", s, re.M):
    raise SystemExit("HVC instruction remains in EL1-only cpu-reset.S")

# Eureka 4.4 predates the ARM64 HYP-stub constants consumed by
# kexec-mod's hyp-shim.S. Keep the architectural ABI values used by Linux:
# HVC_SOFT_RESTART=1 and HVC_STUB_ERR/ARM_EXCEPTION_HYP_GONE=0x0badca11.
p = root / "hyp-shim.S"
s = p.read_text()
hyp_anchor = "#include <asm/virt.h>\n"
hyp_compat = """#include <asm/virt.h>

#ifndef HVC_SOFT_RESTART
#define HVC_SOFT_RESTART 1
#endif
#ifndef ARM_EXCEPTION_HYP_GONE
#define ARM_EXCEPTION_HYP_GONE 0x0badca11
#endif
"""
if s.count(hyp_anchor) != 1:
    raise SystemExit("Could not locate hyp-shim.S compatibility include anchor")
s = s.replace(hyp_anchor, hyp_compat, 1)

# GNU/LLVM AArch64 assemblers cannot encode 0x0badca11 in a single MOV
# immediate. Build the ABI error value explicitly with MOVZ + MOVK.
old_hyp_error = "\t mov x0, #ARM_EXCEPTION_HYP_GONE"
if old_hyp_error not in s:
    old_hyp_error = "\tmov\tx0, #ARM_EXCEPTION_HYP_GONE"
new_hyp_error = "\tmovz\tx0, #0xca11\n\tmovk\tx0, #0x0bad, lsl #16"
if s.count(old_hyp_error) != 1:
    raise SystemExit("Could not locate hyp-shim.S HYP-gone immediate")
s = s.replace(old_hyp_error, new_hyp_error, 1)
p.write_text(s)
if "HVC_SOFT_RESTART 1" not in s or "ARM_EXCEPTION_HYP_GONE 0x0badca11" not in s:
    raise SystemExit("HYP shim constant compatibility validation failed")
if new_hyp_error not in s:
    raise SystemExit("HYP-gone MOVZ/MOVK compatibility validation failed")

# Eureka 4.4 assembler.h provides dcache_line_size but predates the
# raw_dcache_line_size alias and pre_disable_mmu_workaround used upstream.
# The existing dcache_line_size reads CTR_EL0 directly in this tree; the
# Qualcomm-only workaround is a no-op for the Exynos 7885 target.
p = root / "relocate_kernel.S"
s = p.read_text()
anchor = "#include <asm/sysreg.h>\n"
compat = """#include <asm/sysreg.h>

#ifndef SCTLR_ELx_FLAGS
#define SCTLR_ELx_FLAGS 0x100f
#endif

.macro raw_dcache_line_size, reg, tmp
        dcache_line_size \\reg, \\tmp
.endm

.macro pre_disable_mmu_workaround
.endm
"""
if s.count(anchor) != 1:
    raise SystemExit("Could not locate relocate_kernel.S include anchor")
if "raw_dcache_line_size" not in s or "pre_disable_mmu_workaround" not in s:
    raise SystemExit("Expected missing ARM64 assembler macros not found")
s = s.replace(anchor, compat, 1)
p.write_text(s)

# Validate every edit before the compiler runs.
if "read_sysreg(CurrentEL) != CurrentEL_EL2" not in (root / "cpu-reset.h").read_text():
    raise SystemExit("HYP compatibility validation failed")
s = (root / "machine_kexec.c").read_text()
for needle in ("BUG_ON(num_online_cpus() > 1);",
               "flush_icache_range((uintptr_t)reboot_code_buffer",
               "cpu_soft_restart(0, reboot_code_buffer_phys"):
    if needle not in s:
        raise SystemExit(f"ARM64 compatibility validation failed: {needle}")
if "cpus_are_stuck_in_kernel" in s:
    raise SystemExit("cpus_are_stuck_in_kernel remains after patch")
print("kexec-mod ARM64 Eureka 4.4 helper adaptations applied and validated")

# Keep the kexec-mod workflow path trigger synchronized with native A20 MODVERSIONS builds.

# Validate the legacy-kernel header adaptation.
common = common_header.read_text()
if "#include <linux/crash_core.h>" in common:
    raise SystemExit("linux/crash_core.h include remains")
