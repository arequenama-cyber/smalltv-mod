
#include "ThemeWeb.h"

#if WITH_THEME

#if defined(SMALLTV_ESP8266)
static_assert(HTTP_UPLOAD_BUFLEN <= 1024,
    "HTTP_UPLOAD_BUFLEN: see build_flags in platformio.ini");
#endif

void themeWebBegin(
    WebServerClass& server,
    Settings& settings,
    bool (*requireAuth)(),
    bool (*requestAllowed)()
) {
    (void)server;
    (void)settings;
    (void)requireAuth;
    (void)requestAllowed;
}

#endif
