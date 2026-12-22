/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qemu/guest-random.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "elf.h"
#include "exec/target_page.h"
#include "chardev/char.h"
#include "qapi/error.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "qapi/qapi-builtin-visit.h"
#include "qapi/visitor.h"
#include "cpu.h"
#include "hw/block/flash.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "net/can_emu.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "wl83-can.h"
#include "wl83-core.h"
#include "wl83-clock.h"
#include "wl83-crc.h"
#include "wl83-cst3240.h"
#include "wl83-dcp.h"
#include "wl83-dma2d.h"
#include "wl83-dmm.h"
#include "wl83-gpcnt.h"
#include "wl83-gpio.h"
#include "wl83-gpu.h"
#include "wl83-iic.h"
#include "wl83-ledc.h"
#include "wl83-p33.h"
#include "wl83-pwm.h"
#include "wl83-spitz.h"
#include "wl83-spi1.h"
#include "wl83-spi2.h"
#include "wl83-nor.h"
#include "wl83-uart.h"

#define WL83_ELF_EMACHINE 0x00f1
#define WL83_XIP_MAX_SIZE (32 * MiB)
#define WL83_VIDEO_DMA_BASE 0x07f80000
#define WL83_SDRAM_BASE 0x18000000
#define WL83_SDRAM_DMA_BASE 0x1c000000
#define WL83_ROM_API_BASE 0x000f9000
#define WL83_ROM_API_SIZE 0x1000
#define WL83_SDTAP_CON 0x00ff0100
#define WL83_SFCTZ_CON 0x00fe0200
#define WL83_SFCTZ_READY BIT(30)
#define WL83_SFCTZ_NDEC_SADR 0x00fe0210
#define WL83_SFCTZ_NDEC_EADR 0x00fe0214
#define WL83_WLA_CON0 0x00fe0900
#define WL83_WLA_TEST_VBG BIT(14)
#define WL83_ADC_BASE 0x00fc4000
#define WL83_ADC_IO_CH BIT(2)
#define WL83_ADC_TEST_CH BIT(3)
#define WL83_ADC_START BIT(6)
#define WL83_ADC_IDLE BIT(7)
#define WL83_ADC_IO_CHANNEL_MASK (15u << 19)
#define WL83_ADC_CHANNEL_MASK (7u << 23)
#define WL83_ADC_PMU_CH (2u << 23)
#define WL83_ADC_RTC_CH (3u << 23)
#define WL83_ADC_IRQ_EN BIT(28)
#define WL83_ADC_CLEAR BIT(29)
#define WL83_ADC_PENDING BIT(30)
#define WL83_ADC_ENABLE BIT(31)
#define WL83_PMU_ADC_MUX_MASK 0x2f
#define WL83_PMU_ADC_VBG 0x21
#define WL83_PMU_ADC_VBAT 0x2b
#define WL83_RAND64_BASE 0x00fc4800
#define WL83_PMU_BASE 0x00ffe0c0
#define WL83_PMU_RELEASE BIT(0)
#define WL83_PMU_HELD BIT(1)
#define WL83_PMU_RUN BIT(2)
#define WL83_PMU_HOLD_EXIT (WL83_PMU_RUN | BIT(3))
#define WL83_NSC_NS 0x00ffe0e8
#define WL83_CORE_STRIDE 0x800
#define WL83_CPU1_BOOT_VECTOR 0x0011fff8

#define TYPE_WL83_ELF_MACHINE MACHINE_TYPE_NAME("wl83-elf")
OBJECT_DECLARE_SIMPLE_TYPE(WL83ELFMachineState, WL83_ELF_MACHINE)

typedef struct WL83HandoffRegister {
    MemoryRegion iomem;
    uint32_t value;
    uint32_t enable_status;
    bool initialized;
} WL83HandoffRegister;

typedef struct WL83CorePMU {
    MemoryRegion iomem;
    CPUState *cpu;
    uint32_t regs[2];
    bool secondary;
} WL83CorePMU;

struct WL83ELFMachineState {
    MachineState parent_obj;
    WL83MCLRState mclr;
    WL83P33 *p33;
    uint32_t efuse_pages[2];
    bool efuse_configured;
    WL83HandoffRegister sdtap_con;
    WL83HandoffRegister sfctz_con;
    WL83HandoffRegister sfctz_ndec_sadr;
    WL83HandoffRegister sfctz_ndec_eadr;
    DeviceState *nor_flash;
    WL83NorMapping nor_mapping;
    MemoryRegion nor_raw;
    WL83HandoffRegister wla_con0;
    MemoryRegion adc;
    CPUState *adc_irq_cpu;
    uint32_t adc_con;
    uint16_t adc_result;
    uint16_t adc_vbat;
    uint16_t adc_vbg;
    uint16_t adc_pd00;
    uint16_t adc_rtc_pd_set;
    uint16_t adc_rtc_pd_clear;
    bool adc_pending;
    bool adc_configured;
    bool adc_pd00_configured;
    bool adc_rtc_configured;
    bool rtc_calendar_configured;
    uint64_t rtc_calendar[2];
    bool gpio_inputs_configured;
    bool gpio_sd0a_configured;
    bool gpio_porte_configured;
    WL83GPIOInputs *gpio_inputs;
    WL83GPIOIIC gpio_iic;
    uint32_t gpio_porta;
    uint32_t gpio_portc;
    uint32_t gpio_portd;
    uint32_t gpio_porte;
    uint32_t gpio_pd7_out;
    uint32_t gpio_sdc_iomc0;
    WL83HandoffRegister nsc_ns[2];
    MemoryRegion rand64;
    WL83CorePMU pmu[2];
    CPUState *secondary;
    uint32_t boot_info_addr;
    uint32_t cpu1_ssp;
    uint32_t xip_entry;
    uint64_t xip_size;
    bool boot_nor;
    bool nor_tail;
    bool nor_fill_xip;
    bool mcpwm_storage;
    bool gpcnt_capture;
    bool dma2d_poll;
    bool gpu_clear;
    bool dmm_config;
    bool dmm_display;
    uint32_t dmm_width, dmm_height, dmm_refresh_hz;
    bool touch_cst3240;
    bool touch_swap_xy, touch_x_mirror, touch_y_mirror;
    char *touch_script;
    bool sdram_protection_storage;
    bool spi1_flash;
    bool spi1_peer_no_cs;
    char *spi1_peer;
    char *spi2_peer;
    CanBusState *canbus;
    int lock_owner;
};

static void wl83_cpu1_start(CPUState *cpu, run_on_cpu_data data)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(current_machine);

    cpu_reset(cpu);
    PI32V2_CPU(cpu)->env.ssp = s->cpu1_ssp;
    cpu_set_pc(cpu, data.host_ulong);
    cpu->halted = false;
}

static void wl83_pmu_wake(CPUState *cpu, run_on_cpu_data data)
{
    qatomic_set(&PI32V2_CPU(cpu)->idle_hold, PI32V2_IDLE_HOLD_NONE);
    cpu->halted = false;
}

static uint64_t wl83_pmu_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83CorePMU *pmu = opaque;
    uint32_t value = pmu->regs[addr / sizeof(uint32_t)];

    if (!addr && pmu->cpu &&
        qatomic_read(&PI32V2_CPU(pmu->cpu)->idle_hold) == PI32V2_IDLE_HOLD_ACTIVE) {
        value |= WL83_PMU_HELD;
    }
    return value;
}

static MemTxResult wl83_pmu_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83CorePMU *pmu = opaque;

    if (!addr) {
        value &= ~WL83_PMU_HELD;
    }
    if (!addr && pmu->secondary &&
        (value & WL83_PMU_RELEASE) && !(pmu->regs[0] & WL83_PMU_RELEASE)) {
        MemTxResult result;
        uint32_t entry;

        if (!pmu->cpu) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-elf: CPU1 release requires -smp 2\n");
            return MEMTX_ERROR;
        }
        entry = address_space_ldl_le(pmu->cpu->as, WL83_CPU1_BOOT_VECTOR,
                                     attrs, &result);
        if (result != MEMTX_OK || !entry || (entry & 1)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-elf: invalid CPU1 entry %#x\n", entry);
            return MEMTX_ERROR;
        }
        async_run_on_cpu(pmu->cpu, wl83_cpu1_start,
                         RUN_ON_CPU_HOST_ULONG(entry));
    } else if (!addr && pmu->cpu && current_cpu == pmu->cpu) {
        /* dsp_corex_enter_hold clears bit 2 before executing IDLE. */
        qatomic_set(&PI32V2_CPU(pmu->cpu)->idle_hold,
                   (value & WL83_PMU_RUN) ? PI32V2_IDLE_HOLD_NONE :
                   PI32V2_IDLE_HOLD_ARMED);
    } else if (!addr && pmu->cpu && current_cpu != pmu->cpu &&
               (value & WL83_PMU_HOLD_EXIT) == WL83_PMU_HOLD_EXIT &&
               (!pmu->secondary || (value & WL83_PMU_RELEASE))) {
        /* The SDK's dsp_corex_exit_hold resumes its peer from IDLE. */
        async_run_on_cpu(pmu->cpu, wl83_pmu_wake, RUN_ON_CPU_NULL);
    }
    pmu->regs[addr / sizeof(uint32_t)] = value;
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_pmu_ops = {
    .read = wl83_pmu_read,
    .write_with_attrs = wl83_pmu_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_rand64_read(void *opaque, hwaddr addr, unsigned size)
{
    uint32_t sample;

    /* The SDK defines two read-only words; hardware latching is unknown. */
    qemu_guest_getrandom_nofail(&sample, sizeof(sample));
    return sample;
}

static const MemoryRegionOps wl83_rand64_ops = {
    .read = wl83_rand64_read,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

enum {
    WL83_RAM0,
    WL83_VIDEO,
    WL83_CODE,
    WL83_DLOG,
};

static const struct WL83ELFRegion {
    const char *name;
    uint32_t base, size;
    bool readonly, executable;
} wl83_elf_regions[] = {
    /* Include the ELF header prefix in a page-aligned RAM mapping. */
    [WL83_RAM0] = { "wl83-elf.ram0",  0x000ff000, 0x0021000, false, true },
    [WL83_VIDEO] = { "wl83-elf.video", 0x07f00000, 0x0020000, false, false },
    [WL83_CODE] = { "wl83-elf.code",  0x08000000, 0x0101000, true, true },
    [WL83_DLOG] = { "wl83-elf.dlog",  0x20000000, 0x0100000, true, false },
};

typedef struct WL83ELFBoot {
    CPUState *cpu;
    uint64_t entry;
    WL83ELFMachineState *machine;
} WL83ELFBoot;

typedef struct WL83ELFXipRange {
    size_t start;
    size_t end;
} WL83ELFXipRange;

static int wl83_elf_xip_range_compare(gconstpointer a, gconstpointer b)
{
    const WL83ELFXipRange *left = a, *right = b;

    return (left->start > right->start) - (left->start < right->start);
}

static bool wl83_elf_load_nor_gaps(GArray *ranges, const uint8_t *nor,
                                  size_t length, Error **errp)
{
    uint32_t base = wl83_elf_regions[WL83_CODE].base;
    size_t offset = 0;

    g_array_sort(ranges, wl83_elf_xip_range_compare);
    for (unsigned i = 0; i < ranges->len; i++) {
        WL83ELFXipRange range = g_array_index(ranges, WL83ELFXipRange, i);

        if (range.start < offset) {
            error_setg(errp, "wl83-elf: overlapping XIP PT_LOAD segments");
            return false;
        }
        /* The ELF loader owns the full p_memsz range, including zero-fill. */
        if (offset < range.start) {
            rom_add_blob_fixed("wl83-nor.xip-gap", nor + offset,
                               range.start - offset, base + offset);
        }
        offset = range.end;
    }
    if (offset < length) {
        rom_add_blob_fixed("wl83-nor.xip-gap", nor + offset,
                           length - offset, base + offset);
    }
    return true;
}

static bool wl83_elf_prepare(const char *path, size_t ram_size,
                             size_t xip_limit, const uint32_t *nor_entry,
                             GBytes *nor_xip, GBytes *nor_sdram,
                             size_t *code_size, Error **errp)
{
    g_autoptr(GError) map_error = NULL;
    g_autoptr(GMappedFile) file = g_mapped_file_new(path, false, &map_error);
    g_autoptr(GArray) ranges = NULL;
    const uint8_t *nor = NULL, *app = NULL;
    Elf32_Ehdr eh;
    const char *bytes;
    size_t length, app_size = 0;
    uint32_t phoff, entry;
    unsigned phnum;
    const struct WL83ELFRegion sdram = {
        .base = WL83_SDRAM_BASE, .size = ram_size, .executable = true,
    };
    bool valid_entry = false, paired_sdram_entry = false;

    if (!file) {
        error_setg(errp, "%s", map_error->message);
        return false;
    }
    if (nor_xip) {
        nor = g_bytes_get_data(nor_xip, NULL);
        ranges = g_array_new(false, false, sizeof(WL83ELFXipRange));
    }
    if (nor_sdram) {
        app = g_bytes_get_data(nor_sdram, &app_size);
    }
    length = g_mapped_file_get_length(file);
    bytes = g_mapped_file_get_contents(file);
    if (length < sizeof(eh)) {
        goto invalid;
    }
    memcpy(&eh, bytes, sizeof(eh));
    phoff = ldl_le_p(&eh.e_phoff);
    phnum = lduw_le_p(&eh.e_phnum);
    entry = ldl_le_p(&eh.e_entry);
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) ||
        eh.e_ident[EI_CLASS] != ELFCLASS32 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB ||
        lduw_le_p(&eh.e_type) != ET_EXEC ||
        lduw_le_p(&eh.e_machine) != WL83_ELF_EMACHINE ||
        lduw_le_p(&eh.e_phentsize) != sizeof(Elf32_Phdr) ||
        (entry & 1) || phoff < sizeof(eh) || phoff > length ||
        phnum > (length - phoff) / sizeof(Elf32_Phdr)) {
        goto invalid;
    }
    if (nor_entry && entry != *nor_entry) {
        error_setg(errp, "wl83-elf: ELF entry differs from the SDK NOR entry");
        return false;
    }
    for (unsigned i = 0; i < phnum; i++) {
        Elf32_Phdr ph;
        uint32_t offset, addr, filesz, memsz, flags;
        const struct WL83ELFRegion *region = NULL;
        uint64_t end;

        memcpy(&ph, bytes + phoff + i * sizeof(ph), sizeof(ph));
        if (ldl_le_p(&ph.p_type) != PT_LOAD) {
            continue;
        }
        offset = ldl_le_p(&ph.p_offset);
        addr = ldl_le_p(&ph.p_paddr);
        filesz = ldl_le_p(&ph.p_filesz);
        memsz = ldl_le_p(&ph.p_memsz);
        flags = ldl_le_p(&ph.p_flags);
        if (addr != ldl_le_p(&ph.p_vaddr) || filesz > memsz ||
            offset > length || filesz > length - offset) {
            goto invalid;
        }
        if (!memsz) {
            continue;
        }
        end = (uint64_t)addr + memsz;
        if (addr >= sdram.base && end <= (uint64_t)sdram.base + sdram.size) {
            region = &sdram;
        }
        for (unsigned j = 0; !region && j < ARRAY_SIZE(wl83_elf_regions); j++) {
            const struct WL83ELFRegion *candidate = &wl83_elf_regions[j];

            size_t limit = j == WL83_CODE ? xip_limit : candidate->size;

            if (addr >= candidate->base && end <= candidate->base + limit) {
                region = candidate;
                if (j == WL83_CODE) {
                    *code_size = MAX(*code_size, ROUND_UP(end - candidate->base,
                                                        TARGET_PAGE_SIZE));
                }
            }
        }
        if (!region || (region->readonly && (flags & PF_W)) ||
            (!region->executable && (flags & PF_X))) {
            error_setg(errp, "PT_LOAD %u at %#x (size %#x) is outside the "
                       "WL83 ELF memory map or has incompatible permissions",
                       i, addr, memsz);
            return false;
        }
        if (nor && region == &wl83_elf_regions[WL83_CODE]) {
            WL83ELFXipRange range = {
                .start = addr - region->base,
                .end = end - region->base,
            };

            if (memcmp(nor + range.start, bytes + offset, filesz) ||
                !buffer_is_zero(nor + range.start + filesz, memsz - filesz)) {
                error_setg(errp, "wl83-elf: XIP PT_LOAD %u at 0x%x differs "
                           "from the decoded SDK NOR", i, addr);
                return false;
            }
            g_array_append_val(ranges, range);
        }
        if (app && region == &sdram && addr < (uint64_t)entry + app_size &&
            end > entry) {
            if (addr != entry || !(flags & PF_X) || !filesz ||
                filesz > app_size || paired_sdram_entry ||
                memcmp(app, bytes + offset, filesz)) {
                error_setg(errp, "wl83-elf: SDRAM PT_LOAD %u at 0x%x differs "
                           "from the unpacked SDK NOR", i, addr);
                return false;
            }
            paired_sdram_entry = true;
            /*
             * The packed app continues with startup copy sources after
             * p_filesz. Install both in one ROM entry so ELF zero-fill
             * cannot overwrite the copy sources on reset.
             */
            rom_add_blob("wl83-nor.paired-sdram", app, app_size,
                         MAX(memsz, app_size), addr,
                         NULL, NULL, NULL, NULL, true);
        } else if (app) {
            rom_add_elf_program(path, file, (char *)bytes + offset, filesz,
                                memsz, addr, NULL);
        }
        valid_entry |= (flags & PF_X) && entry >= addr && entry - addr < filesz;
    }
    if (valid_entry) {
        if (app && !paired_sdram_entry) {
            error_setg(errp, "wl83-elf: no SDRAM PT_LOAD at the SDK NOR entry");
            return false;
        }
        return !nor || wl83_elf_load_nor_gaps(ranges, nor, xip_limit, errp);
    }
invalid:
    error_setg(errp, "%s is not a supported WL83 ELF executable", path);
    return false;
}

static void wl83_elf_reset(void *opaque)
{
    WL83ELFBoot *boot = opaque;

    cpu_reset(boot->cpu);
    cpu_set_pc(boot->cpu, boot->entry);
    PI32V2_CPU(boot->cpu)->env.regs[0] = boot->machine->boot_info_addr;
    boot->machine->lock_owner = 0;
    for (size_t i = 0; i < ARRAY_SIZE(boot->machine->pmu); i++) {
        memset(boot->machine->pmu[i].regs, 0, sizeof(boot->machine->pmu[i].regs));
    }
    if (boot->machine->secondary) {
        cpu_reset(boot->machine->secondary);
    }
}

static MemTxResult wl83_handoff_read(void *opaque, hwaddr addr, uint64_t *value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83HandoffRegister *reg = opaque;

    if (!reg->initialized) {
        qemu_log_mask(LOG_UNIMP, "%s: supply the ELF handoff register value\n",
                      memory_region_name(&reg->iomem));
        return MEMTX_ERROR;
    }
    *value = reg->value | ((reg->value & 1) ? reg->enable_status : 0);
    return MEMTX_OK;
}

static void wl83_handoff_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    WL83HandoffRegister *reg = opaque;

    reg->value = value & ~reg->enable_status;
    reg->initialized = true;
}

static const MemoryRegionOps wl83_handoff_ops = {
    .read_with_attrs = wl83_handoff_read,
    .write = wl83_handoff_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_handoff_reset(void *opaque)
{
    WL83HandoffRegister *reg = opaque;

    reg->initialized = false;
}

static void wl83_handoff_init(WL83HandoffRegister *reg, const char *name,
                              hwaddr address)
{
    memory_region_init_io(&reg->iomem, NULL, &wl83_handoff_ops, reg, name, 4);
    memory_region_add_subregion(get_system_memory(), address, &reg->iomem);
    qemu_register_reset(wl83_handoff_reset, reg);
}

static MemTxResult wl83_nor_raw_read(void *opaque, hwaddr addr, uint64_t *value,
                                     unsigned size, MemTxAttrs attrs)
{
    WL83ELFMachineState *s = opaque;
    const WL83NorMapping *mapping = &s->nor_mapping;
    hwaddr address = mapping->raw_address + addr;
    uint32_t offset = mapping->raw_offset + addr;
    uint8_t bytes[8] = { 0 };

    if (!s->sfctz_ndec_sadr.initialized || !s->sfctz_ndec_eadr.initialized ||
        address < s->sfctz_ndec_sadr.value ||
        address + size - 1 > s->sfctz_ndec_eadr.value ||
        !m25p80_read_array(s->nor_flash, offset, bytes, size)) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-nor: invalid no-decode read at "
                      "0x%" HWADDR_PRIx "\n", address);
        return MEMTX_ERROR;
    }
    *value = ldq_le_p(bytes);
    return MEMTX_OK;
}

static bool wl83_nor_raw_accepts(void *opaque, hwaddr addr, unsigned size,
                                 bool is_write, MemTxAttrs attrs)
{
    return !is_write;
}

static const MemoryRegionOps wl83_nor_raw_ops = {
    .read_with_attrs = wl83_nor_raw_read,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 8,
        .unaligned = true,
        .accepts = wl83_nor_raw_accepts,
    },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static uint64_t wl83_adc_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83ELFMachineState *s = opaque;

    if (addr == 4) {
        return s->adc_result;
    }
    return s->adc_con | WL83_ADC_IDLE |
           (s->adc_pending ? WL83_ADC_PENDING : 0);
}

static MemTxResult wl83_adc_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83ELFMachineState *s = opaque;
    uint32_t con = value;

    if (addr) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-adc: write to read-only RES\n");
        return MEMTX_ERROR;
    }

    if ((con & (WL83_ADC_ENABLE | WL83_ADC_START)) ==
        (WL83_ADC_ENABLE | WL83_ADC_START)) {
        bool vbg = s->wla_con0.value & WL83_WLA_TEST_VBG;
        bool rtc_pd;
        uint8_t mux = wl83_p33_adc_mux(s->p33) & WL83_PMU_ADC_MUX_MASK;

        if (s->adc_configured && s->wla_con0.initialized &&
            (con & (WL83_ADC_CHANNEL_MASK | WL83_ADC_TEST_CH | WL83_ADC_IO_CH))
            == (WL83_ADC_PMU_CH | WL83_ADC_TEST_CH) &&
            mux == (vbg ? WL83_PMU_ADC_VBG : WL83_PMU_ADC_VBAT)) {
            s->adc_result = vbg ? s->adc_vbg : s->adc_vbat;
        } else if (s->adc_pd00_configured &&
                   (con & (WL83_ADC_IO_CHANNEL_MASK | WL83_ADC_TEST_CH |
                           WL83_ADC_IO_CH)) == WL83_ADC_IO_CH) {
            /* The SDK maps I/O channel zero to PD00. */
            s->adc_result = s->adc_pd00;
        } else if (s->adc_rtc_configured && s->wla_con0.initialized && !vbg &&
                   (con & (WL83_ADC_CHANNEL_MASK | WL83_ADC_TEST_CH |
                           WL83_ADC_IO_CH)) ==
                   (WL83_ADC_RTC_CH | WL83_ADC_TEST_CH) &&
                   wl83_p33_rtc_adc_input(s->p33, &rtc_pd)) {
            s->adc_result = rtc_pd ? s->adc_rtc_pd_set : s->adc_rtc_pd_clear;
        } else {
            qemu_log_mask(LOG_UNIMP,
                          "wl83-adc: unsupported conversion CON=0x%08x "
                          "P33 mux=0x%02x WLA_CON0=0x%08x\n",
                          con, mux, s->wla_con0.value);
            return MEMTX_ERROR;
        }
        s->adc_pending = true;
    } else if (con & WL83_ADC_CLEAR) {
        s->adc_pending = false;
    }

    s->adc_con = con & ~(WL83_ADC_START | WL83_ADC_IDLE |
                         WL83_ADC_CLEAR | WL83_ADC_PENDING);
    wl83_core_set_saradc_irq(s->adc_irq_cpu,
                            s->adc_pending && (s->adc_con & WL83_ADC_IRQ_EN));
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_adc_ops = {
    .read = wl83_adc_read,
    .write_with_attrs = wl83_adc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_adc_reset(void *opaque)
{
    WL83ELFMachineState *s = opaque;

    s->adc_con = 0;
    s->adc_result = 0;
    s->adc_pending = false;
}

static void wl83_elf_init(MachineState *machine)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(machine);
    const char *path = machine->kernel_filename;
    WL83ELFBoot *boot = g_new0(WL83ELFBoot, 1);
    g_autoptr(GBytes) nor_xip = NULL;
    g_autoptr(GBytes) nor_sdram = NULL;
    size_t code_size = wl83_elf_regions[WL83_CODE].size;
    size_t xip_limit = WL83_XIP_MAX_SIZE;
    uint32_t nor_entry = 0;
    ssize_t size;
    qemu_irq spi1_cs = NULL;
    qemu_irq scanout = NULL;
    DeviceState *iic;

    if (s->touch_cst3240 && !s->dmm_display) {
        error_report("wl83-elf: touch-panel=cst3240 requires dmm-display=on");
        exit(EXIT_FAILURE);
    }
    if (s->touch_script && !s->touch_cst3240) {
        error_report("wl83-elf: touch-script requires touch-panel=cst3240");
        exit(EXIT_FAILURE);
    }
    if (s->boot_nor && (path || s->xip_entry)) {
        error_report("wl83-elf: boot-nor conflicts with -kernel and xip-entry");
        exit(EXIT_FAILURE);
    }
    if (s->nor_tail && (!path || s->xip_entry || s->boot_nor)) {
        error_report("wl83-elf: nor-tail requires an ELF -kernel "
                     "without boot-nor");
        exit(EXIT_FAILURE);
    }
    if (s->nor_fill_xip && !s->nor_tail) {
        error_report("wl83-elf: nor-fill-xip requires nor-tail=on");
        exit(EXIT_FAILURE);
    }
    if (!path && !s->boot_nor) {
        error_report("wl83-elf requires -kernel with a WL83 ELF executable "
                     "or a raw XIP image when xip-entry is set");
        exit(EXIT_FAILURE);
    }
    if (s->cpu1_ssp && machine->smp.cpus < 2) {
        error_report("wl83-elf: boot-handoff CPU1 stack requires -smp 2");
        exit(EXIT_FAILURE);
    }
    if (s->spi1_flash && machine->smp.cpus < 2) {
        error_report("wl83-elf: spi1-flash requires -smp 2");
        exit(EXIT_FAILURE);
    }
    if (s->spi1_peer && (s->spi1_flash || machine->smp.cpus < 2)) {
        error_report("wl83-elf: spi1-peer requires -smp 2 and conflicts "
                     "with spi1-flash");
        exit(EXIT_FAILURE);
    }
    if (s->spi1_peer_no_cs && !s->spi1_peer) {
        error_report("wl83-elf: spi1-peer-no-cs requires spi1-peer");
        exit(EXIT_FAILURE);
    }
    if (s->spi2_peer && machine->smp.cpus < 2) {
        error_report("wl83-elf: spi2-peer requires -smp 2");
        exit(EXIT_FAILURE);
    }
    if (machine->ram_size > WL83_SDRAM_DMA_BASE - WL83_SDRAM_BASE) {
        error_report("wl83-elf: SDRAM would overlap its non-cached alias");
        exit(EXIT_FAILURE);
    }
    if (s->xip_size && (s->boot_nor || s->xip_entry)) {
        error_report("wl83-elf: xip-size requires an ELF -kernel");
        exit(EXIT_FAILURE);
    }
    if (s->boot_nor || s->nor_tail) {
        nor_entry = wl83_nor_prepare(&s->nor_mapping, s->boot_nor,
                                     WL83_SDRAM_BASE, machine->ram_size,
                                     s->nor_fill_xip ? &nor_xip : NULL,
                                     s->nor_fill_xip ? &nor_sdram : NULL,
                                     &error_fatal);
        code_size = MAX(code_size, ROUND_UP(s->nor_mapping.xip_size,
                                           TARGET_PAGE_SIZE));
    }
    if (s->nor_tail) {
        xip_limit = s->nor_mapping.xip_size;
    }
    if (!s->boot_nor && !s->xip_entry) {
        if (!wl83_elf_prepare(path, machine->ram_size, xip_limit,
                              s->nor_tail ? &nor_entry : NULL,
                              nor_xip, nor_sdram, &code_size, &error_fatal)) {
            return;
        }
        code_size = MAX(code_size, ROUND_UP(s->xip_size, TARGET_PAGE_SIZE));
    }
    for (unsigned i = 0; i < ARRAY_SIZE(wl83_elf_regions); i++) {
        const struct WL83ELFRegion *region = &wl83_elf_regions[i];
        size_t region_size = i == WL83_CODE ? code_size : region->size;
        MemoryRegion *memory = g_new0(MemoryRegion, 1);

        if (region->readonly) {
            memory_region_init_rom(memory, NULL, region->name, region_size,
                                   &error_fatal);
        } else {
            memory_region_init_ram(memory, NULL, region->name, region->size,
                                   &error_fatal);
        }
        memory_region_add_subregion(get_system_memory(), region->base, memory);
        if (i == WL83_VIDEO) {
            MemoryRegion *dma = g_new0(MemoryRegion, 1);

            /* SDK startup adds 0x80000 to both Video RAM destinations. */
            memory_region_init_alias(dma, NULL, "wl83-elf.video-dma", memory,
                                     0, region->size);
            memory_region_add_subregion(get_system_memory(), WL83_VIDEO_DMA_BASE,
                                        dma);
        }
    }
    if (machine->ram) {
        MemoryRegion *dma = g_new0(MemoryRegion, 1);

        memory_region_add_subregion(get_system_memory(), WL83_SDRAM_BASE,
                                    machine->ram);
        memory_region_init_alias(dma, NULL, "wl83-elf.sdram-dma", machine->ram,
                                 0, machine->ram_size);
        memory_region_add_subregion(get_system_memory(), WL83_SDRAM_DMA_BASE,
                                    dma);
    }
    if (s->xip_entry) {
        const struct WL83ELFRegion *code = &wl83_elf_regions[WL83_CODE];

        size = load_image_targphys(path, code->base, code->size, &error_fatal);
        if (size < 2 || s->xip_entry - code->base > size - 2) {
            error_report("wl83-elf: xip-entry %#x is outside the raw XIP image",
                         s->xip_entry);
            exit(EXIT_FAILURE);
        }
        boot->entry = s->xip_entry;
    } else if (!s->boot_nor && !nor_sdram) {
        size = load_elf(path, NULL, NULL, NULL, &boot->entry, NULL, NULL, NULL,
                        ELFDATA2LSB, WL83_ELF_EMACHINE, 0, 0);
        if (size <= 0) {
            error_report("Cannot load %s: %s", path, load_elf_strerror(size));
            exit(EXIT_FAILURE);
        }
    } else {
        boot->entry = nor_entry;
    }
    if (machine->firmware) {
        MemoryRegion *rom = g_new0(MemoryRegion, 1);

        memory_region_init_rom(rom, NULL, "wl83-elf.rom-api",
                               WL83_ROM_API_SIZE, &error_fatal);
        memory_region_add_subregion(get_system_memory(), WL83_ROM_API_BASE,
                                    rom);
        if (load_image_targphys(machine->firmware, WL83_ROM_API_BASE,
                               WL83_ROM_API_SIZE, &error_fatal) <= 0) {
            error_report("Empty WL83 ROM API image");
            exit(EXIT_FAILURE);
        }
    }
    boot->cpu = cpu_create(machine->cpu_type);
    boot->machine = s;
    if (machine->smp.cpus > 1) {
        s->secondary = cpu_create(machine->cpu_type);
        s->secondary->start_powered_off = true;
        PI32V2_CPU(boot->cpu)->lock_owner = &s->lock_owner;
        PI32V2_CPU(s->secondary)->lock_owner = &s->lock_owner;
    }
    for (size_t i = 0; i < ARRAY_SIZE(s->pmu); i++) {
        WL83CorePMU *pmu = &s->pmu[i];

        pmu->secondary = i != 0;
        pmu->cpu = i ? s->secondary : boot->cpu;
        memory_region_init_io(&pmu->iomem, OBJECT(s), &wl83_pmu_ops, pmu,
                              i ? "wl83-cpu1-pmu" : "wl83-cpu0-pmu",
                              sizeof(pmu->regs));
        memory_region_add_subregion(get_system_memory(),
                                    WL83_PMU_BASE + i * WL83_CORE_STRIDE,
                                    &pmu->iomem);
    }
    wl83_crc_init();
    s->p33 = wl83_p33_init(s->mclr,
                          s->efuse_configured ? s->efuse_pages : NULL,
                          s->adc_rtc_configured,
                          s->rtc_calendar_configured ? s->rtc_calendar : NULL,
                          boot->cpu);
    wl83_clock_init();
    memory_region_init_io(&s->rand64, OBJECT(s), &wl83_rand64_ops, s,
                          "wl83-rand64", 8);
    memory_region_add_subregion(get_system_memory(), WL83_RAND64_BASE,
                               &s->rand64);
    wl83_handoff_init(&s->sdtap_con, "wl83-sdtap.con", WL83_SDTAP_CON);
    /* The ELF mapping is ready as soon as the guest restores SFC enable. */
    s->sfctz_con.enable_status = WL83_SFCTZ_READY;
    wl83_handoff_init(&s->sfctz_con, "wl83-sfctz.con", WL83_SFCTZ_CON);
    wl83_handoff_init(&s->sfctz_ndec_sadr, "wl83-sfctz.ndec-sadr",
                      WL83_SFCTZ_NDEC_SADR);
    wl83_handoff_init(&s->sfctz_ndec_eadr, "wl83-sfctz.ndec-eadr",
                      WL83_SFCTZ_NDEC_EADR);
    wl83_handoff_init(&s->wla_con0, "wl83-wl-rfd.wla-con0", WL83_WLA_CON0);
    memory_region_init_io(&s->adc, OBJECT(s), &wl83_adc_ops, s, "wl83-adc", 8);
    memory_region_add_subregion(get_system_memory(), WL83_ADC_BASE, &s->adc);
    qemu_register_reset(wl83_adc_reset, s);
    wl83_handoff_init(&s->nsc_ns[0], "wl83-cpu0.nsc-ns", WL83_NSC_NS);
    if (s->secondary) {
        wl83_handoff_init(&s->nsc_ns[1], "wl83-cpu1.nsc-ns",
                          WL83_NSC_NS + WL83_CORE_STRIDE);
    }
    wl83_core_init(boot->cpu);
    if (s->mcpwm_storage) {
        wl83_pwm_init();
    }
    if (s->dma2d_poll) {
        wl83_dma2d_init(boot->cpu, wl83_elf_regions[WL83_RAM0].base,
                        wl83_elf_regions[WL83_RAM0].size,
                        WL83_SDRAM_DMA_BASE, machine->ram_size);
    }
    if (s->gpu_clear) {
        wl83_gpu_init(boot->cpu, wl83_elf_regions[WL83_RAM0].base,
                      wl83_elf_regions[WL83_RAM0].size,
                      WL83_SDRAM_DMA_BASE, machine->ram_size);
    }
    if (s->sdram_protection_storage) {
        wl83_sdram_protection_storage_init();
    }
    wl83_can_init(boot->cpu, s->canbus);
    iic = wl83_iic_init();
    wl83_ledc_init(boot->cpu, wl83_elf_regions[WL83_VIDEO].base,
                   wl83_elf_regions[WL83_VIDEO].size);
    s->adc_irq_cpu = boot->cpu;
    if (s->secondary) {
        wl83_core_init(s->secondary);
    }
    wl83_dcp_init(boot->cpu, wl83_elf_regions[WL83_RAM0].base,
                  wl83_elf_regions[WL83_RAM0].size,
                  wl83_elf_regions[WL83_CODE].base, code_size,
                  WL83_VIDEO_DMA_BASE, wl83_elf_regions[WL83_VIDEO].size,
                  WL83_SDRAM_BASE, WL83_SDRAM_DMA_BASE, machine->ram_size);
    if (s->spi1_flash || s->spi1_peer) {
        Chardev *peer = s->spi1_peer ? qemu_chr_find(s->spi1_peer) : NULL;

        if (s->spi1_peer && !peer) {
            error_report("wl83-elf: spi1-peer '%s' was not found",
                         s->spi1_peer);
            exit(EXIT_FAILURE);
        }
        spi1_cs = wl83_spi1_init(s->secondary, wl83_elf_regions[WL83_RAM0].base,
                                wl83_elf_regions[WL83_RAM0].size,
                                WL83_SDRAM_BASE, machine->ram_size,
                                peer, s->spi1_peer_no_cs);
    }
    if (s->spi2_peer) {
        Chardev *peer = qemu_chr_find(s->spi2_peer);

        if (!peer) {
            error_report("wl83-elf: spi2-peer '%s' was not found",
                         s->spi2_peer);
            exit(EXIT_FAILURE);
        }
        wl83_spi2_init(s->secondary, peer);
    }
    s->gpio_inputs = wl83_gpio_inputs_init(wl83_timer5_init(boot->cpu, s->secondary),
                                          s->gpcnt_capture ?
                                          wl83_gpcnt_init(boot->cpu) : NULL,
                                          s->gpio_inputs_configured,
                                          s->gpio_porta, s->gpio_portc,
                                          iic, s->gpio_iic);
    wl83_gpio_init(s->gpio_inputs, wl83_spitz_init(&s->nor_flash), spi1_cs,
                   s->spi1_peer ? 0 : 1, s->spi2_peer != NULL);
    if (s->touch_cst3240) {
        qemu_irq pa03 = wl83_gpio_preview_exti_init(s->gpio_inputs, boot->cpu,
                                                    s->secondary);

        scanout = wl83_cst3240_init(iic, pa03, s->dmm_width, s->dmm_height,
                                   s->touch_swap_xy, s->touch_x_mirror,
                                   s->touch_y_mirror, s->touch_script);
    }
    if (s->dmm_config || s->dmm_display) {
        wl83_dmm_init(boot->cpu, s->secondary, WL83_SDRAM_DMA_BASE,
                      machine->ram_size, s->dmm_display, s->dmm_width,
                      s->dmm_height, s->dmm_refresh_hz, scanout);
    }
    if (s->gpio_sd0a_configured) {
        wl83_gpio_sd0a_init(s->gpio_inputs, s->gpio_pd7_out, s->gpio_sdc_iomc0,
                           s->gpio_portd);
    }
    if (s->gpio_porte_configured) {
        wl83_gpio_porte_init(s->gpio_inputs, s->gpio_porte);
    }
    if (s->nor_mapping.raw_size) {
        /* SDK writes use SPITZ; the no-decode window reads the same array. */
        memory_region_init_io(&s->nor_raw, OBJECT(s), &wl83_nor_raw_ops, s,
                              "wl83-nor.raw", s->nor_mapping.raw_size);
        memory_region_add_subregion_overlap(get_system_memory(),
                                            s->nor_mapping.raw_address,
                                            &s->nor_raw, 1);
    }
    wl83_uart_init(boot->cpu);
    qemu_register_reset(wl83_elf_reset, boot);
}

static char *wl83_elf_get_mclr(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    switch (s->mclr) {
    case WL83_MCLR_OFF:
        return g_strdup("off");
    case WL83_MCLR_ON:
        return g_strdup("on");
    case WL83_MCLR_UNSET:
        return g_strdup("unset");
    }
    g_assert_not_reached();
}

static void wl83_elf_set_mclr(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (g_str_equal(value, "off")) {
        s->mclr = WL83_MCLR_OFF;
    } else if (g_str_equal(value, "on")) {
        s->mclr = WL83_MCLR_ON;
    } else if (g_str_equal(value, "unset")) {
        s->mclr = WL83_MCLR_UNSET;
    } else {
        error_setg(errp, "mclr must be on, off or unset");
    }
}

static char *wl83_elf_get_efuse_pages(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (!s->efuse_configured) {
        return g_strdup("unset");
    }
    return g_strdup_printf("0x%08" PRIx32 ":0x%08" PRIx32,
                           s->efuse_pages[0], s->efuse_pages[1]);
}

static void wl83_elf_set_efuse_pages(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    uint64_t page0, page1;
    const char *sep;

    if (g_str_equal(value, "unset")) {
        s->efuse_configured = false;
        return;
    }
    if (qemu_strtou64(value, &sep, 0, &page0) || *sep != ':' ||
        qemu_strtou64(sep + 1, NULL, 0, &page1) ||
        page0 > UINT32_MAX || page1 > UINT32_MAX) {
        error_setg(errp, "efuse-pages must be PAGE0:PAGE1 (32-bit values) or unset");
        return;
    }
    s->efuse_pages[0] = page0;
    s->efuse_pages[1] = page1;
    s->efuse_configured = true;
}

static char *wl83_elf_get_adc_samples(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (!s->adc_configured) {
        return g_strdup("unset");
    }
    if (s->adc_pd00_configured) {
        return g_strdup_printf("0x%04x:0x%04x:0x%04x", s->adc_vbat, s->adc_vbg,
                               s->adc_pd00);
    }
    return g_strdup_printf("0x%04x:0x%04x", s->adc_vbat, s->adc_vbg);
}

static void wl83_elf_set_adc_samples(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    uint64_t vbat, vbg, pd00 = 0;
    const char *sep;
    bool have_pd00;

    if (g_str_equal(value, "unset")) {
        s->adc_configured = false;
        s->adc_pd00_configured = false;
        return;
    }
    if (qemu_strtou64(value, &sep, 0, &vbat) || *sep != ':' ||
        qemu_strtou64(sep + 1, &sep, 0, &vbg) || vbat >= UINT16_MAX ||
        vbg >= UINT16_MAX || (*sep && *sep != ':') ||
        (*sep == ':' && (qemu_strtou64(sep + 1, NULL, 0, &pd00) ||
                         pd00 >= UINT16_MAX))) {
        error_setg(errp, "adc-samples must be VBAT:VBG[:PD00] (0..65534) or unset");
        return;
    }
    have_pd00 = *sep == ':';
    s->adc_vbat = vbat;
    s->adc_vbg = vbg;
    s->adc_pd00 = pd00;
    s->adc_pd00_configured = have_pd00;
    s->adc_configured = true;
}

static char *wl83_elf_get_rtc_adc_samples(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (!s->adc_rtc_configured) {
        return g_strdup("unset");
    }
    return g_strdup_printf("%u:%u", s->adc_rtc_pd_set, s->adc_rtc_pd_clear);
}

static void wl83_elf_set_rtc_adc_samples(Object *obj, const char *value,
                                        Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    const char *sep;
    uint64_t pd_set, pd_clear;

    if (s->p33) {
        error_setg(errp, "rtc-adc-samples is a machine initialization option");
        return;
    }
    if (g_str_equal(value, "unset")) {
        s->adc_rtc_configured = false;
        return;
    }
    if (qemu_strtou64(value, &sep, 0, &pd_set) || *sep != ':' ||
        qemu_strtou64(sep + 1, NULL, 0, &pd_clear) ||
        pd_set >= UINT16_MAX || pd_clear >= UINT16_MAX) {
        error_setg(errp, "rtc-adc-samples must be PD_SET:PD_CLEAR (0..65534) or unset");
        return;
    }
    s->adc_rtc_pd_set = pd_set;
    s->adc_rtc_pd_clear = pd_clear;
    s->adc_rtc_configured = true;
}

static char *wl83_elf_get_rtc_calendar(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (!s->rtc_calendar_configured) {
        return g_strdup("unset");
    }
    return g_strdup_printf("%" PRIu64 ":%" PRIu64,
                           s->rtc_calendar[0], s->rtc_calendar[1]);
}

static void wl83_elf_set_rtc_calendar(Object *obj, const char *value,
                                    Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    const char *sep;
    uint64_t seconds, alarm;

    if (s->p33) {
        error_setg(errp, "rtc-calendar is a machine initialization option");
        return;
    }
    if (g_str_equal(value, "unset")) {
        s->rtc_calendar_configured = false;
        return;
    }
    if (qemu_strtou64(value, &sep, 10, &seconds) || *sep != ':' ||
        qemu_strtou64(sep + 1, NULL, 10, &alarm) ||
        seconds >= WL83_RTC_CALENDAR_SECONDS ||
        alarm >= WL83_RTC_CALENDAR_SECONDS) {
        error_setg(errp, "rtc-calendar must be TIME:ALARM in seconds since "
                   "2000-01-01 (each below %" PRIu64 ") or unset",
                   WL83_RTC_CALENDAR_SECONDS);
        return;
    }
    s->rtc_calendar[0] = seconds;
    s->rtc_calendar[1] = alarm;
    s->rtc_calendar_configured = true;
}

static char *wl83_elf_get_gpio_inputs(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (!s->gpio_inputs_configured) {
        return g_strdup("unset");
    }
    return g_strdup_printf("0x%08x:0x%08x", s->gpio_porta, s->gpio_portc);
}

static void wl83_elf_set_gpio_inputs(Object *obj, const char *value,
                                     Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    const char *sep;
    uint64_t porta, portc;

    if (g_str_equal(value, "unset")) {
        if (s->gpio_inputs && s->gpio_inputs_configured) {
            error_setg(errp, "gpio-inputs must stay mapped after machine initialization");
            return;
        }
        s->gpio_inputs_configured = false;
        return;
    }
    if (qemu_strtou64(value, &sep, 0, &porta) || *sep != ':' ||
        qemu_strtou64(sep + 1, NULL, 0, &portc) ||
        porta > UINT32_MAX || portc > UINT32_MAX) {
        error_setg(errp, "gpio-inputs must be PORTA:PORTC (32-bit) or unset");
        return;
    }
    if (s->gpio_inputs && !s->gpio_inputs_configured) {
        error_setg(errp, "configure gpio-inputs at startup to drive GPIO levels");
        return;
    }
    s->gpio_porta = porta;
    s->gpio_portc = portc;
    s->gpio_inputs_configured = true;
    if (s->gpio_inputs) {
        wl83_gpio_inputs_set(s->gpio_inputs, porta, portc);
    }
}

static char *wl83_elf_get_gpio_porte(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    return s->gpio_porte_configured ? g_strdup_printf("0x%08x", s->gpio_porte)
                                    : g_strdup("unset");
}

static void wl83_elf_set_gpio_porte(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    uint64_t levels;

    if (s->gpio_inputs) {
        error_setg(errp, "configure gpio-porte at startup");
        return;
    }
    if (g_str_equal(value, "unset")) {
        s->gpio_porte_configured = false;
        return;
    }
    if (parse_uint_full(value, 0, &levels) || levels > UINT32_MAX) {
        error_setg(errp, "gpio-porte must be a 32-bit input value or unset");
        return;
    }
    s->gpio_porte = levels;
    s->gpio_porte_configured = true;
}

static char *wl83_elf_get_gpio_sd0a(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (!s->gpio_sd0a_configured) {
        return g_strdup("unset");
    }
    return g_strdup_printf("0x%08x:0x%08x:0x%08x", s->gpio_pd7_out,
                           s->gpio_sdc_iomc0, s->gpio_portd);
}

static void wl83_elf_set_gpio_sd0a(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    const char *sep;
    uint64_t omap, iomc, portd;

    if (s->gpio_inputs) {
        error_setg(errp, "configure gpio-sd0a at startup");
        return;
    }
    if (g_str_equal(value, "unset")) {
        s->gpio_sd0a_configured = false;
        return;
    }
    if (parse_uint(value, &sep, 0, &omap) || *sep != ':' ||
        parse_uint(sep + 1, &sep, 0, &iomc) || *sep != ':' ||
        parse_uint_full(sep + 1, 0, &portd) ||
        omap > UINT32_MAX || iomc > UINT32_MAX || portd > UINT32_MAX) {
        error_setg(errp, "gpio-sd0a must be PD7_OUT:SDC_IOMC0:PORTD_IN (32-bit) or unset");
        return;
    }
    s->gpio_pd7_out = omap;
    s->gpio_sdc_iomc0 = iomc;
    s->gpio_portd = portd;
    s->gpio_sd0a_configured = true;
}

static const char * const wl83_gpio_iic_routes[] = {
    [WL83_GPIO_IIC_OFF] = "off",
    [WL83_GPIO_IIC_PA06_PA07] = "pa06-pa07",
    [WL83_GPIO_IIC_PB04_PB02] = "pb04-pb02",
};

static char *wl83_elf_get_gpio_iic(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    return g_strdup(wl83_gpio_iic_routes[s->gpio_iic]);
}

static void wl83_elf_set_gpio_iic(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (s->gpio_inputs) {
        error_setg(errp, "configure gpio-iic at startup");
        return;
    }
    for (size_t i = 0; i < ARRAY_SIZE(wl83_gpio_iic_routes); i++) {
        if (g_str_equal(value, wl83_gpio_iic_routes[i])) {
            s->gpio_iic = i;
            return;
        }
    }
    error_setg(errp, "gpio-iic must be off, pa06-pa07 or pb04-pb02");
}

static char *wl83_elf_get_boot_handoff(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    return g_strdup_printf("0x%08x:0x%08x", s->boot_info_addr, s->cpu1_ssp);
}

static void wl83_elf_set_boot_handoff(Object *obj, const char *value,
                                     Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    const char *sep;
    uint64_t info, ssp;

    if (parse_uint(value, &sep, 0, &info) || *sep != ':' ||
        parse_uint_full(sep + 1, 0, &ssp) ||
        info > UINT32_MAX || ssp > UINT32_MAX || ((info | ssp) & 3)) {
        error_setg(errp, "boot-handoff requires two 32-bit aligned addresses"
                   " (BOOT_INFO:CPU1_SSP)");
        return;
    }
    s->boot_info_addr = info;
    s->cpu1_ssp = ssp;
}

static char *wl83_elf_get_xip_entry(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    return g_strdup_printf("0x%08x", s->xip_entry);
}

static bool wl83_elf_get_boot_nor(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->boot_nor;
}

static void wl83_elf_set_boot_nor(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->boot_nor = value;
}

static bool wl83_elf_get_nor_tail(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->nor_tail;
}

static void wl83_elf_set_nor_tail(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->nor_tail = value;
}

static bool wl83_elf_get_nor_fill_xip(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->nor_fill_xip;
}

static void wl83_elf_set_nor_fill_xip(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->nor_fill_xip = value;
}

static bool wl83_elf_get_dma2d_poll(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->dma2d_poll;
}

static void wl83_elf_set_dma2d_poll(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->dma2d_poll = value;
}

static bool wl83_elf_get_gpu_clear(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->gpu_clear;
}

static void wl83_elf_set_gpu_clear(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->gpu_clear = value;
}

static bool wl83_elf_get_dmm_config(Object *obj, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    return s->dmm_config || s->dmm_display;
}

static void wl83_elf_set_dmm_config(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->dmm_config = value;
}

typedef struct WL83PreviewOption {
    size_t offset;
    unsigned max;
} WL83PreviewOption;

static void wl83_preview_get_number(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    WL83PreviewOption *option = opaque;
    uint32_t value = *(uint32_t *)((uint8_t *)obj + option->offset);

    visit_type_uint32(v, name, &value, errp);
}

static void wl83_preview_set_number(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    WL83PreviewOption *option = opaque;
    uint32_t value;

    if (WL83_ELF_MACHINE(obj)->gpio_inputs) {
        error_setg(errp, "configure %s at startup", name);
        return;
    }
    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (!value || value > option->max) {
        error_setg(errp, "%s must be between 1 and %u", name, option->max);
        return;
    }
    *(uint32_t *)((uint8_t *)obj + option->offset) = value;
}

static void wl83_preview_get_bool(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    bool value = *(bool *)((uint8_t *)obj + GPOINTER_TO_SIZE(opaque));

    visit_type_bool(v, name, &value, errp);
}

static void wl83_preview_set_bool(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    bool *value = (bool *)((uint8_t *)obj + GPOINTER_TO_SIZE(opaque));

    if (WL83_ELF_MACHINE(obj)->gpio_inputs) {
        error_setg(errp, "configure %s at startup", name);
        return;
    }
    visit_type_bool(v, name, value, errp);
}

static char *wl83_elf_get_dmm_format(Object *obj, Error **errp)
{
    return g_strdup("rgb565");
}

static void wl83_elf_set_dmm_format(Object *obj, const char *value, Error **errp)
{
    if (!g_str_equal(value, "rgb565")) {
        error_setg(errp, "unsupported dmm-format '%s', expected rgb565", value);
    }
}

static char *wl83_elf_get_touch_panel(Object *obj, Error **errp)
{
    return g_strdup(WL83_ELF_MACHINE(obj)->touch_cst3240 ? "cst3240" : "none");
}

static void wl83_elf_set_touch_panel(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (s->gpio_inputs) {
        error_setg(errp, "configure touch-panel at startup");
    } else if (g_str_equal(value, "none") || g_str_equal(value, "cst3240")) {
        s->touch_cst3240 = g_str_equal(value, "cst3240");
    } else {
        error_setg(errp, "touch-panel must be none or cst3240");
    }
}

static char *wl83_elf_get_touch_script(Object *obj, Error **errp)
{
    return g_strdup(WL83_ELF_MACHINE(obj)->touch_script ?: "");
}

static void wl83_elf_set_touch_script(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (s->gpio_inputs) {
        error_setg(errp, "configure touch-script at startup");
        return;
    }
    g_free(s->touch_script);
    s->touch_script = *value ? g_strdup(value) : NULL;
}

static void wl83_preview_properties(ObjectClass *oc)
{
    static const struct {
        const char *name, *desc;
        size_t offset;
    } flags[] = {
        { "dmm-display", "Enable the synthetic AC792N scanout preview",
          offsetof(WL83ELFMachineState, dmm_display) },
        { "swap-x-y", "Swap CST3240 report axes after mirroring",
          offsetof(WL83ELFMachineState, touch_swap_xy) },
        { "x-mirror", "Mirror the CST3240 display X coordinate",
          offsetof(WL83ELFMachineState, touch_x_mirror) },
        { "y-mirror", "Mirror the CST3240 display Y coordinate",
          offsetof(WL83ELFMachineState, touch_y_mirror) },
    };
    static struct {
        const char *name, *desc;
        WL83PreviewOption option;
    } numbers[] = {
        { "dmm-width", "Preview scanout width in pixels",
          { offsetof(WL83ELFMachineState, dmm_width), WL83_DMM_MAX_DIMENSION } },
        { "dmm-height", "Preview scanout height in pixels",
          { offsetof(WL83ELFMachineState, dmm_height), WL83_DMM_MAX_DIMENSION } },
        { "dmm-refresh-hz", "Synthetic preview frame rate",
          { offsetof(WL83ELFMachineState, dmm_refresh_hz), 1000 } },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(flags); i++) {
        object_class_property_add(oc, flags[i].name, "bool", &bool_type_info,
                                  wl83_preview_get_bool, wl83_preview_set_bool,
                                  NULL, GSIZE_TO_POINTER(flags[i].offset));
        object_class_property_set_description(oc, flags[i].name, flags[i].desc);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(numbers); i++) {
        object_class_property_add(oc, numbers[i].name, "uint32", &uint32_type_info,
                                  wl83_preview_get_number,
                                  wl83_preview_set_number, NULL,
                                  &numbers[i].option);
        object_class_property_set_description(oc, numbers[i].name,
                                              numbers[i].desc);
    }
    object_class_property_add_str(oc, "dmm-format", wl83_elf_get_dmm_format,
                                  wl83_elf_set_dmm_format);
    object_class_property_set_description(oc, "dmm-format",
                                          "Preview pixel format (rgb565)");
    object_class_property_add_str(oc, "touch-panel", wl83_elf_get_touch_panel,
                                  wl83_elf_set_touch_panel);
    object_class_property_set_description(oc, "touch-panel",
                                          "Preview touch panel (none or cst3240)");
    object_class_property_add_str(oc, "touch-script", wl83_elf_get_touch_script,
                                  wl83_elf_set_touch_script);
    object_class_property_set_description(oc, "touch-script",
                                          "JSON file of preview touch events");
}

static bool wl83_elf_get_gpcnt_capture(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->gpcnt_capture;
}

static void wl83_elf_set_gpcnt_capture(Object *obj, bool value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    if (s->gpio_inputs) {
        error_setg(errp, "configure gpcnt-capture at startup");
        return;
    }
    s->gpcnt_capture = value;
}

static bool wl83_elf_get_mcpwm_storage(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->mcpwm_storage;
}

static void wl83_elf_set_mcpwm_storage(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->mcpwm_storage = value;
}

static bool wl83_elf_get_sdram_protection_storage(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->sdram_protection_storage;
}

static void wl83_elf_set_sdram_protection_storage(Object *obj, bool value,
                                                 Error **errp)
{
    WL83_ELF_MACHINE(obj)->sdram_protection_storage = value;
}

static bool wl83_elf_get_spi1_flash(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->spi1_flash;
}

static void wl83_elf_set_spi1_flash(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->spi1_flash = value;
}

static char *wl83_elf_get_spi1_peer(Object *obj, Error **errp)
{
    return g_strdup(WL83_ELF_MACHINE(obj)->spi1_peer);
}

static void wl83_elf_set_spi1_peer(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    g_free(s->spi1_peer);
    s->spi1_peer = g_strdup(value);
}

static bool wl83_elf_get_spi1_peer_no_cs(Object *obj, Error **errp)
{
    return WL83_ELF_MACHINE(obj)->spi1_peer_no_cs;
}

static void wl83_elf_set_spi1_peer_no_cs(Object *obj, bool value, Error **errp)
{
    WL83_ELF_MACHINE(obj)->spi1_peer_no_cs = value;
}

static char *wl83_elf_get_spi2_peer(Object *obj, Error **errp)
{
    return g_strdup(WL83_ELF_MACHINE(obj)->spi2_peer);
}

static void wl83_elf_set_spi2_peer(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    g_free(s->spi2_peer);
    s->spi2_peer = g_strdup(value);
}

static void wl83_elf_finalize(Object *obj)
{
    g_free(WL83_ELF_MACHINE(obj)->spi1_peer);
    g_free(WL83_ELF_MACHINE(obj)->spi2_peer);
}

static void wl83_elf_set_xip_entry(Object *obj, const char *value, Error **errp)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);
    const struct WL83ELFRegion *code = &wl83_elf_regions[WL83_CODE];
    uint64_t entry;

    if (parse_uint_full(value, 0, &entry) || (entry & 1) ||
        (entry && (entry < code->base || entry >= code->base + code->size))) {
        error_setg(errp, "xip-entry requires 0 or a halfword-aligned address "
                   "in the WL83 XIP window");
        return;
    }
    s->xip_entry = entry;
}

static void wl83_elf_get_xip_size(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    uint64_t size = WL83_ELF_MACHINE(obj)->xip_size;

    visit_type_size(v, name, &size, errp);
}

static void wl83_elf_set_xip_size(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    uint64_t size;

    if (!visit_type_size(v, name, &size, errp)) {
        return;
    }
    if (size > WL83_XIP_MAX_SIZE) {
        error_setg(errp, "xip-size must be at most 32 MiB");
        return;
    }
    WL83_ELF_MACHINE(obj)->xip_size = size;
}

static void wl83_elf_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "AC792N (WL83) SDK direct-boot debug machine";
    mc->init = wl83_elf_init;
    mc->default_cpu_type = TYPE_PI32V2_R3_CPU;
    mc->default_ram_id = "wl83-elf.sdram";
    mc->default_ram_size = 2 * MiB;
    mc->max_cpus = 2;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
    wl83_preview_properties(oc);
    object_class_property_add_str(oc, "mclr", wl83_elf_get_mclr,
                                  wl83_elf_set_mclr);
    object_class_property_set_description(oc, "mclr",
        "Initial P33 MCLR state for ELF direct boot (on, off or unset)");
    object_class_property_add_str(oc, "efuse-pages", wl83_elf_get_efuse_pages,
                                  wl83_elf_set_efuse_pages);
    object_class_property_set_description(oc, "efuse-pages",
        "Test values for two read-only eFuse pages (PAGE0:PAGE1 or unset)");
    object_class_property_add_str(oc, "adc-samples", wl83_elf_get_adc_samples,
                                  wl83_elf_set_adc_samples);
    object_class_property_set_description(oc, "adc-samples",
        "Test ADC results for the PMU channels and PD00 (VBAT:VBG[:PD00])");
    object_class_property_add_str(oc, "rtc-adc-samples",
                                  wl83_elf_get_rtc_adc_samples,
                                  wl83_elf_set_rtc_adc_samples);
    object_class_property_set_description(oc, "rtc-adc-samples",
        "Test ADC results for RTC detector channel 3 (PD_SET:PD_CLEAR or unset)");
    object_class_property_add_str(oc, "rtc-calendar",
                                  wl83_elf_get_rtc_calendar,
                                  wl83_elf_set_rtc_calendar);
    object_class_property_set_description(oc, "rtc-calendar",
        "Initial RTC time and alarm in seconds since 2000-01-01 (TIME:ALARM)");
    object_class_property_add_str(oc, "gpio-inputs", wl83_elf_get_gpio_inputs,
                                  wl83_elf_set_gpio_inputs);
    object_class_property_set_description(oc, "gpio-inputs",
        "External test levels for PORTA.IN and PORTC.IN (PORTA:PORTC or unset)");
    object_class_property_add_str(oc, "gpio-porte", wl83_elf_get_gpio_porte,
                                  wl83_elf_set_gpio_porte);
    object_class_property_set_description(oc, "gpio-porte",
        "External test levels for PORTE.IN (32-bit value or unset)");
    object_class_property_add_str(oc, "gpio-sd0a", wl83_elf_get_gpio_sd0a,
                                  wl83_elf_set_gpio_sd0a);
    object_class_property_set_description(oc, "gpio-sd0a",
        "SD0 group A clock probe (PD7_OUT:SDC_IOMC0:PORTD_IN or unset)");
    object_class_property_add_str(oc, "gpio-iic", wl83_elf_get_gpio_iic,
                                  wl83_elf_set_gpio_iic);
    object_class_property_set_description(oc, "gpio-iic",
        "GPIO I2C SCL/SDA route (off, pa06-pa07 or pb04-pb02)");
    object_class_property_add_str(oc, "boot-handoff",
                                  wl83_elf_get_boot_handoff,
                                  wl83_elf_set_boot_handoff);
    object_class_property_set_description(oc, "boot-handoff",
        "Direct boot input for CPU0 R0 and CPU1 SSP (BOOT_INFO:CPU1_SSP)");
    object_class_property_add_str(oc, "xip-entry", wl83_elf_get_xip_entry,
                                  wl83_elf_set_xip_entry);
    object_class_property_set_description(oc, "xip-entry",
        "Entry address for a raw -kernel image mapped at 0x08000000 (0 for ELF)");
    object_class_property_add(oc, "xip-size", "size", &size_type_info,
                              wl83_elf_get_xip_size,
                              wl83_elf_set_xip_size, NULL, NULL);
    object_class_property_set_description(oc, "xip-size",
        "Minimum ELF XIP window size for packed application data (bytes)");
    object_class_property_add_bool(oc, "boot-nor", wl83_elf_get_boot_nor,
                                   wl83_elf_set_boot_nor);
    object_class_property_set_description(oc, "boot-nor",
        "Direct application boot from a key-0xffff SDK NOR image on MTD");
    object_class_property_add_bool(oc, "nor-tail", wl83_elf_get_nor_tail,
                                   wl83_elf_set_nor_tail);
    object_class_property_set_description(oc, "nor-tail",
        "Expose the live SDK MTD NOR no-decode tail alongside an ELF kernel");
    object_class_property_add_bool(oc, "nor-fill-xip",
                                   wl83_elf_get_nor_fill_xip,
                                   wl83_elf_set_nor_fill_xip);
    object_class_property_set_description(oc, "nor-fill-xip",
        "Verify ELF data and fill XIP and SDRAM from the paired SDK MTD NOR");
    object_class_property_add_bool(oc, "dma2d-poll", wl83_elf_get_dma2d_poll,
                                   wl83_elf_set_dma2d_poll);
    object_class_property_set_description(oc, "dma2d-poll",
        "Enable WL83 DMA2D RGB565 transfers with polling or SDK IRQ 82");
    object_class_property_add_bool(oc, "gpu-clear", wl83_elf_get_gpu_clear,
                                   wl83_elf_set_gpu_clear);
    object_class_property_set_description(oc, "gpu-clear",
        "Enable the synchronous WL83 GPU RGB565 window clear model");
    object_class_property_add_bool(oc, "dmm-config", wl83_elf_get_dmm_config,
                                   wl83_elf_set_dmm_config);
    object_class_property_set_description(oc, "dmm-config",
        "Enable WL83 DMM configuration register storage while scanout is off");
    object_class_property_add_bool(oc, "mcpwm-storage",
                                   wl83_elf_get_mcpwm_storage,
                                   wl83_elf_set_mcpwm_storage);
    object_class_property_set_description(oc, "mcpwm-storage",
        "Trace MCPWM register storage without emulating PWM output");
    object_class_property_add_bool(oc, "gpcnt-capture",
                                   wl83_elf_get_gpcnt_capture,
                                   wl83_elf_set_gpcnt_capture);
    object_class_property_set_description(oc, "gpcnt-capture",
        "Count virtual GPIO rising edges in the SDK's PLL96 GPCNT window");
    object_class_property_add_bool(oc, "sdram-protection-storage",
                                   wl83_elf_get_sdram_protection_storage,
                                   wl83_elf_set_sdram_protection_storage);
    object_class_property_set_description(oc, "sdram-protection-storage",
        "Trace SDRAM protection registers without enforcing permissions");
    object_class_property_add_bool(oc, "spi1-flash", wl83_elf_get_spi1_flash,
                                   wl83_elf_set_spi1_flash);
    object_class_property_set_description(oc, "spi1-flash",
        "Connect an independent W25Q64 to SPI1 with PA01 chip select");
    object_class_property_add_str(oc, "spi2-peer", wl83_elf_get_spi2_peer,
                                  wl83_elf_set_spi2_peer);
    object_class_property_add_str(oc, "spi1-peer", wl83_elf_get_spi1_peer,
                                  wl83_elf_set_spi1_peer);
    object_class_property_set_description(oc, "spi1-peer",
                                          "SPI1 byte-stream peer on PA00 CS");
    object_class_property_add_bool(oc, "spi1-peer-no-cs",
                                   wl83_elf_get_spi1_peer_no_cs,
                                   wl83_elf_set_spi1_peer_no_cs);
    object_class_property_set_description(oc, "spi1-peer-no-cs",
                                          "Keep the SPI1 byte peer selected");
    object_class_property_set_description(oc, "spi2-peer",
        "SPI2 byte-stream peer for slave RX and master TX");
    object_class_property_add_link(oc, "canbus", TYPE_CAN_BUS,
                                   offsetof(WL83ELFMachineState, canbus),
                                   object_property_allow_set_link,
                                   OBJ_PROP_LINK_STRONG);
    object_class_property_set_description(oc, "canbus",
        "Virtual CAN bus connected to the WL83 CAN controller");
}

static void wl83_elf_instance_init(Object *obj)
{
    WL83ELFMachineState *s = WL83_ELF_MACHINE(obj);

    s->dmm_width = WL83_DMM_DEFAULT_WIDTH;
    s->dmm_height = WL83_DMM_DEFAULT_HEIGHT;
    s->dmm_refresh_hz = WL83_DMM_DEFAULT_HZ;
}

static void wl83_elf_instance_finalize(Object *obj)
{
    g_free(WL83_ELF_MACHINE(obj)->touch_script);
}

static const TypeInfo wl83_elf_machine_type = {
    .name = TYPE_WL83_ELF_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(WL83ELFMachineState),
    .instance_init = wl83_elf_instance_init,
    .instance_finalize = wl83_elf_instance_finalize,
    .instance_finalize = wl83_elf_finalize,
    .class_init = wl83_elf_class_init,
};

static void wl83_elf_register_types(void)
{
    type_register_static(&wl83_elf_machine_type);
}

type_init(wl83_elf_register_types)
