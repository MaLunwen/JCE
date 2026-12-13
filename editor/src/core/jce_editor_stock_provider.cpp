/* Linked directly into the editor. Only the compiled-in immutable asset image
 * can serve as the JDLT base, even if the user mounts or overrides a shader. */
#include <jce/resource/jce_archive.h>
#include <jce/resource/jce_pak_loader.h>
#include <jce/os/core/jce_log.h>
#include <stddef.h>
#include <string.h>

extern "C" {
extern const unsigned char assets_pak_data[];
extern const size_t assets_pak_data_size;
extern const unsigned char jce_editor_stock_payload[];
extern const size_t jce_editor_stock_payload_size;
}

extern "C" JcePakArchive *jce_open_stock_shader_archive(void)
{
    JcePakArchive *pak = nullptr;
    if (jce_editor_stock_payload_size >= 4 &&
        memcmp(jce_editor_stock_payload, "JPAK", 4) == 0) {
        pak = jce_pak_open(jce_editor_stock_payload, jce_editor_stock_payload_size);
    } else {
        void *stock = nullptr;
        size_t size = 0;
        if (jce_archive_delta_apply(assets_pak_data, assets_pak_data_size,
                                    jce_editor_stock_payload, jce_editor_stock_payload_size,
                                    &stock, &size))
            pak = jce_pak_open_owned(stock, size);
    }
    if (!pak) LOG_WARN("jce_shaders", "Cannot open the embedded editor stock shader PAK");
    return pak;
}
