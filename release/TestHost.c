#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <windows.h>
#include <wchar.h>
#include "../native/updates.h"

static int command(int action) {
    uint8_t result[64] = {0};
    int rc = pp_win_update_control(action, (const uint8_t *)"1.0.0", 5, result, sizeof(result));
    if (action == 3 && rc > 0 && !update_install && strcmp((char *)result, "1.1.0")) return -2;
    return rc;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--background")) {
        FILE *marker = fopen("restarted.txt", "w");
        if (!marker) return 1;
        fclose(marker);
        return 0;
    }
    for (int action = 1; action <= 2; ++action) {
        if (command(action)) return 2;
        int rc = -1;
        for (int i = 0; i < 500 && rc == -1; ++i) {
            Sleep(20);
            rc = command(3);
        }
        if (rc < 1) return 2 + action;
    }
    return command(6) ? 5 : 0;
}
