/*
 * Lunivect Audio tests - the system takes the sound away and gives it back (RFC-0025 section 8.5.2, src/audio/audio_session.c).
 * SPDX-License-Identifier: MIT
 *
 * The offline device stands for the one of a phone: `sleeps` is set by hand, and the test says what the system would say.
 */
#include "audio_internal.h"
#include "lnv_test.h"

#include "lunivect/core/time.h"

#include <string.h>

#define RATE_ 48000u
#define BLOCK_ 480u            /* 10 ms */

typedef struct Bed_ {
    LnvTrackingAllocator mem;
    LnvContext     *ctx;
    LnvAudioEngine *eng;
    LnvAudioOutput *out;
    LnvAudioStream  s;
    uint32_t        lost, back, ended;
    uint32_t        goes_on;       /* so many of `back` said that something plays again */
    bool            close_when_lost;
} Bed;

static void bed_event_(LnvAudioOutput *out, const LnvAudioEvent *ev, void *user)
{
    Bed *b = (Bed *)user;
    if (ev->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) {
        b->lost += 1u;
        if (b->close_when_lost) lnv_audio_output_close(out);
    }
    if (ev->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED) {
        b->back += 1u;
        if (ev->value == LNV_AUDIO_SWITCHED_GOES_ON) b->goes_on += 1u;
    }
    if (ev->kind == LNV_AUDIO_EVENT_STREAM_ENDED) b->ended += 1u;
}

static uint64_t bed_live_(Bed *b)
{
    LnvAllocStats st;
    lnv_tracking_allocator_stats(&b->mem, &st);
    return st.live_bytes;
}

static LnvAudioStream bed_stream_(Bed *b)
{
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = RATE_;
    sd.source_spec.channels = 2u;
    LNV_CHECK_OK(lnv_audio_stream_create(b->out, &sd, &s));
    return s;
}

/* A steady 0.25: whatever is heard of it is easy to tell from nothing. */
static void bed_feed_(Bed *b, LnvAudioStream s, uint32_t blocks)
{
    static float pcm[BLOCK_ * 2u];
    uint32_t i;
    for (i = 0u; i < BLOCK_ * 2u; ++i) pcm[i] = 0.25f;
    for (i = 0u; i < blocks; ++i) {
        uint32_t taken = 0u;
        LNV_CHECK_OK(lnv_audio_stream_write_pcm(b->out, s, pcm, BLOCK_, &taken));
        LNV_CHECK_EQ_U64(taken, BLOCK_);
    }
}

static void bed_open_(Bed *b, LnvAudioDisconnectPolicy policy)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    memset(b, 0, sizeof(*b));
    LNV_REQUIRE(lnv_tracking_allocator_init(&b->mem, NULL) == LNV_OK);
    cd.allocator = &b->mem.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &b->ctx) == LNV_OK);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(b->ctx, &ed, &b->eng) == LNV_OK);
    b->eng->sleeps = true;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = RATE_;
    od.spec.channels = 2u;
    od.disconnect_policy = policy;
    od.on_event = bed_event_;
    od.user = b;
    LNV_REQUIRE(lnv_audio_output_open(b->eng, &od, &b->out) == LNV_OK);
    b->out->offline_host_ns = 100 * LNV_NS_PER_SEC;
    b->s = bed_stream_(b);
}

static void bed_close_(Bed *b)
{
    lnv_audio_output_close(b->out);
    lnv_audio_engine_destroy(b->eng);
    lnv_context_destroy(b->ctx);
    LNV_CHECK_EQ_U64(bed_live_(b), 0u);
    lnv_tracking_allocator_destroy(&b->mem);
}

/* The device plays `blocks`, and each is looked at as a frame of the application would. Returns the loudest sample. */
static float bed_run_(Bed *b, uint32_t blocks)
{
    static float pcm[BLOCK_ * 2u];
    float peak = 0.0f;
    uint32_t i, k;
    for (i = 0u; i < blocks; ++i) {
        LNV_CHECK(!b->out->asleep);                /* a device that stands still asks for nothing */
        memset(pcm, 0, sizeof(pcm));
        LNV_CHECK_OK(lnv_audio_output_render_offline(b->out, pcm, BLOCK_));
        for (k = 0u; k < BLOCK_ * 2u; ++k) if (pcm[k] > peak) peak = pcm[k];
        LNV_CHECK_OK(lnv_audio_output_poll(b->out));
    }
    return peak;
}

/* Time passes, and the device does not ask for anything. */
static void bed_wait_(Bed *b, int64_t ns)
{
    b->out->offline_host_ns += ns;
    LNV_CHECK_OK(lnv_audio_output_poll(b->out));
}

static LnvAudioPosition bed_at_(Bed *b, LnvAudioStream s)
{
    LnvAudioPosition p;
    memset(&p, 0, sizeof(p));
    LNV_CHECK_OK(lnv_audio_stream_position(b->out, s, &p));
    return p;
}

static void bed_play_(Bed *b)
{
    bed_feed_(b, b->s, 20u);
    LNV_CHECK_OK(lnv_audio_stream_play(b->out, b->s));
    LNV_CHECK(bed_run_(b, 5u) > 0.2f);
}

/* To open an output, and to fill it, takes the sound from nobody. To play does. */
static void test_starts_when_it_plays(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_feed_(&b, b.s, 10u);
    LNV_CHECK_OK(lnv_audio_stream_set_gain(b.out, b.s, 1.0f));
    bed_wait_(&b, LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 0u);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_STOPPED);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    LNV_CHECK(bed_run_(&b, 5u) > 0.2f);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    bed_close_(&b);
}

/* Three seconds without a sound: the device stops. A stream that plays but has nothing yet, from the net say, keeps it. */
static void test_stops_when_nothing_plays(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    (void)bed_run_(&b, 400u);                      /* starved */
    LNV_CHECK_EQ_U64(b.out->offline_stops, 0u);
    LNV_CHECK_OK(lnv_audio_stream_pause(b.out, b.s));
    (void)bed_run_(&b, 290u);
    LNV_CHECK_EQ_U64(b.out->offline_stops, 0u);
    bed_wait_(&b, LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(b.out->offline_stops, 1u);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_U64((uint64_t)(b.lost + b.back), 0u);         /* nobody has to know */
    bed_feed_(&b, b.s, 5u);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);
    LNV_CHECK(bed_run_(&b, 5u) > 0.2f);
    bed_close_(&b);
}

/* A call: it is paused where it was, says so, and goes on at the end of it. */
static void test_a_call(void)
{
    Bed b;
    int64_t at;
    uint32_t gen;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    b.out->offline_sim_latency_ns = 20 * LNV_NS_PER_MS;
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_stops, 1u);
    LNV_CHECK_EQ_U64(b.lost, 1u);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    at = bed_at_(&b, b.s).content_ns;
    gen = bed_at_(&b, b.s).generation;
    LNV_CHECK(at > 20 * LNV_NS_PER_MS && at <= 50 * LNV_NS_PER_MS);
    bed_wait_(&b, 60 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).content_ns, at);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    LNV_CHECK_EQ_U64(b.back, 0u);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);
    LNV_CHECK_EQ_U64(b.back, 1u);
    LNV_CHECK_EQ_U64(b.goes_on, 1u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);
    LNV_CHECK(bed_at_(&b, b.s).content_ns >= at && bed_at_(&b, b.s).content_ns <= at + 60 * LNV_NS_PER_MS);      /* not a minute later */
    LNV_CHECK(bed_at_(&b, b.s).generation != gen);
    bed_close_(&b);
}

/* What was played before the call goes on, and nothing else: neither what the user had paused, nor what they pause during it. */
static void test_a_call_leaves_the_paused(void)
{
    Bed b;
    LnvAudioStream second;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    second = bed_stream_(&b);
    bed_feed_(&b, second, 20u);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, second));
    bed_play_(&b);
    LNV_CHECK_OK(lnv_audio_stream_pause(b.out, second));
    lnv_audio_session_taken_(&b.eng->session, false);     /* before the device has heard of the pause */
    bed_wait_(&b, 0);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    (void)bed_run_(&b, 2u);
    LNV_CHECK_EQ_INT(bed_at_(&b, second).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);

    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_OK(lnv_audio_stream_pause(b.out, b.s));
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, LNV_NS_PER_SEC);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);   /* and the device is left alone */
    LNV_CHECK_EQ_U64((uint64_t)(b.back * 10u + b.goes_on), 21u);
    bed_close_(&b);
}

/* The main thread was busy: it all has come and gone between two looks. */
static void test_a_call_between_two_looks(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64((uint64_t)(b.lost * 10u + b.back), 11u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);

    lnv_audio_session_taken_(&b.eng->session, false);
    lnv_audio_session_given_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64((uint64_t)(b.lost * 10u + b.back), 22u);
    LNV_CHECK_EQ_U64(b.goes_on, 1u);               /* not this time */
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    bed_close_(&b);
}

/* One call ends and the next one is there before anybody has looked: nothing plays in between, and all of it after the second. */
static void test_a_call_after_a_call(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64((uint64_t)(b.lost * 10u + b.back), 10u);
    lnv_audio_session_given_(&b.eng->session, true);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.back, 0u);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64((uint64_t)(b.back * 10u + b.goes_on), 11u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    bed_close_(&b);
}

/* The system does not say to go on, after another player say: only an output that always goes on does. */
static void test_not_told_to_go_on(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    lnv_audio_session_given_(&b.eng->session, false);
    bed_wait_(&b, 10 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    /* A later one that does say so is not about this any more. */
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    bed_close_(&b);

    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT);
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    lnv_audio_session_given_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    bed_close_(&b);
}

/* Another player has begun, and does not give it back: nothing goes on by itself, also not what waited for the end of a call. */
static void test_another_player(void)
{
    Bed b;
    LnvAudioStream first;
    uint32_t policy;
    for (policy = 0u; policy < 2u; ++policy) {
        bed_open_(&b, policy == 0u ? LNV_AUDIO_ON_DISCONNECT_PAUSE : LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT);
        bed_play_(&b);
        first = b.s;
        lnv_audio_session_taken_(&b.eng->session, false);      /* a call, and during the call the other player */
        bed_wait_(&b, 0);
        lnv_audio_session_taken_(&b.eng->session, true);
        bed_wait_(&b, 60 * LNV_NS_PER_SEC);
        LNV_CHECK_EQ_INT(bed_at_(&b, first).state, LNV_AUDIO_STREAM_PAUSED);
        LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
        LNV_CHECK_EQ_U64(b.back, 0u);
        b.s = bed_stream_(&b);                                  /* the user chooses something else */
        bed_play_(&b);
        LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);
        lnv_audio_session_taken_(&b.eng->session, false);      /* the next call is about that one alone */
        bed_wait_(&b, 0);
        LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
        lnv_audio_session_given_(&b.eng->session, true);
        bed_wait_(&b, 0);
        LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);
        LNV_CHECK_EQ_INT(bed_at_(&b, first).state, LNV_AUDIO_STREAM_PAUSED);
        bed_close_(&b);
    }
}

/* The user presses play while the sound belongs to somebody else. */
static void test_play_during_a_call(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    b.out->offline_sim_start = LNV_ERR_BUSY;       /* a call: it is refused, and played when the call is over, whatever the system says then */
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);
    LNV_CHECK_NEAR(bed_at_(&b, b.s).playback_rate, 0.0, 0.0);
    bed_wait_(&b, 5 * LNV_NS_PER_SEC);
    b.out->offline_sim_start = LNV_OK;
    bed_wait_(&b, 5 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);   /* not taken from the call by itself */
    lnv_audio_session_given_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);

    /* Another player, which never says that it is done: play means play. */
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    LNV_CHECK_EQ_U64(b.out->offline_starts, 3u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    /* And the sound is ours from then on: also after the background, where the device has to start by itself. */
    lnv_audio_session_away_(&b.eng->session, true);
    bed_wait_(&b, 0);
    lnv_audio_session_away_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 4u);
    bed_close_(&b);
}

/* In the background, where it may not play: it stands still, and goes on in front without a word. */
static void test_background(void)
{
    Bed b;
    int64_t at;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_away_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_stops, 1u);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);
    LNV_CHECK_NEAR(bed_at_(&b, b.s).playback_rate, 0.0, 0.0);
    at = bed_at_(&b, b.s).content_ns;
    bed_wait_(&b, 30 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).content_ns, at);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));           /* the timer of an application, for the next song */
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    lnv_audio_session_away_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    LNV_CHECK_EQ_U64((uint64_t)(b.lost + b.back), 0u);

    /* Both between two looks: the device was stopped from outside, and has to be started. */
    lnv_audio_session_away_(&b.eng->session, true);
    lnv_audio_session_away_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 3u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);

    /* Nothing plays: then nothing is started either. */
    LNV_CHECK_OK(lnv_audio_stream_pause(b.out, b.s));
    lnv_audio_session_away_(&b.eng->session, true);
    bed_wait_(&b, 0);
    lnv_audio_session_away_(&b.eng->session, false);
    bed_wait_(&b, 2 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 3u);
    bed_close_(&b);
}

/* A call that comes while the program is in the background: at the end of it the device waits for the foreground too. */
static void test_a_call_in_the_background(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_away_(&b.eng->session, true);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    lnv_audio_session_away_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 2u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    bed_close_(&b);
}

/* The headphones are pulled out: silence, until the user wants it from the loudspeaker. */
static void test_unplugged(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_unplugged_(&b.eng->session);
    bed_wait_(&b, 10 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_U64((uint64_t)(b.lost * 10u + b.back), 10u);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);

    /* A call comes and ends: that is no reason to be heard from the loudspeaker. */
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);

    /* In a call: then its end does not begin it again either. */
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    lnv_audio_session_unplugged_(&b.eng->session);
    bed_wait_(&b, 0);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    bed_close_(&b);

    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT);
    bed_play_(&b);
    lnv_audio_session_unplugged_(&b.eng->session);
    LNV_CHECK_OK(lnv_audio_output_poll(b.out));
    LNV_CHECK_EQ_U64((uint64_t)b.lost + b.out->offline_stops, 0u);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    bed_close_(&b);
}

/* The audio service of the system has died: everything is opened again, and plays on. */
static void test_the_service_died(void)
{
    Bed b;
    uint32_t gen;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    gen = bed_at_(&b, b.s).generation;
    lnv_audio_session_broken_(&b.eng->session);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);   /* not started: opened, which starts it */
    LNV_CHECK(!b.out->asleep && !b.out->broken);
    LNV_CHECK(bed_run_(&b, 3u) > 0.2f);
    LNV_CHECK(bed_at_(&b, b.s).generation != gen);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PLAYING);

    /* No memory for the new graph: it is silent until there is, and nothing is lost. */
    bed_feed_(&b, b.s, 10u);
    lnv_audio_session_broken_(&b.eng->session);
    lnv_tracking_allocator_fail_after(&b.mem, 0);
    (void)lnv_audio_output_poll(b.out);
    lnv_tracking_allocator_fail_after(&b.mem, -1);
    bed_wait_(&b, 2 * LNV_NS_PER_SEC);
    LNV_CHECK(bed_run_(&b, 5u) > 0.2f);
    bed_close_(&b);
}

/* The device does not start: it is tried again, but not in each frame. */
static void test_start_fails(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_feed_(&b, b.s, 20u);
    b.out->offline_sim_start = LNV_ERR_IO;
    LNV_CHECK_OK(lnv_audio_stream_play(b.out, b.s));
    b.out->offline_sim_start = LNV_OK;
    bed_wait_(&b, 500 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 0u);
    bed_wait_(&b, 600 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(b.out->offline_starts, 1u);
    LNV_CHECK(bed_run_(&b, 5u) > 0.2f);
    bed_close_(&b);
}

/* There is nobody who would take the commands, and nobody who holds the memory: the owner does without. */
static void test_asleep_the_owner_does_it(void)
{
    Bed b;
    uint32_t i;
    uint64_t live;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    for (i = 0u; i < LNV_AUDIO_CMD_RING_CAP * 2u; ++i) LNV_CHECK_OK(lnv_audio_stream_set_gain(b.out, b.s, 0.5f));
    LNV_CHECK_OK(lnv_audio_stream_seek_reset(b.out, b.s, 7 * LNV_NS_PER_SEC));
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).content_ns, 7 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_INT(bed_at_(&b, b.s).state, LNV_AUDIO_STREAM_PAUSED);
    live = bed_live_(&b);
    b.out->offline_sim_start = LNV_ERR_BUSY;
    for (i = 0u; i < 100u; ++i) {
        const LnvAudioStream s = bed_stream_(&b);
        LNV_CHECK_OK(lnv_audio_stream_play(b.out, s));
        LNV_CHECK_OK(lnv_audio_stream_pause(b.out, s));
        lnv_audio_stream_destroy(b.out, s);
        bed_wait_(&b, 0);
    }
    b.out->offline_sim_start = LNV_OK;
    LNV_CHECK(bed_live_(&b) <= live + live / 4u);           /* one stream is much more than that */
    bed_feed_(&b, b.s, 10u);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    LNV_CHECK(bed_run_(&b, 5u) > 0.1f);
    LNV_CHECK(bed_at_(&b, b.s).content_ns >= 7 * LNV_NS_PER_SEC && bed_at_(&b, b.s).content_ns < 8 * LNV_NS_PER_SEC);
    bed_close_(&b);
}

/* One stream waits for another (no gap between two songs): a call in the first does not begin the second. */
static void test_a_call_between_two_songs(void)
{
    Bed b;
    LnvAudioStream next;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    next = bed_stream_(&b);
    bed_feed_(&b, next, 20u);
    bed_play_(&b);
    LNV_CHECK_OK(lnv_audio_stream_mark_eos(b.out, b.s));
    LNV_CHECK_OK(lnv_audio_stream_follow(b.out, next, b.s, NULL));
    (void)bed_run_(&b, 1u);
    lnv_audio_session_taken_(&b.eng->session, false);
    bed_wait_(&b, 0);
    LNV_CHECK_EQ_INT(bed_at_(&b, next).state, LNV_AUDIO_STREAM_PAUSED);
    lnv_audio_session_given_(&b.eng->session, true);
    bed_wait_(&b, 0);
    (void)bed_run_(&b, 2u);
    LNV_CHECK_EQ_INT(bed_at_(&b, next).state, LNV_AUDIO_STREAM_PAUSED);
    (void)bed_run_(&b, 16u);
    LNV_CHECK_EQ_U64(b.ended, 1u);
    LNV_CHECK_EQ_INT(bed_at_(&b, next).state, LNV_AUDIO_STREAM_PLAYING);
    bed_close_(&b);
}

/* The application closes the output when it hears of the call. */
static void test_closed_in_the_event(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    bed_play_(&b);
    b.close_when_lost = true;
    lnv_audio_session_taken_(&b.eng->session, false);
    lnv_audio_session_given_(&b.eng->session, true);
    LNV_CHECK_OK(lnv_audio_output_poll(b.out));
    LNV_CHECK_EQ_U64((uint64_t)(b.lost * 10u + b.back), 10u);
    lnv_audio_engine_destroy(b.eng);
    lnv_context_destroy(b.ctx);
    LNV_CHECK_EQ_U64(bed_live_(&b), 0u);
    lnv_tracking_allocator_destroy(&b.mem);
}

/* Desktops: nobody takes anything, and the device runs from the beginning. */
static void test_desktops_do_not_sleep(void)
{
    Bed b;
    bed_open_(&b, LNV_AUDIO_ON_DISCONNECT_PAUSE);
    lnv_audio_output_close(b.out);
    b.eng->sleeps = false;
    {
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        od.spec.format = LNV_AUDIO_FMT_F32;
        od.spec.sample_rate = RATE_;
        od.spec.channels = 2u;
        LNV_REQUIRE(lnv_audio_output_open(b.eng, &od, &b.out) == LNV_OK);
    }
    LNV_CHECK(!b.out->asleep);
    lnv_audio_session_taken_(&b.eng->session, false);
    (void)bed_run_(&b, 400u);
    LNV_CHECK_EQ_U64((uint64_t)b.out->offline_stops + b.out->offline_starts, 0u);
    bed_close_(&b);
}

LNV_TEST_SUITE(audio_session) = {
    { "audio.session.starts_when_it_plays", test_starts_when_it_plays },
    { "audio.session.stops_when_nothing_plays", test_stops_when_nothing_plays },
    { "audio.session.a_call", test_a_call },
    { "audio.session.a_call_leaves_the_paused", test_a_call_leaves_the_paused },
    { "audio.session.a_call_between_two_looks", test_a_call_between_two_looks },
    { "audio.session.a_call_after_a_call", test_a_call_after_a_call },
    { "audio.session.not_told_to_go_on", test_not_told_to_go_on },
    { "audio.session.another_player", test_another_player },
    { "audio.session.play_during_a_call", test_play_during_a_call },
    { "audio.session.background", test_background },
    { "audio.session.a_call_in_the_background", test_a_call_in_the_background },
    { "audio.session.unplugged", test_unplugged },
    { "audio.session.the_service_died", test_the_service_died },
    { "audio.session.start_fails", test_start_fails },
    { "audio.session.asleep_the_owner_does_it", test_asleep_the_owner_does_it },
    { "audio.session.a_call_between_two_songs", test_a_call_between_two_songs },
    { "audio.session.closed_in_the_event", test_closed_in_the_event },
    { "audio.session.desktops_do_not_sleep", test_desktops_do_not_sleep },
};
LNV_TEST_SUITE_COUNT(audio_session);
