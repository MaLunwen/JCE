/* These cases share the existing MIDI transport and miniaudio fixtures. */

static void test_roll_shared_tempo_and_host_file(void)
{
    JceMidiRollInfo info;
    JceMidiRollNote n[2];
    bool truncated = true;
    fixture_created = jce_fs_host_write_all(fixture_path, song, sizeof(song));
    TEST_ASSERT_TRUE(fixture_created);
    roll_file = jce_audio_file_open(fixture_path);
    TEST_ASSERT_NOT_NULL(roll_file);
    TEST_ASSERT_EQUAL_INT(JCE_MIDI_ROLL_READY, jce_audio_file_midi_roll(roll_file, &info));
    TEST_ASSERT_EQUAL_UINT32(1, info.note_count);
    TEST_ASSERT_EQUAL_UINT32(32000, info.sample_rate);
    TEST_ASSERT_EQUAL_UINT16(2, info.track_count);
    TEST_ASSERT_EQUAL_UINT16(1, info.channel_mask);
    TEST_ASSERT_EQUAL_UINT8(69, info.min_key);
    TEST_ASSERT_EQUAL_UINT8(69, info.max_key);
    /* This key spans the tempo change at tick 96 on a different track. */
    TEST_ASSERT_EQUAL_UINT(1, jce_audio_file_midi_notes(roll_file,0.4,0.5,n,2,&truncated));
    TEST_ASSERT_FALSE(truncated);
    TEST_ASSERT_EQUAL_UINT32(8000,n[0].start_frame);
    TEST_ASSERT_EQUAL_UINT32(20000,n[0].end_frame);
    TEST_ASSERT_EQUAL_UINT8(1,n[0].track);
    TEST_ASSERT_EQUAL_UINT8(40,n[0].program);
    TEST_ASSERT_EQUAL_UINT8(127,n[0].velocity);
    TEST_ASSERT_EQUAL_UINT(0,jce_audio_file_midi_notes(roll_file,0,0.25,n,2,NULL));
    TEST_ASSERT_EQUAL_UINT(0,jce_audio_file_midi_notes(roll_file,0.625,1,n,2,NULL));
    jce_audio_file_seek(roll_file,0.5);
    TEST_ASSERT_EQUAL_UINT32(16000,(uint32_t)(info.sample_rate*jce_audio_file_time(roll_file)));
    TEST_ASSERT_EQUAL_UINT(1,jce_audio_file_midi_notes(roll_file,jce_audio_file_time(roll_file),
                                                     0.625,n,2,NULL));
    int16_t pcm[128*2];
    uint32_t pulled = 0;
    for (unsigned tries=0; tries<1000 && !pulled; ++tries) {
        pulled=jce_audio_file_pull(roll_file,pcm,128);
        if (!pulled) jce_thread_sleep_ms(1);
    }
    TEST_ASSERT_GREATER_THAN_UINT32(0,pulled);
    bool audible=false;
    for (uint32_t i=0; i<pulled*2u; ++i) if (pcm[i]) audible=true;
    TEST_ASSERT_TRUE(audible);
    TEST_ASSERT_EQUAL_UINT32(16000+pulled,(uint32_t)(0.5+info.sample_rate*jce_audio_file_time(roll_file)));
    jce_audio_file_close(roll_file);
    roll_file=NULL;

    /* A WAV with the very same MIDI-looking name remains ordinary audio. */
    const uint8_t wave[] = {'R','I','F','F',38,0,0,0,'W','A','V','E',
        'f','m','t',' ',16,0,0,0,1,0,1,0,0x40,0x1f,0,0,0x80,0x3e,0,0,2,0,16,0,
        'd','a','t','a',2,0,0,0,0,0};
    TEST_ASSERT_TRUE(jce_fs_host_write_all(fixture_path,wave,sizeof(wave)));
    roll_file=jce_audio_file_open(fixture_path);
    TEST_ASSERT_NOT_NULL(roll_file);
    TEST_ASSERT_EQUAL_INT(JCE_MIDI_ROLL_NOT_MIDI,jce_audio_file_midi_roll(roll_file,&info));
    TEST_ASSERT_EQUAL_UINT32(0,info.note_count);
    TEST_ASSERT_EQUAL_UINT(0,jce_audio_file_midi_notes(roll_file,0,1,n,2,&truncated));
    TEST_ASSERT_FALSE(truncated);
}

static JceMidiRollIndex *roll_from_bytes(const uint8_t *bytes, size_t count)
{
    JceMidiSequence s={0};
    if (!jce_midi_sequence_parse(&s,bytes,count)) return NULL;
    JceMidiRollIndex *r=jce_midi_roll_create(&s);
    jce_midi_sequence_dispose(&s);
    return r;
}

static void test_roll_fifo_controls_and_point_boundaries(void)
{
    /* 100 ticks/quarter, 160 frames/tick. Track 0 holds two instances of
     * C4. A note-off on track 1 releases the first. CC123 closes the second
     * even while its sustain pedal is down. Drums use a separate channel. */
    const uint8_t bytes[]={'M','T','h','d',0,0,0,6,0,1,0,2,0,100,
      'M','T','r','k',0,0,0,35, 0,0x90,60,11, 5,60,22, 5,0xb0,64,127,
      10,123,0, 0,0xc0,48, 0,0x90,61,33, 0,61,0, 0,62,44, 5,0xb0,120,0,
      5,255,47,0,
      'M','T','r','k',0,0,0,16, 0,0x99,38,55, 15,0x80,60,0,
      10,0x92,64,66, 5,255,47,0};
    JceMidiRollIndex *r=roll_from_bytes(bytes,sizeof(bytes));
    TEST_ASSERT_NOT_NULL(r);
    JceMidiRollNote n[8]; bool cut;
    TEST_ASSERT_EQUAL_UINT(6,jce_midi_roll_query(r,-1,1,n,8,&cut));
    TEST_ASSERT_FALSE(cut);
    TEST_ASSERT_EQUAL_UINT32(15*160,n[0].end_frame);
    TEST_ASSERT_EQUAL_UINT8(9,n[1].channel);
    TEST_ASSERT_EQUAL_UINT8(38,n[1].key);
    TEST_ASSERT_EQUAL_UINT32(30*160,n[1].end_frame);
    TEST_ASSERT_EQUAL_UINT32(5*160,n[2].start_frame);
    TEST_ASSERT_EQUAL_UINT32(20*160,n[2].end_frame);
    TEST_ASSERT_EQUAL_UINT8(22,n[2].velocity);
    TEST_ASSERT_EQUAL_UINT8(48,n[3].program);
    TEST_ASSERT_EQUAL_UINT32(n[3].start_frame,n[3].end_frame);
    TEST_ASSERT_EQUAL_UINT32(25*160,n[4].end_frame);
    TEST_ASSERT_EQUAL_UINT8(1,n[5].track);
    TEST_ASSERT_EQUAL_UINT32(30*160,n[5].end_frame);
    TEST_ASSERT_EQUAL_UINT(3,jce_midi_roll_query(r,.1,.101,n,8,NULL));
    TEST_ASSERT_EQUAL_UINT8(61,n[1].key); /* the point exactly at .1 */
    TEST_ASSERT_EQUAL_UINT(2,jce_midi_roll_query(r,.100001,.101,n,8,NULL));
    TEST_ASSERT_EQUAL_UINT(0,jce_midi_roll_query(r,.15,.2,n,8,NULL));
    TEST_ASSERT_EQUAL_UINT16((1u<<0)|(1u<<2)|(1u<<9),jce_midi_roll_info(r)->channel_mask);
    jce_midi_roll_destroy(r);
}

static void test_roll_smpte_and_empty(void)
{
    /* -29 = 30000/1001 fps, 10 ticks/frame. Tempo meta must have no effect. */
    const uint8_t smpte[]={'M','T','h','d',0,0,0,6,0,0,0,1,0xe3,10,
        'M','T','r','k',0,0,0,20, 0,0x90,63,100, 0,255,81,3,0,0,1,
        0x82,44,0x80,63,0, 0,255,47,0};
    JceMidiRollIndex *r=roll_from_bytes(smpte,sizeof(smpte));
    TEST_ASSERT_NOT_NULL(r);
    JceMidiRollNote n; bool cut;
    TEST_ASSERT_EQUAL_UINT(1,jce_midi_roll_query(r,1.0,1.01,&n,1,&cut));
    TEST_ASSERT_FALSE(cut);
    TEST_ASSERT_EQUAL_UINT32(32032,n.end_frame);
    jce_midi_roll_destroy(r);
    const uint8_t empty[]={'M','T','h','d',0,0,0,6,0,0,0,1,0,96,
        'M','T','r','k',0,0,0,4, 0,255,47,0};
    r=roll_from_bytes(empty,sizeof(empty));
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_UINT32(0,jce_midi_roll_info(r)->note_count);
    TEST_ASSERT_EQUAL_UINT16(1,jce_midi_roll_info(r)->track_count);
    TEST_ASSERT_EQUAL_UINT(0,jce_midi_roll_query(r,0,1,NULL,0,&cut));
    TEST_ASSERT_FALSE(cut);
    jce_midi_roll_destroy(r);
}

static void test_roll_dense_window_queries(void)
{
    /* Build one long note across many short notes and blocks. The reference
     * knows the designed intervals directly, independent of the index. */
    enum { SHORTS=192 };
    JceMidiTimedEvent ev[1+2*SHORTS]={0};
    ev[0].message=(JceMidiMessage){.kind=JCE_MIDI_NOTE_ON,.channel=1,.key=48,.value=80};
    for (unsigned i=0;i<SHORTS;++i) {
        ev[1+2*i].time=8*i;
        ev[1+2*i].message=(JceMidiMessage){.kind=JCE_MIDI_NOTE_ON,.key=(uint8_t)(50+i%72),.value=100};
        ev[2+2*i].time=8*i+3;
        ev[2+2*i].message=ev[1+2*i].message;
        ev[2+2*i].message.kind=JCE_MIDI_NOTE_OFF;
    }
    JceMidiSequence s={.events=ev,.count=1+2*SHORTS,.length=8*SHORTS,.track_count=1};
    JceMidiRollIndex *r=jce_midi_roll_create(&s);
    TEST_ASSERT_NOT_NULL(r);
    JceMidiRollNote n[8]; bool cut=false;
    for (unsigned frame=1;frame<s.length;frame+=7) {
        size_t expected=1;
        for (unsigned i=0;i<SHORTS;++i)
            if (8*i < frame+19 && 8*i+3 > frame) ++expected;
        TEST_ASSERT_EQUAL_UINT(expected,jce_midi_roll_query(r,(double)frame/32000,
                                       (double)(frame+19)/32000,n,8,&cut));
        TEST_ASSERT_FALSE(cut);
        TEST_ASSERT_EQUAL_UINT8(48,n[0].key);
        TEST_ASSERT_EQUAL_UINT(1,jce_midi_roll_query(r,(double)frame/32000,
                                   (double)(frame+19)/32000,n,1,&cut));
        TEST_ASSERT_EQUAL_INT(expected>1,cut);
    }
    TEST_ASSERT_EQUAL_UINT(0,jce_midi_roll_query(r,0,1,NULL,0,&cut));
    TEST_ASSERT_TRUE(cut);
    TEST_ASSERT_EQUAL_UINT(0,jce_midi_roll_query(r,1,1,NULL,0,&cut));
    TEST_ASSERT_FALSE(cut);
    jce_midi_roll_destroy(r);
}
