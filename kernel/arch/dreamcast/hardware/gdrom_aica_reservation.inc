int gdrom_direct_aica_reserve(size_t bytes,
                             gdrom_direct_aica_reservation_t *reservation) {
    return snd_mem_reserve_wave(bytes, reservation);
}

int gdrom_direct_aica_fill(gdrom_direct_aica_reservation_t reservation,
                          size_t byte_offset, uint32_t fad, size_t sectors,
                          gdrom_direct_sector_type_t sector_type,
                          uint32_t timeout, gdrom_direct_result_t *result) {
    gdrom_direct_result_t local_result;
    gdrom_direct_result_t *observed = result ? result : &local_result;
    wave_write_t writer;
    uint32_t offset;
    size_t bytes = dma_range_bytes(sectors, sector_type);

    memset(observed, 0, sizeof(*observed));
    if(aica_read_args(fad, sectors, bytes, timeout) < 0)
        return -1;
    if(snd_mem_wave_begin(reservation, byte_offset, bytes, &writer, &offset) < 0)
        return -1;

    /* The allocator pins the exact span until the existing transport has
       retired the engine and destination writes. No allocator lock spans
       the optical command. */
    int status = gdrom_direct_read_sectors_dma_aica(offset, fad, sectors,
                                                   sector_type, timeout, observed);
    int error = status < 0 ? errno : 0;
    return snd_mem_wave_finish(writer, error, observed->transferred);
}

int gdrom_direct_aica_adopt(gdrom_direct_aica_reservation_t reservation,
                           uint32_t *sound_offset) {
    if(!sound_offset) {
        errno = EINVAL;
        return -1;
    }
    return snd_mem_wave_close(reservation, sound_offset);
}

int gdrom_direct_aica_discard(gdrom_direct_aica_reservation_t reservation) {
    return snd_mem_wave_close(reservation, NULL);
}
