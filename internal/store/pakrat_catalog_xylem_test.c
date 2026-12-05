/* The same storefront is served to stock LoongOS and Xylem clients. */
#include "internal/store/pakrat_catalog.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SHA "1111111111111111111111111111111111111111111111111111111111111111"
#define PACKAGE(board, pak) \
    "{" \
        "\"platform\":\"" board "\"," \
        "\"runtime\":\"leaf\"," \
        "\"version\":\"0.3.3\"," \
        "\"install_name\":\"" pak "\"," \
        "\"runtime_manifest_path\":\"pak.json\"," \
        "\"artifact\":{" \
          "\"url\":\"https://example.invalid/" pak ".zip\"," \
          "\"name\":\"" pak ".zip\"," \
          "\"archive\":\"zip\"," \
          "\"size\":10," \
          "\"installed_size\":20," \
          "\"sha256\":\"" SHA "\"" \
        "}" \
    "}"

#define APP(id, name, packages) \
    "{" \
      "\"id\":\"" id "\"," \
      "\"name\":\"" name "\"," \
      "\"summary\":\"" name "\"," \
      "\"version\":\"0.3.3\"," \
      "\"packages\":[" packages "]" \
    "}"

static const char *catalog =
    "{"
    "\"schema\":1,"
    "\"product\":\"pak-rat\","
    "\"apps\":["
      APP("org.umrk.discoboy", "Disco Boy", PACKAGE("mlp1", "DiscoBoy.pak")) ","
      APP("org.umrk.videofromhell", "Video From Hell", PACKAGE("mlp1", "VideoFromHell.pak")) ","
      APP("org.umrk.portmaster", "PortMaster", PACKAGE("mlp1", "PortMaster.pak")) ","
      APP("org.umrk.portmaster-xylem", "PortMaster",
          PACKAGE("rgdsplus-xylem", "PortMaster.pak") "," PACKAGE("mlp1-xylem", "PortMaster.pak"))
    "]"
    "}";

/* The same id twice is still a malformed catalog, left-out app or not. */
static const char *catalog_dup =
    "{"
    "\"schema\":1,"
    "\"product\":\"pak-rat\","
    "\"apps\":["
      APP("org.umrk.videofromhell", "Video From Hell", PACKAGE("mlp1", "VideoFromHell.pak"))
    "],"
    "\"content\":["
      APP("org.umrk.videofromhell", "Video From Hell", PACKAGE("mlp1", "VideoFromHell.pak"))
    "]"
    "}";

static const jw_pakrat_catalog_package *find_selected(
    const jw_pakrat_catalog_selection *out, int count, const char *id) {
    for (int i = 0; i < count; i++) {
        if (strcmp(out[i].package.id, id) == 0) return &out[i].package;
    }
    return NULL;
}

#ifdef JW_OS_XYLEM
static void check_xylem_package(const jw_pakrat_catalog_package *pkg,
                                const char *board, const char *install_path) {
    assert(pkg);
    assert(strcmp(pkg->platform, board) == 0);
    assert(strcmp(pkg->install_path, install_path) == 0);
}
#endif

int main(void) {
    const char *portmaster = "org.umrk.portmaster";
    const char *xylem = "org.umrk.portmaster-xylem";
    const char *video = "org.umrk.videofromhell";
    jw_pakrat_catalog_selection out[8];
    jw_pakrat_catalog_package exact;
    int count = -1;

    assert(jw_pakrat_catalog_parse_and_select(catalog, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == 0);
    assert(find_selected(out, count, "org.umrk.discoboy"));
#ifdef JW_OS_XYLEM
    assert(count == 2);
    assert(!find_selected(out, count, video));
    assert(!find_selected(out, count, portmaster));
    check_xylem_package(find_selected(out, count, xylem), "mlp1", "mlp1/PortMaster.pak");
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", portmaster, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", video, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", xylem, "0.3.3", &exact) == 0);
    check_xylem_package(&exact, "mlp1", "mlp1/PortMaster.pak");
#else
    assert(count == 3);
    assert(find_selected(out, count, video));
    assert(find_selected(out, count, portmaster));
    assert(!find_selected(out, count, xylem));
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", portmaster, "0.3.3", &exact) == 0);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", xylem, "0.3.3", &exact) == 1);
#endif

    assert(jw_pakrat_catalog_parse_and_select(catalog, "rgdsplus", "v0.14.0", 0,
                                              out, 8, &count) == 0);
#ifdef JW_OS_XYLEM
    assert(count == 1);
    check_xylem_package(find_selected(out, count, xylem), "rgdsplus", "rgdsplus/PortMaster.pak");
    assert(jw_pakrat_catalog_find_exact(catalog, "rgdsplus", xylem, "0.3.3", &exact) == 0);
    check_xylem_package(&exact, "rgdsplus", "rgdsplus/PortMaster.pak");
#else
    assert(count == 0);
    assert(jw_pakrat_catalog_find_exact(catalog, "rgdsplus", xylem, "0.3.3", &exact) == 1);
#endif

    assert(jw_pakrat_catalog_parse_and_select(catalog_dup, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == -1);

    printf("pakrat_catalog_xylem_test: ok\n");
    return 0;
}
