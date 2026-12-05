#include "internal/core/app_settings.h"

#include <assert.h>

static void write_file(const char *path, const char *contents, mode_t mode) {
    FILE *fp = fopen(path, "wb");
    assert(fp);
    assert(fputs(contents, fp) >= 0);
    assert(fclose(fp) == 0);
    assert(chmod(path, mode) == 0);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    assert(chdir(argv[1]) == 0);
    char fixture[64];
    snprintf(fixture, sizeof(fixture), "app-settings-%ld", (long)getpid());
    assert(mkdir(fixture, 0700) == 0);
    assert(chdir(fixture) == 0);
    assert(mkdir("Demo.pak", 0700) == 0);
    assert(mkdir("Demo.pak/bin", 0700) == 0);
    assert(mkdir("Demo.pak-other", 0700) == 0);
    write_file("Demo.pak/settings.sh", "#!/bin/sh\n", 0700);
    write_file("Demo.pak/bin/settings", "#!/bin/sh\n", 0700);
    write_file("Demo.pak/no-exec", "#!/bin/sh\n", 0600);
    write_file("Demo.pak-other/escape.sh", "#!/bin/sh\n", 0700);
    assert(symlink("../Demo.pak-other/escape.sh", "Demo.pak/escape.sh") == 0);
    assert(symlink("bin/settings", "Demo.pak/link.sh") == 0);

    char pak[PATH_MAX], entry[PATH_MAX], expected[PATH_MAX];
    assert(realpath("Demo.pak", pak));
    assert(!jw__resolve_app_settings(pak, entry));

    const struct {
        const char *manifest;
        const char *target;
    } cases[] = {
        {"{\"settings\":\"settings.sh\"}", "Demo.pak/settings.sh"},
        {"{\"settings\":\"bin/settings\"}", "Demo.pak/bin/settings"},
        {"{\"settings\":\"link.sh\",\"description\":\"literal \\\\u0000\"}", "Demo.pak/bin/settings"},
        {"{}", NULL},
        {"{\"settings\":true}", NULL},
        {"{\"settings\":\"\"}", NULL},
        {"{\"settings\":\"../escape.sh\"}", NULL},
        {"{\"settings\":\"bin/../settings.sh\"}", NULL},
        {"{\"settings\":\"/abs/path\"}", NULL},
        {"{\"settings\":\"bin\\\\settings\"}", NULL},
        {"{\"settings\":\"settings.sh\\n\"}", NULL},
        {"{\"settings\":\"settings.sh\\u0000ignored\"}", NULL},
        {"{\"settings\\u0000ignored\":\"settings.sh\"}", NULL},
        {"{\"settings\":\"escape.sh\"}", NULL},
        {"{\"settings\":\"bin\"}", NULL},
        {"{\"settings\":\"no-exec\"}", NULL},
        {"{\"settings\":\"missing\"}", NULL},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        write_file("Demo.pak/pak.json", cases[i].manifest, 0600);
        assert(jw__resolve_app_settings(pak, entry) == (cases[i].target != NULL));
        if (cases[i].target) {
            assert(realpath(cases[i].target, expected));
            assert(strcmp(entry, expected) == 0);
        }
    }

    assert(unlink("Demo.pak/pak.json") == 0);
    assert(unlink("Demo.pak/escape.sh") == 0);
    assert(unlink("Demo.pak/link.sh") == 0);
    assert(unlink("Demo.pak/settings.sh") == 0);
    assert(unlink("Demo.pak/no-exec") == 0);
    assert(unlink("Demo.pak/bin/settings") == 0);
    assert(unlink("Demo.pak-other/escape.sh") == 0);
    assert(rmdir("Demo.pak-other") == 0);
    assert(rmdir("Demo.pak/bin") == 0);
    assert(rmdir("Demo.pak") == 0);
    assert(chdir("..") == 0);
    assert(rmdir(fixture) == 0);
    puts("app_settings_test: ok");
    return 0;
}
