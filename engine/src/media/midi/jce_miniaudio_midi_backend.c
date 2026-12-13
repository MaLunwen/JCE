#include "jce_miniaudio_midi_backend.h"
#include "jce_midi.h"
#include "os/core/jce_memory.h"
#include <jce/os/core/jce_read_source.h>
#include <string.h>

typedef struct {
    ma_data_source_base base;
    JceMidi *midi;
} MidiSource;

const struct JceMidiSequence *jce_ma_midi_sequence(const ma_decoder *decoder)
{
    if (!decoder || decoder->pBackendVTable != &g_jce_ma_midi_backend_vtable ||
        !decoder->pBackend) return NULL;
    return jce_midi_sequence(((const MidiSource *)decoder->pBackend)->midi);
}

static ma_result read_frames(ma_data_source *ds, void *out, ma_uint64 count,
                             ma_uint64 *read)
{
    MidiSource *source = (MidiSource *)ds;
    uint32_t n = jce_midi_read(source->midi, out,
                               count > UINT32_MAX ? UINT32_MAX : (uint32_t)count);
    if (read) *read = n;
    return n || !count ? MA_SUCCESS : MA_AT_END;
}

static ma_result seek_frame(ma_data_source *ds, ma_uint64 index)
{
    MidiSource *source = (MidiSource *)ds;
    uint32_t length = jce_midi_length(source->midi);
    jce_midi_seek(source->midi, index >= length ? length : (uint32_t)index);
    return MA_SUCCESS;
}

static ma_result get_format(ma_data_source *ds, ma_format *format,
                            ma_uint32 *channels, ma_uint32 *rate,
                            ma_channel *map, size_t map_size)
{
    (void)ds;
    if (format) *format = ma_format_s16;
    if (channels) *channels = JCE_MIDI_CHANNELS;
    if (rate) *rate = JCE_MIDI_RATE;
    if (map) ma_channel_map_init_standard(ma_standard_channel_map_default,
                                           map, map_size, JCE_MIDI_CHANNELS);
    return MA_SUCCESS;
}

static ma_result get_cursor(ma_data_source *ds, ma_uint64 *cursor)
{
    if (cursor) *cursor = jce_midi_cursor(((MidiSource *)ds)->midi);
    return MA_SUCCESS;
}

static ma_result get_length(ma_data_source *ds, ma_uint64 *length)
{
    if (length) *length = jce_midi_length(((MidiSource *)ds)->midi);
    return MA_SUCCESS;
}

static const ma_data_source_vtable midi_ops = {
    read_frames, seek_frame, get_format, get_cursor, get_length, NULL, 0
};

static ma_result open_memory(void *user, const void *data, size_t size,
                             const ma_decoding_backend_config *options,
                             const ma_allocation_callbacks *alloc,
                             ma_data_source **out)
{
    (void)user;
    (void)options;
    JceMidi *midi = jce_midi_open(data, size);
    if (!midi) return MA_INVALID_FILE;
    MidiSource *source = ma_malloc(sizeof(*source), alloc);
    if (!source) {
        jce_midi_close(midi);
        return MA_OUT_OF_MEMORY;
    }
    ma_data_source_config config = ma_data_source_config_init();
    config.vtable = &midi_ops;
    ma_result result = ma_data_source_init(&config, &source->base);
    if (result != MA_SUCCESS) {
        ma_free(source, alloc);
        jce_midi_close(midi);
        return result;
    }
    source->midi = midi;
    *out = (ma_data_source *)source;
    return MA_SUCCESS;
}

static ma_result open_file(void *user, const char *path,
                           const ma_decoding_backend_config *options,
                           const ma_allocation_callbacks *alloc,
                           ma_data_source **out)
{
    uint8_t magic[4];
    JceReadSource *file = jce_read_source_open_file(path);
    if (!file) return MA_INVALID_FILE;
    uint64_t size = jce_read_source_size(file);
    ma_result result = MA_INVALID_FILE;
    if (size >= 14 && size <= JCE_MIDI_MAX_BYTES &&
        jce_read_source_read_at(file, 0, magic, sizeof(magic)) == sizeof(magic) &&
        !memcmp(magic, "MThd", sizeof(magic))) {
        uint8_t *bytes = JCE_MALLOC((size_t)size);
        if (!bytes) result = MA_OUT_OF_MEMORY;
        else if (jce_read_source_read_at(file, 0, bytes, (size_t)size) == size)
            result = open_memory(user, bytes, (size_t)size, options, alloc, out);
        JCE_FREE(bytes);
    }
    jce_read_source_close(file);
    return result;
}

static void close_source(void *user, ma_data_source *ds,
                         const ma_allocation_callbacks *alloc)
{
    MidiSource *source = (MidiSource *)ds;
    (void)user;
    ma_data_source_uninit(&source->base);
    jce_midi_close(source->midi);
    ma_free(source, alloc);
}

const ma_decoding_backend_vtable g_jce_ma_midi_backend_vtable = {
    NULL, open_file, NULL, open_memory, close_source
};
