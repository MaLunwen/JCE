# Shared media implementation

The private media layer sits above engine OS services and below resource cooking and runtime middleware.
Keep public SDK APIs under `engine/include/jce/`. Device, mixer, resource catalog and editor policy
belong to their consumers.

## Standard MIDI Files

`midi/jce_midi_sequence.h` exposes timed SMF events without audio synthesis.
`midi/jce_midi_reader.cpp` is the private C bridge to Conan's CHOC channel-message parser.
`midi/jce_midi_synth.c` owns instruments and voices. `midi/jce_midi.c` owns transport and PCM conversion.
The miniaudio adapter supplies the same player to runtime playback and offline cooking.
`jce_midi_format.h` defines the render format and the PCM revision used for cooked-cache identity.

`cmake/JCEMidiSources.cmake` supplies the synth and adapter sources explicitly to audio and host builds.
All MIDI sources build under both codec policies.

Acoustic piano and bowed-string programs synthesize waveforms from embedded
harmonic measurements. Keep the MS Basic reference attribution in the root
third-party notices. Waveform and controller changes that affect rendered PCM
increment the PCM revision. Compact MIDI assets keep their original identity.

The four GM piano voices use register- and velocity-dependent spectra in
`midi/jce_midi_piano.h`. The synth builds the band-limited attack and held
wavetables when each preset is first used. Keep the measured piano coefficients
separate from the bowed-string profiles in `midi/jce_midi_acoustic.h`.
