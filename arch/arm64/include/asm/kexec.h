/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ARM64_KEXEC_H
#define _ARM64_KEXEC_H

/*
 * Minimal ARM64 kexec architecture definitions for the external kexec-mod
 * module on this Linux 4.4 vendor tree. The vendor tree does not carry the
 * in-kernel ARM64 kexec implementation/header.
 */
#define KEXEC_SOURCE_MEMORY_LIMIT      (-1UL)
#define KEXEC_DESTINATION_MEMORY_LIMIT (-1UL)
#define KEXEC_CONTROL_MEMORY_LIMIT     (-1UL)
#define KEXEC_CONTROL_PAGE_SIZE        4096
#ifndef KEXEC_ARCH_AARCH64
#define KEXEC_ARCH_AARCH64           (183 << 16)
#endif
#define KEXEC_ARCH                    KEXEC_ARCH_AARCH64

#endif /* _ARM64_KEXEC_H */
