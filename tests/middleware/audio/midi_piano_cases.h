/* Through the public transport, measure A3 with soft and hard key strikes.
 * A 3200-frame window contains exactly 22 periods at JCE's 32 kHz rate. */
static double piano_bin_power(const int16_t *stereo, unsigned frames, double coefficient)
{
    double previous = 0.0, older = 0.0;
    for (unsigned i = 0; i < frames; ++i) {
        double next = stereo[2u * i] + coefficient * previous - older;
        older = previous;
        previous = next;
    }
    return previous * previous + older * older - coefficient * previous * older;
}

static void test_piano_strike_harmonics_and_dynamics(void)
{
    uint8_t smf[] = {
        'M','T','h','d',0,0,0,6,0,0,0,1,0,96,
        'M','T','r','k',0,0,0,13,
        0,0x90,57,40, 0x81,0,0x80,57,0, 0,0xff,47,0
    };
    enum { FRAMES = 3200 };
    static int16_t stereo[2 * FRAMES];
    double energy[2] = {0,0};
    for (unsigned strike = 0; strike < 2; ++strike) {
        smf[25] = strike ? 112 : 40;
        JceMidi *song = jce_midi_open(smf, sizeof(smf));
        TEST_ASSERT_NOT_NULL(song);
        jce_midi_seek(song, 1000);
        TEST_ASSERT_EQUAL_UINT32(FRAMES, jce_midi_read(song, stereo, FRAMES));
        jce_midi_close(song);
        for (unsigned i = 0; i < FRAMES; ++i)
            energy[strike] += (double)stereo[2u*i] * stereo[2u*i];
    }
    /* Goertzel coefficients 2*cos(2*pi*f/32000), f=220 and 1980 Hz.
     * Ratios tolerate oscillator phase, gain and small voicing changes. */
    double fundamental = piano_bin_power(stereo, FRAMES, 1.99813431805419);
    double ninth = piano_bin_power(stereo, FRAMES, 1.85075039858172);
    TEST_ASSERT_TRUE(fundamental > 0 && ninth > 0.003 * fundamental);
    TEST_ASSERT_TRUE(energy[0] > 0 && energy[1] > 17.0 * energy[0]);
}
