#ifndef UTIL_STR_H
#define UTIL_STR_H

#include <stdbool.h>
#include <string.h>
#include <strings.h>

#include <wui_tk/str.h>

static inline char *str_trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' ||
                     e[-1] == '\n'))
        *--e = 0;
    return s;
}

static inline bool str_url_scheme_allowed(const char *url)
{
    static const wui_tk_str schemes[] = {
        { "http://", 7 },
        { "https://", 8 },
        { "ftp://", 6 },
        { "mailto:", 7 },
    };
    if (!url || url[0] == '-')
        return false;
    wui_tk_str s = wui_tk_cstr(url);
    for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); i++) {
        if (s.len >= schemes[i].len &&
            wui_tk_str_eq_ignore_case(wui_tk_str_slice(s, 0, schemes[i].len),
                                      schemes[i]))
            return true;
    }
    return false;
}

#endif
