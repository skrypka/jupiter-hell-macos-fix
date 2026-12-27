/* Jupiter Hell Mac Workshop fix.
 *
 * The shipped libsteam_api.dylib is internally mismatched:
 *   - SteamClient() returns a SteamClient017 object
 *   - the flat ISteamClient wrappers use SteamClient018 vtable slots
 *   - GetISteamUGC therefore lands on GetISteamAppList and returns NULL
 *   - the game asks for STEAMUGC_INTERFACE_VERSION010, while this library's
 *     ISteamUGC wrappers match STEAMUGC_INTERFACE_VERSION013
 *
 * The game resolves Steam symbols with dlsym, so this dylib interposes dlsym
 * and returns wrappers for SteamClient and GetISteamUGC. Injected from
 * steam_launch.sh; the game app bundle is not modified.
 */

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *g_log;

static void ugc_log(const char *fmt, ...)
{
    if (!g_log) {
        const char *p = getenv("JH_UGC_LOG");
        if (!p) p = "/tmp/jh_ugc_shim.log";
        g_log = fopen(p, "a");
        if (!g_log) g_log = stderr;
        fprintf(g_log, "\n==== jh_ugc_shim loaded ====\n");
        fflush(g_log);
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

typedef void *(*steam_client_fn)(void);
typedef void *(*create_iface_fn)(const char *);
typedef void *(*get_ugc_fn)(void *, int, int, const char *);
typedef void *(*get_generic_fn)(void *, int, int, const char *);

static steam_client_fn g_real_SteamClient;
static create_iface_fn g_create_iface;
static get_ugc_fn g_real_GetISteamUGC;
static get_generic_fn g_real_GetISteamGenericInterface;

static void *steam_client018(void)
{
    if (!g_create_iface)
        g_create_iface = (create_iface_fn)dlsym(RTLD_DEFAULT, "SteamInternal_CreateInterface");
    if (!g_create_iface)
        return NULL;
    return g_create_iface("SteamClient018");
}

static void *hook_SteamClient(void)
{
    void *p018 = steam_client018();
    if (p018) {
        ugc_log("[SteamClient] returning SteamClient018 %p", p018);
        return p018;
    }
    ugc_log("[SteamClient] SteamClient018 unavailable, falling back");
    return g_real_SteamClient ? g_real_SteamClient() : NULL;
}

static const char *ugc_version_for_lib(const char *version)
{
    if (version && strcmp(version, "STEAMUGC_INTERFACE_VERSION010") == 0)
        return "STEAMUGC_INTERFACE_VERSION013";
    return version;
}

static void *hook_GetISteamUGC(void *client, int user, int pipe, const char *version)
{
    void *p018 = steam_client018();
    void *use = p018 ? p018 : client;
    const char *ver = ugc_version_for_lib(version);
    void *ugc = NULL;

    if (g_real_GetISteamUGC)
        ugc = g_real_GetISteamUGC(use, user, pipe, ver);
    ugc_log("[GetISteamUGC] client=%p use=%p user=%d pipe=%d asked=%s used=%s -> %p",
            client, use, user, pipe, version ? version : "(null)", ver ? ver : "(null)", ugc);
    return ugc;
}

static void *hook_GetISteamGenericInterface(void *client, int user, int pipe, const char *version)
{
    void *p018 = steam_client018();
    void *use = p018 ? p018 : client;
    const char *ver = ugc_version_for_lib(version);
    void *iface = NULL;

    if (g_real_GetISteamGenericInterface)
        iface = g_real_GetISteamGenericInterface(use, user, pipe, ver);
    if (version && strncmp(version, "STEAMUGC_INTERFACE_VERSION", 26) == 0) {
        ugc_log("[GetISteamGenericInterface] asked=%s used=%s -> %p",
                version, ver ? ver : "(null)", iface);
    }
    return iface;
}

static int is_ugc_getter(const char *symbol)
{
    return strcmp(symbol, "SteamAPI_ISteamClient_GetISteamUGC") == 0 ||
           strcmp(symbol, "SteamClient_GetISteamUGC") == 0;
}

static int is_generic_getter(const char *symbol)
{
    return strcmp(symbol, "SteamAPI_ISteamClient_GetISteamGenericInterface") == 0 ||
           strcmp(symbol, "SteamClient_GetISteamGenericInterface") == 0;
}

static void *my_dlsym(void *handle, const char *symbol)
{
    void *real;

    if (!symbol)
        return dlsym(handle, symbol);

    real = dlsym(handle, symbol);
    if (!real)
        return NULL;

    if (strcmp(symbol, "SteamClient") == 0) {
        g_real_SteamClient = (steam_client_fn)real;
        ugc_log("[dlsym] wrapped SteamClient");
        return (void *)hook_SteamClient;
    }
    if (is_ugc_getter(symbol)) {
        g_real_GetISteamUGC = (get_ugc_fn)real;
        ugc_log("[dlsym] wrapped %s", symbol);
        return (void *)hook_GetISteamUGC;
    }
    if (is_generic_getter(symbol)) {
        g_real_GetISteamGenericInterface = (get_generic_fn)real;
        return (void *)hook_GetISteamGenericInterface;
    }
    return real;
}

typedef struct {
    const void *replacement;
    const void *replacee;
} interpose_t;

__attribute__((used)) static const interpose_t g_interposers[]
__attribute__((section("__DATA,__interpose"))) = {
    { (const void *)my_dlsym, (const void *)dlsym },
};

__attribute__((constructor))
static void jh_ugc_shim_init(void)
{
    ugc_log("[init] jh_ugc_shim constructor");
}
