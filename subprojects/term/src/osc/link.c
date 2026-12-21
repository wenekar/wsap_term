#include "osc.h"
#include "../style.h"
#include <string.h>

#define WSAP_VTCORE_LINK_URI_MAX 4096

void wsap_vtcore_osc8(struct wsap_vtcore *t, const char *params)
{
    const char *sep = strchr(params, ';');
    if (!sep)
        return;
    const char *uri = sep + 1;
    wsap_vtcore_style_link(t, strlen(uri) <= WSAP_VTCORE_LINK_URI_MAX ? uri : "");
}
