/* Default provider. Keep this member independent of all other renderer code
 * so a direct executable provider prevents extraction of the standalone PAK. */
#include <jce/os/core/jce_log.h>
#include <jce/resource/jce_pak_loader.h>
#include <stddef.h>

extern const unsigned char jce_engine_shaders_pak[];
extern const size_t jce_engine_shaders_pak_size;

JcePakArchive *jce_open_stock_shader_archive(void)
{
    if (jce_engine_shaders_pak_size <= 1) return NULL;
    JcePakArchive *pak = jce_pak_open(jce_engine_shaders_pak, jce_engine_shaders_pak_size);
    if (!pak) LOG_WARN("jce_shaders", "Cannot open embedded stock shader PAK (%zu bytes)",
                       jce_engine_shaders_pak_size);
    return pak;
}
