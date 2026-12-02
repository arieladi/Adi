// SPDX-License-Identifier: AGPL-3.0-or-later
// Loads each plug-in binary named on the command line, as a host does. Signed with
// the hardened runtime by tests/hardened_plugin_load.sh: exit 0 only if every load succeeded.
#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char **argv) {
    int refused = 0;
    for (int i = 1; i < argc; ++i) {
        void *module = dlopen(argv[i], RTLD_NOW | RTLD_LOCAL);
        if (module == NULL) {
            printf("REFUSED %s\n", dlerror());
            ++refused;
        } else {
            printf("LOADED %s\n", argv[i]);
        }
    }
    return argc > 1 && refused == 0 ? 0 : 1;
}
