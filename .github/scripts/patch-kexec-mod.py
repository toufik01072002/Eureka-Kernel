#!/usr/bin/env python3
from pathlib import Path
import re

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

# Verify all four adaptations before compilation.
if "read_sysreg(CurrentEL) != CurrentEL_EL2" not in (root / "cpu-reset.h").read_text():
    raise SystemExit("HYP compatibility validation failed")
s = (root / "machine_kexec.c").read_text()
for needle in (
    "BUG_ON(num_online_cpus() > 1);",
    "flush_icache_range((uintptr_t)reboot_code_buffer",
    "cpu_soft_restart(1, reboot_code_buffer_phys",
):
    if needle not in s:
        raise SystemExit(f"ARM64 compatibility validation failed: {needle}")
if "cpus_are_stuck_in_kernel" in s:
    raise SystemExit("cpus_are_stuck_in_kernel remains after patch")
print("kexec-mod ARM64 Eureka 4.4 helper adaptations applied and validated")
