/* Tests for update_plan.c: version order, manifests, latest/pick plans, and room. */
#include "internal/update/update_plan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
} while (0)

#define SHA_A "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define SHA_A_UPPER "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF"
#define SHA_B "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"
#define SHA_B_UPPER "FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210"
#define HEADROOM (64LL * 1024LL * 1024LL)

static bool is_all_zero(const void *ptr, size_t size) {
    const unsigned char *p = (const unsigned char *)ptr;
    for (size_t i = 0; i < size; i++) {
        if (p[i] != 0) {
            return false;
        }
    }
    return true;
}

static void replace_once(const char *tmpl, const char *from, const char *to,
                         char *out, size_t out_size) {
    const char *hit = strstr(tmpl, from);
    CHECK(hit != NULL);
    size_t head = (size_t)(hit - tmpl);
    size_t from_len = strlen(from);
    size_t to_len = strlen(to);
    size_t tail = strlen(hit + from_len);
    CHECK(head + to_len + tail + 1u <= out_size);
    memcpy(out, tmpl, head);
    memcpy(out + head, to, to_len);
    memcpy(out + head + to_len, hit + from_len, tail + 1u);
}

static jw_update_unit make_unit(const char *leaf_ver, long long leaf_build,
                                const char *os_ver, const char *os_build) {
    jw_update_unit u;
    memset(&u, 0, sizeof(u));
    if (leaf_ver) {
        snprintf(u.leaf_version, sizeof(u.leaf_version), "%s", leaf_ver);
    }
    u.leaf_build = leaf_build;
    if (os_ver) {
        snprintf(u.os_version, sizeof(u.os_version), "%s", os_ver);
    }
    if (os_build) {
        snprintf(u.os_build, sizeof(u.os_build), "%s", os_build);
    }
    u.os_takes_files = true;
    u.os_busy = false;
    u.os_guard = true;
    u.beta = false;
    return u;
}

static jw_update_leaf make_leaf(const char *ver, long long build,
                                const char *min_xylem,
                                long long size, long long installed_size) {
    jw_update_leaf l;
    memset(&l, 0, sizeof(l));
    if (ver) {
        snprintf(l.version, sizeof(l.version), "%s", ver);
        snprintf(l.release_id, sizeof(l.release_id), "%s", ver);
    }
    l.build = build;
    if (min_xylem) {
        snprintf(l.min_xylem, sizeof(l.min_xylem), "%s", min_xylem);
    }
    l.file.size = size;
    l.installed_size = installed_size;
    return l;
}

static jw_update_os make_os(const char *ver, const char *build,
                            const char *min_leaf, bool beta, bool spent,
                            long long size) {
    jw_update_os o;
    memset(&o, 0, sizeof(o));
    if (ver) {
        snprintf(o.version, sizeof(o.version), "%s", ver);
    }
    if (build) {
        snprintf(o.build, sizeof(o.build), "%s", build);
    }
    if (min_leaf) {
        snprintf(o.min_leaf, sizeof(o.min_leaf), "%s", min_leaf);
    }
    o.beta = beta;
    o.spent = spent;
    o.file.size = size;
    return o;
}

/* ── Versions ─────────────────────────────────────────────────────────────── */

static void test_xylem_versions(void) {
    const char *valid[] = {
        "0", "1", "0.1", "0.2.0", "0.10", "00.01.002", "1.2.3.4",
        "0.1000000000000000000000000000000000000000",
        "0.9999999999999999999999999999999999999999"
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        CHECK(jw_update_xylem_version_valid(valid[i]));
    }

    const char *invalid[] = {
        NULL, "", ".", ".1", "1.", "1..2", "0.1.", ".0.1", "dev", "beta1",
        "v0.2", "V0.2", "0.2-beta", "0.2+1", "0.2 ", " 0.2", "0.a", "1/2"
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        CHECK(!jw_update_xylem_version_valid(invalid[i]));
        CHECK(jw_update_xylem_version_cmp(invalid[i], "0") < 0);
        CHECK(jw_update_xylem_version_cmp("0", invalid[i]) > 0);
        CHECK(jw_update_xylem_version_cmp(invalid[i], invalid[0]) == 0);
        CHECK(jw_update_xylem_version_cmp(invalid[i], "bad") == 0);
    }

    CHECK(jw_update_xylem_version_cmp("0.10", "0.9") > 0);
    CHECK(jw_update_xylem_version_cmp("0.9", "0.10") < 0);
    CHECK(jw_update_xylem_version_cmp("0.2", "0.2.0") == 0);
    CHECK(jw_update_xylem_version_cmp("0.2.0", "0.2") == 0);
    CHECK(jw_update_xylem_version_cmp("0.2", "0.2.0.0") == 0);
    CHECK(jw_update_xylem_version_cmp("00.02", "0.2") == 0);
    CHECK(jw_update_xylem_version_cmp("0.2", "0.2.0.1") < 0);
    CHECK(jw_update_xylem_version_cmp("0.2.1", "0.2") > 0);

    const char *d40_a = "0.1000000000000000000000000000000000000000";
    const char *d40_b = "0.1000000000000000000000000000000000000001";
    const char *d40_z = "0.0000000000000000000000000000000000000002";
    const char *d41   = "0.10000000000000000000000000000000000000000";
    CHECK(jw_update_xylem_version_cmp(d40_a, d40_b) < 0);
    CHECK(jw_update_xylem_version_cmp(d40_b, d40_a) > 0);
    CHECK(jw_update_xylem_version_cmp(d40_a, d40_a) == 0);
    CHECK(jw_update_xylem_version_cmp(d40_z, "0.2") == 0);
    CHECK(jw_update_xylem_version_cmp(d41, d40_b) > 0);

    CHECK(jw_update_xylem_meets("0.1", ""));
    CHECK(jw_update_xylem_meets("0.1", NULL));
    CHECK(jw_update_xylem_meets("", ""));
    CHECK(jw_update_xylem_meets("junk", ""));
    CHECK(jw_update_xylem_meets("dev", "0.2.0"));
    CHECK(jw_update_xylem_meets("dev", "not-a-version"));
    CHECK(jw_update_xylem_meets("0.2", "0.2.0"));
    CHECK(jw_update_xylem_meets("0.10", "0.9"));
    CHECK(!jw_update_xylem_meets("0.1.9", "0.2.0"));
    CHECK(!jw_update_xylem_meets("", "0.2.0"));
    CHECK(!jw_update_xylem_meets(NULL, "0.2.0"));
    CHECK(!jw_update_xylem_meets("junk", "0.2.0"));
    CHECK(!jw_update_xylem_meets("0.2.0", "junk"));
}

static void test_leaf_versions(void) {
    const char *valid[] = {
        "0.0.0", "1.0.0", "v1.0.0", "V1.0.0",
        "0.14.0+xylem.20261210.gabc1234",
        "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-0.3.7",
        "1.0.0-x-y-z.--", "1.0.0-01a", "1.0.0-0",
        "1.0.0+001", "1.0.0-rc.1+build.123",
        "1000000000000000000000000000000000000000.0.0"
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        CHECK(jw_update_leaf_version_valid(valid[i]));
    }

    const char *invalid[] = {
        NULL, "", "1", "1.0", "1.0.0.0", "vv1.0.0", "v1.0",
        "01.0.0", "1.01.0", "1.0.01",
        "1.0.0-", "1.0.0-.a", "1.0.0-a.", "1.0.0-a..b", "1.0.0-01",
        "1.0.0-a_b", "1.0.0-+build", "1.0.0-a b",
        "1.0.0+", "1.0.0+.a", "1.0.0+a.", "1.0.0+a..b", "1.0.0+a_b",
        "1.0.0+a b", "1.0.0+a+b",
        "1.0.0 ", " 1.0.0", "-1.0.0", "+1.0.0", "dev"
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        CHECK(!jw_update_leaf_version_valid(invalid[i]));
        CHECK(jw_update_leaf_version_cmp(invalid[i], "0.0.0-0") < 0);
        CHECK(jw_update_leaf_version_cmp("0.0.0-0", invalid[i]) > 0);
        CHECK(jw_update_leaf_version_cmp(invalid[i], invalid[0]) == 0);
    }

    /* Exact semver.org precedence example order. */
    const char *order[] = {
        "1.0.0-alpha",
        "1.0.0-alpha.1",
        "1.0.0-alpha.beta",
        "1.0.0-beta",
        "1.0.0-beta.2",
        "1.0.0-beta.11",
        "1.0.0-rc.1",
        "1.0.0"
    };
    size_t count = sizeof(order) / sizeof(order[0]);
    for (size_t i = 0; i < count; i++) {
        for (size_t j = 0; j < count; j++) {
            int cmp = jw_update_leaf_version_cmp(order[i], order[j]);
            if (i < j) {
                CHECK(cmp < 0);
            } else if (i > j) {
                CHECK(cmp > 0);
            } else {
                CHECK(cmp == 0);
            }
        }
    }

    CHECK(jw_update_leaf_version_cmp("0.14.0+xylem.20261210.gabc1234",
                                     "0.14.0") == 0);
    CHECK(jw_update_leaf_version_cmp("0.14.0+xylem.20261210.gabc1234",
                                     "1.0.0") < 0);
    CHECK(jw_update_leaf_version_cmp("v1.0.0", "1.0.0") == 0);
    CHECK(jw_update_leaf_version_cmp("V1.0.0-beta.2+meta",
                                     "1.0.0-beta.2+other") == 0);

    const char *big_a = "1.0.0-1000000000000000000000000000000000000000";
    const char *big_b = "1.0.0-1000000000000000000000000000000000000001";
    const char *big_c = "1000000000000000000000000000000000000000.0.0";
    const char *big_d = "1000000000000000000000000000000000000001.0.0";
    CHECK(jw_update_leaf_version_cmp(big_a, big_b) < 0);
    CHECK(jw_update_leaf_version_cmp(big_c, big_d) < 0);

    CHECK(jw_update_leaf_meets("1.0.0", ""));
    CHECK(jw_update_leaf_meets("junk", ""));
    CHECK(jw_update_leaf_meets("", "1.0.0"));
    CHECK(jw_update_leaf_meets(NULL, "1.0.0"));
    CHECK(jw_update_leaf_meets("1.0.0", "1.0.0-beta.2"));
    CHECK(jw_update_leaf_meets("v1.0.0", "1.0.0"));
    CHECK(!jw_update_leaf_meets("1.0.0-beta.2", "1.0.0"));
    CHECK(!jw_update_leaf_meets("junk", "1.0.0"));
    CHECK(!jw_update_leaf_meets("1.0.0", "junk"));
}

/* ── Manifests ────────────────────────────────────────────────────────────── */

static void test_leaf_manifest(void) {
    static const char tmpl[] =
        "{"
        "\"schema\":1,"
        "\"product\":\"leaf\","
        "\"version\":\"1.0.0\","
        "\"release_id\":\"rel-1.0.0\","
        "\"extra_top\":true,"
        "\"platforms\":{"
            "\"mlp1\":{"
                "\"build\":1798000000,"
                "\"min_xylem_version\":\"0.2.0\","
                "\"extra_plat\":42,"
                "\"artifact\":{"
                    "\"kind\":\"xylem_leaf_zip\","
                    "\"name\":\"Leaf-1.0.0-xylem-mlp1.zip\","
                    "\"size\":352000000,"
                    "\"installed_size\":1175000000,"
                    "\"sha256\":\"" SHA_A_UPPER "\","
                    "\"extra_art\":\"ignored\""
                "}"
            "}"
        "}"
        "}";

    jw_update_leaf out;
    char why[JW_UPDATE_PLAN_WHY_MAX];

    /* Good manifest with uppercase SHA and extra fields. */
    memset(&out, 0x5a, sizeof(out));
    CHECK(jw_update_leaf_manifest(tmpl, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_OK);
    CHECK(why[0] == '\0');
    CHECK(strcmp(out.version, "1.0.0") == 0);
    CHECK(strcmp(out.release_id, "rel-1.0.0") == 0);
    CHECK(out.build == 1798000000LL);
    CHECK(strcmp(out.min_xylem, "0.2.0") == 0);
    CHECK(out.installed_size == 1175000000LL);
    CHECK(strcmp(out.file.name, "Leaf-1.0.0-xylem-mlp1.zip") == 0);
    CHECK(out.file.size == 352000000LL);
    CHECK(strcmp(out.file.sha256, SHA_A) == 0);
    CHECK(out.file.url[0] == '\0');
    CHECK(out.notes_url[0] == '\0');
    CHECK(out.published_at[0] == '\0');

    /* Optional fields omitted and lowercase "leaf" prefix. */
    char buf[2048];
    char buf2[2048];
    replace_once(tmpl, "\"release_id\":\"rel-1.0.0\",", "", buf, sizeof(buf));
    replace_once(buf, "\"min_xylem_version\":\"0.2.0\",", "", buf2, sizeof(buf2));
    replace_once(buf2, "Leaf-1.0.0-xylem-mlp1.zip",
                 "leaf-1.0.0+git.1-xylem-mlp1.zip", buf, sizeof(buf));
    CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, NULL, 0)
          == JW_UPDATE_MANIFEST_OK);
    CHECK(strcmp(out.release_id, "1.0.0") == 0);
    CHECK(out.min_xylem[0] == '\0');
    CHECK(strcmp(out.file.name, "leaf-1.0.0+git.1-xylem-mlp1.zip") == 0);

    /* Exact 2^53 whole number is accepted. */
    replace_once(tmpl, "352000000", "9007199254740992", buf, sizeof(buf));
    CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_OK);
    CHECK(out.file.size == 9007199254740992LL);

    /* Board not in manifest: OTHER. */
    memset(&out, 0x5a, sizeof(out));
    CHECK(jw_update_leaf_manifest(tmpl, "rgdsplus", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_OTHER);
    CHECK(is_all_zero(&out, sizeof(out)));
    CHECK(why[0] != '\0');

    /* Table-driven mutation tests for UNKNOWN, OTHER, and BAD. */
    struct {
        const char *from;
        const char *to;
        jw_update_manifest_result want;
    } cases[] = {
        { "\"schema\":1", "\"schema\":2", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"schema\":1", "\"schema\":0", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"schema\":1", "\"schema\":\"1\"", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"schema\":1", "\"schema\":1.5", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"schema\":1,", "", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"product\":\"leaf\"", "\"product\":\"xylem\"", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"product\":\"leaf\",", "", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"kind\":\"xylem_leaf_zip\"", "\"kind\":\"xylem_leaf_tar\"", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"kind\":\"xylem_leaf_zip\",", "", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"mlp1\":{", "\"rgdsplus\":{", JW_UPDATE_MANIFEST_OTHER },
        { "\"version\":\"1.0.0\",", "", JW_UPDATE_MANIFEST_BAD },
        { "\"version\":\"1.0.0\"", "\"version\":\"1.0\"", JW_UPDATE_MANIFEST_BAD },
        { "\"version\":\"1.0.0\"", "\"version\":100", JW_UPDATE_MANIFEST_BAD },
        { "\"release_id\":\"rel-1.0.0\"", "\"release_id\":\"\"", JW_UPDATE_MANIFEST_BAD },
        { "\"release_id\":\"rel-1.0.0\"", "\"release_id\":123", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":1798000000,", "", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":1798000000", "\"build\":0", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":1798000000", "\"build\":-5", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":1798000000", "\"build\":1.5", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":1798000000", "\"build\":9007199254740994", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":1798000000", "\"build\":\"1798000000\"", JW_UPDATE_MANIFEST_BAD },
        { "\"min_xylem_version\":\"0.2.0\"", "\"min_xylem_version\":\"bad\"", JW_UPDATE_MANIFEST_BAD },
        { "\"min_xylem_version\":\"0.2.0\"", "\"min_xylem_version\":\"\"", JW_UPDATE_MANIFEST_BAD },
        { "\"min_xylem_version\":\"0.2.0\"", "\"min_xylem_version\":2", JW_UPDATE_MANIFEST_BAD },
        { "\"name\":\"Leaf-1.0.0-xylem-mlp1.zip\",", "", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", "Leaf-1.0.0/xylem-mlp1.zip", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", "Leaf-1.0.0..-xylem-mlp1.zip", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", ".Leaf-1.0.0-xylem-mlp1.zip", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", "Leaf-1.0.0-xylem-rgdsplus.zip", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", "Other-1.0.0-xylem-mlp1.zip", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", "Leaf-1.0.0-xylem-mlp1.tar", JW_UPDATE_MANIFEST_BAD },
        { "Leaf-1.0.0-xylem-mlp1.zip", "Leaf 1.0.0-xylem-mlp1.zip", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":352000000,", "", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":352000000", "\"size\":0", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":352000000", "\"size\":-1", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":352000000", "\"size\":3.25", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":352000000", "\"size\":1e16", JW_UPDATE_MANIFEST_BAD },
        { "\"installed_size\":1175000000,", "", JW_UPDATE_MANIFEST_BAD },
        { "\"installed_size\":1175000000", "\"installed_size\":0", JW_UPDATE_MANIFEST_BAD },
        { "\"installed_size\":1175000000", "\"installed_size\":-10", JW_UPDATE_MANIFEST_BAD },
        { "\"installed_size\":1175000000", "\"installed_size\":9.5", JW_UPDATE_MANIFEST_BAD },
        { "\"installed_size\":1175000000", "\"installed_size\":9007199254740994", JW_UPDATE_MANIFEST_BAD },
        { "\"sha256\":\"" SHA_A_UPPER "\",", "", JW_UPDATE_MANIFEST_BAD },
        { SHA_A_UPPER, "0123456789abcdef", JW_UPDATE_MANIFEST_BAD },
        { SHA_A_UPPER, SHA_A "0", JW_UPDATE_MANIFEST_BAD },
        { SHA_A_UPPER, "g123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", JW_UPDATE_MANIFEST_BAD }
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        replace_once(tmpl, cases[i].from, cases[i].to, buf, sizeof(buf));
        memset(&out, 0x5a, sizeof(out));
        why[0] = '\0';
        CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, why, sizeof(why))
              == cases[i].want);
        CHECK(is_all_zero(&out, sizeof(out)));
        CHECK(why[0] != '\0');
    }

    /* Non-JSON, trailing garbage, non-object root, missing sections. */
    CHECK(jw_update_leaf_manifest("{", "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);
    CHECK(jw_update_leaf_manifest("[]", "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);
    snprintf(buf, sizeof(buf), "%s trailing", tmpl);
    CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);
    CHECK(jw_update_leaf_manifest(
              "{\"schema\":1,\"product\":\"leaf\",\"version\":\"1.0.0\"}",
              "mlp1", &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);
    CHECK(jw_update_leaf_manifest(
              "{\"schema\":1,\"product\":\"leaf\",\"version\":\"1.0.0\","
              "\"platforms\":{\"mlp1\":{\"build\":1}}}",
              "mlp1", &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);

    /* Too-long strings for version, release_id, min_xylem, and artifact.name. */
    char long_ver[80];
    memcpy(long_ver, "1.0.0+", 6);
    memset(long_ver + 6, 'a', 60);
    long_ver[66] = '\0';
    replace_once(tmpl, "\"version\":\"1.0.0\"", "\"version\":\"X\"", buf, sizeof(buf));
    replace_once(buf, "X", long_ver, buf2, sizeof(buf2));
    CHECK(jw_update_leaf_manifest(buf2, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);

    char long_rel[140];
    memset(long_rel, 'r', 128);
    long_rel[128] = '\0';
    replace_once(tmpl, "rel-1.0.0", long_rel, buf, sizeof(buf));
    CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);

    char long_min[40];
    memset(long_min, '1', 32);
    long_min[32] = '\0';
    replace_once(tmpl, "0.2.0", long_min, buf, sizeof(buf));
    CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);

    char long_name[270];
    memcpy(long_name, "Leaf-", 5);
    memset(long_name + 5, 'a', 237);
    memcpy(long_name + 242, "-xylem-mlp1.zip", 16);
    CHECK(strlen(long_name) == 257u);
    replace_once(tmpl, "Leaf-1.0.0-xylem-mlp1.zip", long_name, buf, sizeof(buf));
    CHECK(jw_update_leaf_manifest(buf, "mlp1", &out, why, sizeof(why))
          == JW_UPDATE_MANIFEST_BAD);
}

static void test_os_manifest(void) {
    static const char tmpl[] =
        "{"
        "\"schema\":1,"
        "\"product\":\"xylem\","
        "\"version\":\"0.2\","
        "\"build\":\"a1b2c3d\","
        "\"name\":\"beta 2\","
        "\"channel\":\"stable\","
        "\"extra_top\":1,"
        "\"targets\":{"
            "\"mlp1\":{"
                "\"mainline\":{"
                    "\"min_leaf_version\":\"1.0.0\","
                    "\"extra_target\":true,"
                    "\"artifact\":{"
                        "\"kind\":\"xylem_xup\","
                        "\"name\":\"xylem-mlp1-mainline-0.2.xup\","
                        "\"size\":110612480,"
                        "\"sha256\":\"" SHA_A_UPPER "\","
                        "\"manifest_sha256\":\"" SHA_B_UPPER "\","
                        "\"extra_art\":\"ok\""
                    "}"
                "}"
            "}"
        "}"
        "}";

    jw_update_os out;
    char why[JW_UPDATE_PLAN_WHY_MAX];
    char buf[2048];
    char buf2[2048];

    /* Good manifest + GitHub prerelease flag against channel both ways. */
    memset(&out, 0x5a, sizeof(out));
    CHECK(jw_update_os_manifest(tmpl, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_OK);
    CHECK(why[0] == '\0');
    CHECK(strcmp(out.version, "0.2") == 0);
    CHECK(strcmp(out.build, "a1b2c3d") == 0);
    CHECK(strcmp(out.name, "beta 2") == 0);
    CHECK(!out.beta);
    CHECK(strcmp(out.min_leaf, "1.0.0") == 0);
    CHECK(strcmp(out.file.name, "xylem-mlp1-mainline-0.2.xup") == 0);
    CHECK(out.file.size == 110612480LL);
    CHECK(strcmp(out.file.sha256, SHA_A) == 0);
    CHECK(strcmp(out.manifest_sha256, SHA_B) == 0);
    CHECK(out.file.url[0] == '\0');
    CHECK(!out.spent);

    /* channel stable + prerelease true => beta wins. */
    CHECK(jw_update_os_manifest(tmpl, "mlp1", "mainline", true,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_OK);
    CHECK(out.beta);

    /* channel beta + prerelease false => beta wins. */
    replace_once(tmpl, "\"channel\":\"stable\"", "\"channel\":\"beta\"",
                 buf, sizeof(buf));
    CHECK(jw_update_os_manifest(buf, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_OK);
    CHECK(out.beta);

    /* channel beta + prerelease true => beta. */
    CHECK(jw_update_os_manifest(buf, "mlp1", "mainline", true,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_OK);
    CHECK(out.beta);

    /* Optional name and min_leaf_version omitted. */
    replace_once(tmpl, "\"name\":\"beta 2\",", "", buf, sizeof(buf));
    replace_once(buf, "\"min_leaf_version\":\"1.0.0\",", "", buf2, sizeof(buf2));
    CHECK(jw_update_os_manifest(buf2, "mlp1", "mainline", false,
                                &out, NULL, 0) == JW_UPDATE_MANIFEST_OK);
    CHECK(out.name[0] == '\0');
    CHECK(out.min_leaf[0] == '\0');

    /* Missing board or chain => OTHER. */
    memset(&out, 0x5a, sizeof(out));
    CHECK(jw_update_os_manifest(tmpl, "rgdsplus", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_OTHER);
    CHECK(is_all_zero(&out, sizeof(out)));
    CHECK(why[0] != '\0');

    memset(&out, 0x5a, sizeof(out));
    CHECK(jw_update_os_manifest(tmpl, "mlp1", "rkuboot", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_OTHER);
    CHECK(is_all_zero(&out, sizeof(out)));
    CHECK(why[0] != '\0');

    /* Table-driven mutation tests. */
    struct {
        const char *from;
        const char *to;
        jw_update_manifest_result want;
    } cases[] = {
        { "\"schema\":1", "\"schema\":2", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"schema\":1,", "", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"product\":\"xylem\"", "\"product\":\"leaf\"", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"product\":\"xylem\",", "", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"kind\":\"xylem_xup\"", "\"kind\":\"xylem_img\"", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"kind\":\"xylem_xup\",", "", JW_UPDATE_MANIFEST_UNKNOWN },
        { "\"version\":\"0.2\",", "", JW_UPDATE_MANIFEST_BAD },
        { "\"version\":\"0.2\"", "\"version\":\"dev\"", JW_UPDATE_MANIFEST_BAD },
        { "\"version\":\"0.2\"", "\"version\":\"0.2.\"", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":\"a1b2c3d\",", "", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":\"a1b2c3d\"", "\"build\":\"\"", JW_UPDATE_MANIFEST_BAD },
        { "\"build\":\"a1b2c3d\"", "\"build\":123", JW_UPDATE_MANIFEST_BAD },
        { "\"name\":\"beta 2\"", "\"name\":123", JW_UPDATE_MANIFEST_BAD },
        { "\"channel\":\"stable\",", "", JW_UPDATE_MANIFEST_BAD },
        { "\"channel\":\"stable\"", "\"channel\":\"nightly\"", JW_UPDATE_MANIFEST_BAD },
        { "\"channel\":\"stable\"", "\"channel\":1", JW_UPDATE_MANIFEST_BAD },
        { "\"min_leaf_version\":\"1.0.0\"", "\"min_leaf_version\":\"1.0\"", JW_UPDATE_MANIFEST_BAD },
        { "\"min_leaf_version\":\"1.0.0\"", "\"min_leaf_version\":\"\"", JW_UPDATE_MANIFEST_BAD },
        { "\"min_leaf_version\":\"1.0.0\"", "\"min_leaf_version\":1", JW_UPDATE_MANIFEST_BAD },
        { "\"name\":\"xylem-mlp1-mainline-0.2.xup\",", "", JW_UPDATE_MANIFEST_BAD },
        { "xylem-mlp1-mainline-0.2.xup", "xylem-rgdsplus-mainline-0.2.xup", JW_UPDATE_MANIFEST_BAD },
        { "xylem-mlp1-mainline-0.2.xup", "xylem-mlp1-rkuboot-0.2.xup", JW_UPDATE_MANIFEST_BAD },
        { "xylem-mlp1-mainline-0.2.xup", "xylem-mlp1-mainline-0.2.0.xup", JW_UPDATE_MANIFEST_BAD },
        { "xylem-mlp1-mainline-0.2.xup", "dir/xylem-mlp1-mainline-0.2.xup", JW_UPDATE_MANIFEST_BAD },
        { "xylem-mlp1-mainline-0.2.xup", "../xylem-mlp1-mainline-0.2.xup", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":110612480,", "", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":110612480", "\"size\":0", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":110612480", "\"size\":-1", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":110612480", "\"size\":12.5", JW_UPDATE_MANIFEST_BAD },
        { "\"size\":110612480", "\"size\":9007199254740994", JW_UPDATE_MANIFEST_BAD },
        { "\"sha256\":\"" SHA_A_UPPER "\",", "", JW_UPDATE_MANIFEST_BAD },
        { SHA_A_UPPER, "deadbeef", JW_UPDATE_MANIFEST_BAD },
        { "\"manifest_sha256\":\"" SHA_B_UPPER "\",", "", JW_UPDATE_MANIFEST_BAD },
        { SHA_B_UPPER, "z" "edcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210", JW_UPDATE_MANIFEST_BAD }
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        replace_once(tmpl, cases[i].from, cases[i].to, buf, sizeof(buf));
        memset(&out, 0x5a, sizeof(out));
        why[0] = '\0';
        CHECK(jw_update_os_manifest(buf, "mlp1", "mainline", false,
                                    &out, why, sizeof(why)) == cases[i].want);
        CHECK(is_all_zero(&out, sizeof(out)));
        CHECK(why[0] != '\0');
    }

    /* Non-JSON and trailing garbage. */
    CHECK(jw_update_os_manifest("not json", "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);
    snprintf(buf, sizeof(buf), "%s extra", tmpl);
    CHECK(jw_update_os_manifest(buf, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);

    /* Too-long strings for version, build, name, and min_leaf_version. */
    char long_ver[40];
    memset(long_ver, '1', 32);
    long_ver[32] = '\0';
    replace_once(tmpl, "\"version\":\"0.2\"", "\"version\":\"X\"", buf, sizeof(buf));
    replace_once(buf, "X", long_ver, buf2, sizeof(buf2));
    CHECK(jw_update_os_manifest(buf2, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);

    char long_build[70];
    memset(long_build, 'b', 64);
    long_build[64] = '\0';
    replace_once(tmpl, "a1b2c3d", long_build, buf, sizeof(buf));
    CHECK(jw_update_os_manifest(buf, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);

    char long_name[70];
    memset(long_name, 'n', 64);
    long_name[64] = '\0';
    replace_once(tmpl, "beta 2", long_name, buf, sizeof(buf));
    CHECK(jw_update_os_manifest(buf, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);

    char long_min[70];
    memcpy(long_min, "1.0.0+", 6);
    memset(long_min + 6, 'm', 60);
    long_min[66] = '\0';
    replace_once(tmpl, "\"min_leaf_version\":\"1.0.0\"",
                 "\"min_leaf_version\":\"X\"", buf, sizeof(buf));
    replace_once(buf, "X", long_min, buf2, sizeof(buf2));
    CHECK(jw_update_os_manifest(buf2, "mlp1", "mainline", false,
                                &out, why, sizeof(why)) == JW_UPDATE_MANIFEST_BAD);
}

/* ── Planning: latest ─────────────────────────────────────────────────────── */

static void test_plan_latest(void) {
    jw_update_unit unit = make_unit("1.0.0", 100, "0.2.0", "aaa");
    jw_update_plan p;

    /* Both counts 0 => NO_RELEASES. */
    p = jw_update_plan_latest(&unit, NULL, 0, NULL, 0);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_RELEASES);
    CHECK(p.leaf == -1 && p.os == -1 && !p.leaf_request && !p.leaf_later);

    /* Nothing new, and never a downgrade on either side (nor same OS version
       with another build). */
    jw_update_leaf old_leaves[] = {
        make_leaf("0.14.0", 90, "0.1", 100, 200),
        make_leaf("1.0.0", 100, "0.2", 100, 200),
        make_leaf("1.0.0", 95, "0.2", 100, 200)
    };
    jw_update_os old_oses[] = {
        make_os("0.1.9", "old", "", false, false, 100),
        make_os("0.2", "bbb", "", false, false, 100)
    };
    p = jw_update_plan_latest(&unit, old_leaves, 3, old_oses, 2);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_CURRENT);
    CHECK(p.leaf == -1 && p.os == -1);

    /* Leaf only. */
    jw_update_leaf l_new = make_leaf("1.1.0", 200, "0.2", 100, 200);
    p = jw_update_plan_latest(&unit, &l_new, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.os == -1);
    CHECK(!p.leaf_request && !p.leaf_later && p.why == JW_UPDATE_WHY_NONE);

    /* xylem only. */
    jw_update_os o_new = make_os("0.3", "ccc", "1.0.0", false, false, 100);
    p = jw_update_plan_latest(&unit, NULL, 0, &o_new, 1);
    CHECK(p.what == JW_UPDATE_OS && p.leaf == -1 && p.os == 0);
    CHECK(!p.leaf_request && !p.leaf_later && p.why == JW_UPDATE_WHY_NONE);

    /* Both with guard. */
    jw_update_leaf l_pair = make_leaf("2.0.0", 300, "0.3", 100, 200);
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_new, 1);
    CHECK(p.what == JW_UPDATE_BOTH && p.leaf == 0 && p.os == 0);
    CHECK(!p.leaf_request && !p.leaf_later && p.why == JW_UPDATE_WHY_NONE);

    /* Both without guard, way 1: installed Leaf meets OS min_leaf => OS with
       leaf_later. */
    unit.os_guard = false;
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_new, 1);
    CHECK(p.what == JW_UPDATE_OS && p.leaf == -1 && p.os == 0);
    CHECK(!p.leaf_request && p.leaf_later && p.why == JW_UPDATE_WHY_NONE);

    /* Both without guard, way 2: installed Leaf does not meet OS min_leaf,
       running xylem meets Leaf min_xylem => Leaf alone. */
    jw_update_leaf l_compat = make_leaf("2.0.0", 300, "0.2", 100, 200);
    jw_update_os o_needs_new = make_os("0.3", "ccc", "2.0.0", false, false, 100);
    p = jw_update_plan_latest(&unit, &l_compat, 1, &o_needs_new, 1);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.os == -1);
    CHECK(!p.leaf_request && !p.leaf_later && p.why == JW_UPDATE_WHY_NONE);

    /* Both without guard, way 3: mutual dependency deadlock => NOTHING. */
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_needs_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_XYLEM);
    CHECK(p.leaf == 0 && p.os == -1 && !p.leaf_request && !p.leaf_later);

    /* With guard, mutual dependency (xylem whose min_leaf only the new Leaf
       meets) installs together as BOTH. */
    unit.os_guard = true;
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_needs_new, 1);
    CHECK(p.what == JW_UPDATE_BOTH && p.leaf == 0 && p.os == 0);
    CHECK(!p.leaf_request && !p.leaf_later);

    /* Newer Leaf whose xylem is missing, spent, beta on stable, no slot, busy. */
    p = jw_update_plan_latest(&unit, &l_pair, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_XYLEM && p.leaf == 0);

    jw_update_os o_spent = make_os("0.3", "ccc", "", false, true, 100);
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_spent, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_XYLEM && p.leaf == 0);

    jw_update_os o_beta = make_os("0.3", "ccc", "", true, false, 100);
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_beta, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_XYLEM && p.leaf == 0);
    unit.beta = true;
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_beta, 1);
    CHECK(p.what == JW_UPDATE_BOTH && p.leaf == 0 && p.os == 0);
    unit.beta = false;

    unit.os_takes_files = false;
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_SLOT && p.leaf == 0);
    unit.os_takes_files = true;

    unit.os_busy = true;
    p = jw_update_plan_latest(&unit, &l_pair, 1, &o_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_OS_BUSY && p.leaf == 0);
    unit.os_busy = false;

    /* Blocked xylem with no usable Leaf: NO_SLOT, OS_BUSY, NEEDS_LEAF. */
    unit.os_takes_files = false;
    p = jw_update_plan_latest(&unit, NULL, 0, &o_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_SLOT && p.os == 0 && p.leaf == -1);
    unit.os_takes_files = true;

    unit.os_busy = true;
    p = jw_update_plan_latest(&unit, NULL, 0, &o_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_OS_BUSY && p.os == 0 && p.leaf == -1);
    unit.os_busy = false;

    p = jw_update_plan_latest(&unit, NULL, 0, &o_needs_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_LEAF && p.os == 0 && p.leaf == -1);

    /* An older Leaf that does fit is offered when the newest does not. */
    jw_update_leaf two_leaves[] = {
        make_leaf("2.0.0", 300, "0.3", 100, 200),
        make_leaf("1.1.0", 200, "0.2", 100, 200)
    };
    p = jw_update_plan_latest(&unit, two_leaves, 2, NULL, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 1 && p.os == -1);

    /* Running "dev": any valid xylem is usable; Leaf min_xylem met on dev. */
    jw_update_unit dev_unit = make_unit("1.0.0", 100, "dev", "gitdev");
    jw_update_os o_any = make_os("0.1", "first", "", false, false, 100);
    p = jw_update_plan_latest(&dev_unit, NULL, 0, &o_any, 1);
    CHECK(p.what == JW_UPDATE_OS && p.os == 0 && p.leaf == -1);

    /* On dev, Leaf needing 0.3 cannot pair with xylem 0.1, so Leaf goes alone. */
    p = jw_update_plan_latest(&dev_unit, &l_pair, 1, &o_any, 1);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.os == -1);

    /* Unknown installed Leaf version (""): any valid Leaf is newer, and
       installed Leaf satisfies any OS min_leaf. */
    jw_update_unit unk_leaf = make_unit("", 0, "0.2.0", "aaa");
    jw_update_leaf l_old = make_leaf("0.14.0", 50, "0.1", 100, 200);
    p = jw_update_plan_latest(&unk_leaf, &l_old, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && !p.leaf_request);
    p = jw_update_plan_latest(&unk_leaf, NULL, 0, &o_needs_new, 1);
    CHECK(p.what == JW_UPDATE_OS && p.os == 0);

    /* Unknown running OS version (""): no xylem is usable. */
    jw_update_unit unk_os = make_unit("1.0.0", 100, "", "");
    p = jw_update_plan_latest(&unk_os, NULL, 0, &o_new, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_CURRENT);
    jw_update_leaf l_no_min = make_leaf("1.1.0", 200, "", 100, 200);
    p = jw_update_plan_latest(&unk_os, &l_no_min, 1, &o_new, 1);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.os == -1);

    /* Installed build 0: same version is not newer; higher version needs no
       request even without os_guard. */
    jw_update_unit zero_build = make_unit("1.0.0", 0, "0.2.0", "aaa");
    zero_build.os_guard = false;
    jw_update_leaf same_ver = make_leaf("1.0.0", 200, "0.2", 100, 200);
    p = jw_update_plan_latest(&zero_build, &same_ver, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_CURRENT);
    p = jw_update_plan_latest(&zero_build, &l_new, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && !p.leaf_request);

    /* Re-release of the same version with a higher build while installed build
       is known. */
    p = jw_update_plan_latest(&unit, &same_ver, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && !p.leaf_request);

    /* Higher version whose build is not higher than installed: needs
       leaf_request, and unusable when os_guard is false. */
    jw_update_leaf low_build = make_leaf("1.1.0", 100, "0.2", 100, 200);
    unit.os_guard = true;
    p = jw_update_plan_latest(&unit, &low_build, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.leaf_request);
    unit.os_guard = false;
    p = jw_update_plan_latest(&unit, &low_build, 1, NULL, 0);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_CURRENT);

    /* Ranking tie-breakers: higher Leaf build, higher xylem version, earlier
       index. */
    unit.os_guard = true;
    jw_update_leaf tie_leaves[] = {
        make_leaf("1.1.0", 200, "0.2", 100, 200),
        make_leaf("1.1.0", 300, "0.2", 100, 200),
        make_leaf("v1.1.0", 300, "0.2", 100, 200)
    };
    jw_update_os tie_oses[] = {
        make_os("0.3", "b1", "", false, false, 100),
        make_os("0.4", "b2", "", false, false, 100),
        make_os("0.4.0", "b3", "", false, false, 100)
    };
    p = jw_update_plan_latest(&unit, tie_leaves, 3, tie_oses, 3);
    CHECK(p.what == JW_UPDATE_BOTH && p.leaf == 1 && p.os == 1);
}

/* ── Planning: pick ───────────────────────────────────────────────────────── */

static void test_plan_pick(void) {
    jw_update_unit unit = make_unit("1.0.0", 200, "0.2.0", "runbuild");
    jw_update_leaf leaves[] = {
        make_leaf("1.1.0", 300, "0.2", 100, 200), /* 0: newer */
        make_leaf("1.0.0", 200, "0.2", 100, 200), /* 1: same */
        make_leaf("0.14.0", 100, "0.1", 100, 200), /* 2: older */
        make_leaf("2.0.0", 400, "0.3", 100, 200)  /* 3: needs xylem 0.3 */
    };
    jw_update_os oses[] = {
        make_os("0.3", "newos", "1.0.0", false, false, 500),
        make_os("0.2", "runbuild", "1.0.0", false, true, 400)
    };
    jw_update_plan p;

    /* Out of range => NO_RELEASES. */
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, -1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_RELEASES && p.leaf == -1);
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 4);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_RELEASES && p.leaf == -1);
    p = jw_update_plan_pick(&unit, NULL, 0, oses, 2, 0);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_RELEASES && p.leaf == -1);

    /* Newer: LEAF without adding the available OS 0.3, with and without guard. */
    unit.os_guard = true;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.os == -1 && !p.leaf_request);
    unit.os_guard = false;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 0);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 0 && p.os == -1 && !p.leaf_request);

    /* Same: with guard => LEAF + leaf_request; without guard => OLD_OS. */
    unit.os_guard = true;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 1);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 1 && p.os == -1 && p.leaf_request);
    unit.os_guard = false;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 1);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_OLD_OS);
    CHECK(p.leaf == 1 && p.os == -1 && !p.leaf_request);

    /* Older blocked by running system's min_leaf (entry 1 in oses). */
    unit.os_guard = true;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 2);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_LEAF);
    CHECK(p.leaf == 2 && p.os == 1 && !p.leaf_request);

    /* Without that running-system min_leaf restriction: older works with guard
       (leaf_request=true) and returns OLD_OS without guard. */
    jw_update_os os_other_build = make_os("0.2", "otherbuild", "1.0.0", false, false, 400);
    p = jw_update_plan_pick(&unit, leaves, 4, &os_other_build, 1, 2);
    CHECK(p.what == JW_UPDATE_LEAF && p.leaf == 2 && p.os == -1 && p.leaf_request);
    unit.os_guard = false;
    p = jw_update_plan_pick(&unit, leaves, 4, &os_other_build, 1, 2);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_OLD_OS && p.leaf == 2);

    /* Needing an OS: BOTH with guard, OS with leaf_later without guard. */
    unit.os_guard = true;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 3);
    CHECK(p.what == JW_UPDATE_BOTH && p.leaf == 3 && p.os == 0);
    CHECK(!p.leaf_request && !p.leaf_later);

    unit.os_guard = false;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 3);
    CHECK(p.what == JW_UPDATE_OS && p.leaf == -1 && p.os == 0);
    CHECK(!p.leaf_request && p.leaf_later);

    /* Needing an OS whose min_leaf is not met by installed Leaf, without guard. */
    jw_update_os os_strict = make_os("0.3", "newos", "2.0.0", false, false, 500);
    p = jw_update_plan_pick(&unit, leaves, 4, &os_strict, 1, 3);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_XYLEM && p.leaf == 3);

    /* Needing an OS when blocked by missing slot, busy, or missing OS. */
    unit.os_guard = true;
    p = jw_update_plan_pick(&unit, leaves, 4, NULL, 0, 3);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NEEDS_XYLEM && p.leaf == 3);

    unit.os_takes_files = false;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 3);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_NO_SLOT && p.leaf == 3);
    unit.os_takes_files = true;

    unit.os_busy = true;
    p = jw_update_plan_pick(&unit, leaves, 4, oses, 2, 3);
    CHECK(p.what == JW_UPDATE_NOTHING && p.why == JW_UPDATE_WHY_OS_BUSY && p.leaf == 3);
    unit.os_busy = false;
}

/* ── Room ─────────────────────────────────────────────────────────────────── */

static void test_plan_room(void) {
    jw_update_leaf leaf = make_leaf("1.0.0", 100, "", 352000000LL, 1175000000LL);
    jw_update_os os = make_os("0.2", "abc", "", false, false, 110612480LL);
    jw_update_plan p;

    memset(&p, 0, sizeof(p));
    p.what = JW_UPDATE_NOTHING;
    p.leaf = -1;
    p.os = -1;
    CHECK(jw_update_plan_room(&p, &leaf, &os) == 0);
    CHECK(jw_update_plan_room(NULL, &leaf, &os) == 0);

    p.what = JW_UPDATE_LEAF;
    p.leaf = 0;
    p.os = -1;
    CHECK(jw_update_plan_room(&p, &leaf, &os) ==
          352000000LL + 1175000000LL + HEADROOM);

    p.what = JW_UPDATE_OS;
    p.leaf = -1;
    p.os = 0;
    CHECK(jw_update_plan_room(&p, &leaf, &os) ==
          110612480LL + HEADROOM);

    p.what = JW_UPDATE_BOTH;
    p.leaf = 0;
    p.os = 0;
    CHECK(jw_update_plan_room(&p, &leaf, &os) ==
          352000000LL + 1175000000LL + 110612480LL + HEADROOM);
}

int main(void) {
    test_xylem_versions();
    test_leaf_versions();
    test_leaf_manifest();
    test_os_manifest();
    test_plan_latest();
    test_plan_pick();
    test_plan_room();
    printf("update-plan-test: ok\n");
    return 0;
}
