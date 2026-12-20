static uint32_t gpt_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t gpt_get64(const uint8_t *p)
{
    return gpt_get32(p) | (uint64_t)gpt_get32(p + 4) << 32;
}

static void gpt_put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}

static uint32_t gpt_crc(const uint8_t *p, size_t size)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= p[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

static int gpt_read_sector(struct ans_core *core, uint64_t lba, uint8_t *buffer)
{
    int r = scope_read_block(core, lba);
    if (r != ANS_OK)
        return r;
    for (size_t i = 0; i < ANS_GPT_SECTOR; i += 4)
        gpt_put32(buffer + i, ans_dma_read32(core, &core->nvme.identify, i));
    return ANS_OK;
}

static int gpt_load_copy(struct ans_core *core, struct ans_gpt_copy *copy, bool primary)
{
    uint64_t last = core->info.blocks - 1;
    copy->header_lba = primary ? 1 : last;
    copy->first = primary ? 2 : last - ANS_GPT_TABLE_BLOCKS;

    uint8_t *header = copy->header;
    int r = gpt_read_sector(core, copy->header_lba, header);
    if (r != ANS_OK)
        return r;
    if (gpt_get64(header) != 0x5452415020494645ull ||
        gpt_get32(header + 12) != 92 ||
        gpt_get64(header + 24) != copy->header_lba ||
        gpt_get64(header + 32) != (primary ? last : 1) ||
        gpt_get64(header + 40) < 2 + ANS_GPT_TABLE_BLOCKS ||
        gpt_get64(header + 48) >= last - ANS_GPT_TABLE_BLOCKS ||
        gpt_get64(header + 72) != copy->first ||
        gpt_get32(header + 80) != 128 || gpt_get32(header + 84) != 128)
        return ANS_ERR_INVALID;

    uint32_t header_crc = gpt_get32(header + 16);
    gpt_put32(header + 16, 0);
    if (header_crc != gpt_crc(header, 92))
        return ANS_ERR_INVALID;
    for (size_t i = 0; i < ANS_GPT_TABLE_BLOCKS; ++i) {
        r = gpt_read_sector(core, copy->first + i, copy->table + i * ANS_GPT_SECTOR);
        if (r != ANS_OK)
            return r;
    }
    return gpt_get32(header + 88) == gpt_crc(copy->table, sizeof(copy->table)) ?
           ANS_OK : ANS_ERR_INVALID;
}

static int gpt_select_esp(struct ans_core *core, struct ans_gpt_copy *copy)
{
    static const uint8_t esp[16] = {
        0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
        0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b,
    };
    static const uint8_t basic[16] = {
        0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
        0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7,
    };
    static const uint8_t linux_data[16] = {
        0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
        0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4,
    };
    const struct ans_write_scope *boot = &core->config.boot_write_scope;
    uint8_t *windows = NULL;
    uint8_t *aurora = NULL;
    for (size_t i = 0; i < sizeof(copy->table); i += 128) {
        uint8_t *entry = copy->table + i;
        uint64_t type0 = gpt_get64(entry), type1 = gpt_get64(entry + 8);
        uint64_t id0 = gpt_get64(entry + 16), id1 = gpt_get64(entry + 24);

        if (type0 == gpt_get64(esp) && type1 == gpt_get64(esp + 8)) {
            if (aurora || id0 != 0x4d0841c5217fdfdbull || id1 != 0xb7336405c50e63b6ull)
                return ANS_ERR_INVALID;
            aurora = entry;
        }
        if (id0 == boot->guid[0] && id1 == boot->guid[1]) {
            if (windows || type0 != gpt_get64(basic) || type1 != gpt_get64(basic + 8) ||
                gpt_get64(entry + 32) != boot->first ||
                gpt_get64(entry + 40) != boot->partition_last)
                return ANS_ERR_INVALID;
            windows = entry;
        }
    }
    if (!windows || !aurora)
        return ANS_ERR_INVALID;
    for (size_t i = 0; i < sizeof(esp); ++i) {
        windows[i] = esp[i];
        aurora[i] = linux_data[i];
    }
    gpt_put32(copy->header + 88, gpt_crc(copy->table, sizeof(copy->table)));
    gpt_put32(copy->header + 16, gpt_crc(copy->header, 92));
    return ANS_OK;
}

static int guest_gpt_start(struct ans_core *core, struct ans_guest_gpt *view)
{
    int r = gpt_load_copy(core, &view->primary, true);
    if (r != ANS_OK)
        return r;
    r = gpt_load_copy(core, &view->backup, false);
    if (r != ANS_OK)
        return r;
    for (size_t i = 0; i < sizeof(view->primary.table); ++i)
        if (view->primary.table[i] != view->backup.table[i])
            return ANS_ERR_INVALID;

    r = gpt_select_esp(core, &view->primary);
    if (r != ANS_OK)
        return r;
    r = gpt_select_esp(core, &view->backup);
    if (r != ANS_OK)
        return r;

    view->valid = true;
    ans_log(core, "gpt: presenting the recorded WINSETUP volume as the guest EFI system partition");
    return ANS_OK;
}
