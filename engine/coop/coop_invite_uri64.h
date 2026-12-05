#ifndef SE64_COOP_INVITE_URI64_H
#define SE64_COOP_INVITE_URI64_H
/* SE64 Co-op Client Phase C1a: Invite URI Parser & Opt-In Run-Dir Config (C11).
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation.
 * Supports:
 *   - Invite URIs:
 *       se64coop://<host>:<port>/<invite_token>?fp=<64-hex-sha256>&w=<world_name>
 *     plus optional `#certsha=<64-hex-sha256>` alias (COOP-PLAN §4.4).
 *   - Opt-in run-dir `se64.coop` key=value config:
 *       invite=..., name=..., socket=..., world=..., can_be_authority=0|1,
 *       guest_hz=20, hud=1, retroid_lod=0|1, interp_delay_ms=100, snap_units=500.0
 *   - Default OFF when `se64.coop` and `SE64_COOP_IPC_SOCKET` are absent:
 *     0 syscalls on single-player hot path, 0 overhead.
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- constants */

#define SE64_COOP_URI_SCHEME          "se64coop://"
#define SE64_COOP_URI_SCHEME_LEN      11u
#define SE64_COOP_URI_MAX_LEN         512u
#define SE64_COOP_HOST_MAX            128u
#define SE64_COOP_TOKEN_MAX           64u
#define SE64_COOP_WORLD_MAX           64u
#define SE64_COOP_NAME_MAX            25u   /* <= 24 UTF-8 bytes + NUL (PROTOCOL.md §5) */
#define SE64_COOP_SOCKET_MAX          108u  /* sockaddr_un.sun_path limit */
#define SE64_COOP_CONFIG_MAX_BYTES    4096u
#define SE64_COOP_DEFAULT_CONFIG_FILE "se64.coop"
#define SE64_COOP_DEFAULT_SOCKET_FILE "coop-client.sock"
#define SE64_COOP_ENV_IPC_SOCKET      "SE64_COOP_IPC_SOCKET"
#define SE64_COOP_ENV_CONFIG          "SE64_COOP_CONFIG"
#define SE64_COOP_ENV_ACTIVE_ACTORS   "SE64_COOP_ACTIVE_ACTORS"

#define SE64_COOP_DEFAULT_GUEST_HZ        20u
#define SE64_COOP_MIN_GUEST_HZ            1u
#define SE64_COOP_MAX_GUEST_HZ            60u
#define SE64_COOP_DEFAULT_INTERP_DELAY_US UINT32_C(100000)
#define SE64_COOP_MIN_INTERP_DELAY_US     UINT32_C(10000)
#define SE64_COOP_MAX_INTERP_DELAY_US     UINT32_C(500000)
#define SE64_COOP_DEFAULT_SNAP_UNITS      500.0f
#define SE64_COOP_DEFAULT_LOD_DIST        1400.0f /* 20 m * 70 Skyrim units/m (COOP-PLAN §6.10) */

enum Se64CoopUriErr64 {
    SE64_COOP_URI_OK             =   0,
    SE64_COOP_URI_ERR_ARG        =  -1,
    SE64_COOP_URI_ERR_TOO_LONG   =  -2,
    SE64_COOP_URI_ERR_CTRL_CHAR  =  -3,
    SE64_COOP_URI_ERR_BAD_SCHEME =  -4,
    SE64_COOP_URI_ERR_BAD_HOST   =  -5,
    SE64_COOP_URI_ERR_BAD_PORT   =  -6,
    SE64_COOP_URI_ERR_BAD_TOKEN  =  -7,
    SE64_COOP_URI_ERR_BAD_FP     =  -8,
    SE64_COOP_URI_ERR_BAD_WORLD  =  -9,
    SE64_COOP_URI_ERR_BAD_QUERY  = -10,
    SE64_COOP_URI_ERR_BAD_CONFIG = -11,
    SE64_COOP_URI_ERR_IO         = -12
};

/* ------------------------------------------------------------------------- structs */

typedef struct Se64CoopInviteUri64 {
    char     host[SE64_COOP_HOST_MAX];
    uint16_t port;
    uint8_t  is_ipv6;
    uint8_t  has_world;
    char     invite_token[SE64_COOP_TOKEN_MAX + 1u];
    uint8_t  fp_bytes[32];
    char     fp_hex[65];
    char     world[SE64_COOP_WORLD_MAX];
} Se64CoopInviteUri64;

typedef struct Se64CoopConfig64 {
    uint8_t            enabled;
    uint8_t            has_invite;
    uint8_t            can_be_authority;
    uint8_t            guest_hz;
    uint8_t            hud_enabled;
    uint8_t            retroid_lod;
    uint8_t            active_actors;
    uint32_t           interp_delay_us;
    float              snap_units;
    float              lod_dist_units;
    char               display_name[SE64_COOP_NAME_MAX];
    char               socket_path[SE64_COOP_SOCKET_MAX];
    char               world_name[SE64_COOP_WORLD_MAX];
    Se64CoopInviteUri64 invite;
} Se64CoopConfig64;

/* ------------------------------------------------------------------------- internal helpers */

static inline int se64_coop_uri_hex_val_(char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a') + 10;
    if (c >= 'A' && c <= 'F') return (int)(c - 'A') + 10;
    return -1;
}

static inline int se64_coop_uri_utf8_valid_(const uint8_t *s, size_t len) {
    size_t i = 0u;
    while (i < len) {
        uint8_t b0 = s[i];
        if (b0 < 0x80u) {
            i += 1u;
        } else if (b0 >= 0xc2u && b0 <= 0xdfu) {
            if (i + 1u >= len || (s[i + 1u] & 0xc0u) != 0x80u) return 0;
            i += 2u;
        } else if (b0 >= 0xe0u && b0 <= 0xefu) {
            if (i + 2u >= len) return 0;
            uint8_t b1 = s[i + 1u], b2 = s[i + 2u];
            if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u) return 0;
            if (b0 == 0xe0u && b1 < 0xa0u) return 0;
            if (b0 == 0xedu && b1 >= 0xa0u) return 0;
            i += 3u;
        } else if (b0 >= 0xf0u && b0 <= 0xf4u) {
            if (i + 3u >= len) return 0;
            uint8_t b1 = s[i + 1u], b2 = s[i + 2u], b3 = s[i + 3u];
            if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u || (b3 & 0xc0u) != 0x80u) return 0;
            if (b0 == 0xf0u && b1 < 0x90u) return 0;
            if (b0 == 0xf4u && b1 > 0x8fu) return 0;
            i += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

static inline int se64_coop_uri_has_ctrl_(const char *s, size_t len) {
    for (size_t i = 0u; i < len; ++i) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20u || ch == 0x7fu) return 1;
    }
    return 0;
}

static inline int se64_coop_uri_parse_fp64_(const char *s, size_t len,
                                            uint8_t out_bytes[32], char out_hex[65]) {
    if (!s || len != 64u) return SE64_COOP_URI_ERR_BAD_FP;
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0u; i < 32u; ++i) {
        int hi = se64_coop_uri_hex_val_(s[i * 2u]);
        int lo = se64_coop_uri_hex_val_(s[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return SE64_COOP_URI_ERR_BAD_FP;
        out_bytes[i] = (uint8_t)((hi << 4) | lo);
        out_hex[i * 2u]      = hx[hi];
        out_hex[i * 2u + 1u] = hx[lo];
    }
    out_hex[64] = '\0';
    return SE64_COOP_URI_OK;
}

static inline int se64_coop_uri_world_valid_(const char *s, size_t len) {
    if (!s || len == 0u || len >= SE64_COOP_WORLD_MAX) return 0;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') ||
                 c == '_' || c == '-' || c == '.';
        if (!ok) return 0;
    }
    if (s[0] == '.' || s[len - 1u] == '.') return 0;
    return 1;
}

static inline int se64_coop_uri_token_valid_(const char *s, size_t len) {
    if (!s || len == 0u || len > SE64_COOP_TOKEN_MAX) return 0;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') ||
                 c == '-' || c == '_';
        if (!ok) return 0;
    }
    return 1;
}

static inline int se64_coop_uri_host_valid_(const char *s, size_t len, int is_ipv6) {
    if (!s || len == 0u || len >= SE64_COOP_HOST_MAX) return 0;
    if (is_ipv6) {
        int has_colon = 0;
        for (size_t i = 0u; i < len; ++i) {
            unsigned char c = (unsigned char)s[i];
            int ok = (c >= '0' && c <= '9') ||
                     (c >= 'a' && c <= 'f') ||
                     (c >= 'A' && c <= 'F') ||
                     c == ':' || c == '.';
            if (!ok) return 0;
            if (c == ':') has_colon = 1;
        }
        return has_colon;
    }
    if (s[0] == '.' || s[0] == '-' || s[len - 1u] == '.' || s[len - 1u] == '-') return 0;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') ||
                 c == '.' || c == '-';
        if (!ok) return 0;
        if (c == '.' && i > 0u && s[i - 1u] == '.') return 0;
    }
    return 1;
}

static inline int se64_coop_uri_parse_port_(const char *s, size_t len, uint16_t *out_port) {
    if (!s || len == 0u || len > 5u || !out_port) return SE64_COOP_URI_ERR_BAD_PORT;
    if (s[0] == '0') return SE64_COOP_URI_ERR_BAD_PORT;
    uint32_t acc = 0u;
    for (size_t i = 0u; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return SE64_COOP_URI_ERR_BAD_PORT;
        acc = acc * 10u + (uint32_t)(s[i] - '0');
        if (acc > 65535u) return SE64_COOP_URI_ERR_BAD_PORT;
    }
    if (acc == 0u) return SE64_COOP_URI_ERR_BAD_PORT;
    *out_port = (uint16_t)acc;
    return SE64_COOP_URI_OK;
}

/* ------------------------------------------------------------------------- public URI parser */

/* Strictly parses:
 *   se64coop://<host>:<port>/<invite_token>?fp=<64-hex>[&w=<world>][#certsha=<64-hex>]
 * or:
 *   se64coop://<host>:<port>/<invite_token>[?w=<world>]#certsha=<64-hex>
 */
static inline int se64_coop_parse_invite_uri64(const char *uri, Se64CoopInviteUri64 *out) {
    if (!uri || !out) return SE64_COOP_URI_ERR_ARG;
    memset(out, 0, sizeof(*out));

    size_t total = 0u;
    while (uri[total] != '\0') {
        if (total >= SE64_COOP_URI_MAX_LEN) return SE64_COOP_URI_ERR_TOO_LONG;
        unsigned char ch = (unsigned char)uri[total];
        if (ch < 0x20u || ch == 0x7fu) return SE64_COOP_URI_ERR_CTRL_CHAR;
        if (ch == ' ') return SE64_COOP_URI_ERR_CTRL_CHAR;
        ++total;
    }
    if (total < SE64_COOP_URI_SCHEME_LEN ||
        memcmp(uri, SE64_COOP_URI_SCHEME, SE64_COOP_URI_SCHEME_LEN) != 0) {
        return SE64_COOP_URI_ERR_BAD_SCHEME;
    }

    const char *p = uri + SE64_COOP_URI_SCHEME_LEN;
    const char *end = uri + total;

    /* Find path separator '/' terminating host:port. */
    const char *slash = (const char *)memchr(p, '/', (size_t)(end - p));
    if (!slash || slash == p) return SE64_COOP_URI_ERR_BAD_HOST;

    /* Reject userinfo '@' or query/fragment before '/'. */
    for (const char *scan = p; scan < slash; ++scan) {
        if (*scan == '@' || *scan == '?' || *scan == '#') {
            return SE64_COOP_URI_ERR_BAD_HOST;
        }
    }

    Se64CoopInviteUri64 tmp;
    memset(&tmp, 0, sizeof(tmp));

    /* Parse host and :port (supports bracketed IPv6 [::1]:27500). */
    const char *host_start = p;
    size_t host_len = 0u;
    const char *port_start = NULL;
    size_t port_len = 0u;

    if (*p == '[') {
        const char *rb = (const char *)memchr(p + 1, ']', (size_t)(slash - (p + 1)));
        if (!rb || rb == p + 1) return SE64_COOP_URI_ERR_BAD_HOST;
        host_start = p + 1;
        host_len = (size_t)(rb - host_start);
        tmp.is_ipv6 = 1u;
        if (rb + 1 >= slash || rb[1] != ':') return SE64_COOP_URI_ERR_BAD_PORT;
        port_start = rb + 2;
        port_len = (size_t)(slash - port_start);
    } else {
        const char *colon = (const char *)memchr(p, ':', (size_t)(slash - p));
        if (!colon || colon == p) return SE64_COOP_URI_ERR_BAD_PORT;
        /* Reject extra colons in non-bracketed host. */
        if (memchr(colon + 1, ':', (size_t)(slash - (colon + 1))) != NULL) {
            return SE64_COOP_URI_ERR_BAD_HOST;
        }
        host_start = p;
        host_len = (size_t)(colon - p);
        port_start = colon + 1;
        port_len = (size_t)(slash - port_start);
    }

    if (!se64_coop_uri_host_valid_(host_start, host_len, (int)tmp.is_ipv6)) {
        return SE64_COOP_URI_ERR_BAD_HOST;
    }
    memcpy(tmp.host, host_start, host_len);
    tmp.host[host_len] = '\0';

    int prc = se64_coop_uri_parse_port_(port_start, port_len, &tmp.port);
    if (prc != SE64_COOP_URI_OK) return prc;

    /* Split remainder after '/' into token, optional ?query, optional #fragment. */
    const char *tok_start = slash + 1;
    const char *hash = (const char *)memchr(tok_start, '#', (size_t)(end - tok_start));
    const char *pre_hash_end = hash ? hash : end;
    const char *qmark = (const char *)memchr(tok_start, '?', (size_t)(pre_hash_end - tok_start));
    const char *tok_end = qmark ? qmark : pre_hash_end;
    size_t tok_len = (size_t)(tok_end - tok_start);

    if (!se64_coop_uri_token_valid_(tok_start, tok_len)) {
        return SE64_COOP_URI_ERR_BAD_TOKEN;
    }
    memcpy(tmp.invite_token, tok_start, tok_len);
    tmp.invite_token[tok_len] = '\0';

    int has_fp = 0;

    /* Parse query parameters (?fp=...&w=...). */
    if (qmark) {
        const char *qp = qmark + 1;
        if (qp >= pre_hash_end) return SE64_COOP_URI_ERR_BAD_QUERY;
        while (qp < pre_hash_end) {
            const char *amp = (const char *)memchr(qp, '&', (size_t)(pre_hash_end - qp));
            const char *kv_end = amp ? amp : pre_hash_end;
            const char *eq = (const char *)memchr(qp, '=', (size_t)(kv_end - qp));
            if (!eq || eq == qp) return SE64_COOP_URI_ERR_BAD_QUERY;
            size_t klen = (size_t)(eq - qp);
            const char *val = eq + 1;
            size_t vlen = (size_t)(kv_end - val);

            if (klen == 2u && memcmp(qp, "fp", 2u) == 0) {
                uint8_t fpb[32];
                char fph[65];
                int frc = se64_coop_uri_parse_fp64_(val, vlen, fpb, fph);
                if (frc != SE64_COOP_URI_OK) return frc;
                if (has_fp && memcmp(tmp.fp_bytes, fpb, 32u) != 0) {
                    return SE64_COOP_URI_ERR_BAD_FP;
                }
                memcpy(tmp.fp_bytes, fpb, 32u);
                memcpy(tmp.fp_hex, fph, 65u);
                has_fp = 1;
            } else if (klen == 1u && qp[0] == 'w') {
                if (!se64_coop_uri_world_valid_(val, vlen)) {
                    return SE64_COOP_URI_ERR_BAD_WORLD;
                }
                if (tmp.has_world) return SE64_COOP_URI_ERR_BAD_QUERY;
                memcpy(tmp.world, val, vlen);
                tmp.world[vlen] = '\0';
                tmp.has_world = 1u;
            } else {
                return SE64_COOP_URI_ERR_BAD_QUERY;
            }

            if (!amp) break;
            qp = amp + 1;
            if (qp >= pre_hash_end) return SE64_COOP_URI_ERR_BAD_QUERY; /* trailing '&' */
        }
    }

    /* Parse optional fragment alias (#certsha=<64-hex>, COOP-PLAN §4.4). */
    if (hash) {
        const char *frag = hash + 1;
        size_t flen = (size_t)(end - frag);
        if (flen <= 8u || memcmp(frag, "certsha=", 8u) != 0) {
            return SE64_COOP_URI_ERR_BAD_FP;
        }
        uint8_t fpb[32];
        char fph[65];
        int frc = se64_coop_uri_parse_fp64_(frag + 8u, flen - 8u, fpb, fph);
        if (frc != SE64_COOP_URI_OK) return frc;
        if (has_fp && memcmp(tmp.fp_bytes, fpb, 32u) != 0) {
            return SE64_COOP_URI_ERR_BAD_FP;
        }
        memcpy(tmp.fp_bytes, fpb, 32u);
        memcpy(tmp.fp_hex, fph, 65u);
        has_fp = 1;
    }

    if (!has_fp) return SE64_COOP_URI_ERR_BAD_FP;

    if (!tmp.has_world) {
        memcpy(tmp.world, "default", 8u);
    }

    *out = tmp;
    return SE64_COOP_URI_OK;
}

/* ------------------------------------------------------------------------- opt-in config parser */

static inline void se64_coop_config_defaults64(Se64CoopConfig64 *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled          = 0u;
    cfg->has_invite       = 0u;
    cfg->can_be_authority = 1u;
    cfg->guest_hz         = (uint8_t)SE64_COOP_DEFAULT_GUEST_HZ;
    cfg->hud_enabled      = 1u;
    cfg->retroid_lod      = 0u;
    cfg->active_actors    = 0u;
    cfg->interp_delay_us  = SE64_COOP_DEFAULT_INTERP_DELAY_US;
    cfg->snap_units       = SE64_COOP_DEFAULT_SNAP_UNITS;
    cfg->lod_dist_units   = SE64_COOP_DEFAULT_LOD_DIST;
    memcpy(cfg->display_name, "Player", 7u);
    memcpy(cfg->world_name, "default", 8u);
}

static inline int se64_coop_parse_bool01_(const char *s, size_t len, uint8_t *out) {
    if (!s || !out || len != 1u) return -1;
    if (s[0] == '0') { *out = 0u; return 0; }
    if (s[0] == '1') { *out = 1u; return 0; }
    return -1;
}

static inline int se64_coop_parse_u32_range_(const char *s, size_t len,
                                             uint32_t lo, uint32_t hi, uint32_t *out) {
    if (!s || !out || len == 0u || len > 10u) return -1;
    uint64_t acc = 0u;
    for (size_t i = 0u; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return -1;
        acc = acc * 10u + (uint64_t)(s[i] - '0');
        if (acc > (uint64_t)hi) return -1;
    }
    if (acc < (uint64_t)lo) return -1;
    *out = (uint32_t)acc;
    return 0;
}

static inline int se64_coop_parse_config_buf64(const char *buf, size_t len, Se64CoopConfig64 *out) {
    if (!out || (!buf && len > 0u)) return SE64_COOP_URI_ERR_ARG;
    se64_coop_config_defaults64(out);
    if (len == 0u) return SE64_COOP_URI_OK;
    if (len > SE64_COOP_CONFIG_MAX_BYTES) return SE64_COOP_URI_ERR_TOO_LONG;

    Se64CoopConfig64 tmp;
    se64_coop_config_defaults64(&tmp);
    int explicit_world = 0;
    int saw_active_key = 0;

    size_t pos = 0u;
    while (pos < len) {
        size_t line_start = pos;
        while (pos < len && buf[pos] != '\n') {
            unsigned char ch = (unsigned char)buf[pos];
            if ((ch < 0x20u && ch != '\t' && ch != '\r') || ch == 0x7fu) {
                return SE64_COOP_URI_ERR_CTRL_CHAR;
            }
            ++pos;
        }
        size_t line_end = pos;
        if (pos < len && buf[pos] == '\n') ++pos;
        if (line_end > line_start && buf[line_end - 1u] == '\r') --line_end;

        /* Trim leading/trailing ASCII spaces and tabs. */
        while (line_start < line_end && (buf[line_start] == ' ' || buf[line_start] == '\t')) {
            ++line_start;
        }
        while (line_end > line_start && (buf[line_end - 1u] == ' ' || buf[line_end - 1u] == '\t')) {
            --line_end;
        }
        if (line_start == line_end || buf[line_start] == '#') continue;

        const char *line = buf + line_start;
        size_t llen = line_end - line_start;
        const char *eq = (const char *)memchr(line, '=', llen);
        if (!eq || eq == line) return SE64_COOP_URI_ERR_BAD_CONFIG;

        const char *k = line;
        size_t klen = (size_t)(eq - line);
        while (klen > 0u && (k[klen - 1u] == ' ' || k[klen - 1u] == '\t')) --klen;
        if (klen == 0u) return SE64_COOP_URI_ERR_BAD_CONFIG;

        const char *v = eq + 1;
        size_t vlen = llen - (size_t)(eq - line) - 1u;
        while (vlen > 0u && (v[0] == ' ' || v[0] == '\t')) { ++v; --vlen; }
        while (vlen > 0u && (v[vlen - 1u] == ' ' || v[vlen - 1u] == '\t')) --vlen;

        if (klen == 6u && memcmp(k, "invite", 6u) == 0) {
            if (vlen == 0u || vlen > SE64_COOP_URI_MAX_LEN) return SE64_COOP_URI_ERR_BAD_CONFIG;
            char ubuf[SE64_COOP_URI_MAX_LEN + 1u];
            memcpy(ubuf, v, vlen);
            ubuf[vlen] = '\0';
            int urc = se64_coop_parse_invite_uri64(ubuf, &tmp.invite);
            if (urc != SE64_COOP_URI_OK) return urc;
            tmp.has_invite = 1u;
            if (!explicit_world) {
                memcpy(tmp.world_name, tmp.invite.world, sizeof(tmp.world_name));
            }
            saw_active_key = 1;
        } else if (klen == 4u && memcmp(k, "name", 4u) == 0) {
            if (vlen == 0u || vlen >= SE64_COOP_NAME_MAX) return SE64_COOP_URI_ERR_BAD_CONFIG;
            if (se64_coop_uri_has_ctrl_(v, vlen) ||
                !se64_coop_uri_utf8_valid_((const uint8_t *)v, vlen)) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            memcpy(tmp.display_name, v, vlen);
            tmp.display_name[vlen] = '\0';
            saw_active_key = 1;
        } else if (klen == 6u && memcmp(k, "socket", 6u) == 0) {
            if (vlen == 0u || vlen >= SE64_COOP_SOCKET_MAX || se64_coop_uri_has_ctrl_(v, vlen)) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            memcpy(tmp.socket_path, v, vlen);
            tmp.socket_path[vlen] = '\0';
            saw_active_key = 1;
        } else if (klen == 5u && memcmp(k, "world", 5u) == 0) {
            if (!se64_coop_uri_world_valid_(v, vlen)) return SE64_COOP_URI_ERR_BAD_WORLD;
            memcpy(tmp.world_name, v, vlen);
            tmp.world_name[vlen] = '\0';
            explicit_world = 1;
            saw_active_key = 1;
        } else if (klen == 16u && memcmp(k, "can_be_authority", 16u) == 0) {
            if (se64_coop_parse_bool01_(v, vlen, &tmp.can_be_authority) != 0) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            saw_active_key = 1;
        } else if (klen == 8u && memcmp(k, "guest_hz", 8u) == 0) {
            uint32_t hz = 0u;
            if (se64_coop_parse_u32_range_(v, vlen, SE64_COOP_MIN_GUEST_HZ,
                                           SE64_COOP_MAX_GUEST_HZ, &hz) != 0) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            tmp.guest_hz = (uint8_t)hz;
            saw_active_key = 1;
        } else if (klen == 3u && memcmp(k, "hud", 3u) == 0) {
            if (se64_coop_parse_bool01_(v, vlen, &tmp.hud_enabled) != 0) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            saw_active_key = 1;
        } else if (klen == 11u && memcmp(k, "retroid_lod", 11u) == 0) {
            if (se64_coop_parse_bool01_(v, vlen, &tmp.retroid_lod) != 0) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            saw_active_key = 1;
        } else if (klen == 13u && memcmp(k, "active_actors", 13u) == 0) {
            if (se64_coop_parse_bool01_(v, vlen, &tmp.active_actors) != 0) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            saw_active_key = 1;
        } else if (klen == 15u && memcmp(k, "interp_delay_ms", 15u) == 0) {
            uint32_t ms = 0u;
            if (se64_coop_parse_u32_range_(v, vlen, 10u, 500u, &ms) != 0) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            tmp.interp_delay_us = ms * 1000u;
            saw_active_key = 1;
        } else if (klen == 10u && memcmp(k, "snap_units", 10u) == 0) {
            if (vlen == 0u || vlen >= 32u) return SE64_COOP_URI_ERR_BAD_CONFIG;
            char fbuf[32];
            memcpy(fbuf, v, vlen);
            fbuf[vlen] = '\0';
            char *fend = NULL;
            float fv = strtof(fbuf, &fend);
            if (!fend || fend == fbuf || *fend != '\0' || !isfinite(fv) || fv < 35.0f || fv > 100000.0f) {
                return SE64_COOP_URI_ERR_BAD_CONFIG;
            }
            tmp.snap_units = fv;
            saw_active_key = 1;
        } else {
            return SE64_COOP_URI_ERR_BAD_CONFIG;
        }
    }

    if (saw_active_key && (tmp.has_invite || tmp.socket_path[0] != '\0')) {
        tmp.enabled = 1u;
    }

    *out = tmp;
    return SE64_COOP_URI_OK;
}

/* Reads run-dir `se64.coop` (missing or empty -> cleanly disabled, returns OK). */
static inline int se64_coop_load_config_file64(const char *path, Se64CoopConfig64 *out) {
    if (!out) return SE64_COOP_URI_ERR_ARG;
    se64_coop_config_defaults64(out);
    if (!path || path[0] == '\0') return SE64_COOP_URI_OK;

    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(path, flags);
    if (fd < 0) {
        if (errno == ENOENT) return SE64_COOP_URI_OK;
        return SE64_COOP_URI_ERR_IO;
    }

    char buf[SE64_COOP_CONFIG_MAX_BYTES + 1u];
    size_t got = 0u;
    while (got < sizeof(buf)) {
        ssize_t n = read(fd, buf + got, sizeof(buf) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            close(fd);
            return SE64_COOP_URI_ERR_IO;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got > SE64_COOP_CONFIG_MAX_BYTES) return SE64_COOP_URI_ERR_TOO_LONG;
    return se64_coop_parse_config_buf64(buf, got, out);
}

/* Unified opt-in loader:
 *   - If config_path_or_null is NULL and SE64_COOP_CONFIG and SE64_COOP_IPC_SOCKET are unset:
 *     performs ZERO syscalls and leaves out->enabled = 0.
 *   - Otherwise loads config file (if given / SE64_COOP_CONFIG set), then applies
 *     SE64_COOP_IPC_SOCKET override if present. */
static inline int se64_coop_load_optin_config64(const char *config_path_or_null,
                                                Se64CoopConfig64 *out) {
    if (!out) return SE64_COOP_URI_ERR_ARG;
    se64_coop_config_defaults64(out);

    const char *env_cfg  = getenv(SE64_COOP_ENV_CONFIG);
    const char *env_sock = getenv(SE64_COOP_ENV_IPC_SOCKET);
    const char *cfg_path = (env_cfg && env_cfg[0] != '\0') ? env_cfg : config_path_or_null;

    if (!cfg_path && (!env_sock || env_sock[0] == '\0')) {
        return SE64_COOP_URI_OK; /* 0 syscalls */
    }

    if (cfg_path && cfg_path[0] != '\0') {
        int rc = se64_coop_load_config_file64(cfg_path, out);
        if (rc != SE64_COOP_URI_OK) {
            se64_coop_config_defaults64(out);
            return rc;
        }
    }

    if (env_sock && env_sock[0] != '\0') {
        size_t slen = strlen(env_sock);
        if (slen >= SE64_COOP_SOCKET_MAX || se64_coop_uri_has_ctrl_(env_sock, slen)) {
            se64_coop_config_defaults64(out);
            return SE64_COOP_URI_ERR_BAD_CONFIG;
        }
        memcpy(out->socket_path, env_sock, slen + 1u);
        out->enabled = 1u;
    }

    if (out->enabled && out->socket_path[0] == '\0') {
        const char *leaf = SE64_COOP_DEFAULT_SOCKET_FILE;
        size_t llen = strlen(leaf);
        const char *dir = ".";
        size_t dlen = 1u;
        if (cfg_path && cfg_path[0] != '\0') {
            const char *slash = strrchr(cfg_path, '/');
            if (slash) {
                dir = cfg_path;
                dlen = (slash == cfg_path) ? 1u : (size_t)(slash - cfg_path);
            }
        }
        size_t need_slash = (dlen == 1u && dir[0] == '/') ? 0u : 1u;
        if (dlen + need_slash + llen < SE64_COOP_SOCKET_MAX) {
            memcpy(out->socket_path, dir, dlen);
            size_t p = dlen;
            if (need_slash) out->socket_path[p++] = '/';
            memcpy(out->socket_path + p, leaf, llen + 1u);
        } else if (2u + llen < SE64_COOP_SOCKET_MAX) {
            out->socket_path[0] = '.';
            out->socket_path[1] = '/';
            memcpy(out->socket_path + 2u, leaf, llen + 1u);
        }
    }

    if (out->enabled) {
        const char *env_act = getenv(SE64_COOP_ENV_ACTIVE_ACTORS);
        if (env_act && env_act[0] != '\0') {
            if (env_act[0] == '1' && env_act[1] == '\0') {
                out->active_actors = 1u;
            } else if (env_act[0] == '0' && env_act[1] == '\0') {
                out->active_actors = 0u;
            }
        }
    }

    return SE64_COOP_URI_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_INVITE_URI64_H */
