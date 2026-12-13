/* Host-only jce_pak command implementation. The owner supplies its shared
 * atomic, unchanged-file-preserving writer for generated outputs. */
#include <jce/resource/jce_archive_writer.h>

/* The editor keeps its complete PAK. Its stock-only fallback can be recovered
 * from that exact linked image using the archive library's standard JDLT.
 * Compare the entire reconstructed archive, including index and dictionaries. */
static int valid_stock_input(const void *bytes, size_t size)
{
    JceArchive *ar = jce_archive_open(bytes, size);
    if (!ar) return 0;
    int ok = jce_archive_verify_header(ar);
    jce_archive_close(ar);
    return ok;
}

static int verify_stock_payload(const void *editor, size_t editor_size,
                                const void *stock, size_t stock_size,
                                const uint8_t *payload, size_t payload_size)
{
    if (payload_size >= 4 && memcmp(payload, "JPAK", 4) == 0)
        return payload_size == stock_size && memcmp(payload, stock, stock_size) == 0;
    /* A verification input can be arbitrary. Bind the allocation request to
     * the real stock image before invoking the delta decoder. */
    if (payload_size < 32 || memcmp(payload, "JDLT", 4) != 0 ||
        jarc_rd64(payload + 24) != stock_size)
        return 0;
    void *decoded = NULL;
    size_t decoded_size = 0;
    int ok = jce_archive_delta_apply(editor, editor_size, payload, payload_size,
                                     &decoded, &decoded_size) &&
             decoded_size == stock_size && memcmp(decoded, stock, stock_size) == 0;
    jce_free(decoded);
    return ok;
}

/* A negative result leaves ordinary pack/inspect parsing to the caller. */
static int try_editor_stock_command(int argc, char **argv)
{
    if (argc < 2) return -1;
    if (strcmp(argv[1], "--supports-editor-stock") == 0) return argc == 2 ? 0 : 1;
    const int make = strcmp(argv[1], "--make-editor-stock") == 0;
    if (!make && strcmp(argv[1], "--verify-editor-stock") != 0) return -1;
    if (argc != 5) {
        fprintf(stderr, "Usage: jce_pak %s <editor.pak> <stock.pak> <payload>\n", argv[1]);
        return 1;
    }
    uint64_t editor_len = 0, stock_len = 0, file_len = 0;
    void *editor = jce_fs_host_read_all(argv[2], &editor_len);
    void *stock = jce_fs_host_read_all(argv[3], &stock_len);
    void *delta = NULL;
    void *file = NULL;
    const size_t editor_size = (size_t)editor_len, stock_size = (size_t)stock_len;
    const uint8_t *payload = (const uint8_t *)stock;
    size_t payload_size = stock_size;
    int result = 1;
    if (!editor || !stock || editor_len > SIZE_MAX || stock_len > SIZE_MAX ||
        !valid_stock_input(editor, (size_t)editor_len) ||
        !valid_stock_input(stock, (size_t)stock_len)) {
        fprintf(stderr, "[jce_pak] invalid editor or stock archive\n");
        goto done;
    }
    if (make) {
        size_t delta_size = 0;
        if (jce_archive_delta_create(editor, editor_size, stock, stock_size,
                                     7, &delta, &delta_size) &&
            delta_size < stock_size && stock_size - delta_size >= 512 &&
            stock_size - delta_size >= stock_size / 8) {
            payload = (const uint8_t *)delta;
            payload_size = delta_size;
        }
    } else {
        file = jce_fs_host_read_all(argv[4], &file_len);
        if (!file || file_len > SIZE_MAX) {
            fprintf(stderr, "[jce_pak] cannot read stock payload: %s\n", argv[4]);
            goto done;
        }
        payload = (const uint8_t *)file;
        payload_size = (size_t)file_len;
    }
    if (!verify_stock_payload(editor, editor_size, stock, stock_size, payload, payload_size)) {
        fprintf(stderr, "[jce_pak] editor stock reconstruction does not match stock archive\n");
        goto done;
    }
    if (make) write_file_atomic(argv[4], payload, payload_size);
    printf("[jce_pak] verified editor stock kind=%.4s editor=%zu stock=%zu payload=%zu\n",
           (const char *)payload, editor_size, stock_size, payload_size);
    result = 0;
done:
    jce_free(delta);
    jce_fs_buffer_free(file);
    jce_fs_buffer_free(stock);
    jce_fs_buffer_free(editor);
    return result;
}
