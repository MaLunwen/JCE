#ifndef JCE_FV_MIDI_ROLL_H
#define JCE_FV_MIDI_ROLL_H

#include <jce/api_audio.h>

struct FvMidiRollView {
    double horizon;
    double drag_time;
    float drag_y;
};

struct FvMidiRollSeek {
    bool dragging;
    double seconds;
};

FvMidiRollSeek fv_draw_midi_roll(FvMidiRollView &view, JceAudioFile *file,
                                  const JceMidiRollInfo &info, double now, double duration);

#endif
