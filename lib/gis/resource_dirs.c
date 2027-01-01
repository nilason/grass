/*!
   \file lib/gis/resource_dirs.c

   \brief GIS Library - Get paths to resource directories.

   \author Nicklas Larsson

   SPDX-FileCopyrightText: 2025 Nicklas Larsson
   SPDX-FileCopyrightText: GRASS Development Team
   SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <grass/config.h>

#if defined(_WIN32)
#include <windows.h>
#include <wchar.h>
#elif defined(HAVE_DLADDR)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <libgen.h>
#else
#error Support for Dynamically Loaded Libraries (DL) is missing
#endif // defined(_WIN32)

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && \
    !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
#define RESOURCE_DIRS_ATOMIC 1
#else
#define RESOURCE_DIRS_ATOMIC 0
#endif

#include <grass/gis.h>
#include <grass/glocale.h>

static char *path_dirname(char *path);
static char *normalize_path_imp(const char *path);

#ifdef _WIN32
#include <windows.h>
#include <wchar.h>

static wchar_t *utf8_to_utf16(const char *str);
static char *utf16_to_utf8(const wchar_t *str);

// #define GRASS_CONFIG_RELATIVE_PATH "../lib/grass/grass.conf"
#define GRASS_CONFIG_RELATIVE_PATH "grass/grass.conf"

#else // POSIX

#define GRASS_CONFIG_RELATIVE_PATH "grass/grass.conf"

#endif // _WIN32

typedef enum {
    GRASS_COLORSDIR,
    GRASS_DOCDIR,
    GRASS_ETCBINDIR,
    GRASS_ETCDIR,
    GRASS_FONTSDIR,
    GRASS_GRAPHICSDIR,
    GRASS_GUISCRIPTDIR,
    GRASS_LOCALEDIR,
    GRASS_MISCDIR,
    GRASS_MKDOCSDIR,
    GRASS_RESOURCE_DIR_COUNT
} GResourceDirType;

static const char *const g_resource_dir_type_names[GRASS_RESOURCE_DIR_COUNT] = {
    "GRASS_COLORSDIR",    "GRASS_DOCDIR",    "GRASS_ETCBINDIR",
    "GRASS_ETCDIR",       "GRASS_FONTSDIR",  "GRASS_GRAPHICSDIR",
    "GRASS_GUISCRIPTDIR", "GRASS_LOCALEDIR", "GRASS_MISCDIR",
    "GRASS_MKDOCSDIR"};

#define MAX_PAIRS   32
#define MAX_KEY_LEN 64
#define MAX_VAL_LEN 512

typedef struct {
    char key[MAX_KEY_LEN];
    char value[MAX_VAL_LEN];
} KVPair;

static KVPair g_config[MAX_PAIRS];
static size_t g_config_count = 0;

static void config_init_if_needed(void);
static const char *config_lookup(const char *key);
static const char *get_g_env(GResourceDirType t);

/*!
   \brief Lexically normalize a path.

   Removes redundant directory separators and resolves
   current-directory and parent-directory components.

   On Windows, the input and output strings are UTF-8 encoded.
   Relative paths are converted to absolute paths on Windows,
   whereas they remain relative on POSIX systems.

   On Windows, relative paths are resolved against the current
   working directory. Windows extended-length and device
   namespace paths may not undergo ordinary lexical normalization.

   Symbolic links are not resolved and the path need not exist.
   An empty input path is returned unchanged.

   The returned string must be released with G_free().

   \since version 8.7

   \param path Null-terminated path

   \return Newly allocated normalized path
   \return NULL on failure
 */
char *G_normalize_path(const char *path)
{
    return normalize_path_imp(path);
}

const char *G_config_get(const char *key)
{
    config_init_if_needed();

    return config_lookup(key);
}

const char *G_colors_dir(void)
{
    return get_g_env(GRASS_COLORSDIR);
}

const char *G_doc_dir(void)
{
    return get_g_env(GRASS_DOCDIR);
}

const char *G_etcbin_dir(void)
{
    return get_g_env(GRASS_ETCBINDIR);
}

const char *G_etc_dir(void)
{
    return get_g_env(GRASS_ETCDIR);
}

const char *G_fonts_dir(void)
{
    return get_g_env(GRASS_FONTSDIR);
}

const char *G_graphics_dir(void)
{
    return get_g_env(GRASS_GRAPHICSDIR);
}

const char *G_gui_resource_dir(void)
{
    return getenv("GRASS_GUIRESDIR");
}

const char *G_gui_script_dir(void)
{
    return get_g_env(GRASS_GUISCRIPTDIR);
}

const char *G_gui_wx_dir(void)
{
    return getenv("GRASS_GUIWXDIR");
}

const char *G_locale_dir(void)
{
    return get_g_env(GRASS_LOCALEDIR);
}

const char *G_misc_dir(void)
{
    return get_g_env(GRASS_MISCDIR);
}

const char *G_mkdoc_dir(void)
{
    return get_g_env(GRASS_MKDOCSDIR);
}

// Internal

static int parse_line(const char *line, char *out_key, char *out_val)
{
    const char *eq = strchr(line, '=');

    if (!eq)
        return 0;

    size_t klen = (size_t)(eq - line);

    if (klen >= MAX_KEY_LEN)
        return -1;

    memcpy(out_key, line, klen);
    out_key[klen] = '\0';

    const char *vstart = eq + 1;
    size_t vlen = strcspn(vstart, "\r\n");

    if (vlen >= MAX_VAL_LEN)
        return -1;

    memcpy(out_val, vstart, vlen);
    out_val[vlen] = '\0';

    G_strip(out_key);
    G_strip(out_val);

    return out_key[0] != '\0';
}

static int config_load_file(FILE *fp)
{
    if (!fp)
        return -1;
    g_config_count = 0;

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        // Skip comments and blank lines
        char *p = line;
        while (isspace((unsigned char)*p))
            p++;
        if (*p == '\0' || *p == '#' || *p == ';')
            continue;

        char key[MAX_KEY_LEN] = {0}, val[MAX_VAL_LEN] = {0};
        int status = parse_line(p, key, val);

        if (status < 0)
            return -1;

        if (status == 0)
            continue;

        // Overwrite if key already exists
        size_t i;
        for (i = 0; i < g_config_count; i++) {
            if (strcmp(g_config[i].key, key) == 0) {
                G_strlcpy(g_config[i].value, val, MAX_VAL_LEN);
                break;
            }
        }
        if (i == g_config_count) {
            if (g_config_count < MAX_PAIRS) {
                G_strlcpy(g_config[g_config_count].key, key, MAX_KEY_LEN);
                G_strlcpy(g_config[g_config_count].value, val, MAX_VAL_LEN);
                g_config_count++;
            }
            else {
                G_warning(
                    "%s maximum number of configuration key-value entries.",
                    __func__);
                return -2;
            }
        }
    }
    return ferror(fp) ? -1 : 0;
}

static const char grass_config_anchor = 0;

static char *get_library_path(void)
{
#if defined(_WIN32)
    HMODULE module = NULL;

    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)&grass_config_anchor, &module)) {
        return NULL;
    }

    DWORD size = 1024;

    for (;;) {
        wchar_t *path = G_malloc((size_t)size * sizeof(*path));
        DWORD len = GetModuleFileNameW(module, path, size);

        if (!len) {
            G_free(path);
            return NULL;
        }

        if (len < size) {
            char *result = utf16_to_utf8(path);
            G_free(path);
            return result;
        }

        G_free(path);
        size *= 2;
    }

#elif defined(HAVE_DLADDR)
    Dl_info info;

    if (dladdr(&grass_config_anchor, &info) == 0)
        return NULL;

    return G_store(info.dli_fname);

#else
#error Support for dynamically loaded libraries is missing
#endif
}

static char *get_config_file(void)
{
    char *libfile_name = get_library_path();

    if (!libfile_name)
        return NULL;

    char buf[GPATH_MAX];
    int len = snprintf(buf, sizeof(buf), "%s%c%s", path_dirname(libfile_name),
                       HOST_DIRSEP, GRASS_CONFIG_RELATIVE_PATH);

    G_free(libfile_name);

    if (len < 0 || (size_t)len >= sizeof(buf)) {
        G_warning("GRASS configuration file path is too long.");
        return NULL;
    }

    return G_normalize_path(buf);
}

#if defined(_WIN32)
static INIT_ONCE g_config_once = INIT_ONCE_STATIC_INIT;
#elif RESOURCE_DIRS_ATOMIC
static _Atomic bool g_config_initialized = false;
static atomic_flag g_config_init_lock = ATOMIC_FLAG_INIT;
#else
static bool g_config_initialized = false;
#endif

static FILE *config_open_file(const char *path)
{
#ifdef _WIN32
    wchar_t *wpath = utf8_to_utf16(path);

    if (!wpath) {
        errno = EINVAL;
        return NULL;
    }

    FILE *fp = _wfopen(wpath, L"r");
    int err = errno;

    G_free(wpath);

    errno = err;

    return fp;
#else
    return fopen(path, "r");
#endif
}

static char g_grass_prefix[GPATH_MAX] = {0};

static void config_init(void)
{
    char *path = get_config_file();

    if (!path)
        G_fatal_error("Unable to locate GRASS configuration file.");

    FILE *fp = config_open_file(path);

    if (!fp) {
        int err = errno;
        G_fatal_error("%s unable to open configuration file '%s', %s.",
                      __func__, path, strerror(err));
    }

    int status = config_load_file(fp);
    fclose(fp);

    if (status != 0)
        G_fatal_error("%s unable to load configuration file '%s'.", __func__,
                      path);

    // Resolve the GRASS installation prefix
    const char *prefix = config_lookup("GRASS_PREFIX_RELATIVE");

    if (!prefix)
        G_fatal_error("GRASS_PREFIX_RELATIVE is missing from '%s'.", path);

    char prefix_path[GPATH_MAX];
    int len = snprintf(prefix_path, sizeof(prefix_path), "%s%c%s",
                       path_dirname(path), HOST_DIRSEP, prefix);

    G_free(path);

    if (len < 0 || (size_t)len >= sizeof(prefix_path))
        G_fatal_error("GRASS prefix path is too long.");

    char *resolved_path = G_normalize_path(prefix_path);

    if (!resolved_path)
        G_fatal_error("%s unable to resolve GRASS prefix '%s'.", __func__,
                      prefix_path);

    if (G_strlcpy(g_grass_prefix, resolved_path, sizeof(g_grass_prefix)) >=
        sizeof(g_grass_prefix)) {
        G_fatal_error("%s resolved GRASS prefix '%s' is too long.", __func__,
                      resolved_path);
    }

    G_free(resolved_path);
}

#ifdef _WIN32
static BOOL CALLBACK config_init_once(PINIT_ONCE once, PVOID parameter,
                                      PVOID *context)
{
    (void)once;
    (void)parameter;
    (void)context;

    config_init();

    return TRUE;
}
#endif

static void config_init_if_needed(void)
{
#if defined(_WIN32)
    if (!InitOnceExecuteOnce(&g_config_once, config_init_once, NULL, NULL)) {
        G_fatal_error("Unable to initialize GRASS configuration.");
    }

#elif RESOURCE_DIRS_ATOMIC
    if (atomic_load_explicit(&g_config_initialized, memory_order_acquire))
        return;

    while (atomic_flag_test_and_set_explicit(&g_config_init_lock,
                                             memory_order_acquire)) {
    }

    if (!g_config_initialized) {
        config_init();

        atomic_store_explicit(&g_config_initialized, true,
                              memory_order_release);
    }

    atomic_flag_clear_explicit(&g_config_init_lock, memory_order_release);

#else
    if (!g_config_initialized) {
        config_init();
        g_config_initialized = true;
    }
#endif
}

static const char *resolve_and_set_resource_path(const char *dir_type_name)
{
    char buf[GPATH_MAX];
    const char *value = G_config_get(dir_type_name);

    if (!value || !*value)
        return NULL;

    int len = snprintf(buf, sizeof(buf), "%s%c%s", g_grass_prefix, HOST_DIRSEP,
                       value);

    if (len < 0 || (size_t)len >= sizeof(buf)) {
        G_warning("%s resource path for '%s' is too long.", __func__,
                  dir_type_name);
        return NULL;
    }

    char *path = G_normalize_path(buf);

    if (!path)
        return NULL;

#ifdef _WIN32
    int status = _putenv_s(dir_type_name, path);
#else
    int status = setenv(dir_type_name, path, 1);
#endif

    G_free(path);

    if (status != 0) {
        G_warning("Unable to set environment variable '%s'.", dir_type_name);
        return NULL;
    }

    return getenv(dir_type_name);
}

static const char *config_lookup(const char *key)
{
    for (size_t i = 0; i < g_config_count; i++) {
        if (strcmp(g_config[i].key, key) == 0)
            return g_config[i].value;
    }

    return NULL;
}

static const char *get_g_env(GResourceDirType t)
{
    const char *dir_type_name = g_resource_dir_type_names[t];
    const char *value = getenv(dir_type_name);
    if (value)
        return value;

    return resolve_and_set_resource_path(dir_type_name);
}

#ifdef _WIN32

static wchar_t *utf8_to_utf16(const char *str)
{
    wchar_t *result;
    int len;

    len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, NULL, 0);
    if (!len)
        return NULL;

    result = G_malloc((size_t)len * sizeof(*result));

    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str, -1, result,
                             len)) {
        G_free(result);
        return NULL;
    }

    return result;
}

static char *utf16_to_utf8(const wchar_t *str)
{
    char *result;
    int len;

    len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, str, -1, NULL, 0,
                              NULL, NULL);
    if (!len)
        return NULL;

    result = G_malloc((size_t)len);

    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, str, -1, result,
                             len, NULL, NULL)) {
        G_free(result);
        return NULL;
    }

    return result;
}

static wchar_t *normalize_path_w(const wchar_t *path)
{
    wchar_t *result;
    DWORD size, len;

    size = GetFullPathNameW(path, 0, NULL, NULL);
    if (!size)
        return NULL;

    for (;;) {
        result = G_malloc((size_t)size * sizeof(*result));

        len = GetFullPathNameW(path, size, result, NULL);

        if (!len) {
            G_free(result);
            return NULL;
        }

        if (len < size)
            return result;

        G_free(result);
        size = len;
    }
}

static char *normalize_path_imp(const char *path)
{
    wchar_t *wpath;
    wchar_t *wresult;
    char *result;

    if (!*path)
        return G_store(path);

    wpath = utf8_to_utf16(path);
    if (!wpath)
        return NULL;

    wresult = normalize_path_w(wpath);
    G_free(wpath);

    if (!wresult)
        return NULL;

    result = utf16_to_utf8(wresult);
    G_free(wresult);

    return result;
}

static int is_dirsep(char c)
{
    return c == '/' || c == '\\';
}

/*!
   \brief Windows-compatible implementation of dirname().

   Returns the directory component of a path, recognizing both
   forward slashes and backslashes as directory separators.

   The input string may be modified. The returned pointer refers
   either to the input string or to statically allocated storage
   and must not be freed.

   UTF-8 encoded paths are supported.
 */
char *path_dirname(char *path)
{
    static char dot[] = ".";

    if (!path || !*path)
        return dot;

    size_t len = strlen(path);
    size_t root = 0;

    // Preserve a drive prefix or drive root
    if (len >= 2 && path[1] == ':')
        root = is_dirsep(path[2]) ? 3 : 2;
    else if (is_dirsep(path[0]))
        root = 1;

    // Remove trailing separators
    while (len > root && is_dirsep(path[len - 1]))
        len--;

    // Remove the final component
    while (len > root && !is_dirsep(path[len - 1]))
        len--;

    // Remove redundant separators
    while (len > root && is_dirsep(path[len - 1]))
        len--;

    if (!len)
        return dot;

    path[len] = '\0';

    return path;
}
#else // POSIX

static char *path_dirname(char *path)
{
    return dirname(path);
}

static char *normalize_path_imp(const char *path)
{
    size_t len = strlen(path);
    char *result = G_malloc(len + 1);
    const char *p = path;
    char *out = result;
    int absolute = (*path == '/');

    if (!len) {
        *result = '\0';
        return result;
    }

    if (absolute)
        *out++ = '/';

    while (*p) {
        const char *start;
        size_t length;

        // Skip directory separators
        while (*p == '/')
            p++;

        if (!*p)
            break;

        start = p;

        while (*p && *p != '/')
            p++;

        length = (size_t)(p - start);

        // Ignore current-directory components
        if (length == 1 && start[0] == '.')
            continue;

        if (length == 2 && start[0] == '.' && start[1] == '.') {
            char *last = out;

            // Locate the preceding component
            while (last > result && last[-1] != '/')
                last--;

            // Remove the preceding component unless it is ".."
            if (last < out &&
                !(out - last == 2 && last[0] == '.' && last[1] == '.')) {
                out = last;

                if (out > result + absolute)
                    out--;

                continue;
            }

            // Do not traverse above the root directory
            if (absolute)
                continue;
        }

        // Append the component
        if (out > result && out[-1] != '/')
            *out++ = '/';

        memcpy(out, start, length);
        out += length;
    }

    if (out == result)
        *out++ = '.';

    *out = '\0';

    return result;
}

#endif // _WIN32
