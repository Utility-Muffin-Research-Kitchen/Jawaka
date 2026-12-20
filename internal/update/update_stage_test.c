/* Staging updates on a scratch card and settling receipts (update_stage.c). */
#include "internal/update/update_stage.h"
#include "internal/platform/xylem_test_util.h"

#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>

static const char test_sha[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

typedef struct {
    char card[256];
    char state_dir[320];
    char data_dir[256];
    char request[320];
    jw_update_stage_paths paths;
} test_env;

static void env_mkdir_p(const char *path) {
    char tmp[512];
    size_t len = strlen(path);
    CHECK(len > 0 && len < sizeof(tmp));
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            CHECK(mkdir(tmp, 0755) == 0 || errno == EEXIST);
            *p = '/';
        }
    }
    CHECK(mkdir(tmp, 0755) == 0 || errno == EEXIST);
}

static void env_put(const char *path, const char *text) {
    const char *slash = strrchr(path, '/');
    if (slash && slash > path) {
        char parent[512];
        size_t plen = (size_t)(slash - path);
        CHECK(plen < sizeof(parent));
        memcpy(parent, path, plen);
        parent[plen] = '\0';
        env_mkdir_p(parent);
    }
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    CHECK(fputs(text, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static bool env_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static bool env_is_reg(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void env_read(const char *path, char *buf, size_t cap) {
    buf[0] = '\0';
    FILE *fp = fopen(path, "r");
    CHECK(fp != NULL);
    size_t n = fread(buf, 1, cap - 1, fp);
    buf[n] = '\0';
    CHECK(fclose(fp) == 0);
}

static void env_join(char *out, size_t cap, const char *a, const char *b) {
    int n = snprintf(out, cap, "%s/%s", a, b);
    CHECK(n > 0 && (size_t)n < cap);
}

static void env_init(test_env *e, const char *name) {
    memset(e, 0, sizeof(*e));
    int n;
    n = snprintf(e->card, sizeof(e->card), "%s/%s/card", t_dir, name);
    CHECK(n > 0 && (size_t)n < sizeof(e->card));
    n = snprintf(e->state_dir, sizeof(e->state_dir), "%s/.umrk/mlp1", e->card);
    CHECK(n > 0 && (size_t)n < sizeof(e->state_dir));
    n = snprintf(e->data_dir, sizeof(e->data_dir), "%s/%s/data", t_dir, name);
    CHECK(n > 0 && (size_t)n < sizeof(e->data_dir));
    n = snprintf(e->request, sizeof(e->request), "%s/leaf-install-request", e->data_dir);
    CHECK(n > 0 && (size_t)n < sizeof(e->request));

    env_mkdir_p(e->state_dir);
    env_mkdir_p(e->data_dir);

    e->paths.card = e->card;
    e->paths.state_dir = e->state_dir;
    e->paths.board = "mlp1";
    e->paths.request = e->request;
    e->paths.boot_id = "boot-1";
}

typedef struct {
    char **lines;
    size_t count;
    size_t cap;
} snap_list;

static void snap_push(snap_list *list, const char *line) {
    if (list->count == list->cap) {
        size_t next = list->cap ? list->cap * 2 : 16;
        char **grown = realloc(list->lines, next * sizeof(*grown));
        CHECK(grown != NULL);
        list->lines = grown;
        list->cap = next;
    }
    size_t len = strlen(line);
    char *copy = malloc(len + 1);
    CHECK(copy != NULL);
    memcpy(copy, line, len + 1);
    list->lines[list->count++] = copy;
}

static void snap_walk(const char *root, const char *rel, snap_list *list) {
    char dir_path[512];
    if (rel[0]) {
        env_join(dir_path, sizeof(dir_path), root, rel);
    } else {
        CHECK(strlen(root) < sizeof(dir_path));
        strcpy(dir_path, root);
    }
    DIR *d = opendir(dir_path);
    CHECK(d != NULL);
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char child_rel[512];
        char child_full[512];
        if (rel[0]) {
            env_join(child_rel, sizeof(child_rel), rel, ent->d_name);
        } else {
            CHECK(strlen(ent->d_name) < sizeof(child_rel));
            strcpy(child_rel, ent->d_name);
        }
        env_join(child_full, sizeof(child_full), root, child_rel);
        struct stat st;
        CHECK(lstat(child_full, &st) == 0);
        char line[600];
        if (S_ISDIR(st.st_mode)) {
            int n = snprintf(line, sizeof(line), "D %s", child_rel);
            CHECK(n > 0 && (size_t)n < sizeof(line));
            snap_push(list, line);
            snap_walk(root, child_rel, list);
        } else {
            int n = snprintf(line, sizeof(line), "F %s %lld",
                             child_rel, (long long)st.st_size);
            CHECK(n > 0 && (size_t)n < sizeof(line));
            snap_push(list, line);
        }
    }
    closedir(d);
}

static int snap_cmp(const void *a, const void *b) {
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static void env_snapshot(const char *root, char *out, size_t cap) {
    snap_list list = { 0 };
    snap_walk(root, "", &list);
    if (list.count > 1) {
        qsort(list.lines, list.count, sizeof(list.lines[0]), snap_cmp);
    }
    size_t pos = 0;
    out[0] = '\0';
    for (size_t i = 0; i < list.count; i++) {
        int n = snprintf(out + pos, cap - pos, "%s\n", list.lines[i]);
        CHECK(n > 0 && (size_t)n < cap - pos);
        pos += (size_t)n;
        free(list.lines[i]);
    }
    free(list.lines);
}

static jw_update_staged make_leaf(bool request) {
    jw_update_staged s;
    memset(&s, 0, sizeof(s));
    s.leaf = true;
    strcpy(s.leaf_file, "Leaf-1.0.0-xylem-mlp1.zip");
    strcpy(s.leaf_version, "1.0.0");
    s.leaf_build = 1765300000LL;
    s.leaf_request = request;
    strcpy(s.leaf_from, "0.14.0");
    return s;
}

static jw_update_staged make_os(void) {
    jw_update_staged s;
    memset(&s, 0, sizeof(s));
    s.os = true;
    strcpy(s.os_file, "xylem-mlp1-mainline-0.2.0.xup");
    strcpy(s.os_version, "0.2.0");
    strcpy(s.os_build, "abc1234");
    strcpy(s.os_manifest_sha256, test_sha);
    strcpy(s.os_from, "0.1.1");
    return s;
}

static jw_update_staged make_both(bool request) {
    jw_update_staged s = make_leaf(request);
    jw_update_staged o = make_os();
    s.os = true;
    strcpy(s.os_file, o.os_file);
    strcpy(s.os_version, o.os_version);
    strcpy(s.os_build, o.os_build);
    strcpy(s.os_manifest_sha256, o.os_manifest_sha256);
    strcpy(s.os_from, o.os_from);
    return s;
}

static void put_download(const test_env *e, const char *name, const char *body) {
    char dl[512];
    char p[600];
    CHECK(jw_update_downloads_dir(&e->paths, dl, sizeof(dl)));
    env_join(p, sizeof(p), dl, name);
    env_put(p, body);
}

static void test_state_names(void) {
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_NONE), "none") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_ARMED), "armed") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_INSTALLED), "installed") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_OS_REFUSED), "os-refused") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_OS_ROLLED_BACK), "os-rolled-back") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_OS_RETRYING), "os-retrying") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_OS_FAILED), "os-failed") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_LEAF_REFUSED), "leaf-refused") == 0);
    CHECK(strcmp(jw_update_receipt_state_name(JW_UPDATE_RECEIPT_LEAF_LEFT), "leaf-left") == 0);
    CHECK(strcmp(jw_update_receipt_state_name((jw_update_receipt_state)99), "none") == 0);
}

static void test_dirs_and_prune(void) {
    test_env e;
    env_init(&e, "dirs-prune");

    /* Prune when downloads does not exist yet is a no-op. */
    jw_update_downloads_prune(&e.paths, NULL, 0);

    char small[8];
    CHECK(!jw_update_downloads_dir(&e.paths, small, sizeof(small)));
    CHECK(!jw_update_aside_dir(&e.paths, small, sizeof(small)));

    char dl[512];
    char aside[512];
    CHECK(jw_update_downloads_dir(&e.paths, dl, sizeof(dl)));
    CHECK(jw_update_aside_dir(&e.paths, aside, sizeof(aside)));

    /* File in the way of a dir prevents creation. */
    test_env bad;
    env_init(&bad, "dirs-blocked");
    char blocker[512];
    env_join(blocker, sizeof(blocker), bad.state_dir, "update");
    env_put(blocker, "not a dir\n");
    CHECK(!jw_update_downloads_dir(&bad.paths, dl, sizeof(dl)));
    CHECK(!jw_update_aside_dir(&bad.paths, aside, sizeof(aside)));

    /* Populate downloads with kept, old, hidden, and a subdirectory. */
    CHECK(jw_update_downloads_dir(&e.paths, dl, sizeof(dl)));
    char p_keep[600], p_old[600], p_dot[600], p_sub[600], p_subfile[640];
    env_join(p_keep, sizeof(p_keep), dl, "keep.zip");
    env_join(p_old, sizeof(p_old), dl, "old.xup");
    env_join(p_dot, sizeof(p_dot), dl, ".partial.zip");
    env_join(p_sub, sizeof(p_sub), dl, "nested");
    env_join(p_subfile, sizeof(p_subfile), p_sub, "inside.txt");
    env_put(p_keep, "keep");
    env_put(p_old, "old");
    env_put(p_dot, "partial");
    env_put(p_subfile, "nested");

    const char *keep[] = { NULL, "keep.zip", NULL };
    jw_update_downloads_prune(&e.paths, keep, 3);
    CHECK(env_is_reg(p_keep));
    CHECK(!env_exists(p_old));
    CHECK(!env_exists(p_dot));
    CHECK(env_is_reg(p_subfile));
}

static void test_installed_leaf(void) {
    test_env e;
    env_init(&e, "installed-leaf");

    char rel[512];
    int n = snprintf(rel, sizeof(rel),
                     "%s/.system/leaf/platforms/mlp1/launcher/xylem-release",
                     e.card);
    CHECK(n > 0 && (size_t)n < sizeof(rel));

    char ver[64];
    long long build = -1;
    CHECK(!jw_update_installed_leaf(&e.paths, ver, sizeof(ver), &build));
    CHECK(!ver[0] && build == 0);

    /* Valid release file with duplicate keys: first match wins, like field(). */
    env_put(rel,
            "version=0.14.0+xylem.20261210\n"
            "build=1765300000\n"
            "platform=mlp1\n"
            "min_xylem_version=0.1.1\n"
            "version=9.9.9\n"
            "build=1999999999\n");
    CHECK(jw_update_installed_leaf(&e.paths, ver, sizeof(ver), &build));
    CHECK(strcmp(ver, "0.14.0+xylem.20261210") == 0);
    CHECK(build == 1765300000LL);

    /* Too small version buffer fails instead of truncating. */
    char tiny[8];
    CHECK(!jw_update_installed_leaf(&e.paths, tiny, sizeof(tiny), &build));
    CHECK(!tiny[0] && build == 0);

    /* Invalid characters in value or non-numeric build rejected. */
    env_put(rel, "version=1.0.0\nbuild=123abc\n");
    CHECK(!jw_update_installed_leaf(&e.paths, ver, sizeof(ver), &build));
    env_put(rel, "version=1.0.0\nbuild=1765300000 extra\n");
    CHECK(!jw_update_installed_leaf(&e.paths, ver, sizeof(ver), &build));
    env_put(rel, "version=1.0.0\n");
    CHECK(!jw_update_installed_leaf(&e.paths, ver, sizeof(ver), &build));
}

static void test_receipt_validation(void) {
    test_env e;
    env_init(&e, "receipt-valid");
    char rpath[512];
    env_join(rpath, sizeof(rpath), e.state_dir, "update/install-result.json");

    jw_update_receipt r;
    CHECK(!jw_update_receipt_read(&e.paths, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_NONE);

    /* Schema 1 (older Leaf) reads as no receipt. */
    env_put(rpath,
            "{\n"
            "  \"schema\": 1,\n"
            "  \"product\": \"leaf\",\n"
            "  \"state\": \"armed\",\n"
            "  \"armed_at\": 1765300000,\n"
            "  \"boot_id\": \"boot-1\",\n"
            "  \"os\": {\"file\":\"a.xup\",\"version\":\"0.2.0\",\"build\":\"1\","
            "\"manifest_sha256\":\"\",\"from\":\"\",\"done\":false}\n"
            "}\n");
    CHECK(!jw_update_receipt_read(&e.paths, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_NONE);

    /* Damaged JSON and trailing garbage read as no receipt. */
    env_put(rpath, "{\"schema\": 2,");
    CHECK(!jw_update_receipt_read(&e.paths, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_NONE);

    env_put(rpath,
            "{\"schema\":2,\"product\":\"leaf\",\"state\":\"armed\",\"boot_id\":\"b1\","
            "\"os\":{\"file\":\"a.xup\",\"version\":\"0.2\",\"build\":\"1\","
            "\"manifest_sha256\":\"\",\"from\":\"\",\"done\":false}} trailing");
    CHECK(!jw_update_receipt_read(&e.paths, &r));

    /* Bad file names in receipt read as no receipt. */
    const char *bad_os[] = { "../x.xup", ".hidden.xup", "a/b.xup", "a.bin", "a b.xup" };
    for (size_t i = 0; i < sizeof(bad_os) / sizeof(bad_os[0]); i++) {
        char json[512];
        snprintf(json, sizeof(json),
                 "{\"schema\":2,\"product\":\"leaf\",\"state\":\"armed\","
                 "\"armed_at\":1,\"boot_id\":\"boot-1\","
                 "\"os\":{\"file\":\"%s\",\"version\":\"0.2.0\",\"build\":\"1\","
                 "\"manifest_sha256\":\"\",\"from\":\"\",\"done\":false}}\n",
                 bad_os[i]);
        env_put(rpath, json);
        CHECK(!jw_update_receipt_read(&e.paths, &r));
        CHECK(r.state == JW_UPDATE_RECEIPT_NONE);
    }

    const char *bad_leaf[] = {
        "../Leaf-1.0-xylem-mlp1.zip",
        ".Leaf-1.0-xylem-mlp1.zip",
        "Leaf-1.0-xylem-rgdsplus.zip",
        "Leaf 1.0-xylem-mlp1.zip",
        "notleaf-xylem-mlp1.zip"
    };
    for (size_t i = 0; i < sizeof(bad_leaf) / sizeof(bad_leaf[0]); i++) {
        char json[512];
        snprintf(json, sizeof(json),
                 "{\"schema\":2,\"product\":\"leaf\",\"state\":\"armed\","
                 "\"armed_at\":1,\"boot_id\":\"boot-1\","
                 "\"leaf\":{\"file\":\"%s\",\"version\":\"1.0.0\",\"build\":123,"
                 "\"request\":false,\"from\":\"\",\"done\":false}}\n",
                 bad_leaf[i]);
        env_put(rpath, json);
        CHECK(!jw_update_receipt_read(&e.paths, &r));
        CHECK(r.state == JW_UPDATE_RECEIPT_NONE);
    }
}

static void test_arm_checks_and_failures(void) {
    char err[256];
    char before[8192];
    char after[8192];

    /* 1. Missing sources, empty source, bad names, leaf_request without path. */
    test_env e;
    env_init(&e, "arm-checks");
    jw_update_staged empty;
    memset(&empty, 0, sizeof(empty));
    CHECK(jw_update_arm(&e.paths, &empty, err, sizeof(err)) == -1);
    CHECK(err[0] != '\0');

    jw_update_staged badname = make_os();
    strcpy(badname.os_file, "../escape.xup");
    CHECK(jw_update_arm(&e.paths, &badname, err, sizeof(err)) == -1);

    jw_update_staged req_no_path = make_leaf(true);
    put_download(&e, req_no_path.leaf_file, "zip-bytes");
    jw_update_stage_paths no_req_paths = e.paths;
    no_req_paths.request = "";
    CHECK(jw_update_arm(&no_req_paths, &req_no_path, err, sizeof(err)) == -1);
    CHECK(strcmp(err, "This xylem can't go back to an older Leaf. Update xylem first.") == 0);
    no_req_paths.request = NULL;
    CHECK(jw_update_arm(&no_req_paths, &req_no_path, err, sizeof(err)) == -1);
    CHECK(strcmp(err, "This xylem can't go back to an older Leaf. Update xylem first.") == 0);

    /* Missing OS source while leaf exists: Step 1 fails without touching card. */
    char old_xup[512];
    env_join(old_xup, sizeof(old_xup), e.card, "OLD.XUP");
    env_put(old_xup, "old-os");
    env_snapshot(e.card, before, sizeof(before));
    jw_update_staged both = make_both(true);
    CHECK(jw_update_arm(&e.paths, &both, err, sizeof(err)) == -1);
    env_snapshot(e.card, after, sizeof(after));
    CHECK(strcmp(before, after) == 0);
    CHECK(!env_exists(e.request));

    /* Empty (0-byte) source fails Step 1 without touching card. */
    put_download(&e, both.os_file, "");
    env_snapshot(e.card, before, sizeof(before));
    CHECK(jw_update_arm(&e.paths, &both, err, sizeof(err)) == -1);
    env_snapshot(e.card, after, sizeof(after));
    CHECK(strcmp(before, after) == 0);

    /* 2. Failure at Step 5 (missing request folder): Step 3 and Step 4 ran and
       must roll back completely; Step 6 never ran so existing top zip stays. */
    test_env e5;
    env_init(&e5, "arm-fail-step5");
    both = make_both(true);
    put_download(&e5, both.leaf_file, "new-zip");
    put_download(&e5, both.os_file, "new-xup");
    char p_old_xup[512], p_other_zip[512], p_same_zip[512];
    env_join(p_old_xup, sizeof(p_old_xup), e5.card, "PREV.XUP");
    env_join(p_other_zip, sizeof(p_other_zip), e5.card, "Leaf-0.9-xylem-mlp1.zip");
    env_join(p_same_zip, sizeof(p_same_zip), e5.card, both.leaf_file);
    env_put(p_old_xup, "prev");
    env_put(p_other_zip, "other-mlp1");
    env_put(p_same_zip, "EXISTING-TOP-ZIP");

    char missing_req[320];
    env_join(missing_req, sizeof(missing_req), e5.data_dir, "missing/req");
    e5.paths.request = missing_req;

    env_snapshot(e5.card, before, sizeof(before));
    CHECK(jw_update_arm(&e5.paths, &both, err, sizeof(err)) == -1);
    CHECK(err[0] != '\0');
    env_snapshot(e5.card, after, sizeof(after));
    CHECK(strcmp(before, after) == 0);
    char body[64];
    env_read(p_same_zip, body, sizeof(body));
    CHECK(strcmp(body, "EXISTING-TOP-ZIP") == 0);

    /* Also test an unwritable request folder when not running as root. */
    if (geteuid() != 0) {
        char ro_dir[320];
        char ro_req[360];
        env_join(ro_dir, sizeof(ro_dir), e5.data_dir, "ro");
        env_mkdir_p(ro_dir);
        env_join(ro_req, sizeof(ro_req), ro_dir, "req");
        CHECK(chmod(ro_dir, 0555) == 0);
        e5.paths.request = ro_req;
        CHECK(jw_update_arm(&e5.paths, &both, err, sizeof(err)) == -1);
        CHECK(chmod(ro_dir, 0755) == 0);
        env_snapshot(e5.card, after, sizeof(after));
        CHECK(strcmp(before, after) == 0);
    }

    /* 3. Failure at Step 6 on zip (folder in the way of zip target): proves
       zip is renamed BEFORE .xup because an existing card/os_file is untouched,
       and rolls back request, aside files, and receipt. */
    test_env e6a;
    env_init(&e6a, "arm-fail-step6-zip");
    both = make_both(true);
    put_download(&e6a, both.leaf_file, "new-zip");
    put_download(&e6a, both.os_file, "new-xup");
    char p_zip_dir[512], p_os_existing[512], p_prev[512];
    env_join(p_zip_dir, sizeof(p_zip_dir), e6a.card, both.leaf_file);
    env_mkdir_p(p_zip_dir);
    env_join(p_os_existing, sizeof(p_os_existing), e6a.card, both.os_file);
    env_put(p_os_existing, "EXISTING-TOP-OS");
    env_join(p_prev, sizeof(p_prev), e6a.card, "OTHER.XUP");
    env_put(p_prev, "other-os");

    env_snapshot(e6a.card, before, sizeof(before));
    CHECK(jw_update_arm(&e6a.paths, &both, err, sizeof(err)) == -1);
    CHECK(err[0] != '\0');
    env_snapshot(e6a.card, after, sizeof(after));
    CHECK(strcmp(before, after) == 0);
    CHECK(!env_exists(e6a.request));
    env_read(p_os_existing, body, sizeof(body));
    CHECK(strcmp(body, "EXISTING-TOP-OS") == 0);

    /* 4. Failure at Step 6 on .xup (folder in the way of .xup target): zip
       moves first, .xup fails, rollback returns zip to downloads, deletes
       request, restores aside files, and removes receipt. */
    test_env e6b;
    env_init(&e6b, "arm-fail-step6-xup");
    both = make_both(true);
    put_download(&e6b, both.leaf_file, "new-zip");
    put_download(&e6b, both.os_file, "new-xup");
    char p_xup_dir[512];
    env_join(p_xup_dir, sizeof(p_xup_dir), e6b.card, both.os_file);
    env_mkdir_p(p_xup_dir);
    env_join(p_prev, sizeof(p_prev), e6b.card, "CAPITALS.XUP");
    env_put(p_prev, "cap-os");

    env_snapshot(e6b.card, before, sizeof(before));
    CHECK(jw_update_arm(&e6b.paths, &both, err, sizeof(err)) == -1);
    CHECK(err[0] != '\0');
    env_snapshot(e6b.card, after, sizeof(after));
    CHECK(strcmp(before, after) == 0);
    CHECK(!env_exists(e6b.request));
}

static void test_arm_happy_and_aside(void) {
    test_env e;
    env_init(&e, "arm-happy");
    jw_update_staged both = make_both(true);
    put_download(&e, both.leaf_file, "new-leaf-zip");
    put_download(&e, both.os_file, "new-os-xup");

    /* Files at the top of the card: competing ones, other board, dot files,
       regular unrelated files, folders, and a same-name target to replace. */
    char p_cap_xup[512], p_low_xup[512], p_same_xup[512];
    char p_comp_zip1[512], p_comp_zip2[512], p_other_board[512];
    char p_note[512], p_dot_xup[512], p_dot_zip[512], p_dir_xup[512];
    env_join(p_cap_xup, sizeof(p_cap_xup), e.card, "OLD.XUP");
    env_join(p_low_xup, sizeof(p_low_xup), e.card, "other.xup");
    env_join(p_same_xup, sizeof(p_same_xup), e.card, both.os_file);
    env_join(p_comp_zip1, sizeof(p_comp_zip1), e.card, "leaf-0.9-xylem-mlp1.zip");
    env_join(p_comp_zip2, sizeof(p_comp_zip2), e.card, "Leaf-0.9-xylem-mlp1 (1).zip");
    env_join(p_other_board, sizeof(p_other_board), e.card, "Leaf-2.0-xylem-rgdsplus.zip");
    env_join(p_note, sizeof(p_note), e.card, "notes.txt");
    env_join(p_dot_xup, sizeof(p_dot_xup), e.card, "._OLD.XUP");
    env_join(p_dot_zip, sizeof(p_dot_zip), e.card, ".Leaf-0.9-xylem-mlp1.zip");
    env_join(p_dir_xup, sizeof(p_dir_xup), e.card, "folder.xup");

    env_put(p_cap_xup, "cap-xup-new");
    env_put(p_low_xup, "low-xup");
    env_put(p_same_xup, "stale-same-name");
    env_put(p_comp_zip1, "comp1");
    env_put(p_comp_zip2, "comp2");
    env_put(p_other_board, "rgdsplus-zip");
    env_put(p_note, "keep-me");
    env_put(p_dot_xup, "dot-xup");
    env_put(p_dot_zip, "dot-zip");
    env_mkdir_p(p_dir_xup);

    /* Pre-existing file of same name in aside gets replaced. */
    char aside[512], p_aside_cap[600], p_aside_low[600], p_aside_z1[600], p_aside_z2[600];
    CHECK(jw_update_aside_dir(&e.paths, aside, sizeof(aside)));
    env_join(p_aside_cap, sizeof(p_aside_cap), aside, "OLD.XUP");
    env_join(p_aside_low, sizeof(p_aside_low), aside, "other.xup");
    env_join(p_aside_z1, sizeof(p_aside_z1), aside, "leaf-0.9-xylem-mlp1.zip");
    env_join(p_aside_z2, sizeof(p_aside_z2), aside, "Leaf-0.9-xylem-mlp1 (1).zip");
    env_put(p_aside_cap, "older-aside-copy");

    char err[256];
    CHECK(jw_update_arm(&e.paths, &both, err, sizeof(err)) == 0);

    /* Staged files are at the top and replaced same-name target. */
    char p_top_zip[512], p_top_xup[512], body[64];
    env_join(p_top_zip, sizeof(p_top_zip), e.card, both.leaf_file);
    env_join(p_top_xup, sizeof(p_top_xup), e.card, both.os_file);
    CHECK(env_is_reg(p_top_zip));
    CHECK(env_is_reg(p_top_xup));
    env_read(p_top_xup, body, sizeof(body));
    CHECK(strcmp(body, "new-os-xup") == 0);

    /* Competing .xup (including .XUP) and mlp1 zips moved to aside. */
    CHECK(!env_exists(p_cap_xup));
    CHECK(!env_exists(p_low_xup));
    CHECK(!env_exists(p_comp_zip1));
    CHECK(!env_exists(p_comp_zip2));
    CHECK(env_is_reg(p_aside_cap));
    env_read(p_aside_cap, body, sizeof(body));
    CHECK(strcmp(body, "cap-xup-new") == 0);
    CHECK(env_is_reg(p_aside_low));
    CHECK(env_is_reg(p_aside_z1));
    CHECK(env_is_reg(p_aside_z2));

    /* Other board's zip, unrelated files, dot files, and folders untouched. */
    CHECK(env_is_reg(p_other_board));
    CHECK(env_is_reg(p_note));
    CHECK(env_is_reg(p_dot_xup));
    CHECK(env_is_reg(p_dot_zip));
    CHECK(env_exists(p_dir_xup));

    /* Request file holds our zip name and newline. */
    env_read(e.request, body, sizeof(body));
    CHECK(strcmp(body, "Leaf-1.0.0-xylem-mlp1.zip\n") == 0);

    /* Receipt reads back cleanly. */
    jw_update_receipt r;
    CHECK(jw_update_receipt_read(&e.paths, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_ARMED);
    CHECK(r.armed_at > 0);
    CHECK(!r.leaf_done && !r.os_done);
    CHECK(r.staged.leaf && r.staged.os && r.staged.leaf_request);
    CHECK(strcmp(r.staged.leaf_file, both.leaf_file) == 0);
    CHECK(strcmp(r.staged.os_file, both.os_file) == 0);
    CHECK(strcmp(r.staged.os_manifest_sha256, test_sha) == 0);

    /* Arming again in the same start is rejected. */
    put_download(&e, both.leaf_file, "again");
    put_download(&e, both.os_file, "again");
    CHECK(jw_update_arm(&e.paths, &both, err, sizeof(err)) == -1);
    CHECK(strcmp(err, "An update is already waiting for a restart") == 0);

    /* Without leaf_request, other Leaf zips at the top are left alone. */
    test_env e_noreq;
    env_init(&e_noreq, "arm-noreq");
    jw_update_staged leaf = make_leaf(false);
    put_download(&e_noreq, leaf.leaf_file, "new-zip");
    char p_other[512];
    env_join(p_other, sizeof(p_other), e_noreq.card, "Leaf-0.9-xylem-mlp1.zip");
    env_put(p_other, "old-zip");
    CHECK(jw_update_arm(&e_noreq.paths, &leaf, err, sizeof(err)) == 0);
    CHECK(env_is_reg(p_other));
    CHECK(!env_exists(e_noreq.request));
}

static void test_disarm(void) {
    test_env e;
    env_init(&e, "disarm");
    jw_update_staged both = make_both(true);
    put_download(&e, both.leaf_file, "zip-body");
    put_download(&e, both.os_file, "xup-body");
    char p_old[512];
    env_join(p_old, sizeof(p_old), e.card, "OLD.XUP");
    env_put(p_old, "old");

    char err[256];
    CHECK(jw_update_arm(&e.paths, &both, err, sizeof(err)) == 0);

    /* Wrong boot_id: -1 and nothing changes. */
    char before[8192], after[8192];
    env_snapshot(e.card, before, sizeof(before));
    jw_update_stage_paths other_boot = e.paths;
    other_boot.boot_id = "boot-2";
    CHECK(jw_update_disarm(&other_boot) == -1);
    env_snapshot(e.card, after, sizeof(after));
    CHECK(strcmp(before, after) == 0);
    CHECK(env_is_reg(e.request));

    /* Same boot_id: files return to downloads, request & receipt go, aside stays. */
    CHECK(jw_update_disarm(&e.paths) == 0);
    char dl[512], aside[512], p_dl_zip[600], p_dl_xup[600], p_top_zip[512], p_top_xup[512], p_aside_old[600];
    CHECK(jw_update_downloads_dir(&e.paths, dl, sizeof(dl)));
    CHECK(jw_update_aside_dir(&e.paths, aside, sizeof(aside)));
    env_join(p_dl_zip, sizeof(p_dl_zip), dl, both.leaf_file);
    env_join(p_dl_xup, sizeof(p_dl_xup), dl, both.os_file);
    env_join(p_top_zip, sizeof(p_top_zip), e.card, both.leaf_file);
    env_join(p_top_xup, sizeof(p_top_xup), e.card, both.os_file);
    env_join(p_aside_old, sizeof(p_aside_old), aside, "OLD.XUP");
    CHECK(env_is_reg(p_dl_zip));
    CHECK(env_is_reg(p_dl_xup));
    CHECK(!env_exists(p_top_zip));
    CHECK(!env_exists(p_top_xup));
    CHECK(!env_exists(e.request));
    CHECK(env_is_reg(p_aside_old));
    jw_update_receipt r;
    CHECK(!jw_update_receipt_read(&e.paths, &r));

    /* Disarm does not remove a request file that names a different zip. */
    CHECK(jw_update_arm(&e.paths, &both, err, sizeof(err)) == 0);
    env_put(e.request, "Leaf-2.0.0-xylem-mlp1.zip\n");
    CHECK(jw_update_disarm(&e.paths) == 0);
    CHECK(env_is_reg(e.request));
}

static void test_settle_leaf_only(void) {
    char err[256];
    jw_update_receipt r;
    jw_update_now now;

    /* No receipt -> false. */
    test_env e0;
    env_init(&e0, "settle-none");
    memset(&now, 0, sizeof(now));
    CHECK(!jw_update_settle(&e0.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_NONE);

    /* Same start -> stays ARMED, changes nothing. */
    test_env e1;
    env_init(&e1, "settle-leaf-ok");
    jw_update_staged leaf = make_leaf(true);
    put_download(&e1, leaf.leaf_file, "zip");
    CHECK(jw_update_arm(&e1.paths, &leaf, err, sizeof(err)) == 0);
    memset(&now, 0, sizeof(now));
    strcpy(now.leaf_version, leaf.leaf_version);
    now.leaf_build = leaf.leaf_build;
    CHECK(jw_update_settle(&e1.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_ARMED);
    CHECK(!r.leaf_done);
    CHECK(env_is_reg(e1.request));

    /* Next start: INSTALLED, request deleted; second settle is a no-op. */
    char p_top[512];
    env_join(p_top, sizeof(p_top), e1.card, leaf.leaf_file);
    CHECK(unlink(p_top) == 0);
    e1.paths.boot_id = "boot-2";
    CHECK(jw_update_settle(&e1.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_INSTALLED);
    CHECK(r.leaf_done && !r.os_done);
    CHECK(!env_exists(e1.request));

    /* Disarm on settled receipt fails. */
    CHECK(jw_update_disarm(&e1.paths) == -1);

    /* Second settle in a row with different now/boot_id changes nothing. */
    memset(&now, 0, sizeof(now));
    e1.paths.boot_id = "boot-3";
    CHECK(jw_update_settle(&e1.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_INSTALLED && r.leaf_done);

    /* LEAF_REFUSED: .failed deleted, unrelated file untouched. */
    test_env e2;
    env_init(&e2, "settle-leaf-refused");
    put_download(&e2, leaf.leaf_file, "zip");
    char p_keep[512];
    env_join(p_keep, sizeof(p_keep), e2.card, "keep.txt");
    env_put(p_keep, "stay");
    CHECK(jw_update_arm(&e2.paths, &leaf, err, sizeof(err)) == 0);
    char p_failed[540];
    env_join(p_top, sizeof(p_top), e2.card, leaf.leaf_file);
    snprintf(p_failed, sizeof(p_failed), "%s.failed", p_top);
    CHECK(rename(p_top, p_failed) == 0);
    e2.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.leaf_version, "0.14.0");
    now.leaf_build = 1700000000LL;
    CHECK(jw_update_settle(&e2.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_LEAF_REFUSED);
    CHECK(!r.leaf_done && !r.os_done);
    CHECK(!env_exists(p_failed));
    CHECK(!env_exists(e2.request));
    CHECK(env_is_reg(p_keep));

    /* LEAF_LEFT: zip still at top is moved back to downloads. */
    test_env e3;
    env_init(&e3, "settle-leaf-left");
    put_download(&e3, leaf.leaf_file, "zip");
    CHECK(jw_update_arm(&e3.paths, &leaf, err, sizeof(err)) == 0);
    e3.paths.boot_id = "boot-2";
    CHECK(jw_update_settle(&e3.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_LEAF_LEFT);
    CHECK(!r.leaf_done);
    char dl[512], p_dl[600];
    CHECK(jw_update_downloads_dir(&e3.paths, dl, sizeof(dl)));
    env_join(p_top, sizeof(p_top), e3.card, leaf.leaf_file);
    env_join(p_dl, sizeof(p_dl), dl, leaf.leaf_file);
    CHECK(!env_exists(p_top));
    CHECK(env_is_reg(p_dl));
    CHECK(!env_exists(e3.request));
}

static void test_settle_os_only(void) {
    char err[256];
    jw_update_staged os = make_os();
    jw_update_receipt r;
    jw_update_now now;
    char p_top[512], p_refused[540];

    /* OS INSTALLED. */
    test_env e1;
    env_init(&e1, "settle-os-ok");
    put_download(&e1, os.os_file, "xup");
    CHECK(jw_update_arm(&e1.paths, &os, err, sizeof(err)) == 0);
    env_join(p_top, sizeof(p_top), e1.card, os.os_file);
    CHECK(unlink(p_top) == 0);
    e1.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.os_version, os.os_version);
    strcpy(now.os_build, os.os_build);
    strcpy(now.os_result, "confirmed");
    CHECK(jw_update_settle(&e1.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_INSTALLED);
    CHECK(r.os_done && !r.leaf_done);

    /* OS_ROLLED_BACK via "rolled-back", deletes both .xup and .xup.refused. */
    test_env e2;
    env_init(&e2, "settle-os-rb");
    put_download(&e2, os.os_file, "xup");
    CHECK(jw_update_arm(&e2.paths, &os, err, sizeof(err)) == 0);
    env_join(p_top, sizeof(p_top), e2.card, os.os_file);
    snprintf(p_refused, sizeof(p_refused), "%s.refused", p_top);
    env_put(p_refused, "ref");
    e2.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.os_version, "0.1.1");
    strcpy(now.os_build, "old");
    strcpy(now.os_result, "rolled-back");
    CHECK(jw_update_settle(&e2.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_ROLLED_BACK);
    CHECK(!r.os_done);
    CHECK(!env_exists(p_top));
    CHECK(!env_exists(p_refused));

    /* OS_ROLLED_BACK via "gave-up". */
    test_env e3;
    env_init(&e3, "settle-os-gaveup");
    put_download(&e3, os.os_file, "xup");
    CHECK(jw_update_arm(&e3.paths, &os, err, sizeof(err)) == 0);
    env_join(p_top, sizeof(p_top), e3.card, os.os_file);
    snprintf(p_refused, sizeof(p_refused), "%s.refused", p_top);
    CHECK(rename(p_top, p_refused) == 0);
    e3.paths.boot_id = "boot-2";
    strcpy(now.os_result, "gave-up");
    CHECK(jw_update_settle(&e3.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_ROLLED_BACK);
    CHECK(!env_exists(p_refused));

    /* OS_REFUSED. */
    test_env e4;
    env_init(&e4, "settle-os-refused");
    put_download(&e4, os.os_file, "xup");
    CHECK(jw_update_arm(&e4.paths, &os, err, sizeof(err)) == 0);
    env_join(p_top, sizeof(p_top), e4.card, os.os_file);
    snprintf(p_refused, sizeof(p_refused), "%s.refused", p_top);
    CHECK(rename(p_top, p_refused) == 0);
    e4.paths.boot_id = "boot-2";
    now.os_result[0] = '\0';
    CHECK(jw_update_settle(&e4.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_REFUSED);
    CHECK(!r.os_done);
    CHECK(!env_exists(p_refused));

    /* OS_RETRYING: stays retrying in same boot_id, settles on next boot_id. */
    test_env e5;
    env_init(&e5, "settle-os-retrying");
    put_download(&e5, os.os_file, "xup");
    CHECK(jw_update_arm(&e5.paths, &os, err, sizeof(err)) == 0);
    env_join(p_top, sizeof(p_top), e5.card, os.os_file);
    e5.paths.boot_id = "boot-2";
    CHECK(jw_update_settle(&e5.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_RETRYING);
    CHECK(env_is_reg(p_top));
    /* Same boot_id again: stays OS_RETRYING without touching the file. */
    CHECK(jw_update_settle(&e5.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_RETRYING);
    /* Next boot: OS succeeded. */
    CHECK(unlink(p_top) == 0);
    e5.paths.boot_id = "boot-3";
    strcpy(now.os_version, os.os_version);
    strcpy(now.os_build, os.os_build);
    CHECK(jw_update_settle(&e5.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_INSTALLED);
    CHECK(r.os_done);

    /* OS_FAILED: .xup gone, no history, old OS running. */
    test_env e6;
    env_init(&e6, "settle-os-failed");
    put_download(&e6, os.os_file, "xup");
    CHECK(jw_update_arm(&e6.paths, &os, err, sizeof(err)) == 0);
    env_join(p_top, sizeof(p_top), e6.card, os.os_file);
    CHECK(unlink(p_top) == 0);
    e6.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.os_version, "0.1.1");
    strcpy(now.os_build, "old");
    CHECK(jw_update_settle(&e6.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_FAILED);
    CHECK(!r.os_done);
}

static void test_settle_both_parts(void) {
    char err[256];
    jw_update_staged both = make_both(true);
    jw_update_receipt r;
    jw_update_now now;
    char p_zip[512], p_xup[512], p_extra[540], dl[512], p_dl_zip[600];

    /* 1. Both done -> INSTALLED. */
    test_env e1;
    env_init(&e1, "settle-both-ok");
    put_download(&e1, both.leaf_file, "zip");
    put_download(&e1, both.os_file, "xup");
    CHECK(jw_update_arm(&e1.paths, &both, err, sizeof(err)) == 0);
    env_join(p_zip, sizeof(p_zip), e1.card, both.leaf_file);
    env_join(p_xup, sizeof(p_xup), e1.card, both.os_file);
    CHECK(unlink(p_zip) == 0 && unlink(p_xup) == 0);
    e1.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.leaf_version, both.leaf_version);
    now.leaf_build = both.leaf_build;
    strcpy(now.os_version, both.os_version);
    strcpy(now.os_build, both.os_build);
    CHECK(jw_update_settle(&e1.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_INSTALLED);
    CHECK(r.os_done && r.leaf_done);
    CHECK(!env_exists(e1.request));

    /* 2. OS retrying leaves .xup, zip, and request intact for the next start. */
    test_env e2;
    env_init(&e2, "settle-both-retry");
    put_download(&e2, both.leaf_file, "zip");
    put_download(&e2, both.os_file, "xup");
    CHECK(jw_update_arm(&e2.paths, &both, err, sizeof(err)) == 0);
    env_join(p_zip, sizeof(p_zip), e2.card, both.leaf_file);
    env_join(p_xup, sizeof(p_xup), e2.card, both.os_file);
    e2.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.leaf_version, "0.14.0");
    now.leaf_build = 1700000000LL;
    strcpy(now.os_version, "0.1.1");
    strcpy(now.os_build, "old");
    CHECK(jw_update_settle(&e2.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_RETRYING);
    CHECK(!r.os_done && !r.leaf_done);
    CHECK(env_is_reg(p_xup));
    CHECK(env_is_reg(p_zip));
    CHECK(env_is_reg(e2.request));

    /* Next start after retry: both finish. */
    CHECK(unlink(p_xup) == 0 && unlink(p_zip) == 0);
    e2.paths.boot_id = "boot-3";
    strcpy(now.leaf_version, both.leaf_version);
    now.leaf_build = both.leaf_build;
    strcpy(now.os_version, both.os_version);
    strcpy(now.os_build, both.os_build);
    CHECK(jw_update_settle(&e2.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_INSTALLED);
    CHECK(r.os_done && r.leaf_done);
    CHECK(!env_exists(e2.request));

    /* 3. OS done, Leaf refused. */
    test_env e3;
    env_init(&e3, "settle-os-ok-leaf-ref");
    put_download(&e3, both.leaf_file, "zip");
    put_download(&e3, both.os_file, "xup");
    CHECK(jw_update_arm(&e3.paths, &both, err, sizeof(err)) == 0);
    env_join(p_zip, sizeof(p_zip), e3.card, both.leaf_file);
    env_join(p_xup, sizeof(p_xup), e3.card, both.os_file);
    snprintf(p_extra, sizeof(p_extra), "%s.failed", p_zip);
    CHECK(unlink(p_xup) == 0 && rename(p_zip, p_extra) == 0);
    e3.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.os_version, both.os_version);
    strcpy(now.os_build, both.os_build);
    strcpy(now.leaf_version, "0.14.0");
    now.leaf_build = 1700000000LL;
    CHECK(jw_update_settle(&e3.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_LEAF_REFUSED);
    CHECK(r.os_done && !r.leaf_done);
    CHECK(!env_exists(p_extra));

    /* 4. OS done, Leaf left -> zip moved back to downloads. */
    test_env e4;
    env_init(&e4, "settle-os-ok-leaf-left");
    put_download(&e4, both.leaf_file, "zip");
    put_download(&e4, both.os_file, "xup");
    CHECK(jw_update_arm(&e4.paths, &both, err, sizeof(err)) == 0);
    env_join(p_zip, sizeof(p_zip), e4.card, both.leaf_file);
    env_join(p_xup, sizeof(p_xup), e4.card, both.os_file);
    CHECK(unlink(p_xup) == 0);
    e4.paths.boot_id = "boot-2";
    CHECK(jw_update_settle(&e4.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_LEAF_LEFT);
    CHECK(r.os_done && !r.leaf_done);
    CHECK(!env_exists(p_zip));
    CHECK(jw_update_downloads_dir(&e4.paths, dl, sizeof(dl)));
    env_join(p_dl_zip, sizeof(p_dl_zip), dl, both.leaf_file);
    CHECK(env_is_reg(p_dl_zip));

    /* 5. OS rolled back, Leaf left -> OS state wins, zip moved back to downloads. */
    test_env e5;
    env_init(&e5, "settle-os-rb-leaf-left");
    put_download(&e5, both.leaf_file, "zip");
    put_download(&e5, both.os_file, "xup");
    CHECK(jw_update_arm(&e5.paths, &both, err, sizeof(err)) == 0);
    env_join(p_zip, sizeof(p_zip), e5.card, both.leaf_file);
    env_join(p_xup, sizeof(p_xup), e5.card, both.os_file);
    e5.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.os_version, "0.1.1");
    strcpy(now.os_build, "old");
    strcpy(now.os_result, "rolled-back");
    strcpy(now.leaf_version, "0.14.0");
    now.leaf_build = 1700000000LL;
    CHECK(jw_update_settle(&e5.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_ROLLED_BACK);
    CHECK(!r.os_done && !r.leaf_done);
    CHECK(!env_exists(p_xup));
    CHECK(!env_exists(p_zip));
    CHECK(jw_update_downloads_dir(&e5.paths, dl, sizeof(dl)));
    env_join(p_dl_zip, sizeof(p_dl_zip), dl, both.leaf_file);
    CHECK(env_is_reg(p_dl_zip));
    CHECK(!env_exists(e5.request));

    /* 6. OS refused, Leaf done -> OS state wins, leaf_done is true. */
    test_env e6;
    env_init(&e6, "settle-os-ref-leaf-ok");
    put_download(&e6, both.leaf_file, "zip");
    put_download(&e6, both.os_file, "xup");
    CHECK(jw_update_arm(&e6.paths, &both, err, sizeof(err)) == 0);
    env_join(p_zip, sizeof(p_zip), e6.card, both.leaf_file);
    env_join(p_xup, sizeof(p_xup), e6.card, both.os_file);
    snprintf(p_extra, sizeof(p_extra), "%s.refused", p_xup);
    CHECK(unlink(p_zip) == 0 && rename(p_xup, p_extra) == 0);
    e6.paths.boot_id = "boot-2";
    memset(&now, 0, sizeof(now));
    strcpy(now.os_version, "0.1.1");
    strcpy(now.os_build, "old");
    strcpy(now.leaf_version, both.leaf_version);
    now.leaf_build = both.leaf_build;
    CHECK(jw_update_settle(&e6.paths, &now, &r));
    CHECK(r.state == JW_UPDATE_RECEIPT_OS_REFUSED);
    CHECK(!r.os_done && r.leaf_done);
    CHECK(!env_exists(p_extra));
}

int main(void) {
    t_init();

    test_state_names();
    test_dirs_and_prune();
    test_installed_leaf();
    test_receipt_validation();
    test_arm_checks_and_failures();
    test_arm_happy_and_aside();
    test_disarm();
    test_settle_leaf_only();
    test_settle_os_only();
    test_settle_both_parts();

    printf("update-stage-test: ok\n");
    return 0;
}
