/*
 * Lunivect Platform - Linux MPRIS2 system media controls over the shared async D-Bus worker
 * (RFC-0031 §3).
 * SPDX-License-Identifier: MIT
 *
 * Uses the exact same LnvLinuxDBus_ worker thread and private session-bus connection as
 * system_prefs_linux.c. Zero blocking D-Bus calls run on the owner or render thread.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "dbus_linux_internal.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include "lunivect/media_controls.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LNV_MPRIS_PATH_ "/org/mpris/MediaPlayer2"
#define LNV_MPRIS_IFACE_ROOT_ "org.mpris.MediaPlayer2"
#define LNV_MPRIS_IFACE_PLAYER_ "org.mpris.MediaPlayer2.Player"
#define LNV_MPRIS_IFACE_PROPS_ "org.freedesktop.DBus.Properties"
#define LNV_MPRIS_IFACE_INTRO_ "org.freedesktop.DBus.Introspectable"
#define LNV_MPRIS_IFACE_PEER_  "org.freedesktop.DBus.Peer"
#define LNV_MPRIS_MIN_RATE_    0.25
#define LNV_MPRIS_MAX_RATE_    4.0
#define LNV_MPRIS_NO_TRACK_    "/org/mpris/MediaPlayer2/TrackList/NoTrack"
#define LNV_MPRIS_MAX_INBOUND_ 64u
#define LNV_MPRIS_ART_DIR_CAP_ 64u
#define LNV_MPRIS_ART_PATH_CAP_ 128u

static const char lnv_mpris_introspect_xml_[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
    " \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node>\n"
    "  <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
    "    <method name=\"Introspect\"><arg name=\"xml_data\" type=\"s\" direction=\"out\"/></method>\n"
    "  </interface>\n"
    "  <interface name=\"org.freedesktop.DBus.Peer\">\n"
    "    <method name=\"Ping\"/>\n"
    "  </interface>\n"
    "  <interface name=\"org.freedesktop.DBus.Properties\">\n"
    "    <method name=\"Get\"><arg name=\"interface_name\" type=\"s\" direction=\"in\"/><arg name=\"property_name\" type=\"s\" direction=\"in\"/><arg name=\"value\" type=\"v\" direction=\"out\"/></method>\n"
    "    <method name=\"GetAll\"><arg name=\"interface_name\" type=\"s\" direction=\"in\"/><arg name=\"properties\" type=\"a{sv}\" direction=\"out\"/></method>\n"
    "    <method name=\"Set\"><arg name=\"interface_name\" type=\"s\" direction=\"in\"/><arg name=\"property_name\" type=\"s\" direction=\"in\"/><arg name=\"value\" type=\"v\" direction=\"in\"/></method>\n"
    "    <signal name=\"PropertiesChanged\"><arg name=\"interface_name\" type=\"s\"/><arg name=\"changed_properties\" type=\"a{sv}\"/><arg name=\"invalidated_properties\" type=\"as\"/></signal>\n"
    "  </interface>\n"
    "  <interface name=\"org.mpris.MediaPlayer2\">\n"
    "    <method name=\"Raise\"/>\n"
    "    <method name=\"Quit\"/>\n"
    "    <property name=\"CanQuit\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanRaise\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"HasTrackList\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"Identity\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"DesktopEntry\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"SupportedUriSchemes\" type=\"as\" access=\"read\"/>\n"
    "    <property name=\"SupportedMimeTypes\" type=\"as\" access=\"read\"/>\n"
    "  </interface>\n"
    "  <interface name=\"org.mpris.MediaPlayer2.Player\">\n"
    "    <method name=\"Next\"/>\n"
    "    <method name=\"Previous\"/>\n"
    "    <method name=\"Pause\"/>\n"
    "    <method name=\"PlayPause\"/>\n"
    "    <method name=\"Stop\"/>\n"
    "    <method name=\"Play\"/>\n"
    "    <method name=\"Seek\"><arg name=\"Offset\" type=\"x\" direction=\"in\"/></method>\n"
    "    <method name=\"SetPosition\"><arg name=\"TrackId\" type=\"o\" direction=\"in\"/><arg name=\"Position\" type=\"x\" direction=\"in\"/></method>\n"
    "    <signal name=\"Seeked\"><arg name=\"Position\" type=\"x\"/></signal>\n"
    "    <property name=\"PlaybackStatus\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"LoopStatus\" type=\"s\" access=\"readwrite\"/>\n"
    "    <property name=\"Rate\" type=\"d\" access=\"readwrite\"/>\n"
    "    <property name=\"Shuffle\" type=\"b\" access=\"readwrite\"/>\n"
    "    <property name=\"Metadata\" type=\"a{sv}\" access=\"read\"/>\n"
    "    <property name=\"Volume\" type=\"d\" access=\"read\"/>\n"
    "    <property name=\"Position\" type=\"x\" access=\"read\"/>\n"
    "    <property name=\"MinimumRate\" type=\"d\" access=\"read\"/>\n"
    "    <property name=\"MaximumRate\" type=\"d\" access=\"read\"/>\n"
    "    <property name=\"CanGoNext\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanGoPrevious\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanPlay\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanPause\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanSeek\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanControl\" type=\"b\" access=\"read\"/>\n"
    "  </interface>\n"
    "</node>\n";

typedef struct LnvMprisRec_ {
    const LnvAllocator *allocator;
    LnvLinuxDBus_ *bus;
    LnvMediaControls *owner_mc; /* touched only under mu when alive == true */
    LnvAtomicU32 refs;
    LnvMutex mu;
    bool has_mu;
    bool alive;
    bool registered;            /* worker thread only */
    LnvAtomicU32 reg_failed;    /* set by worker when RequestName fails */
    bool logged_io_err;         /* owner thread only */
    struct LnvMprisRec_ *next;  /* worker thread list only */

    char app_id[LNV_MEDIA_MAX_APP_ID_BYTES + 1u];
    char display_name[LNV_MEDIA_MAX_DISPLAY_NAME_BYTES + 1u];
    char bus_name[264];

    /* Worker-owned MPRIS state snapshot (updated exclusively by worker tasks). */
    LnvMediaPlaybackState state;
    uint32_t caps;
    bool shuffle;
    LnvMediaRepeatMode repeat;
    double rate;
    int64_t pos_ns;
    int64_t dur_ns;
    int64_t sampled_mono_ns;
    char title[LNV_MEDIA_MAX_TEXT_BYTES + 1u];
    char artist[LNV_MEDIA_MAX_TEXT_BYTES + 1u];
    char album[LNV_MEDIA_MAX_TEXT_BYTES + 1u];
    char track_path[128];
    char art_dir[LNV_MPRIS_ART_DIR_CAP_];
    char art_file[LNV_MPRIS_ART_PATH_CAP_];
    char art_url[LNV_MPRIS_ART_PATH_CAP_ + 16u];
    uint32_t art_seq;
    uint32_t auto_track_seq;
    bool using_auto_track;

    /* Inbound commands posted by worker, drained on owner thread. */
    LnvMediaControlEventData inbound[LNV_MPRIS_MAX_INBOUND_];
    uint32_t in_head;
    uint32_t in_count;
} LnvMprisRec_;

typedef struct LnvMprisHub_ {
    LnvMprisRec_ *active; /* worker thread only: currently exported MPRIS registration */
} LnvMprisHub_;

static LnvMprisHub_ lnv_mpris_hub_; /* single worker thread per process/platform */
static LnvAtomicU32 lnv_mpris_seq_;

static void lnv_mpris_retain_(LnvMprisRec_ *rec)
{
    (void)lnv_atomic_fetch_add_u32(&rec->refs, 1u, LNV_ORDER_RELAXED);
}

static void lnv_mpris_cleanup_art_(LnvMprisRec_ *rec)
{
    if (rec->art_file[0] != '\0') {
        (void)unlink(rec->art_file);
        rec->art_file[0] = '\0';
    }
    rec->art_url[0] = '\0';
}

static void lnv_mpris_cleanup_art_dir_(LnvMprisRec_ *rec)
{
    lnv_mpris_cleanup_art_(rec);
    if (rec->art_dir[0] != '\0') {
        (void)rmdir(rec->art_dir);
        rec->art_dir[0] = '\0';
    }
}

static void lnv_mpris_release_(LnvMprisRec_ *rec)
{
    if (rec == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&rec->refs, 1u, LNV_ORDER_ACQ_REL) == 1u) {
        const LnvAllocator *a = rec->allocator;
        lnv_mpris_cleanup_art_dir_(rec);
        if (rec->has_mu) lnv_mutex_destroy(&rec->mu);
        lnv_free(a, rec, sizeof(*rec), LNV_ALIGNOF(LnvMprisRec_));
    }
}

static void lnv_mpris_build_bus_name_(const char *app_id, char *out, size_t cap)
{
    char san[LNV_MEDIA_MAX_APP_ID_BYTES * 2u + 1u];
    size_t i, j = 0u, n = strlen(app_id);
    bool at_seg_start = true;
    uint32_t seq = lnv_atomic_fetch_add_u32(&lnv_mpris_seq_, 1u, LNV_ORDER_RELAXED) + 1u;
    if (n > LNV_MEDIA_MAX_APP_ID_BYTES) n = LNV_MEDIA_MAX_APP_ID_BYTES;
    for (i = 0u; i < n && j + 2u < sizeof(san); ++i) {
        char c = app_id[i];
        if (c == '-') c = '_';
        if (at_seg_start && c >= '0' && c <= '9') {
            /* D-Bus well-known bus name elements must not start with a digit. */
            san[j++] = '_';
        }
        san[j++] = c;
        at_seg_start = (c == '.');
    }
    san[j] = '\0';
    (void)snprintf(out, cap, "org.mpris.MediaPlayer2.%s.instance%lu_%u",
                   san, (unsigned long)getpid(), (unsigned)seq);
}

static void lnv_mpris_make_track_path_(const char *track_id, bool has_meta, bool keep_auto,
                                       uint32_t *auto_seq, bool *using_auto,
                                       char *out, size_t cap)
{
    uint64_t h = 14695981039346656037ull;
    const unsigned char *s;
    if (!has_meta) {
        if (using_auto != NULL) *using_auto = false;
        (void)snprintf(out, cap, "%s", LNV_MPRIS_NO_TRACK_);
        return;
    }
    if (track_id == NULL || track_id[0] == '\0') {
        uint32_t id;
        if (!keep_auto) {
            if (auto_seq != NULL) ++(*auto_seq);
        }
        if (using_auto != NULL) *using_auto = true;
        id = (auto_seq != NULL && *auto_seq != 0u) ? *auto_seq : 1u;
        (void)snprintf(out, cap, "/org/lunivect/MediaPlayer2/Track/auto_%u", (unsigned)id);
        return;
    }
    if (using_auto != NULL) *using_auto = false;
    for (s = (const unsigned char *)track_id; *s != '\0'; ++s) {
        h ^= (uint64_t)(*s);
        h *= 1099511628211ull;
    }
    (void)snprintf(out, cap, "/org/lunivect/MediaPlayer2/Track/%016llx", (unsigned long long)h);
}

static const char *lnv_mpris_status_str_(LnvMediaPlaybackState st)
{
    if (st == LNV_MEDIA_PLAYBACK_PLAYING) return "Playing";
    if (st == LNV_MEDIA_PLAYBACK_PAUSED) return "Paused";
    return "Stopped";
}

static const char *lnv_mpris_loop_str_(LnvMediaRepeatMode r)
{
    if (r == LNV_MEDIA_REPEAT_TRACK) return "Track";
    if (r == LNV_MEDIA_REPEAT_ALL) return "Playlist";
    return "None";
}

static int64_t lnv_mpris_extrapolated_pos_us_(const LnvMprisRec_ *rec)
{
    int64_t pos_ns = rec->pos_ns;
    if (rec->state == LNV_MEDIA_PLAYBACK_PLAYING && rec->sampled_mono_ns > 0 && rec->rate > 0.0) {
        int64_t dt = lnv_time_now_ns() - rec->sampled_mono_ns;
        if (dt > 0) {
            double adv = (double)dt * rec->rate;
            if (adv < (double)(INT64_MAX - pos_ns)) pos_ns += (int64_t)adv;
            if (rec->dur_ns > 0 && pos_ns > rec->dur_ns) pos_ns = rec->dur_ns;
        }
    }
    return pos_ns / 1000ll;
}

/* Checked D-Bus message iterator builder (52-platform-new #5): any OOM/failure sets ok=false,
 * skips further opens/appends, and abandons already-opened containers instead of closing them. */
typedef struct LnvMprisIter_ {
    const LnvDBusApi_ *api;
    bool ok;
} LnvMprisIter_;

static void lnv_mi_init_(LnvMprisIter_ *b, const LnvDBusApi_ *api)
{
    b->api = api;
    b->ok = true;
}

static bool lnv_mi_open_(LnvMprisIter_ *b, LnvDBusMessageIter_ *parent,
                         int type, const char *sig, LnvDBusMessageIter_ *sub)
{
    memset(sub, 0, sizeof(*sub));
    if (!b->ok) return false;
    if (!b->api->msg_iter_open_container(parent, type, sig, sub)) {
        b->ok = false;
        return false;
    }
    return true;
}

static void lnv_mi_basic_(LnvMprisIter_ *b, LnvDBusMessageIter_ *it, int type, const void *val)
{
    if (!b->ok) return;
    if (!b->api->msg_iter_append_basic(it, type, val)) b->ok = false;
}

static void lnv_mi_close_(LnvMprisIter_ *b, LnvDBusMessageIter_ *parent,
                          LnvDBusMessageIter_ *sub, bool opened)
{
    if (!opened) return;
    if (b->ok) {
        if (!b->api->msg_iter_close_container(parent, sub)) b->ok = false;
    } else if (b->api->msg_iter_abandon_container_if_open != NULL) {
        b->api->msg_iter_abandon_container_if_open(parent, sub);
    }
}

static void lnv_mpris_append_dict_basic_(LnvMprisIter_ *b, LnvDBusMessageIter_ *dict,
                                         const char *key, int dbus_type, const char *sig,
                                         const void *val)
{
    LnvDBusMessageIter_ entry, var;
    bool oe = lnv_mi_open_(b, dict, LNV_DBUS_TYPE_DICT_ENTRY_, NULL, &entry);
    lnv_mi_basic_(b, &entry, LNV_DBUS_TYPE_STRING_, &key);
    {
        bool ov = lnv_mi_open_(b, &entry, LNV_DBUS_TYPE_VARIANT_, sig, &var);
        lnv_mi_basic_(b, &var, dbus_type, val);
        lnv_mi_close_(b, &entry, &var, ov);
    }
    lnv_mi_close_(b, dict, &entry, oe);
}

static void lnv_mpris_append_dict_str_array1_(LnvMprisIter_ *b, LnvDBusMessageIter_ *dict,
                                              const char *key, const char *item)
{
    LnvDBusMessageIter_ entry, var, arr;
    bool oe = lnv_mi_open_(b, dict, LNV_DBUS_TYPE_DICT_ENTRY_, NULL, &entry);
    lnv_mi_basic_(b, &entry, LNV_DBUS_TYPE_STRING_, &key);
    {
        bool ov = lnv_mi_open_(b, &entry, LNV_DBUS_TYPE_VARIANT_, "as", &var);
        bool oa = lnv_mi_open_(b, &var, LNV_DBUS_TYPE_ARRAY_, "s", &arr);
        if (item != NULL && item[0] != '\0') {
            lnv_mi_basic_(b, &arr, LNV_DBUS_TYPE_STRING_, &item);
        }
        lnv_mi_close_(b, &var, &arr, oa);
        lnv_mi_close_(b, &entry, &var, ov);
    }
    lnv_mi_close_(b, dict, &entry, oe);
}

static void lnv_mpris_append_metadata_dict_(LnvMprisIter_ *b, const LnvMprisRec_ *rec,
                                            LnvDBusMessageIter_ *dict)
{
    const char *tp = rec->track_path[0] != '\0' ? rec->track_path : "/org/mpris/MediaPlayer2/TrackList/NoTrack";
    lnv_mpris_append_dict_basic_(b, dict, "mpris:trackid", LNV_DBUS_TYPE_OBJECT_PATH_, "o", &tp);
    if (rec->dur_ns > 0) {
        int64_t len_us = rec->dur_ns / 1000ll;
        lnv_mpris_append_dict_basic_(b, dict, "mpris:length", LNV_DBUS_TYPE_INT64_, "x", &len_us);
    }
    if (rec->title[0] != '\0') {
        const char *t = rec->title;
        lnv_mpris_append_dict_basic_(b, dict, "xesam:title", LNV_DBUS_TYPE_STRING_, "s", &t);
    }
    if (rec->artist[0] != '\0') {
        lnv_mpris_append_dict_str_array1_(b, dict, "xesam:artist", rec->artist);
    }
    if (rec->album[0] != '\0') {
        const char *al = rec->album;
        lnv_mpris_append_dict_basic_(b, dict, "xesam:album", LNV_DBUS_TYPE_STRING_, "s", &al);
    }
    if (rec->art_url[0] != '\0') {
        const char *au = rec->art_url;
        lnv_mpris_append_dict_basic_(b, dict, "mpris:artUrl", LNV_DBUS_TYPE_STRING_, "s", &au);
    }
}

static void lnv_mpris_append_prop_val_(LnvMprisIter_ *b, const LnvMprisRec_ *rec,
                                       const char *iface, const char *prop,
                                       LnvDBusMessageIter_ *parent, bool *out_found)
{
    LnvDBusMessageIter_ var;
    bool ov;
    *out_found = true;
    if (strcmp(iface, LNV_MPRIS_IFACE_ROOT_) == 0) {
        if (strcmp(prop, "CanQuit") == 0 || strcmp(prop, "CanRaise") == 0 ||
            strcmp(prop, "HasTrackList") == 0) {
            uint32_t bv = 0u;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "b", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_BOOLEAN_, &bv);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "Identity") == 0) {
            const char *s = rec->display_name[0] != '\0' ? rec->display_name : rec->app_id;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "s", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_STRING_, &s);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "DesktopEntry") == 0) {
            const char *s = rec->app_id;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "s", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_STRING_, &s);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "SupportedUriSchemes") == 0 || strcmp(prop, "SupportedMimeTypes") == 0) {
            LnvDBusMessageIter_ arr;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "as", &var);
            {
                bool oa = lnv_mi_open_(b, &var, LNV_DBUS_TYPE_ARRAY_, "s", &arr);
                lnv_mi_close_(b, &var, &arr, oa);
            }
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
    } else if (strcmp(iface, LNV_MPRIS_IFACE_PLAYER_) == 0) {
        if (strcmp(prop, "PlaybackStatus") == 0) {
            const char *s = lnv_mpris_status_str_(rec->state);
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "s", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_STRING_, &s);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "LoopStatus") == 0) {
            const char *s = lnv_mpris_loop_str_(rec->repeat);
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "s", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_STRING_, &s);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "Shuffle") == 0) {
            uint32_t bv = rec->shuffle ? 1u : 0u;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "b", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_BOOLEAN_, &bv);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "Rate") == 0 || strcmp(prop, "Volume") == 0 ||
            strcmp(prop, "MinimumRate") == 0 || strcmp(prop, "MaximumRate") == 0) {
            double d = 1.0;
            if (strcmp(prop, "Rate") == 0) d = rec->rate > 0.0 ? rec->rate : 1.0;
            else if (strcmp(prop, "MinimumRate") == 0) d = (rec->caps & LNV_MEDIA_CAP_SET_RATE) ? LNV_MPRIS_MIN_RATE_ : 1.0;
            else if (strcmp(prop, "MaximumRate") == 0) d = (rec->caps & LNV_MEDIA_CAP_SET_RATE) ? LNV_MPRIS_MAX_RATE_ : 1.0;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "d", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_DOUBLE_, &d);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "Position") == 0) {
            int64_t pos_us = lnv_mpris_extrapolated_pos_us_(rec);
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "x", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_INT64_, &pos_us);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "Metadata") == 0) {
            LnvDBusMessageIter_ dict;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "a{sv}", &var);
            {
                bool od = lnv_mi_open_(b, &var, LNV_DBUS_TYPE_ARRAY_, "{sv}", &dict);
                lnv_mpris_append_metadata_dict_(b, rec, &dict);
                lnv_mi_close_(b, &var, &dict, od);
            }
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
        if (strcmp(prop, "CanGoNext") == 0 || strcmp(prop, "CanGoPrevious") == 0 ||
            strcmp(prop, "CanPlay") == 0 || strcmp(prop, "CanPause") == 0 ||
            strcmp(prop, "CanSeek") == 0 || strcmp(prop, "CanControl") == 0) {
            uint32_t bv = 1u;
            if (strcmp(prop, "CanGoNext") == 0) bv = (rec->caps & LNV_MEDIA_CAP_NEXT) ? 1u : 0u;
            else if (strcmp(prop, "CanGoPrevious") == 0) bv = (rec->caps & LNV_MEDIA_CAP_PREVIOUS) ? 1u : 0u;
            else if (strcmp(prop, "CanPlay") == 0) bv = (rec->caps & LNV_MEDIA_CAP_PLAY) ? 1u : 0u;
            else if (strcmp(prop, "CanPause") == 0) bv = (rec->caps & LNV_MEDIA_CAP_PAUSE) ? 1u : 0u;
            else if (strcmp(prop, "CanSeek") == 0) bv = (rec->caps & LNV_MEDIA_CAP_SEEK) ? 1u : 0u;
            ov = lnv_mi_open_(b, parent, LNV_DBUS_TYPE_VARIANT_, "b", &var);
            lnv_mi_basic_(b, &var, LNV_DBUS_TYPE_BOOLEAN_, &bv);
            lnv_mi_close_(b, parent, &var, ov);
            return;
        }
    }
    *out_found = false;
}

static void lnv_mpris_emit_props_changed_(LnvLinuxDBus_ *bus, const LnvMprisRec_ *rec,
                                          const char *const *props, uint32_t count)
{
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    LnvDBusConnection_ *conn = lnv_linux_dbus_conn_(bus);
    LnvDBusMessage_ *sig;
    LnvDBusMessageIter_ it, dict, inv;
    LnvMprisIter_ b;
    bool od, oi;
    const char *iface = LNV_MPRIS_IFACE_PLAYER_;
    uint32_t i;

    if (conn == NULL || !rec->registered) return;
    sig = api->msg_new_signal(LNV_MPRIS_PATH_, LNV_MPRIS_IFACE_PROPS_, "PropertiesChanged");
    if (sig == NULL) return;
    lnv_mi_init_(&b, api);
    memset(&it, 0, sizeof(it));
    api->msg_iter_init_append(sig, &it);
    lnv_mi_basic_(&b, &it, LNV_DBUS_TYPE_STRING_, &iface);
    od = lnv_mi_open_(&b, &it, LNV_DBUS_TYPE_ARRAY_, "{sv}", &dict);
    for (i = 0u; i < count && b.ok; ++i) {
        LnvDBusMessageIter_ entry;
        bool found = false;
        bool oe = lnv_mi_open_(&b, &dict, LNV_DBUS_TYPE_DICT_ENTRY_, NULL, &entry);
        lnv_mi_basic_(&b, &entry, LNV_DBUS_TYPE_STRING_, &props[i]);
        lnv_mpris_append_prop_val_(&b, rec, iface, props[i], &entry, &found);
        lnv_mi_close_(&b, &dict, &entry, oe);
    }
    lnv_mi_close_(&b, &it, &dict, od);
    oi = lnv_mi_open_(&b, &it, LNV_DBUS_TYPE_ARRAY_, "s", &inv);
    lnv_mi_close_(&b, &it, &inv, oi);
    if (b.ok) {
        (void)api->conn_send(conn, sig, NULL);
    }
    api->msg_unref(sig);
}

static void lnv_mpris_emit_seeked_(LnvLinuxDBus_ *bus, const LnvMprisRec_ *rec, int64_t pos_us)
{
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    LnvDBusConnection_ *conn = lnv_linux_dbus_conn_(bus);
    LnvDBusMessage_ *sig;
    if (conn == NULL || !rec->registered) return;
    sig = api->msg_new_signal(LNV_MPRIS_PATH_, LNV_MPRIS_IFACE_PLAYER_, "Seeked");
    if (sig == NULL) return;
    (void)api->msg_append_args(sig, LNV_DBUS_TYPE_INT64_, &pos_us, LNV_DBUS_TYPE_INVALID_);
    (void)api->conn_send(conn, sig, NULL);
    api->msg_unref(sig);
}

static void lnv_mpris_enqueue_inbound_(LnvMprisRec_ *rec, const LnvMediaControlEventData *ev)
{
    bool wake = false;
    lnv_mutex_lock(&rec->mu);
    if (rec->alive && rec->owner_mc != NULL) {
        uint32_t idx;
        if (rec->in_count == LNV_MPRIS_MAX_INBOUND_) {
            rec->in_head = (rec->in_head + 1u) % LNV_MPRIS_MAX_INBOUND_;
            rec->in_count--;
        }
        idx = (rec->in_head + rec->in_count) % LNV_MPRIS_MAX_INBOUND_;
        rec->inbound[idx] = *ev;
        rec->inbound[idx].size = (uint32_t)sizeof(*ev);
        rec->inbound[idx].controls = rec->owner_mc;
        rec->in_count++;
        wake = true;
    }
    lnv_mutex_unlock(&rec->mu);
    if (wake) lnv_linux_dbus_wake_owner_(rec->bus);
}

static void lnv_mpris_send_reply_empty_(const LnvDBusApi_ *api, LnvDBusConnection_ *conn,
                                        LnvDBusMessage_ *call)
{
    LnvDBusMessage_ *rep = api->msg_new_method_return(call);
    if (rep != NULL) {
        (void)api->conn_send(conn, rep, NULL);
        api->msg_unref(rep);
    }
}

static void lnv_mpris_send_error_(const LnvDBusApi_ *api, LnvDBusConnection_ *conn,
                                  LnvDBusMessage_ *call, const char *err_name, const char *msg)
{
    LnvDBusMessage_ *rep = api->msg_new_error(call, err_name, msg);
    if (rep != NULL) {
        (void)api->conn_send(conn, rep, NULL);
        api->msg_unref(rep);
    }
}

static void lnv_mpris_on_message_(LnvLinuxDBus_ *bus, void *ctx, LnvDBusMessage_ *msg)
{
    LnvMprisRec_ *rec;
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    LnvDBusConnection_ *conn = lnv_linux_dbus_conn_(bus);
    const char *path;
    LNV_UNUSED(ctx);

    if (conn == NULL || api->msg_get_type(msg) != LNV_DBUS_MESSAGE_TYPE_METHOD_CALL_) return;
    path = api->msg_get_path(msg);
    if (path == NULL || strcmp(path, LNV_MPRIS_PATH_) != 0) {
        lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownObject", "unknown object path");
        return;
    }
    rec = lnv_mpris_hub_.active;
    if (rec == NULL || !rec->registered) {
        lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownObject", "no active player");
        return;
    }

    if (api->msg_is_method_call(msg, LNV_MPRIS_IFACE_PEER_, "Ping")) {
        lnv_mpris_send_reply_empty_(api, conn, msg);
        return;
    }
    if (api->msg_is_method_call(msg, LNV_MPRIS_IFACE_INTRO_, "Introspect")) {
        LnvDBusMessage_ *rep = api->msg_new_method_return(msg);
        if (rep != NULL) {
            const char *xml = lnv_mpris_introspect_xml_;
            (void)api->msg_append_args(rep, LNV_DBUS_TYPE_STRING_, &xml, LNV_DBUS_TYPE_INVALID_);
            (void)api->conn_send(conn, rep, NULL);
            api->msg_unref(rep);
        }
        return;
    }
    if (api->msg_is_method_call(msg, LNV_MPRIS_IFACE_PROPS_, "Get")) {
        LnvDBusMessageIter_ it;
        const char *iface = NULL, *prop = NULL;
        LnvDBusMessage_ *rep;
        LnvDBusMessageIter_ rit;
        bool found = false;
        if (!api->msg_iter_init(msg, &it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_STRING_) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected interface");
            return;
        }
        api->msg_iter_get_basic(&it, &iface);
        if (!api->msg_iter_next(&it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_STRING_) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected property");
            return;
        }
        api->msg_iter_get_basic(&it, &prop);
        rep = api->msg_new_method_return(msg);
        if (rep == NULL) return;
        {
            LnvMprisIter_ b;
            lnv_mi_init_(&b, api);
            memset(&rit, 0, sizeof(rit));
            api->msg_iter_init_append(rep, &rit);
            lnv_mpris_append_prop_val_(&b, rec, iface, prop, &rit, &found);
            if (!found) {
                api->msg_unref(rep);
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownProperty", "unknown property");
                return;
            }
            if (!b.ok) {
                api->msg_unref(rep);
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.NoMemory", "out of memory");
                return;
            }
        }
        (void)api->conn_send(conn, rep, NULL);
        api->msg_unref(rep);
        return;
    }
    if (api->msg_is_method_call(msg, LNV_MPRIS_IFACE_PROPS_, "GetAll")) {
        LnvDBusMessageIter_ it, rit, dict;
        const char *iface = NULL;
        LnvDBusMessage_ *rep;
        LnvMprisIter_ b;
        bool od;
        if (!api->msg_iter_init(msg, &it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_STRING_) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected interface");
            return;
        }
        api->msg_iter_get_basic(&it, &iface);
        rep = api->msg_new_method_return(msg);
        if (rep == NULL) return;
        lnv_mi_init_(&b, api);
        memset(&rit, 0, sizeof(rit));
        api->msg_iter_init_append(rep, &rit);
        od = lnv_mi_open_(&b, &rit, LNV_DBUS_TYPE_ARRAY_, "{sv}", &dict);
        if (strcmp(iface, LNV_MPRIS_IFACE_ROOT_) == 0) {
            static const char *const k_root[] = {
                "CanQuit", "CanRaise", "HasTrackList", "Identity", "DesktopEntry",
                "SupportedUriSchemes", "SupportedMimeTypes"
            };
            size_t i;
            for (i = 0u; i < sizeof(k_root) / sizeof(k_root[0]) && b.ok; ++i) {
                LnvDBusMessageIter_ entry;
                bool found = false;
                bool oe = lnv_mi_open_(&b, &dict, LNV_DBUS_TYPE_DICT_ENTRY_, NULL, &entry);
                lnv_mi_basic_(&b, &entry, LNV_DBUS_TYPE_STRING_, &k_root[i]);
                lnv_mpris_append_prop_val_(&b, rec, iface, k_root[i], &entry, &found);
                lnv_mi_close_(&b, &dict, &entry, oe);
            }
        } else if (strcmp(iface, LNV_MPRIS_IFACE_PLAYER_) == 0) {
            static const char *const k_player[] = {
                "PlaybackStatus", "LoopStatus", "Rate", "Shuffle", "Metadata",
                "Volume", "Position", "MinimumRate", "MaximumRate",
                "CanGoNext", "CanGoPrevious", "CanPlay", "CanPause", "CanSeek", "CanControl"
            };
            size_t i;
            for (i = 0u; i < sizeof(k_player) / sizeof(k_player[0]) && b.ok; ++i) {
                LnvDBusMessageIter_ entry;
                bool found = false;
                bool oe = lnv_mi_open_(&b, &dict, LNV_DBUS_TYPE_DICT_ENTRY_, NULL, &entry);
                lnv_mi_basic_(&b, &entry, LNV_DBUS_TYPE_STRING_, &k_player[i]);
                lnv_mpris_append_prop_val_(&b, rec, iface, k_player[i], &entry, &found);
                lnv_mi_close_(&b, &dict, &entry, oe);
            }
        }
        lnv_mi_close_(&b, &rit, &dict, od);
        if (!b.ok) {
            api->msg_unref(rep);
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.NoMemory", "out of memory");
            return;
        }
        (void)api->conn_send(conn, rep, NULL);
        api->msg_unref(rep);
        return;
    }
    if (api->msg_is_method_call(msg, LNV_MPRIS_IFACE_PROPS_, "Set")) {
        LnvDBusMessageIter_ it, var;
        const char *iface = NULL, *prop = NULL;
        LnvMediaControlEventData ev = lnv_media_control_event_data_default();
        if (!api->msg_iter_init(msg, &it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_STRING_) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "invalid Set");
            return;
        }
        api->msg_iter_get_basic(&it, &iface);
        if (!api->msg_iter_next(&it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_STRING_) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "invalid Set");
            return;
        }
        api->msg_iter_get_basic(&it, &prop);
        if (!api->msg_iter_next(&it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_VARIANT_) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected variant");
            return;
        }
        api->msg_iter_recurse(&it, &var);
        if (strcmp(iface, LNV_MPRIS_IFACE_ROOT_) == 0) {
            if (strcmp(prop, "CanQuit") == 0 || strcmp(prop, "CanRaise") == 0 ||
                strcmp(prop, "HasTrackList") == 0 || strcmp(prop, "Identity") == 0 ||
                strcmp(prop, "DesktopEntry") == 0 || strcmp(prop, "SupportedUriSchemes") == 0 ||
                strcmp(prop, "SupportedMimeTypes") == 0) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.PropertyReadOnly",
                                      "property is read-only");
            } else {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownProperty",
                                      "unknown property");
            }
            return;
        }
        if (strcmp(iface, LNV_MPRIS_IFACE_PLAYER_) != 0) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownProperty",
                                  "unknown interface");
            return;
        }
        if (strcmp(prop, "Shuffle") == 0) {
            uint32_t bv = 0u;
            if ((rec->caps & LNV_MEDIA_CAP_SET_SHUFFLE) == 0u) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.PropertyReadOnly",
                                      "Shuffle is read-only without SET_SHUFFLE capability");
                return;
            }
            if (api->msg_iter_get_arg_type(&var) != LNV_DBUS_TYPE_BOOLEAN_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected boolean");
                return;
            }
            api->msg_iter_get_basic(&var, &bv);
            ev.cmd = LNV_MEDIA_CMD_SET_SHUFFLE;
            ev.shuffle = (bv != 0u);
            lnv_mpris_enqueue_inbound_(rec, &ev);
        } else if (strcmp(prop, "LoopStatus") == 0) {
            const char *sv = NULL;
            if ((rec->caps & LNV_MEDIA_CAP_SET_REPEAT) == 0u) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.PropertyReadOnly",
                                      "LoopStatus is read-only without SET_REPEAT capability");
                return;
            }
            if (api->msg_iter_get_arg_type(&var) != LNV_DBUS_TYPE_STRING_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected string");
                return;
            }
            api->msg_iter_get_basic(&var, &sv);
            if (sv == NULL) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "invalid LoopStatus");
                return;
            }
            ev.cmd = LNV_MEDIA_CMD_SET_REPEAT;
            if (strcmp(sv, "Track") == 0) ev.repeat = LNV_MEDIA_REPEAT_TRACK;
            else if (strcmp(sv, "Playlist") == 0) ev.repeat = LNV_MEDIA_REPEAT_ALL;
            else if (strcmp(sv, "None") == 0) ev.repeat = LNV_MEDIA_REPEAT_OFF;
            else {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "invalid LoopStatus");
                return;
            }
            lnv_mpris_enqueue_inbound_(rec, &ev);
        } else if (strcmp(prop, "Rate") == 0) {
            double dv = 1.0;
            if ((rec->caps & LNV_MEDIA_CAP_SET_RATE) == 0u) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.PropertyReadOnly",
                                      "Rate is read-only without SET_RATE capability");
                return;
            }
            if (api->msg_iter_get_arg_type(&var) != LNV_DBUS_TYPE_DOUBLE_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected double");
                return;
            }
            api->msg_iter_get_basic(&var, &dv);
            if (!isfinite(dv) || dv < LNV_MPRIS_MIN_RATE_ || dv > LNV_MPRIS_MAX_RATE_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs",
                                      "Rate outside [MinimumRate, MaximumRate]");
                return;
            }
            ev.cmd = LNV_MEDIA_CMD_SET_RATE;
            ev.playback_rate = dv;
            lnv_mpris_enqueue_inbound_(rec, &ev);
        } else if (strcmp(prop, "PlaybackStatus") == 0 || strcmp(prop, "Metadata") == 0 ||
                   strcmp(prop, "Volume") == 0 || strcmp(prop, "Position") == 0 ||
                   strcmp(prop, "MinimumRate") == 0 || strcmp(prop, "MaximumRate") == 0 ||
                   strcmp(prop, "CanGoNext") == 0 || strcmp(prop, "CanGoPrevious") == 0 ||
                   strcmp(prop, "CanPlay") == 0 || strcmp(prop, "CanPause") == 0 ||
                   strcmp(prop, "CanSeek") == 0 || strcmp(prop, "CanControl") == 0) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.PropertyReadOnly",
                                  "property is read-only");
            return;
        } else {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownProperty",
                                  "unknown property");
            return;
        }
        lnv_mpris_send_reply_empty_(api, conn, msg);
        return;
    }
    if (api->msg_is_method_call(msg, LNV_MPRIS_IFACE_ROOT_, "Raise") ||
        api->msg_is_method_call(msg, LNV_MPRIS_IFACE_ROOT_, "Quit")) {
        lnv_mpris_send_reply_empty_(api, conn, msg);
        return;
    }
    if (strcmp(api->msg_get_interface(msg) != NULL ? api->msg_get_interface(msg) : "", LNV_MPRIS_IFACE_PLAYER_) == 0) {
        LnvMediaControlEventData ev = lnv_media_control_event_data_default();
        const char *member = api->msg_get_member(msg);
        if (member == NULL) {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownMethod", "unknown method");
            return;
        }
        if (strcmp(member, "Play") == 0) ev.cmd = LNV_MEDIA_CMD_PLAY;
        else if (strcmp(member, "Pause") == 0) ev.cmd = LNV_MEDIA_CMD_PAUSE;
        else if (strcmp(member, "PlayPause") == 0) ev.cmd = LNV_MEDIA_CMD_TOGGLE;
        else if (strcmp(member, "Stop") == 0) ev.cmd = LNV_MEDIA_CMD_STOP;
        else if (strcmp(member, "Next") == 0) ev.cmd = LNV_MEDIA_CMD_NEXT;
        else if (strcmp(member, "Previous") == 0) ev.cmd = LNV_MEDIA_CMD_PREVIOUS;
        else if (strcmp(member, "Seek") == 0) {
            LnvDBusMessageIter_ it;
            int64_t off_us = 0;
            if (!api->msg_iter_init(msg, &it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_INT64_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs",
                                      "Seek expects int64 offset");
                return;
            }
            api->msg_iter_get_basic(&it, &off_us);
            ev.cmd = LNV_MEDIA_CMD_SEEK_REL;
            if (off_us > INT64_MAX / 1000ll) ev.delta_ns = INT64_MAX;
            else if (off_us < INT64_MIN / 1000ll) ev.delta_ns = INT64_MIN;
            else ev.delta_ns = off_us * 1000ll;
        } else if (strcmp(member, "SetPosition") == 0) {
            LnvDBusMessageIter_ it;
            const char *tid = NULL;
            int64_t pos_us = 0;
            if (!api->msg_iter_init(msg, &it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_OBJECT_PATH_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs",
                                      "SetPosition expects (object path, int64)");
                return;
            }
            api->msg_iter_get_basic(&it, &tid);
            if (!api->msg_iter_next(&it) || api->msg_iter_get_arg_type(&it) != LNV_DBUS_TYPE_INT64_) {
                lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.InvalidArgs",
                                      "SetPosition expects (object path, int64)");
                return;
            }
            api->msg_iter_get_basic(&it, &pos_us);
            if (tid != NULL && strcmp(tid, LNV_MPRIS_NO_TRACK_) != 0 &&
                strcmp(tid, rec->track_path) == 0 && pos_us >= 0 &&
                (rec->dur_ns <= 0 || pos_us <= rec->dur_ns / 1000ll)) {
                ev.cmd = LNV_MEDIA_CMD_SEEK_TO;
                ev.position_ns = (pos_us > INT64_MAX / 1000ll) ? INT64_MAX : (pos_us * 1000ll);
            }
        } else {
            lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownMethod", "unknown method");
            return;
        }
        if (ev.cmd != 0u) {
            lnv_mpris_enqueue_inbound_(rec, &ev);
        }
        lnv_mpris_send_reply_empty_(api, conn, msg);
        return;
    }
    lnv_mpris_send_error_(api, conn, msg, "org.freedesktop.DBus.Error.UnknownMethod", "unknown interface or method");
}

static void lnv_mpris_worker_release_name_(LnvLinuxDBus_ *bus, LnvMprisRec_ *rec)
{
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    LnvDBusMessage_ *msg, *rep;
    bool aborted = false;
    const char *bn = rec->bus_name;
    if (!rec->registered || lnv_linux_dbus_conn_(bus) == NULL) return;
    msg = api->msg_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                   "org.freedesktop.DBus", "ReleaseName");
    if (msg != NULL) {
        if (api->msg_append_args(msg, LNV_DBUS_TYPE_STRING_, &bn, LNV_DBUS_TYPE_INVALID_)) {
            rep = lnv_linux_dbus_call_(bus, msg, 250, &aborted);
            if (rep != NULL) api->msg_unref(rep);
        }
        api->msg_unref(msg);
    }
    rec->registered = false;
    if (lnv_mpris_hub_.active == rec) lnv_mpris_hub_.active = NULL;
}

static void lnv_mpris_on_shutdown_(LnvLinuxDBus_ *bus, void *ctx)
{
    LNV_UNUSED(ctx);
    if (lnv_mpris_hub_.active != NULL) {
        LnvMprisRec_ *rec = lnv_mpris_hub_.active;
        lnv_mpris_worker_release_name_(bus, rec);
        lnv_mpris_cleanup_art_dir_(rec);
        lnv_mpris_hub_.active = NULL;
        lnv_mpris_release_(rec);
    }
}

/* ---- Async task payloads --------------------------------------------------------------------- */
typedef struct LnvMprisTaskRec_ {
    LnvMprisRec_ *rec;
} LnvMprisTaskRec_;

static void lnv_mpris_task_rec_free_(const LnvAllocator *a, void *ctx)
{
    LnvMprisTaskRec_ *t = (LnvMprisTaskRec_ *)ctx;
    if (t == NULL) return;
    lnv_mpris_release_(t->rec);
    lnv_free(a, t, sizeof(*t), LNV_ALIGNOF(LnvMprisTaskRec_));
}

static void lnv_mpris_task_register_(LnvLinuxDBus_ *bus, void *ctx)
{
    LnvMprisTaskRec_ *t = (LnvMprisTaskRec_ *)ctx;
    LnvMprisRec_ *rec = t->rec;
    const LnvDBusApi_ *api = lnv_linux_dbus_api_(bus);
    LnvDBusMessage_ *msg, *rep;
    bool aborted = false;
    const char *bn = rec->bus_name;
    uint32_t flags = LNV_DBUS_NAME_FLAG_DO_NOT_QUEUE_;

    if (lnv_linux_dbus_conn_(bus) == NULL || lnv_linux_dbus_stopping_(bus)) return;
    lnv_mutex_lock(&rec->mu);
    if (!rec->alive) {
        lnv_mutex_unlock(&rec->mu);
        return;
    }
    lnv_mutex_unlock(&rec->mu);

    msg = api->msg_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                   "org.freedesktop.DBus", "RequestName");
    if (msg == NULL) {
        lnv_atomic_store_u32(&rec->reg_failed, 1u, LNV_ORDER_RELEASE);
        return;
    }
    if (!api->msg_append_args(msg, LNV_DBUS_TYPE_STRING_, &bn,
                              LNV_DBUS_TYPE_UINT32_, &flags, LNV_DBUS_TYPE_INVALID_)) {
        api->msg_unref(msg);
        lnv_atomic_store_u32(&rec->reg_failed, 1u, LNV_ORDER_RELEASE);
        return;
    }
    rep = lnv_linux_dbus_call_(bus, msg, LNV_DBUS_TIMEOUT_MS_, &aborted);
    api->msg_unref(msg);
    if (rep == NULL) {
        if (!lnv_linux_dbus_stopping_(bus)) {
            lnv_atomic_store_u32(&rec->reg_failed, 1u, LNV_ORDER_RELEASE);
        }
        return;
    }
    if (api->msg_get_type(rep) == LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_) {
        LnvDBusMessageIter_ it;
        uint32_t rv = 0u;
        if (api->msg_iter_init(rep, &it) && api->msg_iter_get_arg_type(&it) == LNV_DBUS_TYPE_UINT32_) {
            api->msg_iter_get_basic(&it, &rv);
            if (rv == LNV_DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER_) {
                if (lnv_mpris_hub_.active != NULL && lnv_mpris_hub_.active != rec) {
                    LnvMprisRec_ *prev = lnv_mpris_hub_.active;
                    lnv_mpris_worker_release_name_(bus, prev);
                    lnv_mpris_release_(prev);
                }
                rec->registered = true;
                lnv_mpris_retain_(rec);
                lnv_mpris_hub_.active = rec;
            }
        }
    }
    if (!rec->registered) {
        lnv_atomic_store_u32(&rec->reg_failed, 1u, LNV_ORDER_RELEASE);
    }
    api->msg_unref(rep);
}

static void lnv_mpris_task_unregister_(LnvLinuxDBus_ *bus, void *ctx)
{
    LnvMprisTaskRec_ *t = (LnvMprisTaskRec_ *)ctx;
    LnvMprisRec_ *rec = t->rec;
    if (lnv_mpris_hub_.active == rec) {
        lnv_mpris_worker_release_name_(bus, rec);
        lnv_mpris_cleanup_art_dir_(rec);
        lnv_mpris_release_(rec);
    } else {
        lnv_mpris_cleanup_art_dir_(rec);
    }
}

typedef struct LnvMprisStateTask_ {
    LnvMprisRec_ *rec;
    LnvMediaPlaybackState state;
    uint32_t caps;
} LnvMprisStateTask_;

static void lnv_mpris_task_state_free_(const LnvAllocator *a, void *ctx)
{
    LnvMprisStateTask_ *t = (LnvMprisStateTask_ *)ctx;
    lnv_mpris_release_(t->rec);
    lnv_free(a, t, sizeof(*t), LNV_ALIGNOF(LnvMprisStateTask_));
}

static void lnv_mpris_task_state_(LnvLinuxDBus_ *bus, void *ctx)
{
    static const char *const k_props[] = {
        "PlaybackStatus", "CanPlay", "CanPause", "CanGoNext", "CanGoPrevious", "CanSeek",
        "MinimumRate", "MaximumRate"
    };
    LnvMprisStateTask_ *t = (LnvMprisStateTask_ *)ctx;
    LnvMprisRec_ *rec = t->rec;
    if (rec->state != t->state && rec->sampled_mono_ns > 0) {
        int64_t now_ns = lnv_time_now_ns();
        if (rec->state == LNV_MEDIA_PLAYBACK_PLAYING && rec->rate > 0.0 && now_ns > rec->sampled_mono_ns) {
            double adv = (double)(now_ns - rec->sampled_mono_ns) * rec->rate;
            if (adv < (double)(INT64_MAX - rec->pos_ns)) rec->pos_ns += (int64_t)adv;
            if (rec->dur_ns > 0 && rec->pos_ns > rec->dur_ns) rec->pos_ns = rec->dur_ns;
        }
        rec->sampled_mono_ns = now_ns;
    }
    rec->state = t->state;
    rec->caps = t->caps;
    lnv_mpris_emit_props_changed_(bus, rec, k_props, (uint32_t)(sizeof(k_props) / sizeof(k_props[0])));
}

typedef struct LnvMprisModeTask_ {
    LnvMprisRec_ *rec;
    bool shuffle;
    LnvMediaRepeatMode repeat;
} LnvMprisModeTask_;

static void lnv_mpris_task_mode_free_(const LnvAllocator *a, void *ctx)
{
    LnvMprisModeTask_ *t = (LnvMprisModeTask_ *)ctx;
    lnv_mpris_release_(t->rec);
    lnv_free(a, t, sizeof(*t), LNV_ALIGNOF(LnvMprisModeTask_));
}

static void lnv_mpris_task_mode_(LnvLinuxDBus_ *bus, void *ctx)
{
    static const char *const k_props[] = { "Shuffle", "LoopStatus" };
    LnvMprisModeTask_ *t = (LnvMprisModeTask_ *)ctx;
    t->rec->shuffle = t->shuffle;
    t->rec->repeat = t->repeat;
    lnv_mpris_emit_props_changed_(bus, t->rec, k_props, 2u);
}

typedef struct LnvMprisMetaTask_ {
    LnvMprisRec_ *rec;
    char title[LNV_MEDIA_MAX_TEXT_BYTES + 1u];
    char artist[LNV_MEDIA_MAX_TEXT_BYTES + 1u];
    char album[LNV_MEDIA_MAX_TEXT_BYTES + 1u];
    char track_id[LNV_MEDIA_MAX_TRACK_ID_BYTES + 1u];
    bool has_meta;
    int64_t duration_ns;
    uint8_t *art_bytes;
    size_t art_len;
    char art_ext[8];
} LnvMprisMetaTask_;

static void lnv_mpris_task_meta_free_(const LnvAllocator *a, void *ctx)
{
    LnvMprisMetaTask_ *t = (LnvMprisMetaTask_ *)ctx;
    if (t->art_bytes != NULL) lnv_free(a, t->art_bytes, t->art_len, 1u);
    lnv_mpris_release_(t->rec);
    lnv_free(a, t, sizeof(*t), LNV_ALIGNOF(LnvMprisMetaTask_));
}

static void lnv_mpris_task_meta_(LnvLinuxDBus_ *bus, void *ctx)
{
    static const char *const k_props[] = { "Metadata" };
    LnvMprisMetaTask_ *t = (LnvMprisMetaTask_ *)ctx;
    LnvMprisRec_ *rec = t->rec;

    bool keep_auto = rec->using_auto_track && t->has_meta && t->track_id[0] == '\0' &&
                     strcmp(rec->title, t->title) == 0 &&
                     strcmp(rec->artist, t->artist) == 0 &&
                     strcmp(rec->album, t->album) == 0;
    memcpy(rec->title, t->title, sizeof(rec->title));
    memcpy(rec->artist, t->artist, sizeof(rec->artist));
    memcpy(rec->album, t->album, sizeof(rec->album));
    lnv_mpris_make_track_path_(t->track_id, t->has_meta, keep_auto, &rec->auto_track_seq,
                               &rec->using_auto_track, rec->track_path, sizeof(rec->track_path));
    rec->dur_ns = t->duration_ns;

    lnv_mpris_cleanup_art_(rec);
    if (t->art_bytes != NULL && t->art_len > 0u) {
        int fd;
        if (rec->art_dir[0] == '\0') {
            char tmpl[LNV_MPRIS_ART_DIR_CAP_];
            (void)snprintf(tmpl, sizeof(tmpl), "/tmp/lnv-mpris-XXXXXX");
            if (mkdtemp(tmpl) != NULL) {
                (void)chmod(tmpl, 0700u);
                memcpy(rec->art_dir, tmpl, strlen(tmpl) + 1u);
            }
        }
        if (rec->art_dir[0] != '\0') {
            rec->art_seq++;
            (void)snprintf(rec->art_file, sizeof(rec->art_file), "%s/cover_%u.%s",
                           rec->art_dir, (unsigned)rec->art_seq, t->art_ext);
            fd = open(rec->art_file, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600u);
            if (fd >= 0) {
                size_t off = 0u;
                bool ok = true;
                while (off < t->art_len) {
                    ssize_t w = write(fd, t->art_bytes + off, t->art_len - off);
                    if (w < 0) {
                        if (errno == EINTR) continue;
                        ok = false;
                        break;
                    }
                    off += (size_t)w;
                }
                close(fd);
                if (ok) {
                    (void)snprintf(rec->art_url, sizeof(rec->art_url), "file://%s", rec->art_file);
                } else {
                    lnv_mpris_cleanup_art_(rec);
                }
            } else {
                rec->art_file[0] = '\0';
            }
        }
    } else {
        lnv_mpris_cleanup_art_dir_(rec);
    }
    lnv_mpris_emit_props_changed_(bus, rec, k_props, 1u);
}

typedef struct LnvMprisTimelineTask_ {
    LnvMprisRec_ *rec;
    int64_t pos_ns;
    int64_t dur_ns;
    double rate;
    int64_t sampled_mono_ns;
    LnvMediaPlaybackState state;
    bool jumped;
} LnvMprisTimelineTask_;

static void lnv_mpris_task_tl_free_(const LnvAllocator *a, void *ctx)
{
    LnvMprisTimelineTask_ *t = (LnvMprisTimelineTask_ *)ctx;
    lnv_mpris_release_(t->rec);
    lnv_free(a, t, sizeof(*t), LNV_ALIGNOF(LnvMprisTimelineTask_));
}

static void lnv_mpris_task_tl_(LnvLinuxDBus_ *bus, void *ctx)
{
    LnvMprisTimelineTask_ *t = (LnvMprisTimelineTask_ *)ctx;
    LnvMprisRec_ *rec = t->rec;
    bool rate_changed = fabs(rec->rate - t->rate) > 1e-6;
    bool dur_changed = (rec->dur_ns != t->dur_ns);
    rec->pos_ns = t->pos_ns;
    rec->dur_ns = t->dur_ns;
    rec->rate = t->rate;
    rec->sampled_mono_ns = t->sampled_mono_ns;
    rec->state = t->state;
    if (rate_changed || dur_changed) {
        const char *props[2];
        uint32_t np = 0u;
        if (rate_changed) props[np++] = "Rate";
        if (dur_changed) props[np++] = "Metadata";
        lnv_mpris_emit_props_changed_(bus, rec, props, np);
    }
    if (t->jumped) {
        lnv_mpris_emit_seeked_(bus, rec, t->pos_ns / 1000ll);
    }
}

static LnvResult lnv_linux_mc_check_bus_(LnvPlatform *p, LnvMprisRec_ *rec, const char *fn)
{
    if (rec == NULL) return LNV_ERR_UNSUPPORTED;
    if (lnv_linux_dbus_state_(rec->bus) == LNV_DBUS_STATE_FAILED_) {
        if (!rec->logged_io_err) {
            rec->logged_io_err = true;
            return lnv_platform_fail_(p, LNV_ERR_IO, "%s: D-Bus session bus disconnected or unavailable", fn);
        }
        return LNV_ERR_IO;
    }
    if (lnv_atomic_load_u32(&rec->reg_failed, LNV_ORDER_ACQUIRE) != 0u) {
        if (!rec->logged_io_err) {
            rec->logged_io_err = true;
            return lnv_platform_fail_(p, LNV_ERR_IO, "%s: MPRIS2 RequestName failed for '%s'", fn, rec->bus_name);
        }
        return LNV_ERR_IO;
    }
    return LNV_OK;
}

/* ---- Platform-facing hooks ------------------------------------------------------------------- */
LnvResult lnv_linux_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, LnvPlatformWindow *w,
                                           const char *app_id, const char *display_name,
                                           uint32_t flags, bool enable_bg_audio)
{
    LnvLinuxDBus_ *bus;
    LnvMprisRec_ *rec;
    LnvMprisTaskRec_ *task;
    LnvDBusClientHooks_ hooks;
    LnvResult pr;
    LNV_UNUSED(w);
    LNV_UNUSED(flags);
    LNV_UNUSED(enable_bg_audio);

#if defined(LNV_PLATFORM_HAS_SDL3)
    bus = (LnvLinuxDBus_ *)lnv_linux_sdl_ensure_dbus_(p, 0u);
#else
    bus = NULL;
#endif
    if (bus == NULL || lnv_linux_dbus_state_(bus) == LNV_DBUS_STATE_FAILED_) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: D-Bus session bus unavailable");
    }
    rec = (LnvMprisRec_ *)lnv_alloc(p->allocator, sizeof(*rec), LNV_ALIGNOF(LnvMprisRec_));
    if (rec == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_media_controls_create: out of memory");
    memset(rec, 0, sizeof(*rec));
    rec->allocator = p->allocator;
    rec->bus = bus;
    rec->owner_mc = mc;
    lnv_atomic_store_u32(&rec->refs, 1u, LNV_ORDER_RELAXED);
    rec->alive = true;
    rec->rate = 1.0;
    if (lnv_mutex_init(&rec->mu) != LNV_OK) {
        lnv_free(p->allocator, rec, sizeof(*rec), LNV_ALIGNOF(LnvMprisRec_));
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_media_controls_create: mutex init failed");
    }
    rec->has_mu = true;
    (void)snprintf(rec->app_id, sizeof(rec->app_id), "%s", app_id);
    if (display_name != NULL && display_name[0] != '\0') {
        (void)snprintf(rec->display_name, sizeof(rec->display_name), "%s", display_name);
    }
    lnv_mpris_build_bus_name_(app_id, rec->bus_name, sizeof(rec->bus_name));
    lnv_mpris_make_track_path_(NULL, false, false, &rec->auto_track_seq, &rec->using_auto_track,
                               rec->track_path, sizeof(rec->track_path));

    memset(&hooks, 0, sizeof(hooks));
    hooks.ctx = &lnv_mpris_hub_;
    hooks.on_message = lnv_mpris_on_message_;
    hooks.on_shutdown = lnv_mpris_on_shutdown_;
    lnv_linux_dbus_set_client_(bus, LNV_DBUS_SLOT_MEDIA_CONTROLS_, &hooks);

    task = (LnvMprisTaskRec_ *)lnv_alloc(p->allocator, sizeof(*task), LNV_ALIGNOF(LnvMprisTaskRec_));
    if (task == NULL) {
        lnv_mpris_release_(rec);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_media_controls_create: out of memory");
    }
    lnv_mpris_retain_(rec);
    task->rec = rec;
    pr = lnv_linux_dbus_post_task_(bus, lnv_mpris_task_register_, lnv_mpris_task_rec_free_, task);
    if (pr != LNV_OK) {
        lnv_mpris_release_(rec);
        return (pr == LNV_ERR_IO)
                   ? lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                        "lnv_media_controls_create: D-Bus session bus failed")
                   : lnv_platform_fail_(p, pr, "lnv_media_controls_create: failed to enqueue register task");
    }
    lnv_media_controls_set_backend_(mc, rec);
    return LNV_OK;
}

static void lnv_linux_mc_detach_(LnvPlatform *p, LnvMediaControls *mc)
{
    LnvMprisRec_ *rec = (LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
    LnvMprisTaskRec_ *task;
    if (rec == NULL) return;
    lnv_media_controls_set_backend_(mc, NULL);
    lnv_mutex_lock(&rec->mu);
    rec->alive = false;
    rec->owner_mc = NULL;
    rec->in_head = 0u;
    rec->in_count = 0u;
    lnv_mutex_unlock(&rec->mu);

    task = (LnvMprisTaskRec_ *)lnv_alloc(p->allocator, sizeof(*task), LNV_ALIGNOF(LnvMprisTaskRec_));
    if (task != NULL) {
        lnv_mpris_retain_(rec);
        task->rec = rec;
        (void)lnv_linux_dbus_post_task_(rec->bus, lnv_mpris_task_unregister_, lnv_mpris_task_rec_free_, task);
    }
    lnv_mpris_release_(rec);
}

void lnv_linux_media_controls_destroy_(LnvPlatform *p, LnvMediaControls *mc)
{
    lnv_linux_mc_detach_(p, mc);
}

void lnv_linux_media_controls_window_lost_(LnvPlatform *p, LnvMediaControls *mc)
{
    lnv_linux_mc_detach_(p, mc);
}

LnvResult lnv_linux_media_controls_set_state_(LnvPlatform *p, LnvMediaControls *mc,
                                              LnvMediaPlaybackState state, uint32_t caps)
{
    LnvMprisRec_ *rec = (LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
    LnvMprisStateTask_ *t;
    LnvResult r = lnv_linux_mc_check_bus_(p, rec, "lnv_media_controls_set_state");
    if (r != LNV_OK) return r;
    t = (LnvMprisStateTask_ *)lnv_alloc(p->allocator, sizeof(*t), LNV_ALIGNOF(LnvMprisStateTask_));
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_mpris_retain_(rec);
    t->rec = rec;
    t->state = state;
    t->caps = caps;
    r = lnv_linux_dbus_post_task_(rec->bus, lnv_mpris_task_state_, lnv_mpris_task_state_free_, t);
    if (r == LNV_ERR_IO && !rec->logged_io_err) {
        rec->logged_io_err = true;
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_media_controls_set_state: D-Bus session bus disconnected");
    }
    return r;
}

LnvResult lnv_linux_media_controls_set_shuffle_repeat_(LnvPlatform *p, LnvMediaControls *mc,
                                                       bool shuffle, LnvMediaRepeatMode repeat)
{
    LnvMprisRec_ *rec = (LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
    LnvMprisModeTask_ *t;
    LnvResult r = lnv_linux_mc_check_bus_(p, rec, "lnv_media_controls_set_shuffle_repeat");
    if (r != LNV_OK) return r;
    t = (LnvMprisModeTask_ *)lnv_alloc(p->allocator, sizeof(*t), LNV_ALIGNOF(LnvMprisModeTask_));
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_mpris_retain_(rec);
    t->rec = rec;
    t->shuffle = shuffle;
    t->repeat = repeat;
    r = lnv_linux_dbus_post_task_(rec->bus, lnv_mpris_task_mode_, lnv_mpris_task_mode_free_, t);
    if (r == LNV_ERR_IO && !rec->logged_io_err) {
        rec->logged_io_err = true;
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_media_controls_set_shuffle_repeat: D-Bus session bus disconnected");
    }
    return r;
}

LnvResult lnv_linux_media_controls_set_metadata_(LnvPlatform *p, LnvMediaControls *mc,
                                                 const char *title, const char *artist,
                                                 const char *album, const char *track_id,
                                                 int64_t duration_ns,
                                                 const uint8_t *artwork_encoded, size_t artwork_encoded_len,
                                                 const uint8_t *artwork_rgba, uint32_t artwork_w, uint32_t artwork_h)
{
    LnvMprisRec_ *rec = (LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
    LnvMprisMetaTask_ *t;
    LnvResult r = lnv_linux_mc_check_bus_(p, rec, "lnv_media_controls_set_metadata");
    if (r != LNV_OK) return r;
    t = (LnvMprisMetaTask_ *)lnv_alloc(p->allocator, sizeof(*t), LNV_ALIGNOF(LnvMprisMetaTask_));
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(t, 0, sizeof(*t));
    lnv_mpris_retain_(rec);
    t->rec = rec;
    if (title != NULL) (void)snprintf(t->title, sizeof(t->title), "%s", title);
    if (artist != NULL) (void)snprintf(t->artist, sizeof(t->artist), "%s", artist);
    if (album != NULL) (void)snprintf(t->album, sizeof(t->album), "%s", album);
    if (track_id != NULL) (void)snprintf(t->track_id, sizeof(t->track_id), "%s", track_id);
    t->has_meta = (title != NULL || artist != NULL || album != NULL || track_id != NULL ||
                   artwork_encoded != NULL || artwork_rgba != NULL);
    t->duration_ns = duration_ns;

    if (artwork_encoded != NULL && artwork_encoded_len > 0u) {
        t->art_bytes = (uint8_t *)lnv_alloc(p->allocator, artwork_encoded_len, 1u);
        if (t->art_bytes == NULL) {
            lnv_mpris_task_meta_free_(p->allocator, t);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(t->art_bytes, artwork_encoded, artwork_encoded_len);
        t->art_len = artwork_encoded_len;
        if (artwork_encoded_len >= 8u && memcmp(artwork_encoded, "\x89PNG\r\n\x1a\n", 8u) == 0) {
            memcpy(t->art_ext, "png", 4u);
        } else if (artwork_encoded_len >= 3u && artwork_encoded[0] == 0xFFu &&
                   artwork_encoded[1] == 0xD8u && artwork_encoded[2] == 0xFFu) {
            memcpy(t->art_ext, "jpg", 4u);
        } else {
            memcpy(t->art_ext, "img", 4u);
        }
    } else if (artwork_rgba != NULL && artwork_w > 0u && artwork_h > 0u) {
        r = lnv_media_controls_encode_bmp32_(p->allocator, artwork_rgba, artwork_w, artwork_h,
                                             &t->art_bytes, &t->art_len);
        if (r != LNV_OK) {
            lnv_mpris_task_meta_free_(p->allocator, t);
            return r;
        }
        memcpy(t->art_ext, "bmp", 4u);
    }
    r = lnv_linux_dbus_post_task_(rec->bus, lnv_mpris_task_meta_, lnv_mpris_task_meta_free_, t);
    if (r == LNV_ERR_IO && !rec->logged_io_err) {
        rec->logged_io_err = true;
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_media_controls_set_metadata: D-Bus session bus disconnected");
    }
    return r;
}

LnvResult lnv_linux_media_controls_set_timeline_(LnvPlatform *p, LnvMediaControls *mc,
                                                 int64_t position_ns, int64_t duration_ns,
                                                 double playback_rate, int64_t sampled_mono_ns,
                                                 LnvMediaPlaybackState state, bool jumped)
{
    LnvMprisRec_ *rec = (LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
    LnvMprisTimelineTask_ *t;
    LnvResult r = lnv_linux_mc_check_bus_(p, rec, "lnv_media_controls_set_timeline");
    if (r != LNV_OK) return r;
    t = (LnvMprisTimelineTask_ *)lnv_alloc(p->allocator, sizeof(*t), LNV_ALIGNOF(LnvMprisTimelineTask_));
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_mpris_retain_(rec);
    t->rec = rec;
    t->pos_ns = position_ns;
    t->dur_ns = duration_ns;
    t->rate = playback_rate;
    t->sampled_mono_ns = sampled_mono_ns;
    t->state = state;
    t->jumped = jumped;
    r = lnv_linux_dbus_post_task_(rec->bus, lnv_mpris_task_tl_, lnv_mpris_task_tl_free_, t);
    if (r == LNV_ERR_IO && !rec->logged_io_err) {
        rec->logged_io_err = true;
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_media_controls_set_timeline: D-Bus session bus disconnected");
    }
    return r;
}

void lnv_linux_media_controls_pump_(LnvPlatform *p)
{
    LnvMediaControls *mc;
    if (p == NULL) return;
    for (mc = p->media_controls; mc != NULL; mc = lnv_media_controls_next_(mc)) {
        LnvMprisRec_ *rec = (LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
        if (rec == NULL) continue;
        for (;;) {
            LnvMediaControlEventData item;
            bool got = false;
            lnv_mutex_lock(&rec->mu);
            if (rec->alive && rec->in_count > 0u) {
                item = rec->inbound[rec->in_head];
                rec->in_head = (rec->in_head + 1u) % LNV_MPRIS_MAX_INBOUND_;
                rec->in_count--;
                got = true;
            }
            lnv_mutex_unlock(&rec->mu);
            if (!got) break;
            if (!lnv_media_controls_accept_cmd_(mc, item.cmd)) continue;
            {
                LnvEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_MEDIA_CONTROL;
                ev.window_id = 0u;
                ev.u.media_control = item;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
        }
    }
}

bool lnv_linux_media_controls_bus_name_for_test_(const LnvMediaControls *mc, char *out_buf, size_t out_cap)
{
    const LnvMprisRec_ *rec = (const LnvMprisRec_ *)lnv_media_controls_get_backend_(mc);
    if (rec == NULL || out_buf == NULL || out_cap == 0u) return false;
    (void)snprintf(out_buf, out_cap, "%s", rec->bus_name);
    return true;
}

void lnv_linux_media_controls_build_bus_name_for_test_(const char *app_id, char *out_buf, size_t out_cap)
{
    if (app_id == NULL || out_buf == NULL || out_cap == 0u) return;
    lnv_mpris_build_bus_name_(app_id, out_buf, out_cap);
}

void lnv_linux_media_controls_emit_props_for_test_(void *bus_ptr)
{
    LnvLinuxDBus_ *bus = (LnvLinuxDBus_ *)bus_ptr;
    LnvMprisRec_ rec;
    static const char *const k_props[] = {
        "Metadata", "PlaybackStatus", "LoopStatus", "Shuffle", "Rate", "Position", "CanPlay"
    };
    if (bus == NULL) return;
    memset(&rec, 0, sizeof(rec));
    rec.registered = true;
    rec.caps = LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_SET_RATE;
    rec.rate = 1.0;
    rec.dur_ns = 120000000000ll;
    (void)snprintf(rec.track_path, sizeof(rec.track_path), "/org/lunivect/MediaPlayer2/Track/t1");
    (void)snprintf(rec.title, sizeof(rec.title), "Title");
    (void)snprintf(rec.artist, sizeof(rec.artist), "Artist");
    (void)snprintf(rec.album, sizeof(rec.album), "Album");
    (void)snprintf(rec.art_url, sizeof(rec.art_url), "file:///tmp/art.bmp");
    lnv_mpris_emit_props_changed_(bus, &rec, k_props, (uint32_t)(sizeof(k_props) / sizeof(k_props[0])));
}

void lnv_linux_media_controls_dispatch_for_test_(void *bus_ptr, void *msg_ptr, uint32_t caps)
{
    LnvLinuxDBus_ *bus = (LnvLinuxDBus_ *)bus_ptr;
    LnvDBusMessage_ *msg = (LnvDBusMessage_ *)msg_ptr;
    LnvMprisRec_ rec;
    LnvMprisRec_ *prev;
    if (bus == NULL || msg == NULL) return;
    memset(&rec, 0, sizeof(rec));
    rec.bus = bus;
    rec.alive = true;
    rec.registered = true;
    rec.caps = caps;
    rec.rate = 1.0;
    rec.dur_ns = 120000000000ll;
    (void)snprintf(rec.app_id, sizeof(rec.app_id), "org.lunivect.fuzz");
    (void)snprintf(rec.display_name, sizeof(rec.display_name), "Fuzz");
    (void)snprintf(rec.track_path, sizeof(rec.track_path), "/org/lunivect/MediaPlayer2/Track/t1");
    (void)snprintf(rec.title, sizeof(rec.title), "Title");
    if (lnv_mutex_init(&rec.mu) != LNV_OK) return;
    rec.has_mu = true;
    prev = lnv_mpris_hub_.active;
    lnv_mpris_hub_.active = &rec;
    lnv_mpris_on_message_(bus, NULL, msg);
    lnv_mpris_hub_.active = prev;
    lnv_mutex_destroy(&rec.mu);
}

uint64_t lnv_linux_media_controls_dbus_tid_for_test_(LnvPlatform *p)
{
#if defined(LNV_PLATFORM_HAS_SDL3)
    LnvLinuxDBus_ *bus = (LnvLinuxDBus_ *)lnv_linux_sdl_ensure_dbus_(p, 0u);
    return bus != NULL ? lnv_linux_dbus_worker_tid_(bus) : 0ull;
#else
    LNV_UNUSED(p);
    return 0ull;
#endif
}

#endif /* __linux__ && !__ANDROID__ */
