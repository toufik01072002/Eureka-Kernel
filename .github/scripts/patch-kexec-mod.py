#!/usr/bin/env python3
from pathlib import Path

root = Path("/tmp/kexec-mod/kernel/arch/arm64")

# Linux 4.4 records EL2 availability but has no is_kernel_in_hyp_mode().
p = root / "cpu-reset.h"
s = p.read_text()
if "is_kernel_in_hyp_mode()" not in s:
    raise SystemExit("cpu-reset.h no longer contains the expected HYP check")
s = s.replace(
    "el2_switch = el2_switch && !is_kernel_in_hyp_mode() &&",
    "el2_switch = el2_switch && (read_sysreg(CurrentEL) != CurrentEL_EL2) &&",
    1,
)
p.write_text(s)

# Linux 4.4 lacks cpus_are_stuck_in_kernel(); retain the online-CPU guard.
p = root / "machine_kexec.c"
s = p.read_text()
old = """       if (cpus_are_stuck_in_kernel()) {
               pr_err("Can't kexec: CPUs are stuck in the kernel.\\n");
               return -EBUSY;
       }

"""
if s.count(old) != 1:
    raise SystemExit("Could not locate machine_kexec_prepare stuck-CPU check")
s = s.replace(old, "", 1)

old = "       bool stuck_cpus = cpus_are_stuck_in_kernel();\n\n       BUG_ON(stuck_cpus || (num_online_cpus() > 1));"
new = "       BUG_ON(num_online_cpus() > 1);"
if s.count(old) != 1:
    raise SystemExit("Could not locate machine_kexec stuck-CPU guard")
s = s.replace(old, new, 1)

old = "__flush_icache_range((uintptr_t)reboot_code_buffer,"
if s.count(old) != 1:
    raise SystemExit("Could not locate instruction-cache flush")
s = s.replace(old, "flush_icache_range((uintptr_t)reboot_code_buffer,", 1)

old = "cpu_soft_restart(reboot_code_buffer_phys, kimage->head, kimage->start, 0);"
new = "cpu_soft_restart(1, reboot_code_buffer_phys, kimage->head, kimage->start, 0);"
if s.count(old) != 1:
    raise SystemExit("Could not locate cpu_soft_restart call")
s = s.replace(old, new, 1)
p.write_text(s)

# Linux 4.4 has irqflags.h but predates daifflags.h.
p = root / "machine_kexec.c"
s = p.read_text()
old = "#include <asm/daifflags.h>"
new = """#include <asm/irqflags.h>

static inline void local_daif_mask(void)
{
        asm volatile("msr daifset, #0xf" : : : "memory");
}"""
if s.count(old) != 1:
    raise SystemExit("Could not locate daifflags include in machine_kexec.c")
p.write_text(s.replace(old, new, 1))

# Eureka 4.4 predates the ARM64 HYP soft-restart ABI.
for name in ("cpu-reset.S", "hyp-shim.S"):
    p = root / name
    s = p.read_text()
    marker = "#include <asm/virt.h>"
    if s.count(marker) != 1:
        raise SystemExit(f"Could not locate asm/virt.h include in {name}")
    compat = marker + "\n#ifndef HVC_SOFT_RESTART\n#define HVC_SOFT_RESTART 2\n#endif"
    if name == "hyp-shim.S":
        compat += "\n#ifndef ARM_EXCEPTION_HYP_GONE\n#define ARM_EXCEPTION_HYP_GONE 3\n#endif"
    p.write_text(s.replace(marker, compat, 1))

# Linux 4.4 exposes totalram_pages as a variable; use si_meminfo().
p = Path("/tmp/kexec-mod/kernel/kexec_core.c")
s = p.read_text()
if "#include <linux/sysinfo.h>" not in s:
    if "#include <linux/mm.h>" not in s:
        raise SystemExit("Could not locate linux/mm.h include in kexec_core.c")
    s = s.replace("#include <linux/mm.h>", "#include <linux/mm.h>\n#include <linux/sysinfo.h>", 1)
old = "       unsigned long total_pages = 0;"
new = old + "\n       struct sysinfo si;\n\n       si_meminfo(&si);"
if s.count(old) != 1:
    raise SystemExit("Could not locate sanity_check_segment_list() declarations")
s = s.replace(old, new, 1)
if s.count("totalram_pages / 2") != 2:
    raise SystemExit("Unexpected totalram_pages usage count")
s = s.replace("totalram_pages / 2", "si.totalram / 2")
p.write_text(s)

# Post-patch assertions: fail before compilation if any adaptation is missing.
checks = {
    root / "cpu-reset.h": "read_sysreg(CurrentEL) != CurrentEL_EL2",
    root / "machine_kexec.c": "cpu_soft_restart(1, reboot_code_buffer_phys",
    root / "cpu-reset.S": "#define HVC_SOFT_RESTART 2",
    root / "hyp-shim.S": "#define ARM_EXCEPTION_HYP_GONE 3",
    Path("/tmp/kexec-mod/kernel/kexec_core.c"): "si_meminfo(&si)",
}
for path, needle in checks.items():
    if needle not in path.read_text():
        raise SystemExit(f"Post-patch validation failed: {path}: {needle}")
if "cpus_are_stuck_in_kernel" in (root / "machine_kexec.c").read_text():
    raise SystemExit("Post-patch validation failed: cpus_are_stuck_in_kernel remains")
if "totalram_pages / 2" in Path("/tmp/kexec-mod/kernel/kexec_core.c").read_text():
    raise SystemExit("Post-patch validation failed: totalram_pages use remains")

print("kexec-mod Eureka 4.4 compatibility patches applied and validated")
