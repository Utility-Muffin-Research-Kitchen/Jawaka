/* The same storefront is served to stock LoongOS and Xylem clients. */
#include "internal/store/pakrat_catalog.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SHA "1111111111111111111111111111111111111111111111111111111111111111"
#define PACKAGE_AT(board, pak, version, gate) \
    "{" \
        "\"platform\":\"" board "\"," \
        "\"runtime\":\"leaf\"," \
        "\"version\":\"" version "\"," \
        "\"install_name\":\"" pak "\"," \
        "\"runtime_manifest_path\":\"pak.json\"," \
        gate \
        "\"artifact\":{" \
          "\"url\":\"https://example.invalid/" pak ".zip\"," \
          "\"name\":\"" pak ".zip\"," \
          "\"archive\":\"zip\"," \
          "\"size\":10," \
          "\"installed_size\":20," \
          "\"sha256\":\"" SHA "\"" \
        "}" \
    "}"
#define PACKAGE_WITH_GATE(board, pak, gate) PACKAGE_AT(board, pak, "0.3.3", gate)
#define PACKAGE(board, pak) PACKAGE_WITH_GATE(board, pak, "")
#define GATED_PACKAGE(board, pak) \
    PACKAGE_WITH_GATE(board, pak, "\"min_leaf_version\":\"0.14.0\",")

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
      APP("org.umrk.newcard", "New Card", PACKAGE("mlp1", "NewCard.pak")) ","
      APP("org.umrk.portmaster", "PortMaster", PACKAGE("mlp1", "PortMaster.pak")) ","
      APP("org.umrk.portmaster-xylem", "PortMaster",
          PACKAGE("rgdsplus-xylem", "PortMaster.pak") "," PACKAGE("mlp1-xylem", "PortMaster.pak"))
    "],"
    "\"content\":["
      APP("org.helaas.flycastrophe", "Flycastrophe",
          GATED_PACKAGE("mlp1", "Flycastrophe.pak")) ","
      APP("org.umrk.dsperate", "DSperate",
          GATED_PACKAGE("mlp1", "DSperate.pak")) ","
      APP("org.umrk.yabadabadoo", "Yabadabadoo",
          GATED_PACKAGE("mlp1", "Yabadabadoo.pak")) ","
      APP("org.example.keepcore", "Keep Core",
          GATED_PACKAGE("mlp1", "KeepCore.pak") ","
          GATED_PACKAGE("rgdsplus-xylem", "KeepCore.pak"))
    "]"
    "}";

static const char *catalog_gated =
    "{\"schema\":1,\"product\":\"pak-rat\",\"apps\":["
      APP("org.umrk.portmaster", "PortMaster", PACKAGE("mlp1", "PortMaster.pak")) ","
      APP("org.umrk.portmaster-xylem", "PortMaster", GATED_PACKAGE("mlp1-xylem", "PortMaster.pak"))
    "]}";

/* Both targets for one app: xylem takes the -xylem package, stock the other. */
static const char *catalog_twin =
    "{\"schema\":1,\"product\":\"pak-rat\",\"apps\":["
      APP("org.example.twin", "Twin",
          PACKAGE("mlp1", "Twin.pak") "," PACKAGE("mlp1-xylem", "TwinXylem.pak") ","
          PACKAGE("rgdsplus-xylem", "TwinXylem.pak"))
    "]}";

/* A left-out app that has come to xylem: its -xylem packages are listed, on a
   board stock's never ran on too; stock's own stays out. */
static const char *catalog_left_out_twin =
    "{\"schema\":1,\"product\":\"pak-rat\",\"apps\":["
      APP("org.umrk.videofromhell", "Video From Hell",
          PACKAGE("mlp1", "VideoFromHell.pak") ","
          PACKAGE("mlp1-xylem", "VideoXylem.pak") ","
          PACKAGE("rgdsplus-xylem", "VideoXylem.pak"))
    "]}";

/* The entry's version is stock's; the -xylem packages have their own. */
static const char *catalog_own_versions =
    "{\"schema\":1,\"product\":\"pak-rat\",\"apps\":["
      APP("org.example.twin", "Twin",
          PACKAGE("mlp1", "Twin.pak") ","
          PACKAGE_AT("mlp1-xylem", "TwinXylem.pak", "0.4.0", "") ","
          PACKAGE_AT("rgdsplus-xylem", "TwinXylem.pak", "0.4.1", ""))
    "],\"content\":["
      APP("org.example.core", "Core",
          GATED_PACKAGE("mlp1", "Core.pak") ","
          PACKAGE_AT("mlp1-xylem", "CoreXylem.pak", "0.5.0",
                     "\"min_leaf_version\":\"1.0.0\","))
    "]}";

/* A package for the board itself still has to have the entry's version. */
static const char *catalog_stock_version_off =
    "{\"schema\":1,\"product\":\"pak-rat\",\"apps\":["
      APP("org.example.off", "Off", PACKAGE_AT("mlp1", "Off.pak", "0.4.0", ""))
    "]}";

static const char *catalog_gated_stock =
    "{\"schema\":1,\"product\":\"pak-rat\",\"apps\":["
      APP("org.example.stock", "Stock", GATED_PACKAGE("mlp1", "Stock.pak"))
    "]}";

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

static void check_xylem_package(const jw_pakrat_catalog_package *pkg,
                                const char *board, const char *install_path) {
    assert(pkg);
    assert(strcmp(pkg->platform, board) == 0);
    assert(strcmp(pkg->install_path, install_path) == 0);
}

int main(void) {
    const char *portmaster = "org.umrk.portmaster";
    const char *xylem = "org.umrk.portmaster-xylem";
    const char *video = "org.umrk.videofromhell";
    const char *newcard = "org.umrk.newcard";
    const char *flycastrophe = "org.helaas.flycastrophe";
    const char *dsperate = "org.umrk.dsperate";
    const char *yabadabadoo = "org.umrk.yabadabadoo";
    const char *keepcore = "org.example.keepcore";
    jw_pakrat_catalog_selection out[8];
    jw_pakrat_catalog_package exact;
    int count = -1;

    assert(jw_pakrat_catalog_parse_and_select(catalog, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == 0);
    assert(find_selected(out, count, "org.umrk.discoboy"));
    assert(find_selected(out, count, keepcore));
    assert(count == 3);
    assert(!find_selected(out, count, video));
    assert(!find_selected(out, count, newcard));
    assert(!find_selected(out, count, portmaster));
    assert(!find_selected(out, count, flycastrophe));
    assert(!find_selected(out, count, dsperate));
    assert(!find_selected(out, count, yabadabadoo));
    check_xylem_package(find_selected(out, count, xylem), "mlp1", "mlp1/PortMaster.pak");
    check_xylem_package(find_selected(out, count, keepcore), "mlp1", "mlp1/KeepCore.pak");
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", portmaster, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", video, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", newcard, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", flycastrophe, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", dsperate, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", yabadabadoo, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", keepcore, "0.3.3", &exact) == 0);
    assert(jw_pakrat_catalog_find_exact(catalog, "mlp1", xylem, "0.3.3", &exact) == 0);
    check_xylem_package(&exact, "mlp1", "mlp1/PortMaster.pak");

    assert(jw_pakrat_catalog_parse_and_select(catalog, "rgdsplus", "v0.14.0", 0,
                                              out, 8, &count) == 0);
    assert(count == 2);
    assert(!find_selected(out, count, flycastrophe));
    assert(!find_selected(out, count, dsperate));
    assert(!find_selected(out, count, yabadabadoo));
    check_xylem_package(find_selected(out, count, xylem), "rgdsplus", "rgdsplus/PortMaster.pak");
    check_xylem_package(find_selected(out, count, keepcore), "rgdsplus", "rgdsplus/KeepCore.pak");
    assert(jw_pakrat_catalog_find_exact(catalog, "rgdsplus", flycastrophe, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "rgdsplus", dsperate, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "rgdsplus", yabadabadoo, "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_find_exact(catalog, "rgdsplus", xylem, "0.3.3", &exact) == 0);
    check_xylem_package(&exact, "rgdsplus", "rgdsplus/PortMaster.pak");

    assert(jw_pakrat_catalog_parse_and_select(catalog_dup, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == -1);

    /* A -xylem app package needs an ungated floor like any other: a gated-only
       one makes the catalog malformed where it is read, which is xylem only. */
    int gated_rc = jw_pakrat_catalog_parse_and_select(
        catalog_gated, "mlp1", "v0.14.0-xylem", 0, out, 8, &count);
    assert(gated_rc == -1);
    assert(jw_pakrat_catalog_find_exact(catalog_gated, "mlp1", xylem, "0.3.3", &exact) == -1);
    assert(jw_pakrat_catalog_parse_and_select(catalog_gated_stock, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == -1);

    assert(jw_pakrat_catalog_parse_and_select(catalog_twin, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == 0);
    assert(count == 1);
    assert(jw_pakrat_catalog_find_exact(catalog_twin, "mlp1", "org.example.twin",
                                        "0.3.3", &exact) == 0);
    check_xylem_package(&out[0].package, "mlp1", "mlp1/TwinXylem.pak");
    check_xylem_package(&exact, "mlp1", "mlp1/TwinXylem.pak");
    assert(jw_pakrat_catalog_parse_and_select(catalog_twin, "rgdsplus", "v0.14.0", 0,
                                              out, 8, &count) == 0);
    assert(count == 1);
    check_xylem_package(&out[0].package, "rgdsplus", "rgdsplus/TwinXylem.pak");

    assert(jw_pakrat_catalog_parse_and_select(catalog_left_out_twin, "mlp1", "v0.14.0",
                                              0, out, 8, &count) == 0);
    assert(count == 1);
    check_xylem_package(&out[0].package, "mlp1", "mlp1/VideoXylem.pak");
    assert(jw_pakrat_catalog_find_exact(catalog_left_out_twin, "mlp1", video,
                                        "0.3.3", &exact) == 0);
    check_xylem_package(&exact, "mlp1", "mlp1/VideoXylem.pak");
    assert(jw_pakrat_catalog_parse_and_select(catalog_left_out_twin, "rgdsplus",
                                              "v0.14.0", 0, out, 8, &count) == 0);
    assert(count == 1);
    check_xylem_package(&out[0].package, "rgdsplus", "rgdsplus/VideoXylem.pak");

    assert(jw_pakrat_catalog_parse_and_select(catalog_own_versions, "mlp1", "v1.0.0", 0,
                                              out, 8, &count) == 0);
    assert(count == 2);
    check_xylem_package(find_selected(out, count, "org.example.twin"), "mlp1",
                        "mlp1/TwinXylem.pak");
    assert(strcmp(find_selected(out, count, "org.example.twin")->version, "0.4.0") == 0);
    assert(strcmp(find_selected(out, count, "org.example.core")->version, "0.5.0") == 0);
    assert(jw_pakrat_catalog_find_exact(catalog_own_versions, "mlp1", "org.example.twin",
                                        "0.4.0", &exact) == 0);
    check_xylem_package(&exact, "mlp1", "mlp1/TwinXylem.pak");
    assert(jw_pakrat_catalog_find_exact(catalog_own_versions, "mlp1", "org.example.twin",
                                        "0.3.3", &exact) == 1);
    assert(jw_pakrat_catalog_parse_and_select(catalog_own_versions, "rgdsplus", "v1.0.0",
                                              0, out, 8, &count) == 0);
    assert(count == 1);
    assert(strcmp(out[0].package.version, "0.4.1") == 0);
    assert(jw_pakrat_catalog_parse_and_select(catalog_stock_version_off, "mlp1", "v1.0.0",
                                              0, out, 8, &count) == -1);

    printf("pakrat_catalog_xylem_test: ok\n");
    return 0;
}
