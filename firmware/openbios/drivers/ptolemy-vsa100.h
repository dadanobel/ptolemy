/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Mac FCode at 0x3ed, 0x414 and 0x43b reserves room for later BAR resizing. */
static uint32_t vsa_bar_reservation(unsigned reg, uint32_t probed)
{
    const uint32_t reserve = reg < 2 ? 0x10000000u : reg == 2 ? 0x1000u : 0;
    return probed < reserve ? reserve : probed;
}

/* OS 9 NDRV 0x36b8 requests four matching PCI and logical address entries. */
static unsigned vsa_ndrv_size(const uint8_t *rom, unsigned size)
{
    unsigned i, count, end;
    if (size < 40 || memcmp(rom, "Joy!peffpwpc", 12) != 0)
        return 0;
    count = ((unsigned)rom[32] << 8) | rom[33];
    if (!count || count > (size - 40) / 28)
        return 0;
    end = 40 + count * 28;
    for (i = 0; i < count; i++) {
        const uint8_t *p = rom + 40 + i * 28;
        uint32_t packed = (uint32_t)p[16] << 24 | (uint32_t)p[17] << 16 |
                          (uint32_t)p[18] << 8 | p[19];
        uint32_t offset = (uint32_t)p[20] << 24 | (uint32_t)p[21] << 16 |
                          (uint32_t)p[22] << 8 | p[23];
        if (offset > size || packed > size - offset)
            return 0;
        if (offset + packed > end)
            end = offset + packed;
    }
    return end;
}

static void vsa_properties(phandle_t ph, pci_addr addr, pci_config_t *c)
{
    static const unsigned bars[] = { 0, 1, 2, 6 };
    char name[32], slot[16];
    u32 reg[25], assigned[20], logical[4];
    unsigned j, n = 0, fn = PCI_FN(addr);

    if (fn)
        snprintf(name, sizeof(name), "3dfx,Voodoo5,Slave%u", fn);
    else
        snprintf(name, sizeof(name), "3dfx,Voodoo5");
    set_property(ph, "name", name, strlen(name) + 1);
    snprintf(slot, sizeof(slot), "SLOT-%u", (unsigned)PCI_DEV(addr));
    set_property(ph, "AAPL,slot-name", slot, strlen(slot) + 1);
    pci_encode_phys_addr(reg, 0, CONFIGURATION_SPACE, c->dev, 0, 0);
    pci_encode_size(reg + 3, 0);
    for (j = 0; j < sizeof(bars) / sizeof(bars[0]); j++) {
        unsigned i = bars[j];
        unsigned offset = i == 6 ? PCI_ROM_ADDRESS : PCI_BASE_ADDR_0 + 4 * i;
        uint32_t mask;
        int flags, space;
        if (!c->sizes[i])
            continue;
        pci_decode_pci_addr(c->assigned[i], &flags, &space, &mask);
        if (i == 6) {
            flags = 0;
            space = MEMORY_SPACE_32;
            mask = 0x7ff;
        }
        pci_encode_phys_addr(reg + 5 + 5*n, 0, space, c->dev, offset, 0);
        pci_encode_size(reg + 8 + 5*n, c->sizes[i]);
        pci_encode_phys_addr(assigned + 5*n, flags | IS_NOT_RELOCATABLE,
                             space, c->dev, offset, c->assigned[i] & ~mask);
        pci_encode_size(assigned + 3 + 5*n, c->sizes[i]);
        logical[n++] = pci_bus_addr_to_host_addr(space, c->assigned[i] & ~mask);
    }
    set_property(ph, "reg", (char *)reg, (n + 1) * 5 * sizeof(u32));
    if (n) {
        set_property(ph, "assigned-addresses", (char *)assigned, n * 5 * sizeof(u32));
        set_property(ph, "AAPL,address", (char *)logical, n * sizeof(u32));
    }
    if (fn) {
        if (fn == 1) {
            /* The Mac NDRV aliases both BAR2s, then switches I/O ownership via PCI Command. */
            uint16_t cmd = pci_config_read16(addr, PCI_COMMAND);
            pci_config_write16(addr, PCI_COMMAND, cmd & ~PCI_COMMAND_IO);
        }
        feval("\" device_type\" delete-property");
        set_int_property(ph, "slave-id", fn);
        return;
    }
    set_property(ph, "device_type", "display", sizeof("display"));
    set_property(ph, "model", "Voodoo5", sizeof("Voodoo5"));
    if (n != 4)
        return;
    {
        const uint8_t *rom = (const uint8_t *)pci_bus_addr_to_host_addr(
            MEMORY_SPACE_32, c->assigned[6] & ~0x7ffU);
        uint32_t previous = pci_config_read32(addr, PCI_ROM_ADDRESS);
        unsigned bytes;
        pci_config_write32(addr, PCI_ROM_ADDRESS, previous | PCI_ROM_ADDRESS_ENABLE);
        bytes = vsa_ndrv_size(rom, c->sizes[6]);
        if (bytes)
            set_property(ph, "driver,AAPL,MacOS,PowerPC", (const char *)rom, bytes);
        pci_config_write32(addr, PCI_ROM_ADDRESS, previous);
    }
    set_int_property(ph, "address", logical[1]);
    set_int_property(ph, "width", 640);
    set_int_property(ph, "height", 480);
    set_int_property(ph, "depth", 8);
    set_int_property(ph, "linebytes", 640);
    /* ponytail: no boot screen on the V5 - its FCode (ptolemy-vsa100.fs) stops Open Firmware before the boot (u752 V5j:
     * "of_startup returned!"), and before c239 it never ran (the V5 ran the Radeon FCode, which threw). */
}
