/*
 * api_resource.h  Layer 3 — Resource loading and management.
 *
 * PAK archives, asset database, asset format definitions,
 * scene serialisation contract and implementation.
 */

#ifndef JCE_API_RESOURCE_H
#define JCE_API_RESOURCE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <jce/resource/jce_pak_loader.h>
#include <jce/resource/jce_curve.h>
#include <jce/resource/jce_archive.h>
#include <jce/resource/jce_archive_cook.h>
#include <jce/resource/jce_archive_loader.h>
#include <jce/resource/jce_archive_writer.h>
#include <jce/resource/jce_asset.h>
#include <jce/resource/jce_asset_format.h>
#include <jce/resource/jce_scene_contract.h>
#include <jce/resource/jce_scene_serial.h>
#include <jce/resource/jce_bundle_format.h>
#include <jce/resource/jce_bundle_loader.h>
#include <jce/resource/jce_bundle_deps.h>
#include <jce/resource/jce_project_identity.h>
#include <jce/resource/jce_numeric_texture.h>

/* Completed 2026-08-31.  These headers export JCE_API symbols and were
 * reachable from NO umbrella, so §4's promise -- `#include <jce/api.h>`
 * gives you the whole engine -- did not hold for them.  Several are named
 * in §4's own table by capability.
 */
#include <jce/resource/jce_bundle_pack.h>
#include <jce/resource/jce_glb_write.h>
#include <jce/resource/jce_atlas_pack.h>
#include <jce/resource/jce_hlod_bake.h>
#include <jce/resource/jce_mesh_merge.h>
#include <jce/resource/jce_image_decode.h>
#include <jce/resource/jce_mesh_lod.h>
#include <jce/resource/jce_mod_loader.h>
#include <jce/resource/jce_model_importer.h>
#include <jce/resource/jce_static_batch.h>
#include <jce/resource/jce_world_partition.h>



#ifdef __cplusplus
}
#endif
#endif /* JCE_API_RESOURCE_H */
