/* SE64-SKSE64 Native ARM64 Dragonborn Voice Over 2 (DBVO.dll) Store & Topic Matcher
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses DBVO2/default_options.json (+ options.json override) and DBVO2/locale_packs/<lang>/<pack>.json,
 * resolving localized dialogue lines against Sound/Voice/<pack>/ audio files.
 */
#ifndef SE64_SKSE_DBVO64_H
#define SE64_SKSE_DBVO64_H

#include "se64_skse_storage64.h"
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_DBVO_MAX_TOPICS = 16384u
};

typedef struct Se64DbvoTopicMap64 {
    char *loc_key;
    char *canon_val;
} Se64DbvoTopicMap64;

typedef struct Se64DbvoStore64 {
    pthread_mutex_t     mu;
    uint8_t             initialized;
    uint8_t             use_legacy_voice_over;
    uint8_t             disable_player_subtitles;
    int32_t             dialogue_volume;
    int32_t             dialogue_pitch;
    int32_t             dialogue_reverb;
    char                run_dir[SE64_SKSE_STOR_MAX_PATH];
    char                current_pack[128];
    char                legacy_pack[128];
    char                locale[32];

    Se64DbvoTopicMap64 *topics;
    uint32_t            topic_count;
    uint32_t            topic_cap;

    uint32_t            matches_found;
    char                last_topic_key[256];
    char                last_audio_path[1024];
} Se64DbvoStore64;

static inline void se64_dbvo_parse_json_str_opt64(
    const char *raw, const char *key, char *out, size_t out_sz
) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(raw, pat);
    if (!k) return;
    const char *c = strchr(k + strlen(pat), ':');
    if (!c) return;
    while (*++c && (unsigned char)*c <= 0x20u) {}
    if (*c != '"') return;
    ++c;
    size_t j = 0u;
    while (*c && *c != '"') {
        if (*c == '\\' && c[1]) ++c;
        if (j + 1u < out_sz) out[j++] = *c;
        ++c;
    }
    out[j] = '\0';
}

static inline void se64_dbvo_parse_json_int_opt64(
    const char *raw, const char *key, int32_t *out
) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(raw, pat);
    if (!k) return;
    const char *c = strchr(k + strlen(pat), ':');
    if (!c) return;
    while (*++c && (unsigned char)*c <= 0x20u) {}
    if (*c == '-' || isdigit((unsigned char)*c)) *out = (int32_t)strtol(c, NULL, 10);
}

static inline void se64_dbvo_parse_json_bool_opt64(
    const char *raw, const char *key, uint8_t *out
) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(raw, pat);
    if (!k) return;
    const char *c = strchr(k + strlen(pat), ':');
    if (!c) return;
    while (*++c && (unsigned char)*c <= 0x20u) {}
    if (strncmp(c, "true", 4) == 0) *out = 1u;
    else if (strncmp(c, "false", 5) == 0) *out = 0u;
}

static inline void se64_dbvo_parse_options_unlocked64(Se64DbvoStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    se64_dbvo_parse_json_bool_opt64(raw, "use_legacy_voice_over", &st->use_legacy_voice_over);
    se64_dbvo_parse_json_bool_opt64(raw, "disable_player_subtitles", &st->disable_player_subtitles);
    se64_dbvo_parse_json_int_opt64(raw, "dialogue_volume", &st->dialogue_volume);
    se64_dbvo_parse_json_int_opt64(raw, "dialogue_pitch", &st->dialogue_pitch);
    se64_dbvo_parse_json_int_opt64(raw, "dialogue_reverb", &st->dialogue_reverb);
    se64_dbvo_parse_json_str_opt64(raw, "current_pack", st->current_pack, sizeof(st->current_pack));
    se64_dbvo_parse_json_str_opt64(raw, "legacy_pack", st->legacy_pack, sizeof(st->legacy_pack));
    se64_dbvo_parse_json_str_opt64(raw, "locale", st->locale, sizeof(st->locale));
    free(raw);
}

static inline void se64_dbvo_normalize_key64(const char *src, char *dst, size_t dst_sz) {
    if (!dst || !dst_sz) return;
    dst[0] = '\0';
    if (!src) return;
    size_t j = 0u;
    for (size_t i = 0u; src[i] && j + 1u < dst_sz; ++i) {
        unsigned char ch = (unsigned char)src[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (j > 0u && dst[j - 1u] != '_') dst[j++] = '_';
        } else {
            dst[j++] = (char)tolower(ch);
        }
    }
    while (j > 0u && dst[j - 1u] == '_') --j;
    dst[j] = '\0';
}

static inline const char *se64_dbvo_read_qstr64(const char *p, char *out, size_t out_sz) {
    if (!p || *p != '"') return NULL;
    ++p;
    size_t j = 0u;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) ++p;
        if (j + 1u < out_sz) out[j++] = *p;
        ++p;
    }
    out[j] = '\0';
    return (*p == '"') ? (p + 1) : NULL;
}

static inline void se64_dbvo_parse_locale_file_unlocked64(Se64DbvoStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 2u * 1024u * 1024u, NULL);
    if (!raw) return;
    const char *p = strchr(raw, '{');
    if (p) ++p;
    while (p && *p && st->topic_count < SE64_DBVO_MAX_TOPICS) {
        while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) ++p;
        if (!*p || *p == '}') break;
        if (*p != '"') { ++p; continue; }
        char kbuf[256], vbuf[256];
        const char *after_k = se64_dbvo_read_qstr64(p, kbuf, sizeof(kbuf));
        if (!after_k) break;
        p = after_k;
        while (*p && (unsigned char)*p <= 0x20u) ++p;
        if (*p != ':') continue;
        ++p;
        while (*p && (unsigned char)*p <= 0x20u) ++p;
        if (*p != '"') continue;
        const char *after_v = se64_dbvo_read_qstr64(p, vbuf, sizeof(vbuf));
        if (!after_v) break;
        p = after_v;
        if (!kbuf[0] || !vbuf[0]) continue;
        char norm[256];
        se64_dbvo_normalize_key64(kbuf, norm, sizeof(norm));
        if (!norm[0]) continue;
        if (st->topic_count == st->topic_cap) {
            uint32_t ncap = st->topic_cap ? st->topic_cap * 2u : 256u;
            if (ncap > SE64_DBVO_MAX_TOPICS) ncap = SE64_DBVO_MAX_TOPICS;
            Se64DbvoTopicMap64 *nt = (Se64DbvoTopicMap64 *)realloc(
                st->topics, (size_t)ncap * sizeof(Se64DbvoTopicMap64));
            if (!nt) break;
            st->topics = nt; st->topic_cap = ncap;
        }
        st->topics[st->topic_count].loc_key = se64_skse_strdup64(norm);
        st->topics[st->topic_count].canon_val = se64_skse_strdup64(vbuf);
        st->topic_count++;
    }
    free(raw);
}

static inline void se64_dbvo_scan_locale_dir_unlocked64(
    Se64DbvoStore64 *st, const char *base_dir, const char *lang
) {
    char ldir[1536];
    snprintf(ldir, sizeof(ldir), "%.512s/locale_packs/%.64s", base_dir, lang);
    DIR *d = opendir(ldir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t ln = strlen(ent->d_name);
        if (ln >= 6u && se64_skse_strcasecmp64(ent->d_name + ln - 5u, ".json") == 0) {
            char jp[1536];
            snprintf(jp, sizeof(jp), "%.512s/locale_packs/%.64s/%.256s", base_dir, lang, ent->d_name);
            se64_dbvo_parse_locale_file_unlocked64(st, jp);
        }
    }
    closedir(d);
}

static inline int se64_dbvo_init64(Se64DbvoStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->dialogue_volume = 100;
    st->dialogue_pitch = 100;
    st->dialogue_reverb = 80;
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    char p[1024];
    const char *roots[2] = { "Data/SKSE/Plugins/DBVO2", "Mods/SKSE/Plugins/DBVO2" };
    for (int i = 0; i < 2; ++i) {
        snprintf(p, sizeof(p), "%s/%s/default_options.json", st->run_dir, roots[i]);
        se64_dbvo_parse_options_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/options.json", st->run_dir, roots[i]);
        se64_dbvo_parse_options_unlocked64(st, p);
    }
    const char *lang = st->locale[0] ? st->locale : "de";
    for (int i = 0; i < 2; ++i) {
        snprintf(p, sizeof(p), "%s/%s", st->run_dir, roots[i]);
        se64_dbvo_scan_locale_dir_unlocked64(st, p, lang);
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_dbvo_destroy64(Se64DbvoStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < st->topic_count; ++i) {
        free(st->topics[i].loc_key);
        free(st->topics[i].canon_val);
    }
    free(st->topics); st->topics = NULL; st->topic_count = st->topic_cap = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline int se64_dbvo_resolve_topic_audio64(
    Se64DbvoStore64 *st, const char *spoken_text, char *out_path, size_t out_sz
) {
    if (out_path && out_sz) out_path[0] = '\0';
    if (!st || !st->initialized || !spoken_text || !spoken_text[0]) return 0;

    char norm[256];
    se64_dbvo_normalize_key64(spoken_text, norm, sizeof(norm));
    if (!norm[0]) return 0;

    pthread_mutex_lock(&st->mu);
    const char *pack = st->use_legacy_voice_over
        ? (st->legacy_pack[0] ? st->legacy_pack : st->current_pack)
        : st->current_pack;
    if (!pack[0]) {
        pthread_mutex_unlock(&st->mu);
        return 0;
    }

    const char *canon = NULL;
    for (uint32_t i = 0u; i < st->topic_count; ++i) {
        if (strcmp(st->topics[i].loc_key, norm) == 0) { canon = st->topics[i].canon_val; break; }
    }
    const char *stem = canon ? canon : norm;

    static const char *const kExts[3] = { "wav", "fuz", "xwm" };
    static const char *const kTrees[2] = { "Mods/Sound/Voice", "Data/Sound/Voice" };
    int found = 0;
    char cand[1024];
    for (int t = 0; t < 2 && !found; ++t) {
        for (int e = 0; e < 3 && !found; ++e) {
            snprintf(cand, sizeof(cand), "%s/%s/%s/%s.%s", st->run_dir, kTrees[t], pack, stem, kExts[e]);
            struct stat sb;
            if (stat(cand, &sb) == 0 && S_ISREG(sb.st_mode)) {
                found = 1;
                st->matches_found++;
                snprintf(st->last_topic_key, sizeof(st->last_topic_key), "%s", stem);
                snprintf(st->last_audio_path, sizeof(st->last_audio_path), "%s", cand);
                if (out_path && out_sz > 0u) {
                    size_t cl = strlen(cand);
                    if (cl >= out_sz) cl = out_sz - 1u;
                    memcpy(out_path, cand, cl);
                    out_path[cl] = '\0';
                }
            }
        }
    }
    pthread_mutex_unlock(&st->mu);
    return found;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_DBVO64_H */
