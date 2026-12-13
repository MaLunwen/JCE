#ifndef JCE_MACHINE_HUD_STATS_H
#define JCE_MACHINE_HUD_STATS_H
#include <stdint.h>
typedef struct JceHudSensor {
    uint64_t previous_total, previous_idle;
    void *library, *device;
    int gpu_percent, gpu_celsius;
    float cpu_percent;
    double used_ram_gib, used_vram_gib;
} JceHudSensor;
void jce_hud_sensor_open(JceHudSensor *s, int nvidia);
void jce_hud_sensor_sample(JceHudSensor *s);
void jce_hud_sensor_close(JceHudSensor *s);
#endif
