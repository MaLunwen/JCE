/* Immutable registry IDs for render-side component admission. Keep the
 * serializer callback types and cJSON out of the renderer's includes. */
#ifndef JCE_COMPONENT_PRESENCE_INTERNAL_H
#define JCE_COMPONENT_PRESENCE_INTERNAL_H

#include <jce/middleware/scene/jce_component_registry.h>

/* Append-only row IDs in registration order. No entity membership is cached.
 * The zero-flag list includes serializer aliases. The opaque list includes
 * ambiguous legacy rows, excluding the unified Light alias whose concrete
 * components already have their own legacy flags. */
typedef struct {
    int zero_count, opaque_count;
    int zero_ids[JCE_COMP_MAX], opaque_ids[JCE_COMP_MAX];
} JceComponentPresenceIndex;

const JceComponentPresenceIndex *jce_component_presence_index(void);

#endif /* JCE_COMPONENT_PRESENCE_INTERNAL_H */
