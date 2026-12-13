/* Private additional static glTF channels. The SDK PBR vertex ABI is unchanged. */
#ifndef JCE_PBR_MESH_INTERNAL_H
#define JCE_PBR_MESH_INTERNAL_H

#include <jce/renderer/jce_skinned_mesh.h>

typedef struct {
    JcePbrVertex base;
    float uv1[2];
    float uv2[2];
    float color[4];
} JcePbrExtendedVertex;

JceSkinnedMesh *jce_pbr_mesh_create_extended(
    const JcePbrExtendedVertex *vertices, uint32_t num_verts,
    const uint32_t *indices, uint32_t num_indices, bool retain_cpu);

#endif
