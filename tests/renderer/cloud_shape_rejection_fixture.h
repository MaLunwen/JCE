/* Private test bridge to complete, configure-generated cloud owners. */
#ifndef JCE_TEST_CLOUD_SHAPE_REJECTION_FIXTURE_H
#define JCE_TEST_CLOUD_SHAPE_REJECTION_FIXTURE_H

#include "renderer/jce_cloud_noise.h"
#include "renderer/jce_cloud_shadow.h"

typedef struct JceCloudShapeTestOwner {
    float (*shape)(const JceCloudNoiseParams *, float, float, float,
                   float, float, float, float, float *);
    float (*density)(const JceCloudNoiseParams *, float, float, float,
                     float, float, float);
    float (*prepared)(const JceCloudNoiseParams *, float, float, float,
                      float, float, float);
    float (*weather)(const JceCloudNoiseParams *, float, float, float, float);
    bool (*volume)(const JceCloudNoiseParams *, float *, uint32_t, uint32_t, uint32_t);
    bool (*atlas)(const JceCloudNoiseParams *, float *, uint32_t, uint32_t,
                  uint32_t, uint32_t, JceCloudBakeProgressFn, void *);
    bool (*shape_atlas)(const JceCloudNoiseParams *, float *, uint32_t, uint32_t,
                        uint32_t, uint32_t, JceCloudBakeProgressFn, void *);
    bool (*shadow)(const JceCloudShadowDesc *, float *);
    bool (*rows)(const JceCloudShadowDesc *, float *, uint32_t, uint32_t);
    void (*reset_calls)(void);
    uint64_t (*base_calls)(void);
    void (*base_port)(bool, float);
} JceCloudShapeTestOwner;

const JceCloudShapeTestOwner *jce_cloud_shape_test_current(void);
const JceCloudShapeTestOwner *jce_cloud_shape_test_reference(void);

#endif
