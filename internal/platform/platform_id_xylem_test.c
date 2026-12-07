/* xylem's OS version for Info > Device (platform_id_mlp1.c), from os-release
 * files in a scratch directory. */
#include "internal/platform/platform_id.h"
#include "internal/platform/xylem_test_util.h"

static const char *version_of(const char *text) {
    static char out[48];
    t_write("os-release", text);
    jw_platform_os_release_version(t_path("os-release"), out, sizeof(out));
    return out;
}

int main(void) {
    t_init();
    char out[48] = "junk";

    /* No file. */
    jw_platform_os_release_version(t_path("missing"), out, sizeof(out));
    CHECK(out[0] == '\0');

    /* The release image's, as Green Genes writes it. */
    CHECK(strcmp(version_of(
        "NAME=\"xylem\"\nOS_NAME=\"Leaf\"\nID=xylem\nID_LIKE=buildroot\n"
        "VERSION=\"beta1 (b73b9a7-dirty)\"\nVERSION_ID=beta1\n"
        "BUILD_ID=b73b9a7-dirty\nPRETTY_NAME=\"xylem beta1 for Leaf\"\n"
        "VARIANT_ID=mlp1\n"), "xylem beta1 (b73b9a7-dirty)") == 0);

    /* The lab's. */
    CHECK(strcmp(version_of(
        "NAME=xylem\nVERSION=\"Green Genes a2e3d09\"\nVERSION_ID=\"a2e3d09\"\n"
        "PRETTY_NAME=\"xylem (Green Genes lab)\"\n"), "xylem Green Genes a2e3d09") == 0);

    /* Single quotes, CRs, trailing blanks; VERSION_ID is not VERSION. */
    CHECK(strcmp(version_of("NAME='xylem'\r\nVERSION='beta2' \r\n"), "xylem beta2") == 0);
    CHECK(strcmp(version_of("VERSION_ID=beta1\nPRETTY_NAME=\"xylem beta1\"\n"),
                 "xylem beta1") == 0);

    /* Only a name; nothing useful. */
    CHECK(strcmp(version_of("NAME=xylem\n"), "xylem") == 0);
    CHECK(strcmp(version_of("ID=xylem\n"), "") == 0);

    /* Longer than the field: cut, still terminated. */
    CHECK(strlen(version_of("NAME=xylem\nVERSION=\"a very long version string that "
                            "goes on and on past the end\"\n")) == 47);

    /* A small buffer. */
    char small[8];
    t_write("os-release", "NAME=xylem\nVERSION=beta1\n");
    jw_platform_os_release_version(t_path("os-release"), small, sizeof(small));
    CHECK(strcmp(small, "xylem b") == 0);

    printf("platform-id-xylem-test: ok\n");
    return 0;
}
