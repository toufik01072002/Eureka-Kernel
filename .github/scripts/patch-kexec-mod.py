#!/usr/bin/env python3
from pathlib import Path
import re

root = Path("/tmp/kexec-mod/kernel/arch/arm64")

# Eureka 4.4 lacks is_kernel_in_hyp_mode().
p = root / "cpu-reset.h"
s = p.read_text()
old = "el2_switch = el2_switch && !is_kernel_in_hyp_mode() &&"
new = "el2_switch = el2_switch && (read_sysreg(CurrentEL) != CurrentEL_EL2) &&"
if s.count(old) != 1:
    raise SystemExit("Could not locate cpu-reset.h HYP check")
p.write_text(s.replace(old, new, 1))

# Eureka 4.4 lacks cpus_are_stuck_in_kernel(); keep the online CPU guard.
p = root / "machine_kexec.c"
s = p.read_text()
prepare_pattern = r'if\s*\(cpus_are_stuck_in_kernel\(\)\)\s*\{\s*pr_err\("Can.t kexec: CPUs are stuck in the kernel\\n"\);\s*return -EBUSY;\s*\}'
s, n = re.subn(prepare_pattern, "", s, count=1)
if n != 1:
    raise SystemExit("Could not locate machine_kexec_prepare stuck-CPU check")

machine_pattern = r'bool stuck_cpus\s*=\s*cpus_are_stuck_in_kernel\(\);\s*BUG_ON\(stuck_cpus\s*\|\|\s*\(num_online_cpus\(\)\s*>\s*1\)\);'
s, n = re.subn(machine_pattern, "BUG_ON(num_online_cpus() > 1);", s, count=1)
if n != 1:
    raise SystemExit("Could not locate machine_kexec stuck-CPU guard")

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

# Fail early unless every compatibility change is present.
if new not in (root / "machine_kexec.c").read_text():
    raise SystemExit("cpu_soft_restart compatibility validation failed")
if "read_sysreg(CurrentEL) != CurrentEL_EL2" not in (root / "cpu-reset.h").read_text():
    raise SystemExit("HYP compatibility validation failed")
s = (root / "machine_kexec.c").read_text()
for needle in ("BUG_ON(num_online_cpus() > 1);",
               "flush_icache_range((uintptr_t)reboot_code_buffer"):
    if needle not in s:
        raise SystemExit(f"ARM64 compatibility validation failed: {needle}")
if "cpus_are_stuck_in_kernel" in s:
    raise SystemExit("cpus_are_stuck_in_kernel remains after patch")
print("kexec-mod ARM64 Eureka 4.4 helper adaptations applied and validated")
