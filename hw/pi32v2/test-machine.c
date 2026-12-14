/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "elf.h"
#include "qapi/error.h"
#include "cpu.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "system/address-spaces.h"
#include "system/reset.h"

enum {
    TEST_CODE = 0x01c00000,
    TEST_CODE_SIZE = 0x2000,
    TEST_RAM = 0x01c10000,
    TEST_RAM_SIZE = 0x1000,
    PI32V2_ELF_MACHINE = 0x00f1,
};

typedef struct PI32V2TestBoot {
    CPUState *cpu;
    uint64_t entry;
} PI32V2TestBoot;

static void pi32v2_test_reset(void *opaque)
{
    PI32V2TestBoot *boot = opaque;

    cpu_reset(boot->cpu);
    cpu_set_pc(boot->cpu, boot->entry);
    cpu_env(boot->cpu)->sp = TEST_RAM + TEST_RAM_SIZE;
}

static void pi32v2_test_init(MachineState *machine)
{
    MemoryRegion *code = g_new0(MemoryRegion, 1);
    MemoryRegion *ram = g_new0(MemoryRegion, 1);
    PI32V2TestBoot *boot = g_new0(PI32V2TestBoot, 1);
    union {
        Elf32_Ehdr elf32;
        Elf64_Ehdr elf64;
    } header;
    bool is64;
    uint64_t low, high;

    if (!machine->kernel_filename) {
        error_report("pi32v2-test requires -kernel with a PI32V2 test ELF");
        exit(EXIT_FAILURE);
    }
    if (!load_elf_hdr(machine->kernel_filename, &header, &is64, &error_fatal)) {
        return;
    }
    if (is64 || header.elf32.e_ident[EI_CLASS] != ELFCLASS32 ||
        lduw_le_p(&header.elf32.e_type) != ET_EXEC) {
        error_report("pi32v2-test requires an ELF32 executable");
        exit(EXIT_FAILURE);
    }
    memory_region_init_rom(code, NULL, "pi32v2-test.code",
                           TEST_CODE_SIZE, &error_fatal);
    memory_region_add_subregion(get_system_memory(), TEST_CODE, code);
    memory_region_init_ram(ram, NULL, "pi32v2-test.ram",
                           TEST_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(get_system_memory(), TEST_RAM, ram);
    if (load_elf(machine->kernel_filename, NULL, NULL, NULL, &boot->entry,
                 &low, &high, NULL, ELFDATA2LSB, PI32V2_ELF_MACHINE, 0, 0) <= 0 ||
        low < TEST_CODE || high > TEST_RAM + TEST_RAM_SIZE ||
        boot->entry < TEST_CODE || boot->entry >= TEST_CODE + TEST_CODE_SIZE ||
        boot->entry & 1) {
        error_report("Cannot load PI32V2 ELF into the test memory map");
        exit(EXIT_FAILURE);
    }
    boot->cpu = cpu_create(machine->cpu_type);
    qemu_register_reset(pi32v2_test_reset, boot);
}

static void pi32v2_test_class_init(MachineClass *mc)
{
    mc->desc = "PI32V2 instruction test machine";
    mc->init = pi32v2_test_init;
    mc->default_cpu_type = TYPE_PI32V2_R3_CPU;
    mc->max_cpus = 1;
    mc->is_default = true;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
}

DEFINE_MACHINE("pi32v2-test", pi32v2_test_class_init)
