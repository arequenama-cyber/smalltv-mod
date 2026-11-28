
#include "ThemeWeb.h"

#if WITH_THEME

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
