#include "internal/catalog/json.h"
#include "internal/catalog/merge.h"
#include "internal/update/sha256.h"

#include "cJSON.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef JW_MERGE_FIXTURE
#define JW_MERGE_FIXTURE "../leaf-contracts/contracts/leaf-content/merge/fixtures.json"
#endif

static char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END) != 0) {
        if (file) fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    char *text = malloc((size_t)size + 1u);
    assert(text);
    assert(fread(text, 1u, (size_t)size, file) == (size_t)size);
    fclose(file);
    text[size] = '\0';
    return text;
}

static void test_duplicate_default_core(void) {
    static const char base_json[] =
        "{"
        "\"platform\":\"mlp1\","
        "\"systems\":[{"
          "\"id\":\"DC\","
          "\"rom_root\":\"Roms/DC\","
          "\"image_root\":\"Images/DC\","
          "\"patterns\":[\"DC\"],"
          "\"default_core\":\"flycastrophe\","
          "\"alternate_cores\":[\"flycast_standalone\"]"
        "}],"
        "\"cores\":["
          "{\"id\":\"flycastrophe\",\"config_folder\":\"Flycastrophe\","
           "\"info_name\":\"flycastrophe_libretro.info\"},"
          "{\"id\":\"flycast_standalone\",\"config_folder\":\"Flycast\"}"
        "]"
        "}";
    static const char contributors_json[] =
        "[{"
          "\"provider\":\"mlp1/LegacyExt.pak\","
          "\"provides\":{"
            "\"systems\":[],"
            "\"cores\":[{\"id\":\"extra_dc\",\"config_folder\":\"ExtraDC\","
              "\"info_name\":\"extra_dc_libretro.info\"}],"
            "\"system_extensions\":[{"
              "\"system_id\":\"DC\","
              "\"add_alternate_cores\":["
                "\"flycastrophe\",\"FLYCASTROPHE\","
                "\"flycast_standalone\",\"extra_dc\""
              "]"
            "}]"
          "}"
        "}]";

    cJSON *base = cJSON_Parse(base_json);
    cJSON *contributors = cJSON_Parse(contributors_json);
    assert(base && contributors);

    cJSON *merged = NULL, *diagnostics = NULL;
    assert(jw_catalog_merge(base, contributors, &merged, &diagnostics) == 0);
    assert(cJSON_IsArray(diagnostics) && cJSON_GetArraySize(diagnostics) == 0);

    const cJSON *systems = cJSON_GetObjectItemCaseSensitive(merged, "systems");
    assert(cJSON_IsArray(systems) && cJSON_GetArraySize(systems) == 1);
    const cJSON *dc = cJSON_GetArrayItem(systems, 0);
    const cJSON *def = cJSON_GetObjectItemCaseSensitive(dc, "default_core");
    assert(cJSON_IsString(def) && strcmp(def->valuestring, "flycastrophe") == 0);
    const cJSON *alts = cJSON_GetObjectItemCaseSensitive(dc, "alternate_cores");
    assert(cJSON_IsArray(alts) && cJSON_GetArraySize(alts) == 2);
    const cJSON *alt0 = cJSON_GetArrayItem(alts, 0);
    const cJSON *alt1 = cJSON_GetArrayItem(alts, 1);
    assert(cJSON_IsString(alt0) && strcmp(alt0->valuestring, "flycast_standalone") == 0);
    assert(cJSON_IsString(alt1) && strcmp(alt1->valuestring, "extra_dc") == 0);

    cJSON_Delete(diagnostics);
    cJSON_Delete(merged);
    cJSON_Delete(contributors);
    cJSON_Delete(base);
    puts("ok: merge/duplicate-default-core");
}

int main(int argc, char **argv) {
    test_duplicate_default_core();
    if (argc > 1 && strcmp(argv[1], "--unit-only") == 0) {
        puts("PASS catalog-merge-test (unit-only)");
        return 0;
    }

    char *fixture_text = read_file(JW_MERGE_FIXTURE);
    if (!fixture_text) {
        fprintf(stderr, "fixture missing: %s\n", JW_MERGE_FIXTURE);
        return 1;
    }
    cJSON *fixture = cJSON_Parse(fixture_text);
    free(fixture_text);
    assert(fixture);
    const cJSON *base = cJSON_GetObjectItemCaseSensitive(fixture, "base");
    const cJSON *cases = cJSON_GetObjectItemCaseSensitive(fixture, "cases");
    int count = 0;
    const cJSON *test = NULL;
    cJSON_ArrayForEach(test, cases) {
        const cJSON *name_item = cJSON_GetObjectItemCaseSensitive(test, "name");
        const char *name = name_item->valuestring;
        cJSON *merged = NULL, *diagnostics = NULL;
        assert(jw_catalog_merge(base,
                                cJSON_GetObjectItemCaseSensitive(test, "contributors"),
                                &merged, &diagnostics) == 0);

        size_t actual_size = 0, expected_size = 0;
        char *actual = jw_catalog_json_canonical(merged, &actual_size);
        char *expected = jw_catalog_json_canonical(
            cJSON_GetObjectItemCaseSensitive(test, "expected"), &expected_size);
        if (!actual || !expected || actual_size != expected_size ||
            memcmp(actual, expected, actual_size) != 0) {
            fprintf(stderr, "FAIL merge/%s: merged bytes differ\nactual: %s\nexpected: %s\n",
                    name, actual ? actual : "(null)", expected ? expected : "(null)");
            assert(false);
        }
        char digest[65];
        jw_sha256_buf_hex(actual, actual_size, digest);
        const cJSON *expected_sha = cJSON_GetObjectItemCaseSensitive(test, "expected_sha256");
        if (strcmp(digest, expected_sha->valuestring) != 0) {
            fprintf(stderr, "FAIL merge/%s: sha %s != %s\n",
                    name, digest, expected_sha->valuestring);
            assert(false);
        }

        size_t diag_size = 0, expected_diag_size = 0;
        char *diag_bytes = jw_catalog_json_canonical(diagnostics, &diag_size);
        char *expected_diag = jw_catalog_json_canonical(
            cJSON_GetObjectItemCaseSensitive(test, "diagnostics"), &expected_diag_size);
        if (!diag_bytes || !expected_diag || diag_size != expected_diag_size ||
            memcmp(diag_bytes, expected_diag, diag_size) != 0) {
            fprintf(stderr, "FAIL merge/%s: diagnostics differ\nactual: %s\nexpected: %s\n",
                    name, diag_bytes ? diag_bytes : "(null)",
                    expected_diag ? expected_diag : "(null)");
            assert(false);
        }
        printf("ok: merge/%s -> %s\n", name, digest);
        free(expected_diag);
        free(diag_bytes);
        free(expected);
        free(actual);
        cJSON_Delete(diagnostics);
        cJSON_Delete(merged);
        count++;
    }
    cJSON_Delete(fixture);
    assert(count == 17);
    puts("PASS catalog-merge-test");
    return 0;
}
