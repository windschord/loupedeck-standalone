/* Prints what GET /api/services answers about Spotify, without "status" (svc_describe on the tables of spotify_core.c). run_host_test.sh compares
 * it with components/webui/test/browser/services.json, the answer that the browser tests of the Web UI get: so they run with the
 * operations, modes and labels of this firmware. The fields that spotify.c fills in (needs ESP-IDF) are left out there and here. */
#include <stdio.h>
#include <stdlib.h>
#include "spotify_core.h"

int main(void)
{
    static const svc_service_t s = { .id = "spotify", .name = "Spotify", .auth = SVC_AUTH_OAUTH_PKCE, .setup_help = "",
                                     .ops = SPOTIFY_OPS, .nops = SPOTIFY_NOPS, .modes = SPOTIFY_MODES, .nmodes = SPOTIFY_NMODES };
    cJSON *j = svc_describe(&s);
    char *t = cJSON_Print(j);
    if (!t) {
        return 1;
    }
    puts(t);
    free(t);
    cJSON_Delete(j);
    return 0;
}
