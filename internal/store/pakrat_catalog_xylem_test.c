/* The store on xylem (built with -DJW_OS_XYLEM): apps that need stock
   LoongOS's MPP are left out of the selection, which both the listing and an
   install's lookup use. The rest is as on stock (pakrat_catalog_test.c). */
#include "internal/store/pakrat_catalog.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifndef JW_OS_XYLEM
#error "build with -DJW_OS_XYLEM"
#endif

#define SHA "1111111111111111111111111111111111111111111111111111111111111111"
#define APP(id, name, pak) \
    "{" \
      "\"id\":\"" id "\"," \
      "\"name\":\"" name "\"," \
      "\"summary\":\"" name "\"," \
      "\"version\":\"0.3.3\"," \
      "\"packages\":[{" \
        "\"platform\":\"mlp1\"," \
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
      "}]" \
    "}"

static const char *catalog =
    "{"
    "\"schema\":1,"
    "\"product\":\"pak-rat\","
    "\"apps\":["
      APP("org.umrk.discoboy", "Disco Boy", "DiscoBoy.pak") ","
      APP("org.umrk.videofromhell", "Video From Hell", "VideoFromHell.pak")
    "]"
    "}";

/* The same id twice is still a malformed catalog, left-out app or not. */
static const char *catalog_dup =
    "{"
    "\"schema\":1,"
    "\"product\":\"pak-rat\","
    "\"apps\":["
      APP("org.umrk.videofromhell", "Video From Hell", "VideoFromHell.pak")
    "],"
    "\"content\":["
      APP("org.umrk.videofromhell", "Video From Hell", "VideoFromHell.pak")
    "]"
    "}";

int main(void) {
    jw_pakrat_catalog_selection out[8];
    int count = -1;

    assert(jw_pakrat_catalog_parse_and_select(catalog, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == 0);
    assert(count == 1);
    assert(strcmp(out[0].package.id, "org.umrk.discoboy") == 0);
    for (int i = 0; i < count; i++) {
        assert(strcmp(out[i].package.id, "org.umrk.videofromhell") != 0);
    }

    count = -1;
    assert(jw_pakrat_catalog_parse_and_select(catalog_dup, "mlp1", "v0.14.0", 0,
                                              out, 8, &count) == -1);

    printf("pakrat_catalog_xylem_test: ok\n");
    return 0;
}
