#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wsap_vtcore/wsap_vtcore.h"

struct key_entry {
    const char *name;
    enum wsap_vtcore_key key;
};

static const struct key_entry KEY_TABLE[] = {
    { "UP", WSAP_VTCORE_KEY_UP },
    { "DOWN", WSAP_VTCORE_KEY_DOWN },
    { "LEFT", WSAP_VTCORE_KEY_LEFT },
    { "RIGHT", WSAP_VTCORE_KEY_RIGHT },
    { "HOME", WSAP_VTCORE_KEY_HOME },
    { "END", WSAP_VTCORE_KEY_END },
    { "INSERT", WSAP_VTCORE_KEY_INSERT },
    { "DELETE", WSAP_VTCORE_KEY_DELETE },
    { "PAGE_UP", WSAP_VTCORE_KEY_PAGE_UP },
    { "PAGE_DOWN", WSAP_VTCORE_KEY_PAGE_DOWN },
    { "BACKSPACE", WSAP_VTCORE_KEY_BACKSPACE },
    { "TAB", WSAP_VTCORE_KEY_TAB },
    { "KP_ENTER", WSAP_VTCORE_KEY_KP_ENTER },
    { "F1", WSAP_VTCORE_KEY_F1 },
    { "F2", WSAP_VTCORE_KEY_F2 },
    { "F3", WSAP_VTCORE_KEY_F3 },
    { "F4", WSAP_VTCORE_KEY_F4 },
    { "F5", WSAP_VTCORE_KEY_F5 },
    { "F6", WSAP_VTCORE_KEY_F6 },
    { "F7", WSAP_VTCORE_KEY_F7 },
    { "F8", WSAP_VTCORE_KEY_F8 },
    { "F9", WSAP_VTCORE_KEY_F9 },
    { "F10", WSAP_VTCORE_KEY_F10 },
    { "F11", WSAP_VTCORE_KEY_F11 },
    { "F12", WSAP_VTCORE_KEY_F12 },
};

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

static size_t decode_hex(const char *hex, char *out, size_t cap)
{
    size_t len = strlen(hex);
    if (len % 2 != 0 || len / 2 > cap)
        return 0;
    for (size_t i = 0; i < len / 2; i++) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return 0;
        out[i] = (char)((hi << 4) | lo);
    }
    return len / 2;
}

static enum wsap_vtcore_key find_key(const char *name)
{
    for (size_t i = 0; i < sizeof(KEY_TABLE) / sizeof(KEY_TABLE[0]); i++) {
        if (!strcmp(KEY_TABLE[i].name, name))
            return KEY_TABLE[i].key;
    }
    return WSAP_VTCORE_KEY_NONE;
}

/* Reads FEED <hex> and KEY <name> <mods> lines on stdin, writing encoded hex
 * bytes (or an empty line when no bytes are produced) for each KEY line. */
int main(void)
{
    struct wsap_vtcore *term = wsap_vtcore_new(NULL);
    if (!term)
        return 1;
    struct wsap_vtcore_keyboard_state keyboard = {0};
    char line[512];
    int status = 0;

    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        char cmd[16];
        char arg[256];
        unsigned mods = 0;

        if (sscanf(line, "%15s %255s", cmd, arg) == 2 && !strcmp(cmd, "FEED")) {
            char bytes[256];
            size_t n = decode_hex(arg, bytes, sizeof(bytes));
            if (!n || !wsap_vtcore_feed(term, bytes, n, 0)) {
                fprintf(stderr, "invalid FEED payload: %s\n", arg);
                status = 1;
                break;
            }
            continue;
        }
        if (sscanf(line, "%15s %255s %u", cmd, arg, &mods) == 3 && !strcmp(cmd, "KEY")) {
            enum wsap_vtcore_key key = find_key(arg);
            if (key == WSAP_VTCORE_KEY_NONE) {
                fprintf(stderr, "unknown key name: %s\n", arg);
                status = 1;
                break;
            }
            struct wsap_vtcore_modes modes = wsap_vtcore_modes(term);
            struct wsap_vtcore_key_event ev = {
                .action = WSAP_VTCORE_KEY_PRESS,
                .key = (uint16_t)key,
                .keypad = key == WSAP_VTCORE_KEY_KP_ENTER ? (uint16_t)key : 0,
                .mods = mods,
            };
            char out[128];
            struct wsap_vtcore_input_result r =
                wsap_vtcore_input_encode_key(&keyboard, &ev, &modes, out, sizeof(out));
            if (r.status == WSAP_VTCORE_INPUT_BYTES) {
                for (size_t i = 0; i < r.len; i++)
                    printf("%02x", (unsigned char)out[i]);
            }
            putchar('\n');
            continue;
        }
        fprintf(stderr, "invalid command: %s\n", line);
        status = 1;
        break;
    }

    wsap_vtcore_free(term);
    return status;
}
