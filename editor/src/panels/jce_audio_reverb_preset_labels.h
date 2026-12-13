#pragma once

#include "core/jce_editor_i18n.h"
#include <jce/middleware/scene/jce_scene.h>

/* Table indices are serialized JceReverbZonePreset values. The three
 * reserved slots still need labels when opening previously authored scenes. */
inline constexpr const char *kReverbPresetKeys[] = {
    "audioReverb.preset.off", "audioReverb.preset.generic", "audioReverb.preset.paddedCell",
    "audioReverb.preset.room", "audioReverb.preset.bathroom", "audioReverb.preset.livingRoom",
    "audioReverb.preset.stoneRoom", "audioReverb.preset.auditorium", "audioReverb.preset.concertHall",
    "audioReverb.preset.cave", "audioReverb.preset.arena", "audioReverb.preset.hangar",
    "audioReverb.preset.hallway", "audioReverb.preset.stoneCorridor", "audioReverb.preset.alley",
    "audioReverb.preset.forest", "audioReverb.preset.city", "audioReverb.preset.mountains",
    "audioReverb.preset.quarry", "audioReverb.preset.plain", "audioReverb.preset.parkingLot",
    "audioReverb.preset.sewerPipe", "audioReverb.preset.underwater", "audioReverb.preset.reserved23",
    "audioReverb.preset.reserved24", "audioReverb.preset.reserved25", "audioReverb.preset.user",
};
inline constexpr int kReverbPresetCount = sizeof(kReverbPresetKeys) / sizeof(kReverbPresetKeys[0]);
static_assert(kReverbPresetCount == JCE_REVERB_ZONE_PRESET_USER + 1);

inline const char *jce_reverb_preset_items()
{
    return jce_editor_i18n_combo(kReverbPresetKeys, kReverbPresetCount);
}
