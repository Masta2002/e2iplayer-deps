#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <assert.h>
#include <limits.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>

#ifndef _MSC_VER
#if !defined(__APPLE__) && !defined(__MINGW32__) && !defined(__CYGWIN__)
#include <sys/prctl.h>
#endif
#include <sys/types.h>   /* off_t for ftello() in resume_checkpoint() */
#include <unistd.h>
#else
#include <Windows.h>
#define sleep Sleep
#endif

#include <inttypes.h>
#include <zlib.h>        /* inflate for PNG segments with the TS in their pixels */

#include "curl.h"
#include "hls.h"
#include "msg.h"
#include "misc.h"
#include "aes.h"
#include "mpegts.h"

/* EXTINF / TARGETDURATION in microseconds: summed up over a rendition's
 * timeline, durations cut to milliseconds would drift apart. A value too large
 * for the timeline counts as 0. */
static uint64_t get_duration_us(const char *ptr)
{
    uint64_t seconds = 0;
    uint64_t fraction = 0;

    while (*ptr == ' ' || *ptr == '\t') {
        ++ptr;
    }
    while (*ptr >= '0' && *ptr <= '9') {
        seconds = seconds * 10 + (uint64_t)(*ptr++ - '0');
        if (seconds > INT64_MAX / 1000000) {
            return 0;
        }
    }
    if (*ptr == '.') {
        ++ptr;
        for (uint64_t scale = 100000; scale && *ptr >= '0' && *ptr <= '9'; scale /= 10) {
            fraction += (uint64_t)(*ptr++ - '0') * scale;
        }
    }
    return seconds * 1000000 + fraction;
}

static void set_hls_http_header(void *session)
{
    if (hls_args.user_agent) {
        set_user_agent_http_session(session, hls_args.user_agent);
    }

    if (hls_args.proxy_uri) {
        set_proxy_uri_http_session(session, hls_args.proxy_uri);
    }

    if (hls_args.cookie_file) {
        set_cookie_file_session(session, hls_args.cookie_file, hls_args.cookie_file_mutex);
    }

    for (int i=0; i<HLSDL_MAX_NUM_OF_CUSTOM_HEADERS; ++i) {
        if (hls_args.custom_headers[i]) {
            add_custom_header_http_session(session, hls_args.custom_headers[i]);
        }
        else {
            break;
        }
    }
}

/* set by download_live_hls(): a key request gets one try there - the segment is
 * skipped on a failure, and the retries (with their timeouts) would hold the
 * download up until the live window has moved on */
static bool live_download = false;

/* Never returns NULL: without a session (out of memory, no curl handle) hlsdl
 * cannot go on, and an assert would be compiled out with NDEBUG - so every
 * caller can use the session right away. */
static void * init_hls_session(void)
{
    void *session = init_http_session();
    if (!session) {
        MSG_ERROR("Could not create an HTTP session.\n");
        MSG_API("{\"error_code\":-1, \"error_msg\":\"session\"}\n");
        exit(1);
    }
    set_hls_http_header(session);
    return session;
}

long get_hls_data_from_url(char *url, char **out, size_t *size, int type, char **new_url)
{
    void *session = init_hls_session();
    long http_code = get_data_from_url_with_session(&session, url, out, size, type, new_url, -1, -1);
    clean_http_session(session);
    return http_code;
}

int is_playlist_FPS(char* source)
{
    return strstr(source, "KEYFORMAT=\"com.apple.streamingkeydelivery\"") ||
           strstr(source, "urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed") ||
           strstr(source, "com.microsoft.playready");
}

int get_playlist_type(char *source)
{
    if (strncmp("#EXTM3U", source, 7) != 0) {
        MSG_WARNING("Not a valid M3U8 file. Exiting.\n");
        return -1;
    }

    if (strstr(source, "#EXT-X-STREAM-INF")) {
        return MASTER_PLAYLIST;
    }

    if (!hls_args.force_ignoredrm && is_playlist_FPS(source)) {
        MSG_WARNING("HLS stream is DRM protected. Exiting\n");
        return -1;
    }

    return MEDIA_PLAYLIST;
}

/*
 * In response to
 * http://stackoverflow.com/questions/1634359/is-there-a-reverse-fn-for-strstr
 *
 * Basically, strstr but return last occurence, not first.
 *
 * This file contains several implementations and a harness to test and
 * benchmark them.
 *
 * Some of the implementations of the actual function are copied from
 * elsewhere; they are commented with the location. The rest of the coe
 * was written by Lars Wirzenius (liw@liw.fi) and is hereby released into
 * the public domain. No warranty. If it turns out to be broken, you get
 * to keep the pieces.
 */

 /* By liw. */
static char* last_strstr(const char* haystack, const char* needle)
{
    if (*needle == '\0')
        return (char*)haystack;

    char* result = NULL;
    for (;;) {
        char* p = strstr(haystack, needle);
        if (p == NULL)
            break;
        result = p;
        haystack = p + 1;
    }

    return result;
}
static int extend_url(char **url, const char *baseurl)
{
    static const char proxy_marker[] = "englandproxy.co.uk"; // ugly workaround to be fixed
    static const char proxy_url[] = "http://www.englandproxy.co.uk/";
    size_t max_length = strlen(*url) + strlen(baseurl) + 10;

    if (!strncmp(*url, "http://", 7) || !strncmp(*url, "https://", 8)) {
        if (strstr(baseurl, proxy_marker) && !strstr(*url, proxy_marker)) {
            max_length = strlen(*url) + strlen(proxy_url);
            char *buffer = malloc(max_length);
            snprintf(buffer, max_length, "%s%s", proxy_url, strstr(*url, "://") + 3);
            free(*url);
            *url = buffer;
        }
        return 0;
    }
    else if (**url == '/') {
        char *domain = malloc(max_length);
        strcpy(domain, baseurl);
        char proto[6];
        // domain holds max_length > strlen(baseurl) bytes, so %[^/] cannot overflow
        // cppcheck-suppress invalidscanf
        if( 2 == sscanf(baseurl, "%5[^:]://%[^/]", proto, domain))
        {
            char *buffer = malloc(max_length);
            if ( (*url)[1] == '/') // url start with "//"
            {
                snprintf(buffer, max_length, "%s:%s", proto, *url);
            }
            else
            {
                snprintf(buffer, max_length, "%s://%s%s", proto, domain, *url);
            }
            free(*url);
            *url = buffer;
        }
        free(domain);
        return 0;
    }
    else if (strstr(baseurl, "://")) {
        // URLs can have '?'. To make /../ work, remove it.
        char *domain = strdup(baseurl);
        char *find_questionmark = strchr(domain, '?');
        if (find_questionmark) {
            *find_questionmark = '\0';
        }

        char *buffer = malloc(max_length);
        snprintf(buffer, max_length, "%s/../%s", domain, *url);
        free(*url);
        *url = buffer;
        free(domain);
        return 0;
    }
    else {
        // Assume local URL
        char* folder = strdup(baseurl);
        char* separator = "/";
        char* find_folder = last_strstr(folder, separator);
        if (find_folder) {
            *find_folder = '\0';
        } else {
            separator = "\\";
            find_folder = last_strstr(folder, separator);
            if (find_folder)
                *find_folder = '\0';
        }
        if (find_folder) {
            char* buffer = malloc(max_length);
            snprintf(buffer, max_length, "%s%s%s", folder, separator, *url);
            free(*url);
            *url = buffer;
        }
        free(folder);
        return 0;
    }
}

static void segment_list_append(hls_media_segment_t** first, hls_media_segment_t** last, hls_media_segment_t* ms)
{
    if (*first == NULL)
    {
        *first = ms;
        *last = ms;
    }
    else
    {
        (*last)->next = ms;
        ms->prev = *last;
        *last = ms;
    }
}

static char* parse_byterange(char *tag, int64_t *seg_offset, int64_t *seg_size)
{
    *seg_size = strtoll(tag, &tag, 10);
    tag = strchr(tag, '@');
    if (tag) {
        *seg_offset = strtoll(tag+1, &tag, 10);
    }
    return tag;
}

static bool get_next_attrib(char **source, char **tag, char **val);

/* Next NAME=value pair of a tag's attribute list. Unlike get_next_attrib()
 * alone it does not stop at an attribute with an empty value (KEYFORMAT="").
 * A quoted value may hold commas. */
static bool next_tag_attrib(char **source, char **name, char **value)
{
    while (**source) {
        char *before = *source;
        if (get_next_attrib(source, name, value)) {
            return true;
        }
        if (*source == before) {
            break;
        }
    }
    return false;
}

/* EXT-X-KEY: the attributes may come in any order (RFC 8216 4.2), METHOD
 * included. A missing METHOD leaves the key state as it is; a key without URI
 * keeps the previous key URL. An unknown METHOD (e.g. AES-256-GCM of the HLS
 * 2nd edition) marks the following segments ENC_UNSUPPORTED: the client must
 * not decrypt them (draft-pantos-hls-rfc8216bis 6.3.6), and keeping the
 * previous method would write ciphertext into the output. */
static int parse_key(hls_media_playlist_t *me, char *attrs)
{
    char *name = NULL;
    char *value = NULL;
    char *method = NULL;
    char *uri = NULL;
    char *iv = NULL;
    int enc_type;

    while (next_tag_attrib(&attrs, &name, &value)) {
        if (!strcmp(name, "METHOD")) {
            method = value;
        } else if (!strcmp(name, "URI")) {
            uri = value;
        } else if (!strcmp(name, "IV")) {
            iv = value;
        }
    }

    if (!method) {
        return 1;
    } else if (!strcmp(method, "NONE")) {
        /* the segments that follow are in the clear */
        me->current_encryptiontype = ENC_NONE;
        return 0;
    } else if (!strcmp(method, "AES-128")) {
        enc_type = ENC_AES128;
        me->enc_aes.iv_is_static = false;
    } else if (!strcmp(method, "SAMPLE-AES-CTR")) {
        enc_type = ENC_AES_SAMPLE_CTR;
        me->enc_aes.iv_is_static = is_playlist_FPS(me->source);
    } else if (!strcmp(method, "SAMPLE-AES")) {
        enc_type = ENC_AES_SAMPLE;
        me->enc_aes.iv_is_static = is_playlist_FPS(me->source);
    } else {
        static bool warned = false;   /* a live playlist is parsed again on every refresh */
        if (!warned) {
            MSG_WARNING("Unsupported EXT-X-KEY METHOD=%s - its segments cannot be decrypted.\n", method);
            warned = true;
        }
        me->encryption = true;
        me->encryptiontype = ENC_UNSUPPORTED;
        me->current_encryptiontype = ENC_UNSUPPORTED;
        return 1;
    }

    me->encryption = true;
    me->encryptiontype = enc_type;
    me->current_encryptiontype = enc_type;

    if (enc_type != ENC_AES128 && enc_type != ENC_AES_SAMPLE) {
        return 0;
    }

    if (uri) {
        char *link_to_key = strdup(uri);
        if (!link_to_key) {
            return 1;
        }
        extend_url(&link_to_key, me->url);
        free(me->enc_aes.key_url);
        me->enc_aes.key_url = link_to_key;
    }

    /* IV=0x... is a hexadecimal-sequence: [0-9A-F], lower case accepted too;
     * fewer than 32 digits = leading zeros */
    if (iv && iv[0] == '0' && (iv[1] == 'x' || iv[1] == 'X')) {
        const char *hex = iv + 2;
        size_t digits = strspn(hex, "0123456789abcdefABCDEF");
        if (digits > 0 && digits <= 2 * KEYLEN) {
            char iv_str[STRLEN_BTS(KEYLEN)];
            memset(iv_str, '0', 2 * KEYLEN);
            memcpy(iv_str + 2 * KEYLEN - digits, hex, digits);
            iv_str[2 * KEYLEN] = '\0';
            str_to_bin(me->enc_aes.iv_value, iv_str, KEYLEN);
            me->enc_aes.iv_is_static = true;
        }
    }
    return 0;
}

/* EXT-X-MAP: URI and BYTERANGE in any order. BYTERANGE is a quoted-string
 * here (RFC 8216 4.4.4.5), unlike the unquoted #EXT-X-BYTERANGE value. */
static int parse_map(hls_media_playlist_t *me, char *attrs)
{
    char *name = NULL;
    char *value = NULL;
    char *uri = NULL;
    char *range = NULL;

    while (next_tag_attrib(&attrs, &name, &value)) {
        if (!strcmp(name, "URI")) {
            uri = value;
        } else if (!strcmp(name, "BYTERANGE")) {
            range = value;
        }
    }
    if (!uri) {
        return 0;
    }

    hls_media_segment_t* map = calloc(1, sizeof(struct hls_media_segment));
    if (!map) {
        return 1;
    }
    map->url = strdup(uri);
    if (!map->url) {
        free(map);
        return 1;
    }
    map->is_map = true;
    map->size = -1;
    if (range) {
        parse_byterange(range, &map->offset, &map->size);
    }
    segment_list_append(&me->first_media_segment, &me->last_media_segment, map);
    return 0;
}

/* tag is one NUL-terminated playlist line (a copy), so the attribute searches
 * cannot run on into a later tag (e.g. take the IV of the next EXT-X-KEY) */
static int parse_tag(hls_media_playlist_t *me, struct hls_media_segment *ms, char *tag, int64_t *seg_offset, int64_t *seg_size)
{
    if (!strncmp(tag, "#EXT-X-KEY:", 11)) {
        return parse_key(me, tag + 11);
    } else if (!strncmp(tag, "#EXT-X-MAP:", 11)) {
        return parse_map(me, tag + 11);
    } else if (!strncmp(tag, "#EXTINF:", 8)) {
        ms->duration_us = get_duration_us(tag + 8);
        ms->duration_ms = ms->duration_us / 1000;
    } else if (!strncmp(tag, "#EXT-X-ENDLIST", 14)) {
        me->is_endlist = true;
    } else if (!strncmp(tag, "#EXT-X-PLAYLIST-TYPE:VOD", 24)) {
        /* a VOD playlist cannot change (RFC 8216 4.3.3.5) - complete even
         * without EXT-X-ENDLIST, so it must not be taken for a live window */
        me->is_endlist = true;
    } else if (!strncmp(tag, "#EXT-X-GAP", 10)) {
        /* the segment is missing (HLS 2nd edition): skipped instead of
         * being fetched and retried until the download gives up */
        ms->is_gap = true;
    } else if (!strncmp(tag, "#EXT-X-DISCONTINUITY-SEQUENCE:", 30)) {
        sscanf(tag + 30, "%d", &(me->discontinuity_sequence));
    } else if (!strncmp(tag, "#EXT-X-DISCONTINUITY", 20)) {
        /* every segment carries the sequence in force: a skipped segment
         * (EXT-X-GAP, -I, the live start trim) must not take the change of
         * timeline with it */
        if (me->discontinuity_sequence < INT_MAX) {
            me->discontinuity_sequence++;
        }
        ms->discontinuity = true;
    } else if (!strncmp(tag, "#EXT-X-MEDIA-SEQUENCE:", 22)) {
        return sscanf(tag + 22, "%d", &(me->first_media_sequence)) == 1 ? 0 : 1;
    } else if (!strncmp(tag, "#EXT-X-TARGETDURATION:", 22)) {
        me->target_duration_ms = get_duration_us(tag + 22) / 1000;
    } else if (!strncmp(tag, "#EXT-X-BYTERANGE:", 17)) {
        parse_byterange(tag + 17, seg_offset, seg_size);
    } else {
        return 1;
    }
    return 0;
}

/* Each segment keeps the method, key and IV that were in force where it stands
 * in the playlist - a later EXT-X-KEY (key rotation, METHOD=NONE) must not
 * change how an earlier segment is decrypted. */
static void setup_segment_aes(hls_media_playlist_t *me, hls_media_segment_t *ms, int enc_type)
{
    ms->encryptiontype = enc_type;
    if (enc_type == ENC_AES128 || enc_type == ENC_AES_SAMPLE) {
        memcpy(ms->enc_aes.key_value, me->enc_aes.key_value, KEYLEN);
        memcpy(ms->enc_aes.iv_value, me->enc_aes.iv_value, KEYLEN);
        free(ms->enc_aes.key_url);
        /* an EXT-X-KEY without URI leaves no key to fetch */
        ms->enc_aes.key_url = me->enc_aes.key_url ? strdup(me->enc_aes.key_url) : NULL;
        if (me->enc_aes.iv_is_static == false) {
            /* RFC 8216 4.3.2.5 requires an explicit IV on the EXT-X-KEY that
             * applies to an EXT-X-MAP, so for the init segment this
             * sequence-number value is a best-effort guess for non-conformant
             * playlists. For a media segment it is the mandated IV. */
            char iv_str[STRLEN_BTS(KEYLEN)];
            uint8_t iv_bin[KEYLEN];
            snprintf(iv_str, STRLEN_BTS(KEYLEN), "%032x\n", ms->sequence_number);
            str_to_bin(iv_bin, iv_str, KEYLEN);
            memcpy(ms->enc_aes.iv_value, iv_bin, KEYLEN);
        }
    }
}

/* ------------------------------------------------------------------------
 * EXT-X-DEFINE (HLS 2nd edition): variables, used as {$name} in URI lines and
 * quoted attribute values. NAME + VALUE defines one; QUERYPARAM="x" takes the
 * value of query parameter x of the playlist's own URL (a token passed on to
 * the child URLs); IMPORT="x" (media playlists) takes variable x of the master
 * playlist. A reference to an unknown variable is left as it is (the request
 * then fails like any other wrong URL).
 * ------------------------------------------------------------------------ */

typedef struct hls_var {
    char *name;
    char *value;
    struct hls_var *next;
} hls_var_t;

/* the master playlist's variables, for IMPORT - one master per run */
static hls_var_t *master_vars = NULL;

static const char *hls_var_get(const hls_var_t *list, const char *name, size_t len)
{
    for (; list; list = list->next) {
        if (strlen(list->name) == len && !strncmp(list->name, name, len)) {
            return list->value;
        }
    }
    return NULL;
}

static void hls_var_set(hls_var_t **list, const char *name, const char *value)
{
    hls_var_t *var = calloc(1, sizeof(hls_var_t));
    if (!var) {
        return;
    }
    var->name = strdup(name);
    var->value = strdup(value);
    if (!var->name || !var->value) {
        free(var->name);
        free(var->value);
        free(var);
        return;
    }
    /* in front: a later definition of the same name wins */
    var->next = *list;
    *list = var;
}

static void hls_var_free(hls_var_t *list)
{
    while (list) {
        hls_var_t *next = list->next;
        free(list->name);
        free(list->value);
        free(list);
        list = next;
    }
}

/* raw (still percent-encoded - it goes back into a URL) value of query
 * parameter name of url, NULL if it has none; malloc'ed */
static char *url_query_param(const char *url, const char *name)
{
    const char *q = url ? strchr(url, '?') : NULL;
    size_t len = strlen(name);
    while (q) {
        q++;
        size_t pair = strcspn(q, "&#");
        if (pair > len && q[len] == '=' && !strncmp(q, name, len)) {
            return strndup(q + len + 1, pair - len - 1);
        }
        q = q[pair] == '&' ? q + pair : NULL;
    }
    return NULL;
}

static bool is_var_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

typedef struct text_buf {
    char *data;
    size_t len;
    size_t cap;
    bool failed;
} text_buf_t;

static void text_put(text_buf_t *b, const char *s, size_t n)
{
    if (b->failed) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->len + n + 1) {
            cap *= 2;
        }
        char *tmp = realloc(b->data, cap);
        if (!tmp) {
            b->failed = true;
            return;
        }
        b->data = tmp;
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

/* One EXT-X-DEFINE line (without the tag) into vars. */
static void parse_define(char *attrs, hls_var_t **vars, const char *url, const hls_var_t *imports)
{
    static bool warned_query = false;
    static bool warned_import = false;
    char *token = NULL;
    char *value = NULL;
    char *name = NULL;
    char *val = NULL;
    char *queryparam = NULL;
    char *import = NULL;

    /* VALUE="" is a valid (empty) value, but next_tag_attrib() skips empty
     * values - looked for in the raw list, before the parse cuts it up */
    bool empty_value = false;
    for (const char *p = attrs; (p = strstr(p, "VALUE=\"\"")) != NULL; p++) {
        if (p == attrs || p[-1] == ',' || p[-1] == ' ') {
            empty_value = true;
            break;
        }
    }

    while (next_tag_attrib(&attrs, &token, &value)) {
        if (!strcmp(token, "NAME")) {
            name = value;
        } else if (!strcmp(token, "VALUE")) {
            val = value;
        } else if (!strcmp(token, "QUERYPARAM")) {
            queryparam = value;
        } else if (!strcmp(token, "IMPORT")) {
            import = value;
        }
    }
    if (name && (val || empty_value)) {
        hls_var_set(vars, name, val ? val : "");
    } else if (queryparam) {
        char *qval = url_query_param(url, queryparam);
        if (qval) {
            hls_var_set(vars, queryparam, qval);
            free(qval);
        } else if (!warned_query) {   /* a live playlist is parsed again on every refresh */
            MSG_WARNING("EXT-X-DEFINE: the playlist URL has no query parameter \"%s\".\n", queryparam);
            warned_query = true;
        }
    } else if (import) {
        const char *ival = hls_var_get(imports, import, strlen(import));
        if (ival) {
            hls_var_set(vars, import, ival);
        } else if (!warned_import) {
            MSG_WARNING("EXT-X-DEFINE: the master playlist defines no \"%s\" to import.\n", import);
            warned_import = true;
        }
    }
}

/* The playlist text with its {$name} references replaced, NULL when it has no
 * EXT-X-DEFINE (nothing to do). url: the playlist's URL (QUERYPARAM); imports:
 * the master's variables (IMPORT); the variables defined here go to *defined
 * (may be NULL). A definition only applies to the lines after it. */
static char *substitute_variables(const char *source, const char *url, const hls_var_t *imports, hls_var_t **defined)
{
    if (!source || !strstr(source, "#EXT-X-DEFINE:")) {
        return NULL;
    }
    hls_var_t *vars = NULL;
    text_buf_t out = {0};
    const char *line = source;

    while (*line) {
        size_t len = strcspn(line, "\n");
        size_t full = len + (line[len] == '\n' ? 1 : 0);
        if (!strncmp(line, "#EXT-X-DEFINE:", 14)) {
            char *attrs = strndup(line + 14, len - 14);
            if (attrs) {
                /* \r of a CRLF playlist off the last value */
                size_t alen = strlen(attrs);
                if (alen && attrs[alen - 1] == '\r') {
                    attrs[alen - 1] = '\0';
                }
                parse_define(attrs, &vars, url, imports);
                free(attrs);
            }
            text_put(&out, line, full);
        } else {
            const char *p = line;
            const char *end = line + full;
            while (p < end) {
                const char *ref = NULL;
                for (const char *s = p; s + 1 < end; s++) {
                    if (s[0] == '{' && s[1] == '$') {
                        ref = s;
                        break;
                    }
                }
                if (!ref) {
                    text_put(&out, p, (size_t)(end - p));
                    break;
                }
                const char *n = ref + 2;
                const char *e = n;
                while (e < end && is_var_name_char(*e)) {
                    e++;
                }
                const char *value = (e < end && *e == '}' && e > n) ? hls_var_get(vars, n, (size_t)(e - n)) : NULL;
                text_put(&out, p, (size_t)(ref - p));
                if (value) {
                    text_put(&out, value, strlen(value));
                    p = e + 1;
                } else {
                    /* unknown: kept as it is */
                    text_put(&out, ref, 2);
                    p = ref + 2;
                }
            }
        }
        line += full;
    }

    if (defined) {
        hls_var_free(*defined);
        *defined = vars;
    } else {
        hls_var_free(vars);
    }
    if (out.failed) {
        free(out.data);
        MSG_ERROR("out of memory\n");
        return NULL;
    }
    return out.data ? out.data : strdup("");
}

static int media_playlist_get_links(hls_media_playlist_t *me)
{
    struct hls_media_segment *map = NULL;
    struct hls_media_segment *ms = NULL;

    /* EXT-X-DEFINE: references replaced before anything is parsed (also on
     * every live refresh); QUERYPARAM reads the URL the playlist was asked
     * for, IMPORT the master's variables */
    char *substituted = substitute_variables(me->source, me->orig_url ? me->orig_url : me->url, master_vars, NULL);
    if (substituted) {
        free(me->source);
        me->source = substituted;
    }

    char *src = me->source;
    int64_t seg_offset = 0;
    int64_t seg_size = -1;
    int64_t timeline_us = 0;   /* start of the next segment, by EXTINF */

    MSG_PRINT("> START media_playlist_get_links\n");

    int i = 0;
    while(src != NULL){
        if (ms == NULL)
        {
            ms = malloc(sizeof(struct hls_media_segment));
            memset(ms, 0x00, sizeof(struct hls_media_segment));
        }

        while ((src = (strchr(src, '\n')))) {
            src++;
            if (*src == '\n') {
                continue;
            }
            if (*src == '\r') {
                continue;
            }
            if (*src == '#') {
                char *tag = strndup(src, strcspn(src, "\r\n"));
                if (tag) {
                    parse_tag(me, ms, tag, &seg_offset, &seg_size);
                    free(tag);
                }

                if (me->last_media_segment && me->last_media_segment->is_map
                        && me->last_media_segment != map) { // a new EXT-X-MAP was just parsed
                    map = me->last_media_segment;

                    map->sequence_number = i + me->first_media_sequence;
                    map->discontinuity_sequence = me->discontinuity_sequence;
                    map->start_us = timeline_us;
                    setup_segment_aes(me, map, me->current_encryptiontype);

                    /* Get full url */
                    extend_url(&(map->url), me->url);
                }
                
                continue;                    
            }
            if (*src == '\0') {
                goto finish;
            }

            /* the URL ends at \r or \n, or at the end of a playlist without a
             * final newline */
            ms->url = strndup(src, strcspn(src, "\r\n"));
            if (!ms->url) {
                goto finish;
            }

            ms->sequence_number = i + me->first_media_sequence;
            ms->discontinuity_sequence = me->discontinuity_sequence;
            ms->start_us = timeline_us;
            if (ms->duration_us <= (uint64_t)(INT64_MAX - timeline_us)) {
                timeline_us += (int64_t)ms->duration_us;
            }
            setup_segment_aes(me, ms, me->current_encryptiontype);

            /* Get full url */
            extend_url(&(ms->url), me->url);

            ms->size = seg_size;
            if (seg_size >= 0) {
                ms->offset = seg_offset;
                seg_offset += seg_size;
                seg_size = -1;
            } else {
                ms->offset = 0;
                seg_offset = 0;
            }

            /* Add new segment to segment list */
            segment_list_append(&(me->first_media_segment), &(me->last_media_segment), ms);
            ms = NULL;
            i += 1;
            break;
        }
    }

finish:

    if (i > 0) {
        me->last_media_sequence = me->first_media_sequence + i - 1;
    }

    /* An EXT-X-MAP that appeared before the EXT-X-KEY it belongs to was
     * parsed while encryption was still off, so setup_segment_aes() gave it
     * no key and it would be written out undecrypted. Back-fill from the
     * final key state - correct for the common single-key playlist; the
     * warning covers anything more exotic. Not for an unsupported METHOD: it
     * would fail the clear init and the clear segments in front of that key. */
    if (me->encryption && (me->encryptiontype == ENC_AES128 || me->encryptiontype == ENC_AES_SAMPLE)) {
        struct hls_media_segment *s = me->first_media_segment;
        while (s) {
            if (s->is_map && s->encryptiontype == ENC_NONE && s->enc_aes.key_url == NULL) {
                MSG_WARNING("EXT-X-MAP before EXT-X-KEY - applying the playlist key to the init segment.\n");
                setup_segment_aes(me, s, me->encryptiontype);
            }
            s = s->next;
        }
    }

    media_segment_cleanup(ms);

    /* Live: the windows of the video and the audio playlist need not start at
     * the same moment, but both end at the live edge - their timelines are
     * counted back from there until media timestamps can pair the segments. */
    if (!me->is_endlist) {
        for (ms = me->first_media_segment; ms; ms = ms->next) {
            ms->start_us -= timeline_us;
        }
    }

    MSG_PRINT("> END media_playlist_get_links\n");

    return 0;
}

static uint64_t get_duration_hls_media_playlist(hls_media_playlist_t *me)
{
    uint64_t duration_ms = 0;
    struct hls_media_segment *ms = me->first_media_segment;
    while(ms) {
        duration_ms += ms->duration_ms;
        ms = ms->next;
    }
    return duration_ms;
}

int handle_hls_media_playlist(hls_media_playlist_t *me)
{
    me->encryption = false;
    me->encryptiontype = ENC_NONE;
    me->current_encryptiontype = ENC_NONE;

    if (!me->source) {
        size_t size = 0;
        long http_code = 0;
        int tries = hls_args.open_max_retries;

        while (tries) {
            http_code = get_hls_data_from_url(me->orig_url, &me->source, &size, STRING, &me->url);
            if (200 != http_code || size == 0) {
                MSG_ERROR("%s %d tries[%d]\n", me->orig_url, (int)http_code, (int)tries);
                --tries;
                sleep(1);
                continue;
            }
            break;
        }
    }

    me->first_media_segment = NULL;
    me->last_media_segment = NULL;
    me->target_duration_ms = 0;
    me->is_endlist = false;
    me->first_media_sequence = 0;
    me->last_media_sequence = 0;
    me->discontinuity_sequence = 0;
    me->live_edge_us = 0;

    if (media_playlist_get_links(me)) {
        MSG_ERROR("Could not parse links. Exiting.\n");
        return 1;
    }
    me->total_duration_ms = get_duration_hls_media_playlist(me);
    return 0;
}

static bool get_next_attrib(char **source, char **tag, char **val)
{
    bool ret = false;
    char *ptr = NULL;
    char *token = NULL;
    char *value = NULL;
    char end_val_marker = '\0';
    char *src = *source;
    while (*src != '\0' && strchr(", \t\n\r", *src)) {
        ++src;
        continue;
    }

    ptr = src;
    while (*ptr != '=' && *ptr != '\0' && !strchr("\n\r", *ptr)) ++ptr;
    if (*ptr != '\0') {
        token = src;
        *ptr = '\0';

        ptr += 1;
        if (*ptr == '"') {
            ++ptr;
            end_val_marker = '"';
        } else {
            end_val_marker = ',';
        }

        value = ptr;
        while (*ptr != end_val_marker && *ptr != '\0' && !strchr("\n\r", *ptr)) ++ptr;
        src = ptr;
        if (*ptr) {
            ++src;
            *ptr = '\0';
        }

        if (*value) {
            *val = value;
            *tag = token;
            ret = true;
        }
        *source = src;
    } else {
        *source = ptr;
    }

    return ret;
}

int handle_hls_master_playlist(struct hls_master_playlist *ma)
{
    bool url_expected = false;
    unsigned int bitrate = 0;
    char *res = NULL;
    char *codecs = NULL;
    char *audio_grp = NULL;

    char *token = NULL;
    char *value = NULL;

    /* EXT-X-DEFINE: references replaced first; the master's variables are
     * kept for IMPORT in its media playlists. QUERYPARAM reads the URL hlsdl
     * was given. */
    char *substituted = substitute_variables(ma->source, hls_args.url, NULL, &master_vars);
    if (substituted) {
        free(ma->source);
        ma->source = substituted;
    }

    char *src = ma->source;
    while(*src != '\0'){
        char *end_ptr = strchr(src, '\n');
        if (!end_ptr) {
            /* last line without a newline - still a variant URL */
            end_ptr = src + strlen(src);
        }
        bool last_line = (*end_ptr == '\0');
        *end_ptr = '\0';
        /* CRLF playlist: the \r would end up in the variant URL */
        if (end_ptr > src && end_ptr[-1] == '\r') {
            end_ptr[-1] = '\0';
        }
        if (*src == '\0') {
            /* a blank line - also one between EXT-X-STREAM-INF and its URI,
             * which used to become the variant URL (the master's directory)
             * while the real URI line after it was dropped */
        } else if (*src == '#') {
            /* attributes in any order (RFC 8216 4.2); next_tag_attrib() goes
             * on past an empty value (X="") instead of dropping the rest */
            if (!strncmp(src, "#EXT-X-STREAM-INF:", 18)) {
                bitrate = 0;
                res = NULL;
                codecs = NULL;
                audio_grp = NULL;
                src += 18;
                while (next_tag_attrib(&src, &token, &value)) {
                    if (!strcmp(token, "BANDWIDTH")) {
                        sscanf(value, "%u", &bitrate);
                    } else if (!strcmp(token, "AUDIO")) {
                        audio_grp = value;
                    } else if (!strcmp(token, "RESOLUTION")) {
                        res = value;
                    } else if (!strcmp(token, "CODECS")) {
                        codecs = value;
                    }
                }
                url_expected = true;
            } else if (!strncmp(src, "#EXT-X-MEDIA:", 13)) {
                /* TYPE may stand anywhere in the list, not only first */
                src += 13;
                char *type = NULL;
                char *grp_id = NULL;
                char *name = NULL;
                char *lang = NULL;
                char *url = NULL;
                bool is_default = false;

                while (next_tag_attrib(&src, &token, &value)) {
                    if (!strcmp(token, "TYPE")) {
                        type = value;
                    } else if (!strcmp(token, "GROUP-ID")) {
                        grp_id = value;
                    } else if (!strcmp(token, "NAME")) {
                        name = value;
                    } else if (!strcmp(token, "LANGUAGE")) {
                        lang = value;
                    } else if (!strcmp(token, "URI")) {
                        url = value;
                    } else if (!strcmp(token, "DEFAULT")) {
                        is_default = !strcmp(value, "YES");
                    }
                }

                /* A rendition without URI is the audio muxed into the variant
                 * itself (usually the original language). It is kept with
                 * url = NULL so that choosing it means "no separate audio" -
                 * dropping it made hlsdl pick the only rendition with a URI,
                 * i.e. another language. */
                if (type && !strcmp(type, "AUDIO") && grp_id && name) {
                    hls_audio_t *audio = calloc(1, sizeof(hls_audio_t));
                    if (audio) {
                        if (url && (audio->url = strdup(url)) != NULL) {
                            extend_url(&(audio->url), ma->url);
                        }
                        audio->grp_id = strdup(grp_id);
                        audio->name = strdup(name);
                        audio->lang = lang ? strdup(lang) : NULL;
                        audio->is_default = is_default;

                        /* appended: "the first one" means the first in the playlist */
                        hls_audio_t **tail = &(ma->audio);
                        while (*tail) {
                            tail = &((*tail)->next);
                        }
                        *tail = audio;
                    }
                }
            }
            /* any other tag (or comment) leaves a pending variant alone - its
             * URI line still follows */
        } else if (url_expected) {
            size_t len = strlen(src);

            // here we will fill new playlist
            hls_media_playlist_t *me = malloc(sizeof(hls_media_playlist_t));
            memset(me, 0x00, sizeof(hls_media_playlist_t));

            me->url = malloc(len + 1);
            memcpy(me->url, src, len);
            me->url[len] = '\0';
            extend_url(&(me->url), ma->url);
            me->bitrate = bitrate;
            me->audio_grp = audio_grp ? strdup(audio_grp) : NULL;
            me->resolution = res ? strdup(res) : strdup("unknown");
            me->codecs = codecs ? strdup(codecs) : strdup("unknown");

            if (ma->media_playlist) {
                me->next = ma->media_playlist;
            }
            ma->media_playlist = me;

            url_expected = false;
        }

        src = last_line ? end_ptr : end_ptr + 1;
    }

    return 0;
}

static int sample_aes_append_av_data(ByteBuffer_t *out, ByteBuffer_t *in, const uint8_t *pcr, uint16_t pid, uint8_t *cont_count)
{
    uint8_t *av_data = in->data;
    uint32_t av_size = in->pos;

    uint8_t ts_header[4] = {TS_SYNC_BYTE, 0x40, 0x00, 0x10};
    ts_header[1] = ((pid >> 8) & 0x1F) | 0x40; // 0x40 - set payload_unit_start_indicator
    ts_header[2] = pid & 0xFF;

    uint8_t adapt_header[8] = {0x00};
    uint8_t adapt_header_size = 0;
    uint32_t payload_size = TS_PACKET_LENGTH - sizeof(ts_header);
    if (pcr[0] & 0x10) {
        adapt_header_size = 8;
        adapt_header[1] = pcr[0] & 0xF0; // set previus flags: discontinuity_indicator, random_access_indicator, elementary_stream_priority_indicator, PCR_flag
        memcpy(adapt_header + 2, pcr + 1, 6);
    } else if (pcr[0] & 0x20) {
        adapt_header_size = 2;
        adapt_header[1] = pcr[0] & 0xF0; // restore flags as described above
    } else if (av_size < payload_size) {
        adapt_header_size = payload_size - av_size == 1 ? 1 : 2;
    }

    payload_size -= adapt_header_size;

    if (adapt_header_size) {
        adapt_header[0] = adapt_header_size - 1; // size without field size
        if (av_size < payload_size) {
            adapt_header[0] += payload_size - av_size;
        }

        if (adapt_header[0]) {
            ts_header[3] = (ts_header[3] & 0xcf) | 0x30; // set addaptation filed flag
        }
    }

    // ts header
    ts_header[3] = (ts_header[3] & 0xf0) | (*cont_count);
    *cont_count = (*cont_count + 1) % 16;
    memcpy(&out->data[out->pos], ts_header, sizeof(ts_header));
    out->pos += sizeof(ts_header);

    // adaptation field
    if (adapt_header_size) {
        memcpy(&out->data[out->pos], adapt_header, adapt_header_size);
        out->pos += adapt_header_size;
    }

    if (av_size < payload_size) {
        uint32_t s;
        for(s=0; s < payload_size - av_size; ++s) {
            out->data[out->pos + s] = 0xff;
        }
        out->pos += payload_size - av_size;
        payload_size = av_size;
    }

    memcpy(&out->data[out->pos], av_data, payload_size);
    out->pos += payload_size;
    av_data += payload_size;
    av_size -= payload_size;

    if (av_size > 0) {
        uint32_t packets_num = av_size / (TS_PACKET_LENGTH - 4);
        uint32_t p;
        ts_header[1] &= 0xBF; // unset payload_unit_start_indicator
        ts_header[3] = (ts_header[3] & 0xcf) | 0x10; // unset addaptation filed flag
        for (p=0; p < packets_num; ++p) {
           ts_header[3] = (ts_header[3] & 0xf0) | (*cont_count);
           *cont_count = (*cont_count + 1) % 16;
           memcpy(&out->data[out->pos], ts_header, sizeof(ts_header));
           memcpy(&out->data[out->pos+4], av_data, TS_PACKET_LENGTH - sizeof(ts_header));
           out->pos += TS_PACKET_LENGTH;
           av_data += TS_PACKET_LENGTH - sizeof(ts_header);
           av_size -= TS_PACKET_LENGTH - sizeof(ts_header);
        }

        ts_header[3] = (ts_header[3] & 0xcf) | 0x30; // set addaptation filed flag to add aligment
        adapt_header[1] = 0; // none flags set, only for alignment
        if (av_size > 0) {
            ts_header[3] = (ts_header[3] & 0xf0) | (*cont_count);
            *cont_count = (*cont_count + 1) % 16;
            // add ts_header
            memcpy(&out->data[out->pos], ts_header, sizeof(ts_header));

            // add adapt header
            adapt_header_size = TS_PACKET_LENGTH - 4 - av_size == 1 ? 1 : 2;
            adapt_header[0] = adapt_header_size - 1; // size without field size
            if (adapt_header[0]) {
                adapt_header[0] +=  TS_PACKET_LENGTH - 4 - 2 - av_size;
            }

            memcpy(&out->data[out->pos+4], adapt_header, adapt_header_size);
            out->pos += 4 + adapt_header_size;

            // add alignment
            if (adapt_header[0]) {
                int32_t s;
                for(s=0; s < adapt_header[0] - 1; ++s) {
                    out->data[out->pos + s] = 0xff;
                }
                out->pos += adapt_header[0] -1;
            }

            // add payload
            memcpy(out->data + out->pos, av_data, av_size);
            out->pos += av_size;
        }
    }

    return 0;
}


static uint8_t * remove_emulation_prev(const uint8_t  *src,
                                       const uint8_t  *src_end,
                                             uint8_t  *dst,
                                             uint8_t  *dst_end)
{
    while (src + 2 < src_end)
        if (!*src && !*(src + 1) && *(src + 2) == 3) {
            *dst++ = *src++;
            *dst++ = *src++;
            src++; // remove emulation_prevention_three_byte
        } else
            *dst++ = *src++;

    while (src < src_end)
        *dst++ = *src++;

    return dst;
}

static int insert_emulation_prev(   const uint8_t   *src,
                                    const uint8_t   *src_end,
                                          uint8_t   *dst,
                                          uint8_t   *dst_end)
{
    int bytes_inserted = 0;
    while (src + 2 < src_end && dst + 3 < dst_end)
        if (!*src && !*(src + 1) && *(src + 2) < 3) {
            *dst++ = *src++;
            *dst++ = *src++;
            *dst++ = 3; // insert emulation_prevention_three_byte
            *dst++ = *src++;
            bytes_inserted++;
        }
        else {
            *dst++ = *src++;
        }

    while (src < src_end)
        *dst++ = *src++;

    return bytes_inserted;
}

static uint8_t *ff_avc_find_startcode_internal(uint8_t *p, uint8_t *end)
{
    uint8_t *a = p + 4 - ((intptr_t)p & 3);

    for (end -= 3; p < a && p < end; p++) {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1)
            return p;
    }

    for (end -= 3; p < end; p += 4) {
        uint32_t x = *(uint32_t*)p;
        if ((x - 0x01010101) & (~x) & 0x80808080) { // generic
            if (p[1] == 0) {
                if (p[0] == 0 && p[2] == 1)
                    return p;
                if (p[2] == 0 && p[3] == 1)
                    return p+1;
            }
            if (p[3] == 0) {
                if (p[2] == 0 && p[4] == 1)
                    return p+2;
                if (p[4] == 0 && p[5] == 1)
                    return p+3;
            }
        }
    }

    for (end += 3; p < end; p++) {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1)
            return p;
    }

    return end + 3;
}

static uint8_t *ff_avc_find_startcode(uint8_t *p, uint8_t *end){
    uint8_t *out= ff_avc_find_startcode_internal(p, end);
    if(p<out && out<end && !out[-1]) out--;
    return out;
}

/* SAMPLE-AES restarts the CBC chain for every NAL unit / audio frame. One
 * cipher context, re-initialised each time, instead of allocating and freeing
 * one per frame. Used from the downloading thread only; lives until exit. */
static void *sample_aes_ctx(void)
{
    static void *ctx = NULL;
    if (!ctx) {
        ctx = AES128_CBC_CTX_new();
        if (!ctx) {
            MSG_ERROR("out of memory\n");
        }
    }
    return ctx;
}

static int sample_aes_decrypt_nal_units(hls_media_segment_t *s, uint8_t *buf_in, int size)
{
    uint8_t *end = buf_in + size;
    uint8_t *nal_start;
    uint8_t *nal_end;
    uint8_t* nal_new_start = NULL;
    int      nal_new_allocated = 0;
    end = remove_emulation_prev(buf_in, end, buf_in, end);

    nal_start = ff_avc_find_startcode(buf_in, end);
    for (;;) {
        while (nal_start < end && !*(nal_start++));
        if (nal_start == end)
            break;

        nal_end = ff_avc_find_startcode(nal_start, end);
        int nal_unit_type = *nal_start & 0x1F;
        int nal_size = nal_end - nal_start;
        // NAL unit with length of 48 bytes or fewer is completely unencrypted.
        void *ctx = sample_aes_ctx();
        if ((nal_unit_type == 1 || nal_unit_type == 5) && nal_size > 48 && ctx) {
            uint8_t* nal_start_bkup = nal_start;
            nal_start += 32;
            AES128_CBC_DecryptInit(ctx, s->enc_aes.key_value, s->enc_aes.iv_value, false);
            while (nal_start + 16 < nal_end) {
                AES128_CBC_DecryptUpdate(ctx, nal_start, nal_start, 16);
                nal_start += 16 * 10; // Each 16-byte block of encrypted data is followed by up to nine 16-byte blocks of unencrypted data.
            }
            nal_start = nal_start_bkup;
        }
        int bytes_inserted = 0;
        if (nal_size) {
            int nal_new_maxsize = nal_size * 4 / 3;
            if (nal_new_maxsize > nal_new_allocated) {
                uint8_t *tmp = realloc(nal_new_start, nal_new_maxsize);
                if (!tmp) {
                    MSG_ERROR("out of memory\n");
                    break;
                }
                nal_new_start = tmp;
                nal_new_allocated = nal_new_maxsize;
            }
            bytes_inserted = insert_emulation_prev(nal_start, nal_end, nal_new_start, nal_new_start + nal_new_maxsize);
        }
        if (bytes_inserted) {
            memmove(nal_end + bytes_inserted, nal_end, end - nal_end);
            memcpy(nal_start, nal_new_start, nal_size + bytes_inserted);
            nal_start = nal_end + bytes_inserted;
            end += bytes_inserted;
        }
        else
            nal_start = nal_end;
    }
    free(nal_new_start);
    return (int)(end - buf_in);
}

static int sample_aes_decrypt_audio_data(hls_media_segment_t *s, uint8_t *ptr, uint32_t size, audiotype_t audio_codec)
{
    bool (* get_next_frame)(const uint8_t **, const uint8_t *, uint32_t *);
    switch (audio_codec)
    {
    case AUDIO_ADTS:
        get_next_frame = adts_get_next_frame;
        break;
    case AUDIO_AC3:
        get_next_frame = ac3_get_next_frame;
        break;
    case AUDIO_EC3:
        get_next_frame = ec3_get_next_frame;
        break;
    case AUDIO_UNKNOWN:
    default:
        MSG_ERROR("Wrong audio_codec! Should never happen here > EXIT!\n");
        exit(1);
    }

    uint8_t *audio_frame = ptr;
    uint8_t *end_ptr = ptr + size;
    uint32_t frame_length = 0;
    while (get_next_frame((const uint8_t **)&audio_frame, end_ptr, &frame_length)) {
        // The IV must be reset at the beginning of every packet.
        uint8_t leaderSize = 0;

        if (audio_codec == AUDIO_ADTS) {
            // ADTS headers can contain CRC checks.
            // If the CRC check bit is 0, CRC exists.
            //
            // Header (7 or 9 byte) + unencrypted leader (16 bytes)
            leaderSize = (audio_frame[1] & 0x01) ? 23 : 25;
        } else { // AUDIO_AC3, AUDIO_EC3
            // AC3 Audio is untested. Sample streams welcome.
            //
            // unencrypted leader
            leaderSize = 16;
        }

        int tmp_size = frame_length > leaderSize ? (frame_length - leaderSize) & 0xFFFFFFF0  : 0;
        void *ctx = sample_aes_ctx();
        if (tmp_size && ctx) {
            AES128_CBC_DecryptInit(ctx, s->enc_aes.key_value, s->enc_aes.iv_value, false);
            AES128_CBC_DecryptUpdate(ctx, audio_frame + leaderSize, audio_frame + leaderSize, tmp_size);
        }

        audio_frame += frame_length;
    }

    return 0;
}


static int sample_aes_handle_pes_data(hls_media_segment_t *s, ByteBuffer_t *out, ByteBuffer_t *in, uint8_t *pcr, uint16_t pid, audiotype_t audio_codec, uint8_t *counter)
{
    uint16_t pes_header_size = 0;
    // we need to skip PES header it is not part of NAL unit
    if (in->pos <= PES_HEADER_SIZE || in->data[0] != 0x00 || in->data[1] != 0x00 || in->data[2] != 0x01) {
        MSG_ERROR("Wrong or missing PES header!\n");
        return -1;
    }

    pes_header_size = in->data[8] + 9;
    if (pes_header_size >= in->pos) {
        MSG_ERROR("Wrong PES header size %hu!\n", pes_header_size);
        return -1;
    }

    if (AUDIO_UNKNOWN == audio_codec) {
        // handle video data in NAL units
        int size = sample_aes_decrypt_nal_units(s, in->data + pes_header_size, in->pos - pes_header_size) + pes_header_size;

        // to check if I did not any mistake in offset calculation
        if (size > in->pos) {
            MSG_ERROR("NAL size after decryption is grater then before - before: %d, after: %d - should never happen!\n", size, in->pos);
            exit(-1);
        }

        // output size could be less then input because the start code emulation prevention could be removed if available
        if (size < in->pos) {
            // we need to update size in the PES header if it was set
            int32_t payload_size = ((uint16_t)(in->data[4]) << 8) | in->data[5];
            if (payload_size > 0) {
                payload_size -=  in->pos - size;
                in->data[4] = (payload_size >> 8) & 0xff;
                in->data[5] = payload_size & 0xff;
            }
            in->pos = size;
        }
    } else {
        sample_aes_decrypt_audio_data(s, in->data + pes_header_size, in->pos - pes_header_size, audio_codec);
    }

    return sample_aes_append_av_data(out, in, pcr, pid, counter);
}

/* 1: no key or no memory - the segment cannot be used; < 0: it is written
 * as it is (no PMT, no audio/video stream found) */
static int decrypt_sample_aes(hls_media_segment_t *s, ByteBuffer_t *buf)
{
    int ret = 0;
    /* without the key the "decrypted" data would be garbage */
    if (fill_key_value(&(s->enc_aes))) {
        return 1;
    }
    if (buf->len > TS_PACKET_LENGTH && buf->data[0] == TS_SYNC_BYTE) {
        pmt_data_t pmt = {0};
        if (find_pmt(buf->data, buf->len, &pmt)) {
            bool write_pmt = true;
            uint16_t audio_PID = PID_UNSPEC;
            uint16_t video_PID = PID_UNSPEC;
            audiotype_t audio_codec = AUDIO_UNKNOWN;
            uint32_t i;
            // https://developer.apple.com/library/archive/documentation/AudioVideo/Conceptual/HLS_Sample_Encryption/TransportStreamSignaling/TransportStreamSignaling.html
            for (i=0; i < pmt.component_num; ++i) {
                uint8_t stream_type = pmt.components[i].stream_type;
                switch (stream_type) {
                    case 0xdb:
                        video_PID = pmt.components[i].elementary_PID;
                        stream_type = 0x1B; // AVC video stream as defined in ITU-T Rec. H.264 | ISO/IEC 14496-10 Video, or AVC base layer of an HEVC video stream as defined in ITU-T H.265 | ISO/IEC 23008-2
                        break;
                    case 0xcf:
                        audio_codec = AUDIO_ADTS;
                        audio_PID = pmt.components[i].elementary_PID;
                        stream_type = 0x0F; // ISO/IEC 13818-7 Audio with ADTS transport syntax
                        break;
                    case 0xc1:
                        audio_codec = AUDIO_AC3;
                        audio_PID = pmt.components[i].elementary_PID;
                        stream_type = 0x81; // User Private / AC-3 (ATSC)
                        break;
                    case 0xc2:
                        audio_codec = AUDIO_EC3;
                        audio_PID = pmt.components[i].elementary_PID;
                        stream_type = 0x87; // User Private / E-AC-3 (ATSC)
                        break;
                    default:
                        MSG_DBG("Unknown component type: 0x%02hhx, pid: 0x%03hx\n", pmt.components[i].stream_type, pmt.components[i].elementary_PID);
                        break;
                }

                if (stream_type != pmt.components[i].stream_type) {
                    // we update stream type to reflect unencrypted data
                    pmt.components[i].stream_type = stream_type;
                    pmt.data[pmt.components[i].offset] = stream_type;
                }
            }

            if (audio_PID != PID_UNSPEC || video_PID != PID_UNSPEC) {
                uint8_t audio_counter = 0;
                uint8_t video_counter = 0;
                uint8_t audio_pcr[7] = {0}; // first byte is adaptation filed flags
                uint8_t video_pcr[7] = {0}; // - || -
                ByteBuffer_t outBuffer = {NULL};
                outBuffer.data = malloc((size_t)buf->len * 4 / 3);
                outBuffer.len = buf->len;

                ByteBuffer_t audioBuffer = {NULL};
                ByteBuffer_t videoBuffer = {NULL};

                if (audio_PID != PID_UNSPEC) {
                    audioBuffer.data = malloc(buf->len);
                    audioBuffer.len = buf->len;
                }

                if (video_PID != PID_UNSPEC) {
                    videoBuffer.data = malloc((size_t)buf->len * 4 / 3);    // reserve space for emulation_prevention_three_byte
                    videoBuffer.len = buf->len;
                }

                /* the copies below write into these buffers unchecked */
                if (!outBuffer.data
                    || (audio_PID != PID_UNSPEC && !audioBuffer.data)
                    || (video_PID != PID_UNSPEC && !videoBuffer.data)) {
                    MSG_ERROR("out of memory\n");
                    free(outBuffer.data);
                    free(audioBuffer.data);
                    free(videoBuffer.data);
                    return 1;
                }

                // collect all audio and video data
                uint32_t packet_id = 0;
                uint8_t *ptr = buf->data;
                uint8_t *end = ptr + buf->len;
                while (ptr + TS_PACKET_LENGTH <= end) {
                    if (*ptr != TS_SYNC_BYTE) {
                        MSG_WARNING("Expected sync byte but got 0x%02hhx!\n", *ptr);
                        ptr += 1;
                        continue;
                    }
                    ts_packet_t packed = {0};
                    parse_ts_packet(ptr, &packed);

                    if (packed.pid == pmt.pid) {
                        if (write_pmt) {
                            write_pmt = false;
                            pmt_update_crc(&pmt);
                            memcpy(&outBuffer.data[outBuffer.pos], pmt.data, TS_PACKET_LENGTH);
                            outBuffer.pos += TS_PACKET_LENGTH;
                        }
                    } else if (packed.pid == audio_PID || packed.pid == video_PID) {
                        ByteBuffer_t *pCurrBuffer = packed.pid == audio_PID ? &audioBuffer : &videoBuffer;
                        uint8_t *pcr = packed.pid == audio_PID ? audio_pcr : video_pcr;
                        uint8_t *counter = packed.pid == audio_PID ? &audio_counter : &video_counter;

                        if (packed.unitstart) {
                            // consume previous data if any
                            if (pCurrBuffer->pos) {
                                sample_aes_handle_pes_data(s, &outBuffer, pCurrBuffer, pcr, packed.pid, packed.pid == audio_PID ? audio_codec : AUDIO_UNKNOWN, counter);
                            }

                            if ((packed.afc & 2) && (ptr[5] & 0x10)) { // remember PCR if available
                                memcpy(pcr, ptr + 4 + 1, 7);
                            } else if ((packed.afc & 2) && (ptr[5] & 0x20)) { // remember discontinuity_indicator if set
                                pcr[0] = ptr[5];
                            } else {
                                pcr[0] = 0;
                            }
                            pCurrBuffer->pos = 0;
                        }

                        if (packed.payload_offset < TS_PACKET_LENGTH) {
                            memcpy(&(pCurrBuffer->data[pCurrBuffer->pos]), ptr + packed.payload_offset, TS_PACKET_LENGTH - packed.payload_offset);
                            pCurrBuffer->pos += TS_PACKET_LENGTH - packed.payload_offset;
                        }
                    } else {
                        memcpy(&outBuffer.data[outBuffer.pos], ptr, TS_PACKET_LENGTH);
                        outBuffer.pos += TS_PACKET_LENGTH;
                    }

                    ptr += TS_PACKET_LENGTH;
                    packet_id += 1;
                }

                if (audioBuffer.pos) {
                    sample_aes_handle_pes_data(s, &outBuffer, &audioBuffer, audio_pcr, audio_PID, audio_codec, &audio_counter);
                }

                if (videoBuffer.pos) {
                    sample_aes_handle_pes_data(s, &outBuffer, &videoBuffer, video_pcr, video_PID, AUDIO_UNKNOWN, &video_counter);
                }

                if (outBuffer.pos > buf->len ) {
                    MSG_ERROR("decrypt_sample_aes - buffer overflow detected!\n");
                    exit(-1);
                }

                free(videoBuffer.data);
                free(audioBuffer.data);

                // replace encrypted data with decrypted one
                free(buf->data);
                buf->data = outBuffer.data;
                buf->len = outBuffer.pos;
            } else {
                MSG_WARNING("None audio nor video component found!\n");
                ret = -3;
            }
        } else {
            MSG_WARNING("PMT could not be found!\n");
            ret = -2;
        }
    } else {
        MSG_WARNING("Unknown segment type!\n");
        ret = -1;
    }

    return ret;
}

static int decrypt_aes128(hls_media_segment_t *s, ByteBuffer_t *buf)
{
    // The AES128 method encrypts whole segments.
    // Simply decrypting them is enough.
    // Without the key, or with data that is no whole number of cipher blocks
    // (cut transfer, or no ciphertext at all), the result is garbage.
    if (fill_key_value(&(s->enc_aes)) || buf->len <= 0 || buf->len % KEYLEN) {
        return 1;
    }

    void *ctx = AES128_CBC_CTX_new();
    /* some AES-128 encrypted segments could be not correctly padded
     * and decryption with padding will fail - example stream with such problem is welcome
     * From other hand dump correctly padded segment will contain trashes, which will cause many
     * errors during processing such TS, for example by DVBInspector,
     * if padding will be not removed.
     */
#if 1
    int out_size = 0;
    int decrypted = ctx && AES128_CBC_DecryptInit(ctx, s->enc_aes.key_value, s->enc_aes.iv_value, true);
    if (decrypted) {
        /* A bad padding block is only logged: the data before it is fine, and
         * such segments played before - failing the download on it would
         * break streams that work today. */
        AES128_CBC_DecryptPadded(ctx, buf->data, buf->data, buf->len, &out_size);
    }
    // decoded data size could be less then input because of the padding
    buf->len = out_size;
#else
    int decrypted = 1;
    AES128_CBC_DecryptInit(ctx, s->enc_aes.key_value, s->enc_aes.iv_value, false);
    AES128_CBC_DecryptUpdate(ctx, buf->data, buf->data, buf->len);
#endif
    AES128_CBC_free(ctx);
    /* nothing left after the padding is no segment either */
    return (decrypted && buf->len > 0) ? 0 : 1;
}

/* Drops the segments of pl in front of start, but keeps the EXT-X-MAP in force
 * at start (the last one of the dropped part) right in front of it - its tag
 * may stand several segments earlier in the live window. */
static void trim_live_before(hls_media_playlist_t *pl, hls_media_segment_t *start)
{
    if (!start) {
        return;
    }
    hls_media_segment_t *map = NULL;
    while (pl->first_media_segment && pl->first_media_segment != start) {
        hls_media_segment_t *s = pl->first_media_segment;
        pl->first_media_segment = s->next;
        if (s->is_map) {
            media_segment_cleanup(map);
            map = s;
        } else {
            media_segment_cleanup(s);
        }
    }
    start->prev = map;
    if (map) {
        map->prev = NULL;
        map->next = start;
        pl->first_media_segment = map;
    }
}

/* The live stream was restarted with lower media sequence numbers (see
 * hls_playlist_update_thread()). Called with the playlist mutex held, before
 * the new segments are spliced in: drops what is still queued from the old
 * stream (those URLs are gone or reused by the new one - fetching them cost up
 * to -w retries each), lowers me->last_media_sequence so that the splice takes
 * the new segments from three target durations before the end, and puts the
 * EXT-X-MAP in force there right in front of them (the splice only takes a map
 * that directly precedes the first new segment). */
static void follow_restarted_playlist(hls_media_playlist_t *me, hls_media_playlist_t *new_me)
{
    uint64_t target_ms = new_me->target_duration_ms ? new_me->target_duration_ms : me->target_duration_ms;
    uint64_t duration_ms = 0;
    struct hls_media_segment *start = NULL;
    struct hls_media_segment *s;

    for (s = new_me->last_media_segment; s; s = s->prev) {
        if (s->is_map) {
            continue;
        }
        start = s;
        duration_ms += s->duration_ms;
        if (duration_ms >= 3 * target_ms) {
            break;
        }
    }
    if (!start) {
        return;
    }
    MSG_WARNING("Media sequence went back from %d to %d - following the restarted stream from segment %d.\n",
                me->last_media_sequence, new_me->last_media_sequence, start->sequence_number);

    trim_live_before(new_me, start);
    /* the old stream's segments the download has not taken yet */
    while (me->first_media_segment) {
        struct hls_media_segment *old = me->first_media_segment;
        me->first_media_segment = old->next;
        media_segment_cleanup(old);
    }
    me->last_media_segment = NULL;

    /* timestamps start over: the A/V merge works its PMT out again. Every
     * segment queued from now on carries the new restart count: the live
     * audio pairing tells the streams apart by it, and a segment of the old
     * stream that is being fetched right now is not retried any more. */
    start->discontinuity = true;
    me->restart_gen++;
    /* the new stream's timeline goes on from where it is spliced in */
    me->live_edge_us = start->start_us;
    me->last_media_sequence = start->sequence_number - 1;
}

static void *hls_playlist_update_thread(void *arg)
{
#ifndef _MSC_VER
    char threadname[50];
    strncpy(threadname, __func__, sizeof(threadname));
    threadname[49] = '\0';
#if !defined(__APPLE__) && !defined(__MINGW32__) && !defined(__CYGWIN__)
    prctl(PR_SET_NAME, (unsigned long)&threadname);
#endif
#endif

    hls_playlist_updater_params *updater_params = arg;

    hls_media_playlist_t *me = updater_params->media_playlist;
    pthread_mutex_t *media_playlist_mtx         = (pthread_mutex_t *)(updater_params->media_playlist_mtx);

    pthread_cond_t  *media_playlist_refresh_cond = (pthread_cond_t *)(updater_params->media_playlist_refresh_cond);
    pthread_cond_t  *media_playlist_empty_cond   = (pthread_cond_t *)(updater_params->media_playlist_empty_cond);

    void *session = init_hls_session();
    set_timeout_session(session, 2L, 3L);
    bool is_endlist = false;
    //char *url = NULL;
    int refresh_delay_s = 0;

    // no lock is needed here because download_live_hls not change this fields
    //pthread_mutex_lock(media_playlist_mtx);
    is_endlist = me->is_endlist;
    if (hls_args.refresh_delay_sec < 0) {
        refresh_delay_s = (int)(me->target_duration_ms / 1000);
        //pthread_mutex_unlock(media_playlist_mtx);

        if (refresh_delay_s > HLSDL_MAX_REFRESH_DELAY_SEC) {
            refresh_delay_s = HLSDL_MAX_REFRESH_DELAY_SEC;
        } else if (refresh_delay_s < HLSDL_MIN_REFRESH_DELAY_SEC) {
            refresh_delay_s = HLSDL_MIN_REFRESH_DELAY_SEC;
        }
    } else {
        refresh_delay_s = hls_args.refresh_delay_sec;
    }

    struct timespec ts;
    memset(&ts, 0x00, sizeof(ts));
    /* refreshes in a row that failed / that went back in media sequence */
    int failed_refreshes = 0;
    int backward_refreshes = 0;
    /* refreshes in a row answered 404 / 410 (HLSDL_LIVE_GONE_REFRESHES) */
    int gone_refreshes = 0;
    /* me->url is where the last refresh was redirected to; when that keeps
     * failing (an expired token in the redirect target) the original url is
     * asked again, as on the first request */
    bool use_orig_url = false;
    MSG_VERBOSE("Update thread started\n");
    while (!is_endlist) {
        // download live hls can interrupt waiting
        ts.tv_sec =  time(NULL) + refresh_delay_s;
        /* the download ends this thread with stop_updater_thread(), never
         * with pthread_cancel() (which could leave the mutex locked) */
        pthread_mutex_lock(media_playlist_mtx);
        if (!updater_params->stop) {
            pthread_cond_timedwait(media_playlist_refresh_cond, media_playlist_mtx, &ts);
        }
        bool stop = updater_params->stop;
        pthread_mutex_unlock(media_playlist_mtx);
        if (stop) {
            break;
        }

        // update playlist
        hls_media_playlist_t new_me;
        memset(&new_me, 0x00, sizeof(new_me));

        size_t size = 0;
        char *list_url = (use_orig_url && me->orig_url) ? me->orig_url : me->url;
        MSG_PRINT("> START DOWNLOAD LIST url[%s]\n", list_url);
        long http_code = get_data_from_url_with_session(&session, list_url, &new_me.source, &size, STRING, &(new_me.url), -1, -1);
        MSG_PRINT("> END DOWNLOAD LIST\n");
        /* EXT-X-DEFINE:QUERYPARAM reads the URL the playlist is asked for, not
         * where a redirect took it (that one may have no query) */
        new_me.orig_url = strdup(me->orig_url ? me->orig_url : list_url);
        if (200 == http_code && 0 == media_playlist_get_links(&new_me)) {
            failed_refreshes = 0;
            gone_refreshes = 0;
            if (use_orig_url && new_me.url) {
                char *url = strdup(new_me.url);
                if (url) {
                    pthread_mutex_lock(media_playlist_mtx);
                    free(me->url);
                    me->url = url;
                    pthread_mutex_unlock(media_playlist_mtx);
                }
                use_orig_url = false;
            }
            // no mutex is needed here because download_live_hls not change this fields
            if (new_me.is_endlist ||
                new_me.first_media_sequence != me->first_media_sequence ||
                new_me.last_media_sequence != me->last_media_sequence)
            {
                bool list_extended = false;
                // we need to update list
                pthread_mutex_lock(media_playlist_mtx);
                int old_first_media_sequence = me->first_media_sequence;
                me->is_endlist = new_me.is_endlist;
                is_endlist = new_me.is_endlist;
                me->first_media_sequence = new_me.first_media_sequence;

                /* Media sequence numbers went back: either a stale copy from
                 * another CDN edge (ignored - it has nothing new) or a restart
                 * of the encoder / restream, after which no number ever gets
                 * past the old last one and the download would wait forever.
                 * A restart is taken at once for a clear jump - the new window
                 * lies below the old one by more than twice its length - and
                 * otherwise when the numbers stay back for three refreshes in a
                 * row (a stale edge a little behind must not make the download
                 * repeat a window); it then goes on from three target
                 * durations before the new end. */
                if (new_me.last_media_sequence < me->last_media_sequence) {
                    int window = new_me.last_media_sequence - new_me.first_media_sequence + 1;
                    bool clear_jump = new_me.last_media_sequence < old_first_media_sequence
                                   && old_first_media_sequence - new_me.last_media_sequence > 2 * window;
                    backward_refreshes++;
                    if (new_me.last_media_segment && (clear_jump || backward_refreshes >= 3)) {
                        follow_restarted_playlist(me, &new_me);
                        backward_refreshes = 0;
                    }
                } else {
                    backward_refreshes = 0;
                }

                if (new_me.last_media_sequence > me->last_media_sequence)
                {
                    // add new segments
                    struct hls_media_segment *ms = new_me.first_media_segment;
                    while (ms) {
                        /* Only splice in genuinely new media segments -
                         * re-queuing the whole window on every refresh would
                         * re-download it all. An EXT-X-MAP right in front of
                         * the first new segment is the init those segments
                         * need (a new one after a discontinuity) and goes
                         * along; the writer drops it when it is the init it
                         * already wrote. Maps further on come with the rest
                         * of the list. */
                        if (!ms->is_map && ms->sequence_number > me->last_media_sequence) {
                            if (ms->prev && ms->prev->is_map) {
                                ms = ms->prev;
                            }
                            if (ms->prev) {
                                ms->prev->next = NULL;
                            }
                            ms->prev = NULL;

                            if (me->last_media_segment) {
                                /* keep the queue doubly linked */
                                ms->prev = me->last_media_segment;
                                me->last_media_segment->next = ms;
                            } else {
                                assert(me->first_media_segment == NULL);
                                me->first_media_segment = ms;
                            }

                            me->last_media_segment = new_me.last_media_segment;
                            me->last_media_sequence = new_me.last_media_sequence;

                            if (ms == new_me.first_media_segment) {
                                // all segments are new
                                new_me.first_media_segment = NULL;
                                new_me.last_media_segment = NULL;
                            }

                            while (ms) {
                                me->total_duration_ms += ms->duration_ms;
                                ms->restart_gen = me->restart_gen;
                                /* the segments go on the timeline behind the
                                 * ones already queued */
                                ms->start_us = me->live_edge_us;
                                if (me->live_edge_us <= INT64_MAX - (int64_t)ms->duration_us) {
                                    me->live_edge_us += (int64_t)ms->duration_us;
                                }
                                ms = ms->next;
                            }

                            list_extended = true;
                            break;
                        }

                        ms = ms->next;
                    }
                }
                /* an ENDLIST without new segments must wake the downloader
                 * too, or it waits forever on an empty queue after this thread
                 * has ended */
                if (list_extended || is_endlist) {
                    pthread_cond_signal(media_playlist_empty_cond);
                }
                pthread_mutex_unlock(media_playlist_mtx);
            }
        } else {
            MSG_WARNING("Fail to update playlist \"%s\". http_code[%d].\n", list_url, (int)http_code);
            if (++failed_refreshes >= 3 && !use_orig_url && me->orig_url && strcmp(me->orig_url, me->url)) {
                MSG_WARNING("The playlist keeps failing - asking the original url again.\n");
                use_orig_url = true;
            }
            gone_refreshes = (404 == http_code || 410 == http_code) ? gone_refreshes + 1 : 0;
            if (gone_refreshes >= HLSDL_LIVE_GONE_REFRESHES) {
                /* ended like an ENDLIST: the segments still queued are
                 * written, then the download finishes normally (exit 0) */
                MSG_WARNING("The live playlist is gone (http_code[%d] %d times in a row) - the stream has ended.\n",
                            (int)http_code, gone_refreshes);
                pthread_mutex_lock(media_playlist_mtx);
                me->is_endlist = true;
                is_endlist = true;
                pthread_cond_signal(media_playlist_empty_cond);
                pthread_mutex_unlock(media_playlist_mtx);
                media_playlist_cleanup(&new_me);
                break;
            }
            clean_http_session(session);
            sleep(1);
            session = init_hls_session();
            set_timeout_session(session, 2L, 15L);
            set_fresh_connect_http_session(session, 1);
        }
        media_playlist_cleanup(&new_me);
    }

    clean_http_session(session);
    pthread_exit(NULL);
    return NULL;
}

/* An fMP4 / CMAF segment starts with an ISO-BMFF box: <4-byte size><4-byte
 * type>. A TS segment starts with the 0x47 sync byte. */
static bool buffer_is_fmp4(const struct ByteBuffer *buf)
{
    if (!buf || !buf->data || buf->len < 8) {
        return false;
    }
    const uint8_t *d = (const uint8_t *)buf->data;
    if (d[0] == 0x47) {
        return false;   /* MPEG-2 TS sync byte - definitely not fMP4 */
    }
    const uint8_t *t = d + 4;
    return !memcmp(t, "ftyp", 4) || !memcmp(t, "styp", 4)
        || !memcmp(t, "moof", 4) || !memcmp(t, "moov", 4)
        || !memcmp(t, "sidx", 4) || !memcmp(t, "emsg", 4);
}

/* Called once, after the first EXT-X-MAP or media segment has been fetched.
 * Sets me->media_type and rejects the combinations hlsdl cannot produce a
 * usable file for. Returns non-zero to abort the download. */
static int detect_media_type(hls_media_playlist_t *me, const struct ByteBuffer *first)
{
    if (me->media_type != MEDIA_TYPE_UNKNOWN) {
        return 0;
    }
    me->media_type = buffer_is_fmp4(first) ? MEDIA_TYPE_FMP4 : MEDIA_TYPE_TS;

    if (me->media_type == MEDIA_TYPE_FMP4) {
        MSG_VERBOSE("Fragmented MP4 stream.\n");
        if (me->encryption && (me->encryptiontype == ENC_AES_SAMPLE
                            || me->encryptiontype == ENC_AES_SAMPLE_CTR)) {
            MSG_ERROR("SAMPLE-AES encrypted fragmented MP4 is not supported by "
                      "hlsdl - use a remuxer (e.g. ffmpeg).\n");
            MSG_API("{\"error_code\":-1, \"error_msg\":\"fmp4-sample-aes\"}\n");
            return 1;
        }
    }
    return 0;
}

/* Segments that are real PNG images with the MPEG-TS hidden in their pixels
 * (11.2026: live streams on TikTok's image CDN and on hls.st). The image is
 * decoded like a browser's canvas would: IDAT inflated, the filter of every
 * row undone, the alpha byte of every pixel dropped. The pixel bytes are then
 * either "KWP1" + a 32-bit big-endian length + the TS data, or the TS data
 * cut to the length held in a private "kwLn" chunk, or - neither there - TS
 * packets up to the zero padding of the last rows. The older trick - a small
 * PNG with the TS data behind its IEND chunk - is left to the cut below.
 * Only 8-bit, non-interlaced grey / RGB / grey+alpha / RGBA images qualify. */
#define PIXEL_PNG_MAX_RAW (256u * 1024u * 1024u)

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int png_paeth(int a, int b, int c)
{
    int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
    if (pa <= pb && pa <= pc) {
        return a;
    }
    return pb <= pc ? b : c;
}

/* 1: seg now holds the TS data of a pixel PNG; 0: no such PNG; -1: a PNG
 * that could not be decoded. Nothing is changed unless 1 - the caller then
 * goes on with the image head cut as before. */
static int decode_pixel_png(struct ByteBuffer *seg)
{
    static bool warned = false;
    const uint8_t *d = seg->data;
    size_t len = (size_t)seg->len;

    if (len < 8 + 25 || memcmp(d, "\x89PNG\r\n\x1a\n", 8)) {
        return 0;
    }

    /* pass 1: header, payload length chunk, IDAT size; stop at IEND */
    uint32_t width = 0, height = 0;
    int depth = 0, color = -1, interlace = 0;
    int64_t kwln = -1;
    size_t idat_size = 0, pos = 8;
    bool ihdr = false;
    while (pos + 12 <= len) {
        uint32_t clen = read_be32(d + pos);
        const uint8_t *type = d + pos + 4, *body = d + pos + 8;
        if (clen > len - pos - 12) {
            return 0;   /* truncated: not a complete image */
        }
        if (!memcmp(type, "IHDR", 4) && clen >= 13) {
            width = read_be32(body);
            height = read_be32(body + 4);
            depth = body[8];
            color = body[9];
            interlace = body[12];
            ihdr = true;
        } else if (!memcmp(type, "kwLn", 4) && clen == 4) {
            kwln = read_be32(body);
        } else if (!memcmp(type, "IDAT", 4)) {
            idat_size += clen;
        } else if (!memcmp(type, "IEND", 4)) {
            if (pos + 12 < len && d[pos + 12] == TS_SYNC_BYTE) {
                return 0;   /* TS data behind the image: the old trick */
            }
            break;
        }
        pos += 12 + (size_t)clen;
    }
    int bpp = color == 0 ? 1 : color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 0;
    if (!ihdr || depth != 8 || interlace || !bpp || !idat_size || !width || !height) {
        return 0;
    }
    uint64_t stride = (uint64_t)width * (uint64_t)bpp;
    uint64_t raw_size = (stride + 1) * (uint64_t)height;
    if (raw_size > PIXEL_PNG_MAX_RAW) {
        MSG_WARNING("PNG segment of %ux%u is too large to decode.\n", width, height);
        return -1;
    }

    /* pass 2: inflate the IDAT chunks one after the other */
    uint8_t *raw = malloc((size_t)raw_size);
    if (!raw) {
        return -1;
    }
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK) {
        free(raw);
        return -1;
    }
    zs.next_out = raw;
    zs.avail_out = (uInt)raw_size;
    int zret = Z_OK;
    pos = 8;
    while (pos + 12 <= len && zret == Z_OK) {
        uint32_t clen = read_be32(d + pos);
        if (!memcmp(d + pos + 4, "IEND", 4)) {
            break;
        }
        if (!memcmp(d + pos + 4, "IDAT", 4) && clen) {
            zs.next_in = (Bytef *)(d + pos + 8);
            zs.avail_in = clen;
            while (zs.avail_in && zret == Z_OK) {
                zret = inflate(&zs, Z_NO_FLUSH);
                if (zret == Z_OK && !zs.avail_out && zs.avail_in) {
                    zret = Z_BUF_ERROR;   /* more data than the image holds */
                }
            }
        }
        pos += 12 + (size_t)clen;
    }
    size_t got = (size_t)raw_size - zs.avail_out;
    inflateEnd(&zs);
    if ((zret != Z_OK && zret != Z_STREAM_END) || got != (size_t)raw_size) {
        MSG_WARNING("PNG segment could not be inflated (%d, %zu of %" PRIu64 " bytes).\n", zret, got, raw_size);
        free(raw);
        return -1;
    }

    /* undo the row filters in place, then keep the colour bytes of every
     * pixel (the alpha byte goes) */
    int keep = (color == 4 || color == 6) ? bpp - 1 : bpp;
    size_t out_size = (size_t)width * (size_t)height * (size_t)keep;
    uint8_t *out = malloc(out_size + 1);
    if (!out) {
        free(raw);
        return -1;
    }
    size_t s = (size_t)stride, o = 0;
    const uint8_t *prev = NULL;
    for (uint32_t y = 0; y < height; y++) {
        uint8_t *row = raw + (size_t)y * (s + 1);
        int filter = row[0];
        uint8_t *px = row + 1;
        if (filter > 4) {
            MSG_WARNING("PNG segment has an unknown row filter %d.\n", filter);
            free(raw);
            free(out);
            return -1;
        }
        for (size_t i = 0; i < s && filter; i++) {
            int a = i >= (size_t)bpp ? px[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            int c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
            int p = filter == 1 ? a : filter == 2 ? b : filter == 3 ? (a + b) >> 1 : png_paeth(a, b, c);
            px[i] = (uint8_t)(px[i] + p);
        }
        if (keep == bpp) {
            memcpy(out + o, px, s);
            o += s;
        } else {
            for (size_t i = 0; i < s; i += (size_t)bpp) {
                memcpy(out + o, px + i, (size_t)keep);
                o += (size_t)keep;
            }
        }
        prev = px;
    }
    free(raw);

    size_t start = 0, size = 0;
    if (out_size >= 8 && !memcmp(out, "KWP1", 4) && read_be32(out + 4) <= out_size - 8) {
        start = 8;
        size = read_be32(out + 4);
    } else if (kwln >= 0 && (uint64_t)kwln <= out_size) {
        size = (size_t)kwln;
    } else if (out_size >= TS_PACKET_LENGTH && out[0] == TS_SYNC_BYTE) {
        /* no length at all, but the pixels start with a TS packet: whole
         * packets up to the padding that fills the last rows */
        size = out_size / TS_PACKET_LENGTH * TS_PACKET_LENGTH;
        while (size >= TS_PACKET_LENGTH && out[size - TS_PACKET_LENGTH] != TS_SYNC_BYTE) {
            size -= TS_PACKET_LENGTH;
        }
    } else {
        /* an ordinary picture: left to the image head cut */
        free(out);
        return 0;
    }
    if (size > INT_MAX) {
        free(out);
        return -1;
    }
    memmove(out, out + start, size);
    out[size] = '\0';
    free(seg->data);
    seg->data = out;
    seg->len = (int)size;
    if (!warned) {
        MSG_WARNING("Segments are PNG images with the MPEG-TS in their pixels - decoding them.\n");
        warned = true;
    }
    return 1;
}

/* Some CDNs disguise MPEG-TS segments as images: a PNG/JPEG/GIF/WEBP
 * sits in front of the TS data (e.g. live streams whose segments are served
 * from an image CDN). Written as-is, the output starts with the image and no
 * player opens it. Only a segment that starts with an image signature AND has
 * a run of TS packets within the first 1 MB is cut at the first packet -
 * anything else (plain TS, fMP4, unknown data) is left untouched. The cut runs
 * on the plaintext: an image in front of AES-128 ciphertext breaks the
 * decryption before this point and cannot be repaired here.
 * Most images are a few bytes, but real JPEGs of 35-300 KB are in use too. */
#define DISGUISE_SEARCH_LEN (1024 * 1024)
/* packets in a row that mark the TS start - more than the usual three, since
 * this cuts real data and image bytes may hold 0x47 by chance */
#define DISGUISE_PACKET_RUN 5

static void strip_disguise_prefix(struct ByteBuffer *seg)
{
    static bool warned = false;

    if (!seg || !seg->data || seg->len < 12 || seg->data[0] == TS_SYNC_BYTE) {
        return;
    }
    const uint8_t *d = seg->data;
    bool image = !memcmp(d, "\x89PNG\r\n\x1a\n", 8)
              || (d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF)
              || !memcmp(d, "GIF8", 4)
              || (!memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4));
    if (!image) {
        return;
    }
    /* a PNG whose pixels are the segment: nothing to cut */
    if (decode_pixel_png(seg) == 1) {
        return;
    }

    /* look for the packet run in the head only, image data practically never
     * holds one */
    int limit = seg->len;
    if (limit > DISGUISE_SEARCH_LEN + 3 * TS_PACKET_LENGTH) {
        limit = DISGUISE_SEARCH_LEN + 3 * TS_PACKET_LENGTH;
    }
    struct ByteBuffer head = *seg;
    head.len = limit;
    uint8_t *first;
    while ((first = find_first_ts_packet(&head)) != NULL) {
        size_t left = (size_t)(seg->len - (first - seg->data));
        if (consecutive_sync_byte(first, left, DISGUISE_PACKET_RUN)) {
            break;
        }
        head.data = first + 1;
        head.len = limit - (int)(head.data - seg->data);
    }
    if (first == NULL) {
        return;
    }
    int skip = (int)(first - seg->data);
    memmove(seg->data, first, seg->len - skip);
    seg->len -= skip;
    if (!warned) {
        MSG_WARNING("Segments are disguised as images - cutting %d bytes in front of the MPEG-TS data.\n", skip);
        warned = true;
    }
}

/* A response that came back fine but cannot be this segment. A server that
 * ignores the Range header answers 200 with the whole file: an init segment
 * with BYTERANGE must be exactly that range, and a media segment with
 * BYTERANGE must not be larger (it would put the whole file into the output
 * once per segment). A segment over 2 GB does not fit the buffer length.
 * Retrying changes none of this, so the caller does not retry. (An empty body
 * is handled like a failed transfer and is retried.) */
static bool unusable_segment_response(const struct hls_media_segment *ms, long http_code, size_t size)
{
    if (size > INT_MAX) {
        return true;
    }
    if (ms->size < 0) {
        return false;
    }
    if (!ms->is_map) {
        return size > (size_t)ms->size;
    }
    return size != (size_t)ms->size || (strstr(ms->url, "://") && http_code != 206);
}

/* The init segment (EXT-X-MAP) last written to the output. Packagers repeat
 * the tag - after every discontinuity, around ad breaks, sometimes with a new
 * token in the URL - and a second ftyp/moov in the middle of an fMP4 file
 * breaks playback. A map is written only when it differs from this one: by
 * its source (URL + byte range, checked before the download) or, failing
 * that, by its plaintext bytes. */
typedef struct written_map {
    char *url;
    int64_t offset;
    int64_t size;
    uint8_t *data;   /* NULL when the bytes are unknown (skipped by -R) */
    int len;
} written_map_t;

static bool written_map_same_source(const written_map_t *w, const struct hls_media_segment *ms)
{
    return w->url && ms->url && !strcmp(w->url, ms->url)
        && w->offset == ms->offset && w->size == ms->size;
}

static bool written_map_same_bytes(const written_map_t *w, const struct ByteBuffer *seg)
{
    return w->data && seg->data && w->len == seg->len && !memcmp(w->data, seg->data, seg->len);
}

/* seg may be NULL: the source is known, the bytes are not */
static void written_map_set(written_map_t *w, const struct hls_media_segment *ms, const struct ByteBuffer *seg)
{
    free(w->url);
    free(w->data);
    w->url = ms->url ? strdup(ms->url) : NULL;
    w->offset = ms->offset;
    w->size = ms->size;
    w->data = NULL;
    w->len = 0;
    if (seg && seg->data && seg->len > 0) {
        w->data = malloc(seg->len);
        if (w->data) {
            memcpy(w->data, seg->data, seg->len);
            w->len = seg->len;
        }
    }
}

static void written_map_free(written_map_t *w)
{
    free(w->url);
    free(w->data);
    memset(w, 0, sizeof(*w));
}

/* Where merge_packets() takes an audio segment from: packed audio (raw
 * AAC / AC-3 behind an ID3 tag with the timestamp) as it is - merge_packets()
 * packs it into TS itself, and looking for TS packets in it would find none,
 * so the audio was dropped - and a TS segment from its first packet. */
/* Bytes of the ID3 tags at the start of seg, 0 if it has none. The tag size is
 * syncsafe (7 bits per byte), a footer adds 10 bytes. */
static size_t id3_prefix_size(const ByteBuffer_t *seg)
{
    size_t tag = 0;
    while (tag + 10 <= (size_t)seg->len && 0 == memcmp(seg->data + tag, "ID3", 3)) {
        const uint8_t *d = seg->data + tag;
        tag += 10 + (((size_t)(d[6] & 0x7f) << 21) | ((size_t)(d[7] & 0x7f) << 14)
                   | ((size_t)(d[8] & 0x7f) << 7) | (size_t)(d[9] & 0x7f));
        if (d[5] & 0x10) {
            tag += 10;
        }
    }
    return tag;
}

static uint8_t *audio_merge_start(ByteBuffer_t *seg)
{
    /* ID3 tags can also sit in front of a TS segment (timed metadata) - only
     * raw audio behind the tags is packed audio */
    size_t tag = id3_prefix_size(seg);
    if (!tag) {
        return find_first_ts_packet(seg);
    }
    if (tag < (size_t)seg->len && seg->data[tag] == TS_SYNC_BYTE
        && consecutive_sync_byte(seg->data + tag, (size_t)seg->len - tag, 3)) {
        return seg->data + tag;
    }
    return seg->data;
}

/* ------------------------------------------------------------------------
 * fMP4 / CMAF with a separate audio rendition: one fragmented MP4 file with
 * both tracks. The HLS spec leaves the output to the client; a player plays
 * the renditions side by side, kept in sync by their own timestamps. Here the
 * two init segments become one moov (the video's tracks plus the audio track,
 * renumbered if its track_ID is taken), and the moof/mdat pairs of both are
 * written one after the other - every fragment carries its own decode time
 * (tfdt) and track_ID, so the demuxer puts the samples back in order. The
 * media data itself is copied untouched.
 *
 * Not muxable (the caller reports "fmp4-alt-audio" so the plugin can use
 * ffmpeg instead): an init without moov/mvex/trex, an audio init with more
 * than one track, and fragments that give an absolute base data offset
 * (tfhd base-data-offset-present - it points into the original file).
 * ------------------------------------------------------------------------ */

/* defined with the VOD download below, also used for the live audio init */
static int vod_download_segment(void **psession, hls_media_playlist_t *me, struct hls_media_segment *ms, struct ByteBuffer *seg);

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t rd64(const uint8_t *p)
{
    return ((uint64_t)rd32(p) << 32) | rd32(p + 4);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)(v >> 32));
    wr32(p + 4, (uint32_t)v);
}

/* One ISO-BMFF box: start, total size and header size (8, or 16 with a
 * 64-bit largesize). */
typedef struct fmp4_box {
    uint8_t *data;
    size_t size;
    size_t hdr;
} fmp4_box_t;

/* The next box in [*p, end), false at the end or when it does not fit. */
static bool fmp4_next_box(uint8_t **p, uint8_t *end, fmp4_box_t *box)
{
    size_t left = (size_t)(end - *p);
    if (left < 8) {
        return false;
    }
    uint64_t size = rd32(*p);
    size_t hdr = 8;
    if (size == 1) {
        if (left < 16) {
            return false;
        }
        size = rd64(*p + 8);
        hdr = 16;
    } else if (size == 0) {
        size = left;   /* up to the end */
    }
    if (size < hdr || size > left) {
        return false;
    }
    box->data = *p;
    box->size = (size_t)size;
    box->hdr = hdr;
    *p += size;
    return true;
}

static bool fmp4_box_is(const fmp4_box_t *box, const char *type)
{
    return !memcmp(box->data + 4, type, 4);
}

/* first child of the given type, false if there is none */
static bool fmp4_child(const fmp4_box_t *parent, const char *type, fmp4_box_t *child)
{
    uint8_t *p = parent->data + parent->hdr;
    uint8_t *end = parent->data + parent->size;
    while (fmp4_next_box(&p, end, child)) {
        if (fmp4_box_is(child, type)) {
            return true;
        }
    }
    return false;
}

/* growing output buffer */
typedef struct fmp4_buf {
    uint8_t *data;
    size_t len;
    size_t cap;
    bool failed;   /* out of memory */
} fmp4_buf_t;

static void fmp4_put(fmp4_buf_t *b, const void *data, size_t len)
{
    if (b->failed) {
        return;
    }
    if (b->len + len > b->cap) {
        size_t cap = b->cap ? b->cap : 64 * 1024;
        while (cap < b->len + len) {
            cap *= 2;
        }
        uint8_t *tmp = realloc(b->data, cap);
        if (!tmp) {
            MSG_ERROR("out of memory\n");
            b->failed = true;
            return;
        }
        b->data = tmp;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
}

/* Starts a box; returns where it starts, for fmp4_close_box(). */
static size_t fmp4_open_box(fmp4_buf_t *b, const char *type)
{
    size_t pos = b->len;
    uint8_t hdr[8] = {0};
    memcpy(hdr + 4, type, 4);
    fmp4_put(b, hdr, sizeof(hdr));
    return pos;
}

static void fmp4_close_box(fmp4_buf_t *b, size_t pos)
{
    if (!b->failed) {
        wr32(b->data + pos, (uint32_t)(b->len - pos));
    }
}

/* version 1 of a full box (64-bit times); an empty box reads as version 0 -
 * the size checks after it then fail */
static bool fmp4_v1(const fmp4_box_t *box)
{
    return box->size > box->hdr && box->data[box->hdr] == 1;
}

/* track_ID of a trak (from its tkhd), 0 if it cannot be read */
static uint32_t fmp4_trak_id(const fmp4_box_t *trak)
{
    fmp4_box_t tkhd;
    if (!fmp4_child(trak, "tkhd", &tkhd)) {
        return 0;
    }
    size_t off = tkhd.hdr + (fmp4_v1(&tkhd) ? 20 : 12);
    return tkhd.size >= off + 4 ? rd32(tkhd.data + off) : 0;
}

/* timescale of a mvhd, 0 if it cannot be read */
static uint32_t fmp4_mvhd_timescale(const fmp4_box_t *mvhd)
{
    size_t off = mvhd->hdr + (fmp4_v1(mvhd) ? 20 : 12);
    return mvhd->size >= off + 4 ? rd32(mvhd->data + off) : 0;
}

/* handler_type of a trak (mdia/hdlr: full-box header, pre_defined, then the
 * type), NULL if it cannot be read */
static const uint8_t *fmp4_handler_type(const fmp4_box_t *trak)
{
    fmp4_box_t mdia, hdlr;
    if (!fmp4_child(trak, "mdia", &mdia) || !fmp4_child(&mdia, "hdlr", &hdlr)
        || hdlr.size < hdlr.hdr + 12) {
        return NULL;
    }
    return hdlr.data + hdlr.hdr + 8;
}

static uint64_t fmp4_rescale(uint64_t v, uint32_t to, uint32_t from)
{
    if (!from || !to || to == from || v > (UINT64_MAX - from / 2) / to) {
        return v;
    }
    return (v * to + from / 2) / from;
}

/* The audio trak, copied into the output, gets its new track_ID, and its
 * movie-timescale durations (tkhd duration, edit list segment durations) are
 * converted from the audio init's movie timescale to the video's. */
static void fmp4_patch_audio_trak(fmp4_box_t *trak, uint32_t new_id, uint32_t to_ts, uint32_t from_ts)
{
    fmp4_box_t tkhd;
    if (fmp4_child(trak, "tkhd", &tkhd)) {
        bool v1 = fmp4_v1(&tkhd);
        size_t id_off = tkhd.hdr + (v1 ? 20 : 12);
        size_t dur_off = tkhd.hdr + (v1 ? 28 : 20);
        if (tkhd.size >= id_off + 4) {
            wr32(tkhd.data + id_off, new_id);
        }
        if (v1 && tkhd.size >= dur_off + 8) {
            uint64_t d = rd64(tkhd.data + dur_off);
            if (d != UINT64_MAX) {
                wr64(tkhd.data + dur_off, fmp4_rescale(d, to_ts, from_ts));
            }
        } else if (!v1 && tkhd.size >= dur_off + 4) {
            uint32_t d = rd32(tkhd.data + dur_off);
            if (d != UINT32_MAX) {
                uint64_t r = fmp4_rescale(d, to_ts, from_ts);
                wr32(tkhd.data + dur_off, r > UINT32_MAX - 1 ? UINT32_MAX - 1 : (uint32_t)r);
            }
        }
    }

    fmp4_box_t edts, elst;
    if (fmp4_child(trak, "edts", &edts) && fmp4_child(&edts, "elst", &elst) && elst.size >= elst.hdr + 8) {
        bool v1 = fmp4_v1(&elst);
        size_t entry = v1 ? 20 : 12;
        uint32_t count = rd32(elst.data + elst.hdr + 4);
        uint8_t *e = elst.data + elst.hdr + 8;
        for (uint32_t i = 0; i < count && e + entry <= elst.data + elst.size; i++, e += entry) {
            if (v1) {
                wr64(e, fmp4_rescale(rd64(e), to_ts, from_ts));
            } else {
                uint64_t r = fmp4_rescale(rd32(e), to_ts, from_ts);
                wr32(e, r > UINT32_MAX ? UINT32_MAX : (uint32_t)r);
            }
        }
    }
}

typedef struct fmp4_av_mux {
    uint32_t audio_src_id;   /* track_ID of the audio track in its own init */
    uint32_t audio_id;       /* ... and in the output */
} fmp4_av_mux_t;

/* One init (ftyp + moov) from the video and the audio init segment, into out.
 * 0 on success. */
static int fmp4_build_av_init(fmp4_av_mux_t *mux, const ByteBuffer_t *vinit, const ByteBuffer_t *ainit, fmp4_buf_t *out)
{
    fmp4_box_t box, ftyp = {0}, vmoov = {0}, amoov = {0};
    uint8_t *p, *end;

    for (p = vinit->data, end = vinit->data + vinit->len; fmp4_next_box(&p, end, &box); ) {
        if (fmp4_box_is(&box, "ftyp") && !ftyp.data) {
            ftyp = box;
        } else if (fmp4_box_is(&box, "moov") && !vmoov.data) {
            vmoov = box;
        }
    }
    for (p = ainit->data, end = ainit->data + ainit->len; fmp4_next_box(&p, end, &box); ) {
        if (fmp4_box_is(&box, "moov") && !amoov.data) {
            amoov = box;
        }
    }
    if (!vmoov.data || !amoov.data) {
        MSG_ERROR("fMP4 A/V mux: an init segment has no moov.\n");
        return 1;
    }

    fmp4_box_t vmvhd, amvhd, vmvex, amvex, atrak = {0};
    if (!fmp4_child(&vmoov, "mvhd", &vmvhd) || !fmp4_child(&amoov, "mvhd", &amvhd)
        || !fmp4_child(&vmoov, "mvex", &vmvex) || !fmp4_child(&amoov, "mvex", &amvex)) {
        MSG_ERROR("fMP4 A/V mux: an init segment has no mvhd / mvex.\n");
        return 1;
    }

    /* the audio init: exactly one track, and its trex */
    int atraks = 0;
    for (p = amoov.data + amoov.hdr, end = amoov.data + amoov.size; fmp4_next_box(&p, end, &box); ) {
        if (fmp4_box_is(&box, "trak")) {
            atrak = box;
            atraks++;
        }
    }
    const uint8_t *audio_type = atraks == 1 ? fmp4_handler_type(&atrak) : NULL;
    mux->audio_src_id = audio_type ? fmp4_trak_id(&atrak) : 0;
    if (!mux->audio_src_id || memcmp(audio_type, "soun", 4)) {
        MSG_ERROR("fMP4 A/V mux: the audio init segment has %d tracks, expected one audio track.\n", atraks);
        return 1;
    }
    fmp4_box_t atrex = {0};
    for (p = amvex.data + amvex.hdr, end = amvex.data + amvex.size; fmp4_next_box(&p, end, &box); ) {
        if (fmp4_box_is(&box, "trex") && box.size >= box.hdr + 8 && rd32(box.data + box.hdr + 4) == mux->audio_src_id) {
            atrex = box;
        }
    }
    if (!atrex.data) {
        MSG_ERROR("fMP4 A/V mux: no trex for the audio track.\n");
        return 1;
    }

    /* the audio keeps its track_ID unless a video track has it */
    uint32_t max_video_id = 0;
    bool id_taken = false;
    for (p = vmoov.data + vmoov.hdr, end = vmoov.data + vmoov.size; fmp4_next_box(&p, end, &box); ) {
        if (fmp4_box_is(&box, "trak")) {
            uint32_t id = fmp4_trak_id(&box);
            if (id > max_video_id) {
                max_video_id = id;
            }
            id_taken = id_taken || id == mux->audio_src_id;
        }
    }
    mux->audio_id = id_taken ? max_video_id + 1 : mux->audio_src_id;
    uint32_t next_id = (max_video_id > mux->audio_id ? max_video_id : mux->audio_id) + 1;

    out->len = 0;
    if (ftyp.data) {
        fmp4_put(out, ftyp.data, ftyp.size);
    }
    size_t moov_pos = fmp4_open_box(out, "moov");

    /* mvhd with the next free track_ID */
    size_t mvhd_pos = out->len;
    fmp4_put(out, vmvhd.data, vmvhd.size);
    size_t next_off = vmvhd.hdr + (fmp4_v1(&vmvhd) ? 108 : 96);
    if (!out->failed && vmvhd.size >= next_off + 4) {
        wr32(out->data + mvhd_pos + next_off, next_id);
    }

    /* the video tracks, then the audio track */
    for (p = vmoov.data + vmoov.hdr, end = vmoov.data + vmoov.size; fmp4_next_box(&p, end, &box); ) {
        if (fmp4_box_is(&box, "trak")) {
            fmp4_put(out, box.data, box.size);
        }
    }
    size_t atrak_pos = out->len;
    fmp4_put(out, atrak.data, atrak.size);
    if (!out->failed) {
        fmp4_box_t copy = {out->data + atrak_pos, atrak.size, atrak.hdr};
        fmp4_patch_audio_trak(&copy, mux->audio_id, fmp4_mvhd_timescale(&vmvhd), fmp4_mvhd_timescale(&amvhd));
    }

    /* mvex: the video's (mehd, trex ...) plus the audio trex */
    size_t mvex_pos = fmp4_open_box(out, "mvex");
    for (p = vmvex.data + vmvex.hdr, end = vmvex.data + vmvex.size; fmp4_next_box(&p, end, &box); ) {
        fmp4_put(out, box.data, box.size);
    }
    size_t atrex_pos = out->len;
    fmp4_put(out, atrex.data, atrex.size);
    if (!out->failed) {
        wr32(out->data + atrex_pos + atrex.hdr + 4, mux->audio_id);
    }
    fmp4_close_box(out, mvex_pos);

    /* the rest of the video moov (udta, meta ...) */
    for (p = vmoov.data + vmoov.hdr, end = vmoov.data + vmoov.size; fmp4_next_box(&p, end, &box); ) {
        if (!fmp4_box_is(&box, "mvhd") && !fmp4_box_is(&box, "trak") && !fmp4_box_is(&box, "mvex")) {
            fmp4_put(out, box.data, box.size);
        }
    }
    fmp4_close_box(out, moov_pos);

    if (out->failed) {
        return 1;
    }
    MSG_VERBOSE("fMP4 A/V mux: audio track %u written as track %u.\n", mux->audio_src_id, mux->audio_id);
    return 0;
}

/* Checks one fMP4 segment for the mux and changes the track_ID src_id to
 * dst_id in its tfhd boxes (src_id 0: no change), in place - the segment is a
 * buffer of our own, so nothing is copied. -1 when it cannot be muxed, else
 * the number of fragments. A few bytes after the last box (padding, < 8) are
 * ignored. */
static int fmp4_prepare_fragments(ByteBuffer_t *seg, uint32_t src_id, uint32_t dst_id)
{
    fmp4_box_t box;
    uint8_t *p = seg->data;
    uint8_t *end = seg->data + seg->len;
    int fragments = 0;
    bool need_mdat = false;   /* a moof is still waiting for its mdat */

    while (fmp4_next_box(&p, end, &box)) {
        if (fmp4_box_is(&box, "mdat")) {
            if (!fragments || box.size == box.hdr) {
                goto incomplete;
            }
            /* size 0 means "up to the end of the file" - true only in the
             * segment; in the muxed file the audio fragments follow, so the
             * real size is written in */
            if (box.hdr == 8 && !rd32(box.data)) {
                if (box.size > UINT32_MAX) {
                    goto incomplete;
                }
                wr32(box.data, (uint32_t)box.size);
            }
            need_mdat = false;
            continue;
        }
        if (!fmp4_box_is(&box, "moof")) {
            continue;
        }
        if (need_mdat) {
            goto incomplete;
        }
        bool have_track = false;
        fmp4_box_t traf;
        uint8_t *q = box.data + box.hdr;
        uint8_t *qend = box.data + box.size;
        while (fmp4_next_box(&q, qend, &traf)) {
            fmp4_box_t tfhd;
            if (!fmp4_box_is(&traf, "traf")) {
                continue;
            }
            if (!fmp4_child(&traf, "tfhd", &tfhd) || tfhd.size < tfhd.hdr + 8) {
                goto incomplete;
            }
            have_track = true;
            uint32_t flags = rd32(tfhd.data + tfhd.hdr) & 0xFFFFFF;
            if (flags & 0x000001) {
                MSG_ERROR("fMP4 A/V mux: a fragment uses an absolute base data offset.\n");
                return -1;
            }
            if (src_id) {
                /* a track the audio init does not describe would end up
                 * without a trak in the muxed moov */
                if (rd32(tfhd.data + tfhd.hdr + 4) != src_id) {
                    MSG_ERROR("fMP4 A/V mux: an audio fragment does not match the audio init segment.\n");
                    return -1;
                }
                wr32(tfhd.data + tfhd.hdr + 4, dst_id);
            }
        }
        if (q != qend || !have_track) {
            goto incomplete;
        }
        need_mdat = true;
        fragments++;
    }
    if (end - p < 8 && fragments && !need_mdat) {
        return fragments;
    }

incomplete:
    MSG_ERROR("fMP4 A/V mux: a segment is no fMP4 fragment (missing or cut short).\n");
    return -1;
}

/* Writes the fragments of a segment checked by fmp4_prepare_fragments()
 * straight from it: each moof together with everything up to its last mdat,
 * as one piece - the sample data offsets count from the moof, so a box
 * between moof and mdat must stay. styp, sidx and prft in front of a moof are
 * left out - a sidx describes the original segment, not the muxed file. Bytes
 * written, -1 when the output took fewer (disk full). */
static int64_t fmp4_write_fragments(write_ctx_t *out_ctx, const ByteBuffer_t *seg)
{
    fmp4_box_t box;
    uint8_t *p = seg->data;
    uint8_t *end = seg->data + seg->len;
    int64_t written = 0;
    uint8_t *start = NULL;      /* the moof of the current fragment */
    uint8_t *data_end = NULL;   /* ... and the end of its last mdat */

    for (;;) {
        bool done = !fmp4_next_box(&p, end, &box);
        if (!done && !fmp4_box_is(&box, "moof")) {
            if (start && fmp4_box_is(&box, "mdat")) {
                data_end = p;
            }
            continue;
        }
        if (start && data_end) {
            size_t size = (size_t)(data_end - start);
            if (out_ctx->write(start, size, out_ctx->opaque) != size) {
                return -1;
            }
            written += (int64_t)size;
        }
        if (done) {
            return written;
        }
        start = box.data;
        data_end = NULL;
    }
}

static void fmp4_alt_audio_failed(void)
{
    MSG_ERROR("fMP4 with a separate audio track cannot be muxed here - use a remuxer (e.g. ffmpeg).\n");
    MSG_API("{\"error_code\":-1, \"error_msg\":\"fmp4-alt-audio\"}\n");
}

/* Live audio rendition (EXT-X-MEDIA TYPE=AUDIO, or -a): consecutive audio
 * segments that could not be had before the audio track is given up and the
 * video goes on alone. Waiting for and fetching the audio of one segment
 * share one deadline (audio_wait_sec): an audio CDN that is down must not
 * hold up the video until the live window has moved on. */
#define LIVE_AUDIO_MAX_MISSES 3

static void unlink_queue_head(hls_media_playlist_t *pl)
{
    struct hls_media_segment *head = pl->first_media_segment;
    pl->first_media_segment = head->next;
    if (pl->first_media_segment) {
        pl->first_media_segment->prev = NULL;
    } else {
        /* the refresh thread appends through last_media_segment */
        pl->last_media_segment = NULL;
    }
    head->next = NULL;
}

/* Takes the next segment off the audio queue, NULL when none shows up before
 * the deadline (the playlist refresh is asked for while waiting). The caller
 * owns it: the mutex is not held while it is fetched or its timestamps read. */
static hls_media_segment_t *live_pop_audio(hls_playlist_updater_params *params, time_t deadline)
{
    hls_media_playlist_t *pl = params->media_playlist;
    pthread_mutex_t *mtx = (pthread_mutex_t *)params->media_playlist_mtx;
    struct timespec ts;
    memset(&ts, 0x00, sizeof(ts));
    ts.tv_sec = deadline;

    pthread_mutex_lock(mtx);
    while (!pl->first_media_segment && !pl->is_endlist) {
        pthread_cond_broadcast((pthread_cond_t *)params->media_playlist_refresh_cond);
        if (pthread_cond_timedwait((pthread_cond_t *)params->media_playlist_empty_cond, mtx, &ts)) {
            break;
        }
    }
    hls_media_segment_t *as = pl->first_media_segment;
    if (as) {
        unlink_queue_head(pl);
    }
    pthread_mutex_unlock(mtx);
    return as;
}

/* Fetches and decrypts one live audio segment - the video waits meanwhile, so
 * a failed transfer is retried only while the deadline leaves time for it.
 * 0: seg holds the plaintext. */
static int live_fetch_audio(void **psession, struct hls_media_segment *as, struct ByteBuffer *seg, time_t deadline)
{
    int tries = 0;
    memset(seg, 0x00, sizeof(*seg));
    if (as->encryptiontype == ENC_UNSUPPORTED) {
        MSG_WARNING("Live mode skipping audio segment %d - unsupported encryption.\n", as->sequence_number);
        return 1;
    }
    while (true) {
        memset(seg, 0x00, sizeof(*seg));
        size_t size = 0;
        long http_code = get_data_from_url_with_session(psession, as->url, (char **)&(seg->data), &size, BINARY, NULL, as->offset, as->size);
        seg->len = (int)size;
        bool http_ok = http_code == 200 || (http_code == 206 && (as->size > -1 || hls_args.accept_partial_content));
        if (http_ok && size > 0 && !unusable_segment_response(as, http_code, size)) {
            if (tries) {
                set_fresh_connect_http_session(*psession, 0);
            }
            bool failed = (as->encryptiontype == ENC_AES128 && 0 != decrypt_aes128(as, seg));
            if (!failed && !as->is_map) {
                strip_disguise_prefix(seg);
                failed = (as->encryptiontype == ENC_AES_SAMPLE && 1 == decrypt_sample_aes(as, seg));
            }
            if (!failed) {
                return 0;
            }
            free(seg->data);
            seg->data = NULL;
            return 1;
        }
        free(seg->data);
        seg->data = NULL;
        if (http_ok || http_code == 403 || http_code == 401 || http_code == 410
            || tries >= 2 || tries >= hls_args.segment_download_retries || time(NULL) + 2 > deadline) {
            MSG_WARNING("Live mode skipping audio segment %d. http_code[%d].\n", as->sequence_number, (int)http_code);
            return 1;
        }
        clean_http_session(*psession);
        sleep(1);
        *psession = init_hls_session();
        set_timeout_session(*psession, 2L, 5L);
        set_fresh_connect_http_session(*psession, 1);
        tries += 1;
    }
}

/* Start of a media segment in microseconds by its tfdt, in the timescale of
 * the init's (first) track (mdhd, same field layout as mvhd) - the two
 * renditions need not count in the same units. */
static bool fmp4_start_us(const ByteBuffer_t *init, const ByteBuffer_t *seg, double *start)
{
    if (!init->data || !seg->data) {
        return false;
    }
    fmp4_box_t root = {init->data, (size_t)init->len, 0}, moov, trak, mdia, mdhd;
    fmp4_box_t media = {seg->data, (size_t)seg->len, 0}, moof, traf, tfdt;
    if (!fmp4_child(&root, "moov", &moov) || !fmp4_child(&moov, "trak", &trak)
        || !fmp4_child(&trak, "mdia", &mdia) || !fmp4_child(&mdia, "mdhd", &mdhd)
        || !fmp4_child(&media, "moof", &moof) || !fmp4_child(&moof, "traf", &traf)
        || !fmp4_child(&traf, "tfdt", &tfdt)) {
        return false;
    }
    uint32_t scale = fmp4_mvhd_timescale(&mdhd);
    bool v1 = fmp4_v1(&tfdt);
    if (!scale || tfdt.size < tfdt.hdr + (v1 ? 12 : 8)) {
        return false;
    }
    const uint8_t *t = tfdt.data + tfdt.hdr + 4;
    *start = (double)(v1 ? rd64(t) : rd32(t)) * 1000000.0 / scale;
    return true;
}

static bool ts_start_pts(ByteBuffer_t *seg, bool audio, int64_t *pts)
{
    uint8_t *start = audio ? audio_merge_start(seg) : find_first_ts_packet(seg);
    return start && mpegts_start_pts(start, (size_t)(seg->len - (start - seg->data)), audio, pts);
}

/* The live audio rendition, paired with the video segments by time. */
typedef struct live_audio {
    void *session;
    hls_media_segment_t *pending;   /* taken off the queue, not used up yet */
    ByteBuffer_t data;              /* its plaintext, once fetched */
    ByteBuffer_t init;              /* fMP4: the audio init (track timescale) */
} live_audio_t;

/* Where the pending audio segment starts relative to the video segment ms, in
 * microseconds: by the media clocks when both can be read, else by the EXTINF
 * timelines counted back from the live edge. Media sequence numbers are local
 * to each playlist and say nothing about the pairing. */
static double live_audio_offset(const hls_media_segment_t *ms, ByteBuffer_t *video, const ByteBuffer_t *vinit,
                                live_audio_t *audio, bool fmp4)
{
    if (audio->data.data) {
        if (fmp4) {
            double v, a;
            if (fmp4_start_us(vinit, video, &v) && fmp4_start_us(&audio->init, &audio->data, &a)) {
                return a - v;
            }
        } else {
            int64_t v, a;
            if (ts_start_pts(video, false, &v) && ts_start_pts(&audio->data, true, &a)) {
                int64_t offset = a - v;
                /* the 33-bit clock may have wrapped between the two */
                if (offset > (INT64_C(1) << 32)) {
                    offset -= INT64_C(1) << 33;
                } else if (offset < -(INT64_C(1) << 32)) {
                    offset += INT64_C(1) << 33;
                }
                return (double)offset * (1000000.0 / 90000.0);
            }
        }
    }
    return (double)audio->pending->start_us - (double)ms->start_us;
}

enum live_audio_result {
    AUDIO_MATCH,     /* out holds the audio of the video segment */
    AUDIO_AHEAD,     /* the queued audio starts after it (or belongs to a later stream) */
    AUDIO_GAP,       /* its audio is a gap (EXT-X-GAP) */
    AUDIO_MISSING,   /* no audio in time, or it could not be fetched */
    AUDIO_ERROR      /* the audio cannot go with this video at all */
};

/* Most renditions have one audio segment per video segment. An encoder with
 * shorter audio chunks gets all the ones that go with the video segment
 * collected; the first buffer is taken over without a copy. */
static bool append_live_audio(ByteBuffer_t *out, ByteBuffer_t *chunk, bool fmp4)
{
    if (!out->data) {
        *out = *chunk;
        memset(chunk, 0x00, sizeof(*chunk));
        return true;
    }
    /* packed audio: only the first chunk keeps its ID3 timestamp */
    size_t skip = fmp4 ? 0 : id3_prefix_size(chunk);
    if (skip >= (size_t)chunk->len || (size_t)chunk->len - skip > (size_t)(INT_MAX - out->len)) {
        return false;
    }
    size_t len = (size_t)chunk->len - skip;
    uint8_t *data = realloc(out->data, (size_t)out->len + len);
    if (!data) {
        return false;
    }
    memcpy(data + out->len, chunk->data + skip, len);
    out->data = data;
    out->len += (int)len;
    return true;
}

/* Whether the next queued audio segment still belongs to the video segment
 * ms (end_us: where the collected audio ends, relative to ms). Only the
 * current queue is looked at - no waiting for a refresh for a further chunk
 * that may not exist. */
static bool more_live_audio(hls_playlist_updater_params *params, const hls_media_segment_t *ms, double end_us)
{
    pthread_mutex_lock((pthread_mutex_t *)params->media_playlist_mtx);
    const hls_media_segment_t *next = params->media_playlist->first_media_segment;
    bool more = next && !next->is_map && next->restart_gen == ms->restart_gen
             && next->discontinuity_sequence == ms->discontinuity_sequence
             && next->duration_us && end_us + (double)next->duration_us * 0.5 < (double)ms->duration_us;
    pthread_mutex_unlock((pthread_mutex_t *)params->media_playlist_mtx);
    return more;
}

/* The audio of the live video segment ms (its plaintext in video) into out.
 * An audio segment goes with the video segment its midpoint falls into -
 * codec frame lengths make the boundaries differ a little. Audio that is
 * older is dropped, audio that is later stays pending for the next video
 * segment. Audio EXT-X-MAPs are dropped: the muxed init is built once from
 * the first one (a new init cannot go into the file). */
static enum live_audio_result live_audio_for_video(live_audio_t *audio, hls_playlist_updater_params *params,
                                                   const hls_media_segment_t *ms, ByteBuffer_t *video,
                                                   const ByteBuffer_t *vinit, bool fmp4, time_t deadline,
                                                   ByteBuffer_t *out)
{
    for (;;) {
        if (!audio->pending) {
            audio->pending = live_pop_audio(params, deadline);
        }
        hls_media_segment_t *as = audio->pending;
        if (!as) {
            return out->data ? AUDIO_MATCH : AUDIO_MISSING;
        }
        if (as->restart_gen > ms->restart_gen) {
            return out->data ? AUDIO_MATCH : AUDIO_AHEAD;
        }
        if (as->is_map || as->restart_gen < ms->restart_gen
            || as->discontinuity_sequence < ms->discontinuity_sequence) {
            goto discard;
        }
        if (as->discontinuity_sequence > ms->discontinuity_sequence) {
            return out->data ? AUDIO_MATCH : AUDIO_AHEAD;
        }

        if (!as->is_gap && !audio->data.data) {
            /* audio that is already behind gets no retries */
            bool older = (double)as->start_us - (double)ms->start_us + (double)as->duration_us * 0.5 < 0;
            if (live_fetch_audio(&audio->session, as, &audio->data, older ? time(NULL) : deadline)) {
                if (older) {
                    goto discard;
                }
                media_segment_cleanup(as);
                audio->pending = NULL;
                return out->data ? AUDIO_MATCH : AUDIO_MISSING;
            }
            if (fmp4 != buffer_is_fmp4(&audio->data)) {
                MSG_WARNING("The live audio rendition is %s, the video is not - they cannot be muxed.\n",
                            fmp4 ? "no fMP4" : "fMP4");
                return out->data ? AUDIO_MATCH : AUDIO_ERROR;
            }
        }
        double offset = live_audio_offset(ms, video, vinit, audio, fmp4);
        double midpoint = offset + (double)as->duration_us * 0.5;
        if (as->duration_us && midpoint < 0) {
            goto discard;
        }
        if (ms->duration_us && midpoint >= (double)ms->duration_us) {
            return out->data ? AUDIO_MATCH : AUDIO_AHEAD;
        }
        if (!as->is_gap && !append_live_audio(out, &audio->data, fmp4)) {
            MSG_ERROR("out of memory\n");
            return AUDIO_ERROR;
        }
        if (!more_live_audio(params, ms, offset + (double)as->duration_us)) {
            free(audio->data.data);
            memset(&audio->data, 0x00, sizeof(audio->data));
            media_segment_cleanup(as);
            audio->pending = NULL;
            return out->data ? AUDIO_MATCH : AUDIO_GAP;
        }

discard:
        free(audio->data.data);
        memset(&audio->data, 0x00, sizeof(audio->data));
        media_segment_cleanup(as);
        audio->pending = NULL;
    }
}

/* Ends a live updater thread started with stop = false. */
static void stop_updater_thread(hls_playlist_updater_params *params, pthread_t thread)
{
    pthread_mutex_lock((pthread_mutex_t *)params->media_playlist_mtx);
    params->stop = true;
    pthread_cond_broadcast((pthread_cond_t *)params->media_playlist_refresh_cond);
    pthread_mutex_unlock((pthread_mutex_t *)params->media_playlist_mtx);
    pthread_join(thread, NULL);
}

int download_live_hls(write_ctx_t *out_ctx, hls_media_playlist_t *me, hls_media_playlist_t *me_audio)
{
    MSG_API("{\"d_t\":\"live\"}\n");
    live_download = true;

    if (hls_args.resume) {
        MSG_WARNING("-R (resume) has no effect on a live stream.\n");
    }

    hls_playlist_updater_params updater_params;

    /* declaration synchronization prymitives */
    pthread_mutex_t media_playlist_mtx;
    pthread_mutex_t cookie_file_mtx;

    pthread_cond_t  media_playlist_refresh_cond;
    pthread_cond_t  media_playlist_empty_cond;

    /* init synchronization prymitives */
    pthread_mutex_init(&media_playlist_mtx, NULL);
    pthread_mutex_init(&cookie_file_mtx, NULL);

    pthread_cond_init(&media_playlist_refresh_cond, NULL);
    pthread_cond_init(&media_playlist_empty_cond, NULL);

    memset(&updater_params, 0x00, sizeof(updater_params));
    updater_params.media_playlist = me;
    updater_params.media_playlist_mtx = (void *)&media_playlist_mtx;
    updater_params.media_playlist_refresh_cond = (void *)&media_playlist_refresh_cond;
    updater_params.media_playlist_empty_cond   = (void *)&media_playlist_empty_cond;

    hls_args.cookie_file_mutex = (void *)&cookie_file_mtx;

    /* Start -s seconds before the live edge, but (RFC 8216 6.3.3) not closer
     * to it than three target durations - a start right at the live edge runs
     * dry at once. The EXT-X-MAP in force there stays in front. The audio
     * window is cut at the same point of its timeline (counted back from the
     * live edge); the media timestamps refine the pairing later. */
    uint64_t offset_ms = (uint64_t)hls_args.live_start_offset_sec * 1000;
    if (offset_ms < 3 * me->target_duration_ms) {
        MSG_VERBOSE("Live start moved back to three target durations (%u s).\n", (unsigned)(3 * me->target_duration_ms / 1000));
        offset_ms = 3 * me->target_duration_ms;
    }
    uint64_t remaining_ms = 0;
    hls_media_segment_t *start = me->last_media_segment;
    for (; start; start = start->prev) {
        if (start->is_map) {
            continue;
        }
        remaining_ms += start->duration_ms;
        if (remaining_ms >= offset_ms) {
            break;
        }
    }
    if (start) {
        bool trimmed = remaining_ms < get_duration_hls_media_playlist(me);
        trim_live_before(me, start);
        me->total_duration_ms = get_duration_hls_media_playlist(me);
        if (trimmed && me_audio && !me_audio->is_endlist) {
            hls_media_segment_t *as = me_audio->first_media_segment;
            while (as) {
                if (!as->is_map && (as->discontinuity_sequence > start->discontinuity_sequence
                    || (as->discontinuity_sequence == start->discontinuity_sequence
                        && as->start_us + (int64_t)(as->duration_us / 2) >= start->start_us))) {
                    break;
                }
                as = as->next;
            }
            trim_live_before(me_audio, as);
        }
    }

    /* Separate audio rendition: its own refresh thread on the same mutex and
     * conditions; each video segment gets the audio that plays during it -
     * by the media timestamps (PTS / tfdt), else by the EXTINF timelines of
     * both playlists counted from the live edge - muxed into its TS packets,
     * or appended as fragments of the audio track (fMP4). Media sequence
     * numbers are not used: the renditions may number their segments apart
     * and cut them to other lengths. */
    bool audio_on = me_audio && me_audio->first_media_segment;
    hls_playlist_updater_params audio_params;
    pthread_t audio_thread;
    int audio_misses = 0;
    /* video segments in a row whose audio is still to come (audio of a later
     * stream or discontinuity) - for a segment or two normal around a
     * restart, for longer only when the audio playlist alone was restarted:
     * then the audio is given up like a failing one */
    int audio_ahead_run = 0;
    int audio_wait_sec = 0;
    live_audio_t audio;
    merge_context_t live_merge;
    /* the timeline of the last merge: a new one (discontinuity, restart)
     * means new PIDs / PMT - the merge works them out again */
    bool merged_before = false;
    int merge_discontinuity = 0;
    int merge_generation = 0;
    /* fMP4 video + audio rendition: one fMP4 with both tracks, see
     * fmp4_build_av_init() */
    struct hls_media_segment *audio_map = NULL;
    fmp4_av_mux_t fmp4_mux = {0};
    fmp4_buf_t fmp4_buf = {0};
    bool fmp4_mux_ready = false;   /* the muxed init is written */
    bool fmp4_warned_map = false;
    memset(&audio_params, 0x00, sizeof(audio_params));
    memset(&audio, 0x00, sizeof(audio));
    memset(&live_merge, 0x00, sizeof(live_merge));
    if (audio_on) {
        /* long segments (14 s and more) wait at most 30 s for their audio */
        audio_wait_sec = me_audio->target_duration_ms >= 14000 ? 30 : 2 * (int)(me_audio->target_duration_ms / 1000) + 2;
        if (audio_wait_sec < 4) {
            audio_wait_sec = 4;
        }
        live_merge.out = out_ctx;
        /* the audio init (fMP4): taken off the queue before its refresh
         * thread runs - the pairing drops init segments */
        if (me_audio->first_media_segment->is_map) {
            audio_map = me_audio->first_media_segment;
            unlink_queue_head(me_audio);
        }
        audio_params.media_playlist = me_audio;
        audio_params.media_playlist_mtx = (void *)&media_playlist_mtx;
        audio_params.media_playlist_refresh_cond = (void *)&media_playlist_refresh_cond;
        audio_params.media_playlist_empty_cond   = (void *)&media_playlist_empty_cond;
        audio.session = init_hls_session();
        set_timeout_session(audio.session, 2L, 3L);
        if (0 != pthread_create(&audio_thread, NULL, hls_playlist_update_thread, &audio_params)) {
            MSG_WARNING("Could not start the audio playlist refresh - writing the video only.\n");
            audio_on = false;
        }
    }
    bool audio_thread_running = audio_on;

    // start update thread
    pthread_t thread;
    bool updating = 0 == pthread_create(&thread, NULL, hls_playlist_update_thread, &updater_params);
    if (!updating) {
        MSG_ERROR("Could not start the playlist refresh.\n");
    }

    void *session = init_hls_session();
    set_timeout_session(session, 2L, 3L);
    written_map_t written_map = {0};
    uint64_t downloaded_duration_ms = 0;
    int64_t download_size = 0;
    time_t repTime = 0;
    bool download = updating;
    int result = updating ? 0 : 1;
    /* -d: the recording ends before a segment that would make it longer */
    uint64_t limit_ms = hls_args.live_duration_sec > 0 ? (uint64_t)hls_args.live_duration_sec * 1000 : UINT64_MAX;

    while(download) {
        pthread_mutex_lock(&media_playlist_mtx);
        struct hls_media_segment *ms = me->first_media_segment;
        if (ms != NULL) {
            me->first_media_segment = ms->next;
            if (me->first_media_segment) {
                me->first_media_segment->prev = NULL;
            } else {
                /* ms was the tail: clear last_media_segment in the same
                 * critical section, otherwise the refresh thread can write
                 * through it (me->last_media_segment->next = ...) after
                 * loop_cleanup has freed this node - a use-after-free that
                 * also exists upstream. */
                me->last_media_segment = NULL;
            }
        }
        else {
            me->last_media_segment = NULL;
            download = !me->is_endlist;
        }
        if (ms == NULL) {
            if (download) {
                /* broadcast: the audio refresh thread waits on it too */
                pthread_cond_broadcast(&media_playlist_refresh_cond);
                pthread_cond_wait(&media_playlist_empty_cond, &media_playlist_mtx);
            }
        }
        pthread_mutex_unlock(&media_playlist_mtx);
        if (ms == NULL) {
            continue;
        }

        if (ms->is_gap) {
            MSG_WARNING("Live mode skipping segment %d - it is a gap (EXT-X-GAP).\n", ms->sequence_number);
            goto loop_cleanup;
        }
        if (ms->encryptiontype == ENC_UNSUPPORTED) {
            /* must not be decrypted nor written as ciphertext - playback fails */
            MSG_ERROR("Segment %d uses an EXT-X-KEY METHOD hlsdl cannot decrypt.\n", ms->sequence_number);
            MSG_API("{\"error_code\":-1, \"error_msg\":\"encryption\"}\n");
            download = false;
            result = 1;
            goto loop_cleanup;
        }
        if (!ms->is_map && ms->duration_ms > limit_ms - downloaded_duration_ms) {
            /* -d reached: this segment is not fetched any more */
            download = false;
            goto loop_cleanup;
        }

        int retries = 0;

        if (ms->is_map) {
            // don't duplicate the init segment if it is the one already written
            if (written_map_same_source(&written_map, ms))
                goto loop_cleanup;

            MSG_PRINT("Downloading init segment %s\n", ms->url);
        } else
            MSG_PRINT("Downloading part %d\n", ms->sequence_number);

        do {
            struct ByteBuffer seg;
            memset(&seg, 0x00, sizeof(seg));
            size_t size = 0;
            long http_code = get_data_from_url_with_session(&session, ms->url, (char **)&(seg.data), &size, BINARY, NULL, ms->offset, ms->size);
            seg.len = (int)size;
            /* an empty body counts as a failed transfer */
            if (!(http_code == 200 || (http_code == 206 && (ms->size > -1 || hls_args.accept_partial_content))) || size == 0) {
                int first_media_sequence = 0;
                int restart_gen = 0;
                if (seg.data) {
                    free(seg.data);
                    seg.data  = NULL;
                }

                pthread_mutex_lock(&media_playlist_mtx);
                first_media_sequence = me->first_media_sequence;
                restart_gen = me->restart_gen;
                pthread_mutex_unlock(&media_playlist_mtx);

                /* retried while it is still in the window - the first segment
                 * of the window is still in it - and its stream was not
                 * restarted meanwhile (its URL is gone then) */
                if (http_code != 403 && http_code != 401 && http_code != 410
                        && retries < hls_args.segment_download_retries
                        && ms->restart_gen == restart_gen
                        && (ms->sequence_number >= first_media_sequence || ms->is_map)) {
                    clean_http_session(session);
                    sleep(1);
                    session = init_hls_session();
                    set_timeout_session(session, 2L, 5L);
                    set_fresh_connect_http_session(session, 1);
                    MSG_WARNING("Live retry segment %d download, due to previous error. http_code[%d].\n", ms->sequence_number, (int)http_code);
                    retries += 1;
                    continue;
                }
                MSG_WARNING("Live mode skipping segment %d. http_code[%d].\n", ms->sequence_number, (int)http_code);
                break;
            }
            if (unusable_segment_response(ms, http_code, size)) {
                MSG_WARNING("Live mode skipping segment %d - the response does not match its byte range.\n", ms->sequence_number);
                free(seg.data);
                break;
            }

            if (ms->discontinuity) {
                MSG_WARNING("Crossing EXT-X-DISCONTINUITY at segment %d - output may not be seamless.\n", ms->sequence_number);
            }

            /* AES-128 encrypts the whole segment, so the container sniff has to
             * run on the plaintext. An image head in front of the TS data is cut
             * off before the sniff. SAMPLE-AES leaves the box/PES headers in the
             * clear - sniff (and reject fMP4) before decrypt_sample_aes touches
             * the buffer. A segment that cannot be decrypted (key server
             * hiccup) is skipped like one that cannot be fetched - stopping a
             * live stream for it would be worse; VOD fails instead, so the
             * download can be resumed. */
            if (ms->encryptiontype == ENC_AES128 && 0 != decrypt_aes128(ms, &seg)) {
                MSG_WARNING("Live mode skipping segment %d - it could not be decrypted.\n", ms->sequence_number);
                free(seg.data);
                break;
            }
            if (!ms->is_map) {
                strip_disguise_prefix(&seg);
            }

            if (0 != detect_media_type(me, &seg)) {
                free(seg.data);
                download = false;
                result = 1;
                break;
            }

            if (ms->encryptiontype == ENC_AES_SAMPLE && 1 == decrypt_sample_aes(ms, &seg)) {
                MSG_WARNING("Live mode skipping segment %d - it could not be decrypted.\n", ms->sequence_number);
                free(seg.data);
                break;
            }

            if (ms->is_map && written_map_same_bytes(&written_map, &seg)) {
                /* same init under a new URL (e.g. a fresh token) */
                written_map_set(&written_map, ms, &seg);
                free(seg.data);
                break;
            }

            /* fMP4 video + fMP4 audio rendition: the video init and the
             * audio init become one init, and every video segment is
             * followed by the fragments of its audio segment. Once that init
             * is written the video stays in this form, also after the audio
             * track was given up (no raw styp / sidx in the muxed file). */
            bool fmp4_av = me->media_type == MEDIA_TYPE_FMP4 && (audio_on || fmp4_mux_ready);
            if (fmp4_av && ms->is_map && fmp4_mux_ready) {
                /* one moov for the whole file - a new init cannot go in */
                if (!fmp4_warned_map) {
                    MSG_WARNING("A new EXT-X-MAP mid-stream is ignored when the audio track is muxed in.\n");
                    fmp4_warned_map = true;
                }
                written_map_set(&written_map, ms, &seg);
                free(seg.data);
                break;
            }
            if (fmp4_av) {
                bool fmp4_err = false;
                fmp4_buf.len = 0;
                if (ms->is_map) {
                    /* the audio init is fetched like a live audio segment: a
                     * few tries within the audio deadline, not the VOD retries */
                    ByteBuffer_t ainit;
                    memset(&ainit, 0x00, sizeof(ainit));
                    fmp4_err = !audio_map
                            || 0 != live_fetch_audio(&audio.session, audio_map, &ainit, time(NULL) + audio_wait_sec)
                            || 0 != fmp4_build_av_init(&fmp4_mux, &seg, &ainit, &fmp4_buf);
                    /* kept: the audio track's timescale for the pairing */
                    free(audio.init.data);
                    audio.init = ainit;
                    fmp4_mux_ready = !fmp4_err;
                } else {
                    /* no init came first (fMP4 without EXT-X-MAP) - nothing to mux into */
                    fmp4_err = !fmp4_mux_ready || fmp4_prepare_fragments(&seg, 0, 0) < 0;
                }
                if (fmp4_err) {
                    fmp4_alt_audio_failed();
                    free(seg.data);
                    download = false;
                    result = 1;
                    break;
                }
            }

            /* the audio of this segment, muxed into its TS packets (or
             * appended as fragments of the audio track, fMP4) */
            size_t merged = 0;
            struct ByteBuffer seg_audio;     /* fMP4: written after the video */
            memset(&seg_audio, 0x00, sizeof(seg_audio));
            if (audio_on && !ms->is_map) {
                ByteBuffer_t vinit = {written_map.data, written_map.len, 0};
                enum live_audio_result status = live_audio_for_video(&audio, &audio_params, ms, &seg, &vinit, fmp4_av,
                                                                     time(NULL) + audio_wait_sec, &seg_audio);
                /* a new timeline (discontinuity, restart) since the last
                 * merge: new PIDs / PMT, the merge works them out again */
                if (merged_before && (ms->discontinuity_sequence != merge_discontinuity
                                      || ms->restart_gen != merge_generation)) {
                    merge_context_reset(&live_merge);
                    merged_before = false;
                }
                if (status == AUDIO_MATCH && seg_audio.data) {
                    if (fmp4_av) {
                        if (fmp4_prepare_fragments(&seg_audio, fmp4_mux.audio_src_id, fmp4_mux.audio_id) > 0) {
                            merged = (size_t)seg_audio.len;   /* kept, written after the video */
                        }
                    } else {
                        uint8_t *v = find_first_ts_packet(&seg);
                        uint8_t *a = audio_merge_start(&seg_audio);
                        if (v && a) {
                            merged = merge_packets(&live_merge, v, (uint32_t)(seg.len - (v - seg.data)),
                                                   a, (uint32_t)(seg_audio.len - (a - seg_audio.data)));
                        }
                    }
                }
                if (!merged) {
                    free(seg_audio.data);
                    memset(&seg_audio, 0x00, sizeof(seg_audio));
                }

                if (merged) {
                    audio_misses = 0;
                    audio_ahead_run = 0;
                    merged_before = true;
                    merge_discontinuity = ms->discontinuity_sequence;
                    merge_generation = ms->restart_gen;
                } else if (status == AUDIO_GAP) {
                    /* a declared gap is no failing audio track */
                    MSG_WARNING("Audio segment of segment %d is a gap (EXT-X-GAP) - writing the video only.\n", ms->sequence_number);
                } else if (status == AUDIO_AHEAD && ++audio_ahead_run < 3 * LIVE_AUDIO_MAX_MISSES) {
                    /* the audio starts later, e.g. around a restart */
                    MSG_WARNING("No audio for segment %d - the audio rendition starts later.\n", ms->sequence_number);
                } else {
                    MSG_WARNING("No audio for segment %d - writing the video only.\n", ms->sequence_number);
                    /* an audio rendition that cannot go with the video, or
                     * starts later for too long, is given up at once */
                    if (status == AUDIO_ERROR || status == AUDIO_AHEAD || ++audio_misses >= LIVE_AUDIO_MAX_MISSES) {
                        MSG_WARNING("The audio track keeps failing - going on with the video only.\n");
                        audio_on = false;
                        stop_updater_thread(&audio_params, audio_thread);
                        audio_thread_running = false;
                    }
                }
            }

            bool write_ok;
            if (fmp4_av && ms->is_map) {
                /* the muxed init */
                size_t written = out_ctx->write(fmp4_buf.data, fmp4_buf.len, out_ctx->opaque);
                download_size += written;
                write_ok = written == fmp4_buf.len;
            } else if (fmp4_av) {
                /* the video fragments, then those of its audio segment,
                 * straight from the segment buffers */
                int64_t video_bytes = fmp4_write_fragments(out_ctx, &seg);
                int64_t audio_bytes = (video_bytes >= 0 && seg_audio.data) ? fmp4_write_fragments(out_ctx, &seg_audio) : 0;
                download_size += (video_bytes > 0 ? video_bytes : 0) + (audio_bytes > 0 ? audio_bytes : 0);
                write_ok = video_bytes >= 0 && audio_bytes >= 0;
            } else {
                /* merge_packets() does not tell a short write apart; a full
                 * disk then shows up with the next video-only write or at close */
                size_t written = merged ? (size_t)seg.len : out_ctx->write(seg.data, seg.len, out_ctx->opaque);
                download_size += merged ? merged : written;
                write_ok = written == (size_t)seg.len;
            }
            if (ms->is_map && write_ok) {
                written_map_set(&written_map, ms, &seg);
            }
            free(seg.data);
            free(seg_audio.data);
            if (!write_ok) {
                /* disk full or the reader of stdout went away */
                MSG_ERROR("Could not write segment %d.\n", ms->sequence_number);
                download = false;
                result = 1;
                break;
            }
            if (!ms->is_map) {
                downloaded_duration_ms += ms->duration_ms;
                if (downloaded_duration_ms >= limit_ms) {
                    download = false;   /* -d reached */
                }
            }

            set_fresh_connect_http_session(session, 0);

            time_t curRepTime = time(NULL);
            if ((curRepTime - repTime) >= 1) {
                MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);
                repTime = curRepTime;
            }

            break;
        } while(true);

loop_cleanup:
        media_segment_cleanup(ms);
    }

    written_map_free(&written_map);
    free(fmp4_buf.data);
    media_segment_cleanup(audio_map);
    media_segment_cleanup(audio.pending);
    free(audio.data.data);
    free(audio.init.data);

    if (audio_thread_running) {
        stop_updater_thread(&audio_params, audio_thread);
    }
    if (me_audio) {
        /* what the audio refresh queued after the last video segment */
        while (me_audio->first_media_segment) {
            struct hls_media_segment *as = me_audio->first_media_segment;
            unlink_queue_head(me_audio);
            media_segment_cleanup(as);
        }
    }
    if (audio.session) {
        clean_http_session(audio.session);
    }

    if (updating) {
        stop_updater_thread(&updater_params, thread);
    }
    pthread_mutex_destroy(&media_playlist_mtx);

    pthread_cond_destroy(&media_playlist_refresh_cond);
    pthread_cond_destroy(&media_playlist_empty_cond);

    pthread_mutex_destroy(&cookie_file_mtx);
    hls_args.cookie_file_mutex = NULL;

    MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);
    clean_http_session(session);

    return result;
}

/* vod_download_segment() results besides 0: VOD_SEG_DOWNLOAD_ERROR is a
 * transfer that still failed after the retries - the only kind -I skips; key,
 * decryption and output errors stay fatal. */
#define VOD_SEG_ERROR          1
#define VOD_SEG_DOWNLOAD_ERROR 2

static int vod_download_segment(void **psession, hls_media_playlist_t *me, struct hls_media_segment *ms, struct ByteBuffer *seg)
{
    int retries = 0;
    int ret = 0;
    memset(seg, 0x00, sizeof(*seg));
    if (ms->encryptiontype == ENC_UNSUPPORTED) {
        MSG_ERROR("Segment %d uses an EXT-X-KEY METHOD hlsdl cannot decrypt.\n", ms->sequence_number);
        MSG_API("{\"error_code\":-1, \"error_msg\":\"encryption\"}\n");
        return VOD_SEG_ERROR;
    }
    while (true) {
        if (ms->is_map) {
            MSG_PRINT("Downloading init segment %s\n", ms->url);
        } else {
            MSG_PRINT("Downloading part %d\n", ms->sequence_number);
        }

        memset(seg, 0x00, sizeof(*seg));
        size_t size = 0;
        long http_code = get_data_from_url_with_session(psession, ms->url, (char **)&(seg->data), &size, BINARY, NULL, ms->offset, ms->size);
        seg->len = (int)size;
        bool http_ok = http_code == 200 || (http_code == 206 && (ms->size > -1 || hls_args.accept_partial_content));
        /* an empty body counts as a failed transfer (retried, skipped by -I) */
        if (!http_ok || size == 0) {
            if (seg->data) {
                free(seg->data);
                seg->data = NULL;
            }
            /* -w N = at most N retries (-w 0: none) */
            if (http_code != 403 && http_code != 401 && http_code != 410 && retries < hls_args.segment_download_retries) {
                clean_http_session(*psession);
                sleep(1);
                *psession = init_hls_session();
                set_timeout_session(*psession, 2L, 30L);
                set_fresh_connect_http_session(*psession, 1);
                MSG_WARNING("VOD retry segment %d download, due to previous error. http_code[%d].\n", ms->sequence_number, (int)http_code);
                retries += 1;
                continue;
            }
            ret = VOD_SEG_DOWNLOAD_ERROR;
            if (http_ok) {
                MSG_ERROR("Segment %d came back empty.\n", ms->sequence_number);
                MSG_API("{\"error_code\":-1, \"error_msg\":\"empty\"}\n");
            } else {
                MSG_API("{\"error_code\":%d, \"error_msg\":\"http\"}\n", (int)http_code);
            }
            break;
        }
        if (unusable_segment_response(ms, http_code, size)) {
            MSG_ERROR("Segment %s: the response does not match its byte range.\n", ms->url);
            MSG_API("{\"error_code\":-1, \"error_msg\":\"range\"}\n");
            ret = VOD_SEG_ERROR;
        }
        break;
    }

    /* A segment that cannot be decrypted fails the VOD download instead of
     * landing in the file as garbage; with -R the download can carry on from
     * here later. For SAMPLE-AES only a missing key or no memory (return 1)
     * is fatal - its other errors (no PMT, unknown streams) still write the
     * segment. */
    if (ret == 0) {
        bool decrypt_failed = ms->encryptiontype == ENC_AES128 && 0 != decrypt_aes128(ms, seg);
        if (!decrypt_failed && !ms->is_map) {
            strip_disguise_prefix(seg);
        }
        if (!decrypt_failed && ms->encryptiontype == ENC_AES_SAMPLE) {
            decrypt_failed = 1 == decrypt_sample_aes(ms, seg);
        }
        if (decrypt_failed) {
            MSG_ERROR("Could not decrypt segment %d.\n", ms->sequence_number);
            MSG_API("{\"error_code\":-1, \"error_msg\":\"decrypt\"}\n");
            ret = VOD_SEG_ERROR;
        }
    }
    if (ret != 0) {
        free(seg->data);
        seg->data = NULL;
    }

    /* normally we want to reuse sessions,
     * so restore it in case when fresh session
     * was requested do to re-try
     */
    if (retries) {
        set_fresh_connect_http_session(*psession, 0);
    }

    return ret;
}

bool consecutive_sync_byte(uint8_t *buf, size_t len, uint8_t n) {
    if (len < n * TS_PACKET_LENGTH) {
        return false;
    }

    for (uint8_t i = 1; i < n; ++i) {
        if (buf[i * TS_PACKET_LENGTH] != TS_SYNC_BYTE) {
            return false;
        }
    }

    return true;
}

uint8_t * find_first_ts_packet(ByteBuffer_t *buf) {
    uint8_t *cursor = buf->data;
    size_t len = buf->len;

    while (TS_PACKET_LENGTH <= len) {
        uint8_t *next = memchr(cursor, TS_SYNC_BYTE, len);
        if (next == NULL) {
            return NULL;
        }
        len -= (next - cursor);
        cursor = next;
        if (consecutive_sync_byte(cursor, len, 3)) {
            return cursor;
        }
        ++cursor;
        --len;
    }

    return NULL;
}

/* Write one VOD segment. false when the output took fewer bytes (disk full) -
 * the download then fails instead of reporting an incomplete file as done; the
 * resume sidecar still points before this segment. */
static bool vod_write(write_ctx_t *out_ctx, const uint8_t *data, int len, int64_t *download_size)
{
    size_t written = out_ctx->write(data, (size_t)len, out_ctx->opaque);
    *download_size += written;
    if (written != (size_t)len) {
        MSG_ERROR("Could not write to the output file.\n");
        MSG_API("{\"error_code\":-1, \"error_msg\":\"write\"}\n");
        return false;
    }
    return true;
}

/* Persist resume progress after a media segment. Flush the output, then take
 * the byte count from the real file position rather than a running counter -
 * that way a miscount anywhere in the writer (e.g. a short write counted in
 * full) cannot desync the sidecar from the file. */
static void resume_checkpoint(hls_resume_state_t *resume, write_ctx_t *out_ctx, int done, int64_t bytes)
{
    if (!resume) {
        return;
    }
    if (out_ctx && out_ctx->opaque) {
        FILE *f = (FILE *)out_ctx->opaque;
        fflush(f);
#ifdef _MSC_VER
        __int64 pos = _ftelli64(f);
#else
        off_t pos = ftello(f);
#endif
        if (pos >= 0) {
            bytes = (int64_t)pos;
        }
    }
    resume_save(resume, done, bytes);
}

/* download_hls_fmp4_av(): the video is not fMP4 - the normal path goes on */
#define FMP4_AV_NOT_FMP4 (-1)

/* two EXT-X-MAPs with the same source (URL + byte range) */
static bool same_map_source(const struct hls_media_segment *a, const struct hls_media_segment *b)
{
    return a && b && a->url && b->url && !strcmp(a->url, b->url)
        && a->offset == b->offset && a->size == b->size;
}

/* the first media segment after ms, NULL if there is none */
static struct hls_media_segment *next_media_segment(struct hls_media_segment *ms)
{
    for (ms = ms ? ms->next : NULL; ms && ms->is_map; ms = ms->next) {
    }
    return ms;
}

/* Writes one fMP4 segment's fragments (track src_id renamed to dst_id)
 * straight from its buffer. 0 written, 1 error (reported). */
static int fmp4_write_segment(write_ctx_t *out_ctx, ByteBuffer_t *seg, uint32_t src_id, uint32_t dst_id,
                              int64_t *download_size)
{
    if (fmp4_prepare_fragments(seg, src_id, dst_id) < 0) {
        fmp4_alt_audio_failed();
        return 1;
    }
    int64_t written = fmp4_write_fragments(out_ctx, seg);
    if (written < 0) {
        MSG_ERROR("Could not write to the output file.\n");
        MSG_API("{\"error_code\":-1, \"error_msg\":\"write\"}\n");
        return 1;
    }
    *download_size += written;
    return 0;
}

/* VOD, fMP4 video with a separate fMP4 audio rendition (both start with an
 * EXT-X-MAP): one fMP4 file with both tracks, see fmp4_build_av_init().
 * After each video segment comes the audio that starts before the video
 * segment ends (by the EXTINF timeline), after the last one all the rest - so
 * a resume after N video segments knows exactly which audio is in the file.
 * Returns 0 / 1 like download_hls(), or FMP4_AV_NOT_FMP4. */
static int download_hls_fmp4_av(write_ctx_t *out_ctx, hls_media_playlist_t *me, hls_media_playlist_t *me_audio,
                                hls_resume_state_t *resume, void **psession)
{
    struct hls_media_segment *ms = me->first_media_segment;
    struct hls_media_segment *as = me_audio->first_media_segment;
    ByteBuffer_t vinit, ainit, seg;
    fmp4_buf_t buf = {0};
    fmp4_av_mux_t mux = {0};
    int ret = 0;

    memset(&ainit, 0x00, sizeof(ainit));
    if (0 != vod_download_segment(psession, me, ms, &vinit)) {
        return 1;
    }
    if (0 != detect_media_type(me, &vinit)) {
        free(vinit.data);
        return 1;
    }
    if (me->media_type != MEDIA_TYPE_FMP4) {
        free(vinit.data);
        return FMP4_AV_NOT_FMP4;
    }
    if (0 != vod_download_segment(psession, me_audio, as, &ainit)) {
        free(vinit.data);
        return 1;
    }
    if (0 != fmp4_build_av_init(&mux, &vinit, &ainit, &buf)) {
        fmp4_alt_audio_failed();
        ret = 1;
        goto out;
    }

    bool resuming = resume && resume->done > 0;
    int64_t download_size = resume ? resume->bytes : 0;
    if (!resuming && !vod_write(out_ctx, buf.data, (int)buf.len, &download_size)) {
        ret = 1;
        goto out;
    }

    uint64_t video_end_ms = 0;      /* EXTINF timeline: end of the current video segment */
    uint64_t audio_start_ms = 0;    /* ... start of the next audio segment */
    uint64_t downloaded_duration_ms = 0;
    int media_seg_done = 0;
    int written_segments = 0, skipped_segments = 0, gap_segments = 0, total_media_segments = 0;
    bool warned_map = false;
    time_t repTime = 0;

    for (struct hls_media_segment *t = me->first_media_segment; t; t = t->next) {
        total_media_segments += t->is_map ? 0 : 1;
    }

    for (ms = ms->next, as = as->next; ms; ms = ms->next) {
        if (ms->is_map) {
            /* one moov for the whole file - a new init cannot go in */
            if (!warned_map && !same_map_source(me->first_media_segment, ms)) {
                MSG_WARNING("A new EXT-X-MAP mid-stream is ignored when the audio track is muxed in.\n");
                warned_map = true;
            }
            continue;
        }
        video_end_ms += ms->duration_ms;
        bool last = NULL == next_media_segment(ms);

        if (resuming && media_seg_done < resume->done) {
            /* already in the file, with the audio that goes with it */
            downloaded_duration_ms += ms->duration_ms;
            media_seg_done++;
            while (as && (as->is_map || audio_start_ms < video_end_ms || last)) {
                audio_start_ms += as->is_map ? 0 : as->duration_ms;
                as = as->next;
            }
            continue;
        }

        if (ms->is_gap) {
            MSG_WARNING("Segment %d is a gap (EXT-X-GAP) - skipped.\n", ms->sequence_number);
            gap_segments++;
        } else {
            int seg_ret = vod_download_segment(psession, me, ms, &seg);
            if (seg_ret == VOD_SEG_DOWNLOAD_ERROR && hls_args.ignore_download_errors) {
                MSG_WARNING("Skipping segment %d - the output will have a gap.\n", ms->sequence_number);
                skipped_segments++;
            } else if (seg_ret) {
                ret = 1;
                break;
            } else {
                ret = fmp4_write_segment(out_ctx, &seg, 0, 0, &download_size);
                free(seg.data);
                if (ret) {
                    break;
                }
                written_segments++;
            }
        }

        /* the audio that plays during this video segment */
        while (as && (as->is_map || audio_start_ms < video_end_ms || last)) {
            if (as->is_map) {
                if (!warned_map && !same_map_source(me_audio->first_media_segment, as)) {
                    MSG_WARNING("A new EXT-X-MAP mid-stream is ignored when the audio track is muxed in.\n");
                    warned_map = true;
                }
                as = as->next;
                continue;
            }
            audio_start_ms += as->duration_ms;
            if (as->is_gap) {
                MSG_WARNING("Audio segment %d is a gap (EXT-X-GAP) - skipped.\n", as->sequence_number);
            } else {
                int audio_ret = vod_download_segment(psession, me_audio, as, &seg);
                if (audio_ret == VOD_SEG_DOWNLOAD_ERROR && hls_args.ignore_download_errors) {
                    MSG_WARNING("Skipping audio segment %d - the output will have a gap.\n", as->sequence_number);
                } else if (audio_ret) {
                    ret = 1;
                    break;
                } else {
                    ret = fmp4_write_segment(out_ctx, &seg, mux.audio_src_id, mux.audio_id, &download_size);
                    free(seg.data);
                    if (ret) {
                        break;
                    }
                }
            }
            as = as->next;
        }
        if (ret) {
            break;
        }

        downloaded_duration_ms += ms->duration_ms;
        media_seg_done++;
        time_t curRepTime = time(NULL);
        if ((curRepTime - repTime) >= 1) {
            MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);
            repTime = curRepTime;
        }
        resume_checkpoint(resume, out_ctx, media_seg_done, download_size);
    }

    if (ret == 0 && (skipped_segments > 0 || gap_segments > 0)) {
        if (written_segments == 0) {
            MSG_ERROR("No media segment could be downloaded.\n");
            ret = 1;
        } else {
            MSG_WARNING("%d of %d segments were skipped - the output has gaps.\n", skipped_segments + gap_segments, total_media_segments);
        }
    }
    if (resume && ret == 0) {
        resume_clear(resume->out_filename);
    }
    MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);

out:
    free(vinit.data);
    free(ainit.data);
    free(buf.data);
    return ret;
}

int download_hls(write_ctx_t *out_ctx, hls_media_playlist_t *me, hls_media_playlist_t *me_audio, hls_resume_state_t *resume)
{
    MSG_VERBOSE("Downloading segments.\n");
    MSG_API("{\"d_t\":\"vod\"}\n"); // d_t - download type
    MSG_API("{\"t_d\":%u,\"d_d\":0, \"d_s\":0}\n", (uint32_t)(me->total_duration_ms / 1000)); // t_d - total duration, d_d  - download duration, d_s - download size

    int ret = 0;
    void *session = init_hls_session();
    set_timeout_session(session, 2L, 3L);
    time_t repTime = 0;

    int total_media_segments = 0;
    for (struct hls_media_segment *t = me->first_media_segment; t; t = t->next) {
        if (!t->is_map) {
            total_media_segments++;
        }
    }

    uint64_t downloaded_duration_ms = 0;
    int media_seg_done = resume ? resume->done : 0;
    int64_t download_size = resume ? resume->bytes : 0;
    struct ByteBuffer seg;
    struct ByteBuffer seg_audio;

    struct hls_media_segment *ms = me->first_media_segment;
    struct hls_media_segment *ms_audio = NULL;
    merge_context_t merge_context;
    bool audio_map_written = (resume && resume->done > 0);
    int skipped_segments = 0;   /* -I */
    int gap_segments = 0;       /* EXT-X-GAP */
    int written_segments = 0;
    written_map_t written_map = {0};
    /* a discontinuity was crossed since the last A/V merge - kept until the
     * next merge, also when -I skips the flagged segment */
    bool merge_reset_pending = false;

    if (me_audio) {
        ms_audio = me_audio->first_media_segment;
        memset(&merge_context, 0x00, sizeof(merge_context));
        merge_context.out = out_ctx;
    }

    if (resume && resume->done >= total_media_segments && total_media_segments > 0) {
        MSG_PRINT("Nothing to resume - the download was already complete.\n");
        /* a final progress line, so a frontend that only reads the JSON status
         * sees the finished size instead of the initial "d_s":0 */
        MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(me->total_duration_ms / 1000), resume->bytes);
        resume_clear(resume->out_filename);
        clean_http_session(session);
        return 0;
    }

    /* fMP4 video and audio rendition, both with an init segment: muxed into
     * one fMP4 file with both tracks */
    if (ms && ms->is_map && ms_audio && ms_audio->is_map) {
        int fmp4_ret = download_hls_fmp4_av(out_ctx, me, me_audio, resume, &session);
        if (fmp4_ret != FMP4_AV_NOT_FMP4) {
            clean_http_session(session);
            return fmp4_ret;
        }
    }

    /* Fast-forward past the media segments a previous run already wrote,
     * without fetching or writing anything. The video cursor is the one that
     * matters; the TS+merge path keeps the audio cursor in lockstep with it
     * (as the main loop does), and the fMP4 path does not use the audio
     * cursor at all. */
    if (resume && resume->done > 0) {
        int skipped = 0;
        while (ms && skipped < resume->done) {
            if (ms->is_map) {
                /* already in the file - a repeat of it after the resume point
                 * must not be written again */
                written_map_set(&written_map, ms, NULL);
                ms = ms->next;
                continue;
            }
            if (me_audio && ms_audio && ms_audio->is_map) {
                ms_audio = ms_audio->next;
                continue;
            }
            downloaded_duration_ms += ms->duration_ms;   /* keep the progress report honest */
            ms = ms->next;
            if (me_audio && ms_audio) {
                ms_audio = ms_audio->next;
            }
            skipped++;
        }
        MSG_VERBOSE("Resumed past %d segments.\n", resume->done);
    }

    while(ms) {
        /* Initialization segment (EXT-X-MAP): write it verbatim, never run it
         * through the TS packet scanner or the audio/video merge, and do not
         * consume a segment from the other playlist for it. */
        if (ms->is_map) {
            /* a repeated EXT-X-MAP (same source) is not fetched again */
            if (written_map_same_source(&written_map, ms)) {
                ms = ms->next;
                continue;
            }
            if (0 != vod_download_segment(&session, me, ms, &seg)) {
                ret = 1;
                break;
            }
            if (0 != detect_media_type(me, &seg)) {
                free(seg.data);
                ret = 1;
                break;
            }
            /* same init bytes under another URL: nothing to write */
            bool map_ok = written_map_same_bytes(&written_map, &seg)
                       || vod_write(out_ctx, seg.data, seg.len, &download_size);
            if (map_ok) {
                written_map_set(&written_map, ms, &seg);
            }
            free(seg.data);
            if (!map_ok) {
                ret = 1;
                break;
            }
            ms = ms->next;
            continue;
        }
        if (ms_audio && ms_audio->is_map) {
            if (0 != vod_download_segment(&session, me_audio, ms_audio, &seg_audio)) {
                ret = 1;
                break;
            }
            /* fMP4 video with an audio init lands here only when the mux in
             * download_hls_fmp4_av() was not possible (no video EXT-X-MAP in
             * front) - video alone would come out silent. An fMP4 audio init
             * must not go raw into a TS file either. */
            if (me->media_type == MEDIA_TYPE_FMP4 || buffer_is_fmp4(&seg_audio)) {
                free(seg_audio.data);
                fmp4_alt_audio_failed();
                ret = 1;
                break;
            }
            /* Only the leading audio init segment may be written raw. A
             * second one mid-stream (re-init after a discontinuity) would
             * land inside the muxed TS and corrupt it. */
            if (!audio_map_written) {
                if (!vod_write(out_ctx, seg_audio.data, seg_audio.len, &download_size)) {
                    free(seg_audio.data);
                    ret = 1;
                    break;
                }
                audio_map_written = true;
            } else {
                MSG_WARNING("Mid-stream audio EXT-X-MAP ignored - re-init after a discontinuity is not handled.\n");
            }
            free(seg_audio.data);
            ms_audio = ms_audio->next;
            continue;
        }

        if (ms->discontinuity || (ms_audio && ms_audio->discontinuity)) {
            merge_reset_pending = true;
        }
        if (ms->is_gap) {
            /* EXT-X-GAP: nothing to fetch; the paired audio segment goes with
             * it so the TS merge stays in step (fMP4 does not use that cursor) */
            MSG_WARNING("Segment %d is a gap (EXT-X-GAP) - skipped.\n", ms->sequence_number);
            gap_segments++;
            ms = ms->next;
            if (ms_audio && me->media_type != MEDIA_TYPE_FMP4) {
                ms_audio = ms_audio->next;
            }
            media_seg_done++;
            resume_checkpoint(resume, out_ctx, media_seg_done, download_size);
            continue;
        }
        int seg_ret = vod_download_segment(&session, me, ms, &seg);
        if (0 != seg_ret) {
            if (seg_ret == VOD_SEG_DOWNLOAD_ERROR && hls_args.ignore_download_errors) {
                /* -I: leave a gap; the paired audio segment goes with it so
                 * the TS merge stays in step (fMP4 does not use that cursor) */
                MSG_WARNING("Skipping segment %d - the output will have a gap.\n", ms->sequence_number);
                skipped_segments++;
                ms = ms->next;
                if (ms_audio && me->media_type != MEDIA_TYPE_FMP4) {
                    ms_audio = ms_audio->next;
                }
                continue;
            }
            ret = 1;
            break;
        }

        if (0 != detect_media_type(me, &seg)) {
            free(seg.data);
            ret = 1;
            break;
        }

        if (ms->discontinuity) {
            MSG_WARNING("Crossing EXT-X-DISCONTINUITY at segment %d - output may not be seamless.\n", ms->sequence_number);
        }

        /* Fragmented MP4: concatenate init + media fragments verbatim. With
         * a separate audio rendition this is reached only when the mux in
         * download_hls_fmp4_av() was not possible (no init segments) - video
         * alone would come out silent. */
        if (me->media_type == MEDIA_TYPE_FMP4) {
            if (ms_audio) {
                free(seg.data);
                fmp4_alt_audio_failed();
                ret = 1;
                break;
            }
            bool frag_ok = vod_write(out_ctx, seg.data, seg.len, &download_size);
            free(seg.data);
            if (!frag_ok) {
                ret = 1;
                break;
            }
            written_segments++;
            downloaded_duration_ms += ms->duration_ms;
            time_t curRepTime = time(NULL);
            if ((curRepTime - repTime) >= 1) {
                MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);
                repTime = curRepTime;
            }
            ms = ms->next;
            media_seg_done++;
            resume_checkpoint(resume, out_ctx, media_seg_done, download_size);
            continue;
        }

        uint8_t *first_video_packet = find_first_ts_packet(&seg);
        uint8_t *first_audio_packet = NULL;
        memset(&seg_audio, 0x00, sizeof(seg_audio));
        if (ms_audio && ms_audio->is_gap) {
            /* the audio of this segment is missing (EXT-X-GAP): video alone */
            MSG_WARNING("Audio segment %d is a gap (EXT-X-GAP) - writing the video only.\n", ms_audio->sequence_number);
        } else if (ms_audio) {
            int audio_ret = vod_download_segment(&session, me_audio, ms_audio, &seg_audio);
            if (0 != audio_ret) {
                free(seg.data);
                if (audio_ret == VOD_SEG_DOWNLOAD_ERROR && hls_args.ignore_download_errors) {
                    /* -I: drop the video segment too, so both tracks have
                     * the same gap */
                    MSG_WARNING("Skipping segment %d - the output will have a gap.\n", ms->sequence_number);
                    skipped_segments++;
                    ms = ms->next;
                    ms_audio = ms_audio->next;
                    continue;
                }
                ret = 1;
                break;
            }
            /* fMP4 audio cannot go into the TS packets - without this the
             * video would be written alone, silently */
            if (buffer_is_fmp4(&seg_audio)) {
                free(seg_audio.data);
                free(seg.data);
                fmp4_alt_audio_failed();
                ret = 1;
                break;
            }
            first_audio_packet = audio_merge_start(&seg_audio);
        }

        // first segment should be TS for success merge
        if (first_video_packet && first_audio_packet) {
            size_t video_len = seg.len - (first_video_packet - seg.data);
            size_t audio_len = seg_audio.len - (first_audio_packet - seg_audio.data);

            /* the PIDs / PMT may have changed at the discontinuity: the merge
             * works its PMT out again */
            if (merge_reset_pending) {
                merge_context_reset(&merge_context);
                merge_reset_pending = false;
            }
            size_t merged = merge_packets(
                &merge_context,
                first_video_packet,
                video_len,
                first_audio_packet,
                audio_len
            );
            download_size += merged;
            if (!merged && first_audio_packet == seg_audio.data && !memcmp(seg_audio.data, "ID3", 3)) {
                /* packed audio hlsdl cannot pack (no timestamp in the ID3
                 * tag, unknown codec): the video goes in alone, as it always
                 * did before packed audio was merged */
                MSG_WARNING("Could not merge the packed audio of segment %d - writing the video only.\n", ms->sequence_number);
                if (!vod_write(out_ctx, seg.data, seg.len, &download_size)) {
                    ret = 1;
                }
            } else if (!merged) {
                /* 0 = no PMT to merge or nothing could be written - the
                 * segment would silently be missing from the file */
                MSG_ERROR("Could not merge audio and video of segment %d.\n", ms->sequence_number);
                MSG_API("{\"error_code\":-1, \"error_msg\":\"merge\"}\n");
                ret = 1;
            }
        } else if (!vod_write(out_ctx, seg.data, seg.len, &download_size)) {
            ret = 1;
        }

        if (ms_audio) {
            free(seg_audio.data);
            ms_audio = ms_audio->next;
        }

        free(seg.data);
        if (ret) {
            break;
        }
        written_segments++;

        downloaded_duration_ms += ms->duration_ms;

        time_t curRepTime = time(NULL);
        if ((curRepTime - repTime) >= 1) {
            MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);
            repTime = curRepTime;
        }

        ms = ms->next;
        media_seg_done++;
        resume_checkpoint(resume, out_ctx, media_seg_done, download_size);
    }

    if (ret == 0 && (skipped_segments > 0 || gap_segments > 0)) {
        if (written_segments == 0) {
            /* -I must not turn "nothing could be fetched" into a success */
            MSG_ERROR("No media segment could be downloaded.\n");
            ret = 1;
        } else {
            MSG_WARNING("%d of %d segments were skipped - the output has gaps.\n", skipped_segments + gap_segments, total_media_segments);
        }
    }

    if (resume && ret == 0) {
        resume_clear(resume->out_filename);
    }

    MSG_API("{\"t_d\":%u,\"d_d\":%u,\"d_s\":%"PRId64"}\n", (uint32_t)(me->total_duration_ms / 1000), (uint32_t)(downloaded_duration_ms / 1000), download_size);

    written_map_free(&written_map);
    clean_http_session(session);

    return ret;
}

int print_enc_keys(hls_media_playlist_t *me)
{
    struct hls_media_segment *ms = me->first_media_segment;
    while(ms) {
        if (ms->encryptiontype == ENC_UNSUPPORTED) {
            MSG_PRINT("[UNSUPPORTED METHOD] segment %d\n", ms->sequence_number);
        } else if (ms->encryptiontype != ENC_NONE) {
            fill_key_value(&(ms->enc_aes));
            MSG_PRINT("[AES-128]KEY: 0x");
            for(size_t count = 0; count < KEYLEN; count++) {
                MSG_PRINT("%02x", ms->enc_aes.key_value[count]);
            }
            MSG_PRINT(" IV: 0x");
            for(size_t count = 0; count < KEYLEN; count++) {
                MSG_PRINT("%02x", ms->enc_aes.iv_value[count]);
            }
            MSG_PRINT("\n");
        }
        ms = ms->next;
    }
    return 0;
}

void media_segment_cleanup(struct hls_media_segment *ms)
{
    if (ms)
    {
        free(ms->url);
        free(ms->enc_aes.key_url);
        free(ms);
    }
}

void media_playlist_cleanup(hls_media_playlist_t *me)
{
    struct hls_media_segment *ms = me->first_media_segment;
    free(me->source);
    free(me->orig_url);
    free(me->url);
    free(me->audio_grp);
    free(me->resolution);
    free(me->codecs);
    free(me->enc_aes.key_url);

    while(ms){
        me->first_media_segment = ms->next;
        media_segment_cleanup(ms);
        ms = me->first_media_segment;
    }
    assert(me->first_media_segment == NULL);
    me->last_media_segment = NULL;
}

static void audio_cleanup(hls_audio_t *audio)
{
    free(audio->url);
    free(audio->grp_id);
    free(audio->lang);
    free(audio->name);
}

void master_playlist_cleanup(struct hls_master_playlist *ma)
{
    hls_media_playlist_t *me = ma->media_playlist;
    while (me) {
        hls_media_playlist_t *ptr = me;
        me = me->next;
        media_playlist_cleanup(ptr);
        free(ptr);
    }

    hls_audio_t *audio = ma->audio;
    while (audio) {
        hls_audio_t *ptr = audio;
        audio = audio->next;
        audio_cleanup(ptr);
        free(ptr);
    }

    free(ma->source);
    free(ma->orig_url);
    free(ma->url);
}

/* Keys fetched so far, by key URL. Several entries, because a separate audio
 * rendition usually has a key of its own: with a single entry the video and
 * the audio key pushed each other out and every segment cost a key request.
 * Replaced round robin. Used from the downloading thread only. */
#define KEY_CACHE_SIZE 8
/* attempts per key request (VOD; live gets one, see live_download) */
#define KEY_MAX_TRIES 3

static struct {
    char *url;
    uint8_t value[KEYLEN];
} key_cache[KEY_CACHE_SIZE];
static int key_cache_next = 0;
/* kept between key requests, so a key costs no new TCP / TLS handshake */
static void *key_session = NULL;

static void key_cache_put(const char *url, const uint8_t *value)
{
    char *copy = strdup(url);
    if (!copy) {
        return;
    }
    free(key_cache[key_cache_next].url);
    key_cache[key_cache_next].url = copy;
    memcpy(key_cache[key_cache_next].value, value, KEYLEN);
    key_cache_next = (key_cache_next + 1) % KEY_CACHE_SIZE;
}

static bool key_cache_get(const char *url, uint8_t *value)
{
    for (int i = 0; i < KEY_CACHE_SIZE; i++) {
        if (key_cache[i].url && 0 == strcmp(key_cache[i].url, url)) {
            memcpy(value, key_cache[i].value, KEYLEN);
            return true;
        }
    }
    return false;
}

void fill_key_value_cleanup(void)
{
    for (int i = 0; i < KEY_CACHE_SIZE; i++) {
        free(key_cache[i].url);
        key_cache[i].url = NULL;
    }
    if (key_session) {
        clean_http_session(key_session);
        key_session = NULL;
    }
}

int fill_key_value(struct enc_aes128 *es)
{
    if (es && es->key_url)
    {
        if (key_cache_get(es->key_url, es->key_value))
        {
            /* known key */
        }
        else if (hls_args.key_value)
        {
            memcpy(es->key_value, hls_args.key_value, KEYLEN);
            key_cache_put(es->key_url, es->key_value);
        } else
        {
            char *key_url = NULL;
            char *key_value = NULL;
            size_t size = 0;
            long http_code = 0;

            if (NULL != hls_args.key_uri_replace_old && \
                NULL != hls_args.key_uri_replace_new && \
                '\0' != hls_args.key_uri_replace_old[0]) {
                key_url = repl_str(es->key_url, hls_args.key_uri_replace_old, hls_args.key_uri_replace_new);
            } else {
                key_url = es->key_url;
            }

            /* A key server hiccup used to fail a whole VOD download at once
             * (segments get HLSDL_MAX_RETRIES, the key got none). A refused
             * key (401/403/410) is not asked for again. */
            for (int tries = 0; ; tries++) {
                if (!key_session) {
                    key_session = init_hls_session();
                    set_timeout_session(key_session, 2L, 15L);
                }
                size = 0;
                http_code = get_data_from_url_with_session(&key_session, key_url, &key_value, &size, BINKEY, NULL, -1, -1);
                if (http_code == 200) {
                    break;
                }
                free(key_value);
                key_value = NULL;
                /* the next attempt starts on a fresh connection */
                clean_http_session(key_session);
                key_session = NULL;
                if (http_code == 401 || http_code == 403 || http_code == 410 || tries + 1 >= (live_download ? 1 : KEY_MAX_TRIES)) {
                    break;
                }
                MSG_WARNING("Getting key-file [%s] failed http_code[%d] - retrying.\n", es->key_url, (int)http_code);
                sleep(1);
            }
            if (es->key_url != key_url) {
                free(key_url);
            }

            if (http_code != 200) {
                MSG_ERROR("Getting key-file [%s] failed http_code[%d].\n", es->key_url, (int)http_code);
                return 1;
            }

            if (size != KEYLEN || !key_value) {
                MSG_ERROR("Wrong length key-file. Expected %u bytes but got %u.\n", KEYLEN, (unsigned)size);
                free(key_value);
                return 1;
            }

            memcpy(es->key_value, key_value, KEYLEN);
            free(key_value);

            key_cache_put(es->key_url, es->key_value);
        }

        free(es->key_url);
        es->key_url = NULL;
    }

    return 0;
}
