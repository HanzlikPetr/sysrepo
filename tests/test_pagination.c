/**
 * @file test_pagination.c
 * @author Petr Hanzlik <Petr.hanzlik@cesnet.cz>
 * @brief test of list pagination
 *
 * @copyright
 * Copyright (c) 2026 Deutsche Telekom AG.
 * Copyright (c) 2026 CESNET, z.s.p.o.
 *
 * This source code is licensed under BSD 3-Clause License (the "License").
 * You may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://opensource.org/licenses/BSD-3-Clause
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>
#include <libyang/libyang.h>

#include "sysrepo.h"
#include "tests/tcommon.h"

/* targets of the pagination calls, "example-social" model of draft-ietf-netconf-list-pagination Appendix A.1 */
#define XPATH_MEMBERS "/example-social:members/member"
#define XPATH_ALICE_UINT8 "/example-social:members/member[member-id='alice']/favorites/uint8-numbers"
#define XPATH_ALICE XPATH_MEMBERS "[member-id='alice']"

struct state {
    sr_conn_ctx_t *conn;
    sr_session_ctx_t *sess;
};

/**
 * @brief Read a whole file into a NUL-terminated buffer.
 */
static char *
read_file(const char *path)
{
    FILE *f;
    long size;
    char *buf;

    f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    if ((fseek(f, 0, SEEK_END) == -1) || ((size = ftell(f)) == -1) || (fseek(f, 0, SEEK_SET) == -1)) {
        fclose(f);
        return NULL;
    }
    buf = malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[size] = '\0';
    fclose(f);
    return buf;
}

static int
setup(void **state)
{
    struct state *st;
    const char *schema_paths[] = {
        TESTS_SRC_DIR "/files/iana-crypt-hash@2014-04-04.yang",
        TESTS_SRC_DIR "/files/example-social.yang",
        NULL
    };
    const struct ly_ctx *ly_ctx;
    struct lyd_node *seed = NULL;
    char *json;
    int ret;

    st = calloc(1, sizeof *st);
    *state = st;

    if (sr_connect(0, &st->conn) != SR_ERR_OK) {
        return 1;
    }

    if (sr_install_modules(st->conn, schema_paths, TESTS_SRC_DIR "/files", NULL) != SR_ERR_OK) {
        return 1;
    }

    if (sr_session_start(st->conn, SR_DS_RUNNING, &st->sess) != SR_ERR_OK) {
        return 1;
    }

    /* seed the draft A.2 data set into RUNNING, idempotent "replace" of the whole data tree */
    json = read_file(TESTS_SRC_DIR "/files/example-social-data.json");
    ly_ctx = sr_session_acquire_context(st->sess);
    if (!json || !ly_ctx ||
            lyd_parse_data_mem(ly_ctx, json, LYD_JSON, LYD_PARSE_ONLY | LYD_PARSE_NO_STATE, 0, &seed)) {
        return 1;
    }
    ret = sr_edit_batch(st->sess, seed, "replace");
    sr_session_release_context(st->sess);
    lyd_free_all(seed);
    free(json);
    if (ret != SR_ERR_OK) {
        return 1;
    }

    if (sr_apply_changes(st->sess, 0) != SR_ERR_OK) {
        return 1;
    }

    return 0;
}

static int
teardown(void **state)
{
    struct state *st = (struct state *)*state;
    const char *module_names[] = {
        "example-social",
        "iana-crypt-hash",
        NULL
    };

    sr_remove_modules(st->conn, module_names, 0);

    sr_disconnect(st->conn);
    free(st);
    return 0;
}

/**
 * @brief Read data with pagination applied and compare it with the expected JSON.
 *
 * The result is printed as in the draft examples - only the nodes selected by @p xpath
 * are printed as top-level data.
 * @p exp NULL expects an empty result.
 */
static void
lp_assert(struct state *st, const char *xpath, uint32_t max_depth, sr_listpagination_params_t *params, const char *exp)
{
    sr_data_t *data = NULL;
    struct ly_set *set = NULL;
    char *str = NULL;
    int ret;

    ret = sr_listpagination_get_data(st->sess, xpath, max_depth, 0, 0, params, &data);
    assert_int_equal(ret, SR_ERR_OK);

    if (!data || !data->tree) {
        /* no data (left) */
        assert_null(exp);
        goto cleanup;
    }

    assert_non_null(exp);

    /* print only the target nodes, as top-level data */
    ret = lyd_find_xpath(data->tree, xpath, &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_true(set->count > 0);
    ret = lyd_print_mem(&str, set->dnodes[0], LYD_JSON, LYD_PRINT_SIBLINGS | LYD_PRINT_SHRINK);
    assert_int_equal(ret, LY_SUCCESS);
    assert_string_equal(str, exp);

cleanup:
    free(str);
    ly_set_free(set, NULL);
    if (data) {
        sr_release_data(data);
    }
}

/**
 * @brief Read data with pagination applied and expect an error, optionally with @p exp_msg
 * contained in the error message.
 */
static void
lp_assert_error(struct state *st, const char *xpath, sr_listpagination_params_t *params, int exp_ret,
        const char *exp_msg)
{
    sr_data_t *data = NULL;
    const sr_error_info_t *err_info = NULL;
    int ret;

    ret = sr_listpagination_get_data(st->sess, xpath, 0, 0, 0, params, &data);
    assert_int_equal(ret, exp_ret);
    assert_null(data);

    if (exp_msg) {
        ret = sr_session_get_error(st->sess, &err_info);
        assert_int_equal(ret, SR_ERR_OK);
        assert_non_null(err_info);
        assert_true(err_info->err_count > 0);
        assert_non_null(strstr(err_info->err[0].message, exp_msg));
    }
}

/**
 * @brief Read data with pagination applied and compare the values of all the nodes
 * matching @p val_xpath in the result, joined by " ", with @p exp.
 * @p exp NULL expects an empty result.
 */
static void
lp_assert_values(struct state *st, const char *xpath, sr_listpagination_params_t *params,
        const char *val_xpath, const char *exp)
{
    sr_data_t *data = NULL;
    struct ly_set *set = NULL;
    char buf[512] = "";
    uint32_t i;
    int ret;

    ret = sr_listpagination_get_data(st->sess, xpath, 0, 0, 0, params, &data);
    assert_int_equal(ret, SR_ERR_OK);

    if (!data || !data->tree) {
        /* no data (left) */
        assert_null(exp);
        goto cleanup;
    }

    assert_non_null(exp);
    ret = lyd_find_xpath(data->tree, val_xpath, &set);
    assert_int_equal(ret, LY_SUCCESS);

    for (i = 0; i < set->count; ++i) {
        strncat(buf, lyd_get_value(set->dnodes[i]), sizeof buf - strlen(buf) - 1);
        if ((i + 1) < set->count) {
            strncat(buf, " ", sizeof buf - strlen(buf) - 1);
        }
    }
    assert_string_equal(buf, exp);

cleanup:
    ly_set_free(set, NULL);
    if (data) {
        sr_release_data(data);
    }
}

static void
test_limit(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    /* NULL parameters mean no pagination, the result is exactly the one of ::sr_get_data() */
    lp_assert(st, XPATH_ALICE_UINT8, 0, NULL, "{\"example-social:uint8-numbers\":[17,13,11,7,5,3]}");

    /* draft A.3.1, "limit" of alice's "uint8-numbers" (6 entries) */
    memset(&params, 0, sizeof params);
    params.limit = 1;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17],"
            "\"@example-social:uint8-numbers\":[{\"ietf-list-pagination:remaining\":5}]}");

    params.limit = 2;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13],"
            "\"@example-social:uint8-numbers\":[{\"ietf-list-pagination:remaining\":4},null]}");

    params.limit = 5;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13,11,7,5],"
            "\"@example-social:uint8-numbers\":[{\"ietf-list-pagination:remaining\":1},null,null,null,null]}");

    /* limit not smaller than the number of the entries, no "remaining" metadata */
    params.limit = 6;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13,11,7,5,3]}");

    params.limit = 7;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13,11,7,5,3]}");
}

static void
test_offset(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    memset(&params, 0, sizeof params);

    /* draft A.3.2, "offset" of alice's "uint8-numbers" (6 entries) */
    params.offset = 0;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13,11,7,5,3]}");

    params.offset = 1;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[13,11,7,5,3]}");

    params.offset = 2;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[11,7,5,3]}");

    params.offset = 5;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[3]}");

    params.offset = 6;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params, NULL);
}

static void
test_direction(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    memset(&params, 0, sizeof params);

    /* draft A.3.4, "direction" of alice's "uint8-numbers" */
    params.direction = SR_LP_FORWARDS;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13,11,7,5,3]}");
}

static void
test_where(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    memset(&params, 0, sizeof params);

    /* draft A.3.6, "where" */
    params.where = ". > 7";
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13,11]}");

    params.where = ". > 20";
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params, NULL);

    params.where = "contains(email-address,'@example.com')";
    lp_assert_values(st, XPATH_MEMBERS, &params, XPATH_MEMBERS "/member-id", "alice bob eric joe lin");

    params.where = "posts/post[starts-with(timestamp,'2020')]";
    lp_assert_values(st, XPATH_MEMBERS, &params, XPATH_MEMBERS "/member-id", "alice bob eric joe");

    /* "where" referring to a node that does not exist in the schema never matches,
     * the result is empty (draft 3.1.1) */
    params.where = "xyz = 'alice'";
    lp_assert(st, XPATH_MEMBERS, 0, &params, NULL);
}

/* draft A.3.8.2, "sublist-limit" 1 of the whole datastore, also the result of the "members"
 * container target, which selects the same top-level data */
static const char EXP_DATASTORE_SUBLIST_LIMIT[] =
        "{\"example-social:members\":{\"member\":[{"
        /* "member" list, only the first of 6 entries kept */
        "\"@\":{\"ietf-list-pagination:remaining\":5},"
        "\"member-id\":\"alice\","
        "\"email-address\":\"alice@example.com\","
        "\"password\":\"$0$1543\","
        "\"avatar\":\"BASE64VALUE=\","
        "\"tagline\":\"Every day is a new day\","
        "\"privacy-settings\":{\"hide-network\":false,\"post-visibility\":\"public\"},"
        /* "following" leaf-list, only the first of 3 entries kept */
        "\"following\":[\"bob\"],"
        "\"@following\":[{\"ietf-list-pagination:remaining\":2}],"
        /* "post" list, only the first of 2 entries kept */
        "\"posts\":{\"post\":[{"
        "\"@\":{\"ietf-list-pagination:remaining\":1},"
        "\"timestamp\":\"2020-07-08T13:12:45Z\","
        "\"title\":\"My first post\","
        "\"body\":\"Hiya all!\"}]},"
        "\"favorites\":{"
        /* "uint8-numbers" leaf-list, only the first of 6 entries kept */
        "\"uint8-numbers\":[17],"
        "\"@uint8-numbers\":[{\"ietf-list-pagination:remaining\":5}],"
        /* "int8-numbers" leaf-list, only the first of 6 entries kept */
        "\"int8-numbers\":[-5],"
        "\"@int8-numbers\":[{\"ietf-list-pagination:remaining\":5}]}}]}}";

static void
test_sublist_limit(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;
    sr_data_t *data = NULL;
    struct ly_set *set = NULL;
    struct lyd_meta *meta;
    int ret;

    memset(&params, 0, sizeof params);

    /* draft A.3.8, "sublist-limit" */
    /* sublist-limit 1, xpath "/example-social:members/member[member-id='alice']" */
    params.sublist_limit = 1;
    ret = sr_listpagination_get_data(st->sess, XPATH_ALICE, 0, 0, 0, &params, &data);
    assert_int_equal(ret, SR_ERR_OK);
    assert_non_null(data);

    /* "following" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/following", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "bob");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "2");
    ly_set_free(set, NULL);
    set = NULL;

    /* "posts/post", get "timestamp" to check value*/
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/posts/post", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "1");
    ly_set_free(set, NULL);
    set = NULL;

    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/posts/post/timestamp", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "2020-07-08T13:12:45Z");
    ly_set_free(set, NULL);
    set = NULL;

    /* "uint8-numbers" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/favorites/uint8-numbers", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "17");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "5");
    ly_set_free(set, NULL);
    set = NULL;

    /* "int8-numbers" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/favorites/int8-numbers", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "-5");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "5");
    ly_set_free(set, NULL);
    set = NULL;

    sr_release_data(data);
    data = NULL;

    /* the target is a union of a member and its (leaf-)list entries, the set contains both
     * an ancestor and its descendants so the descendants are learned in the reverse document
     * order, while still linked, and only then their ancestor, which frees them */
    ret = sr_listpagination_get_data(st->sess, XPATH_ALICE " | " XPATH_ALICE_UINT8, 0, 0, 0, &params, &data);
    assert_int_equal(ret, SR_ERR_OK);
    assert_non_null(data);

    /* "following" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/following", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "bob");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "2");
    ly_set_free(set, NULL);
    set = NULL;

    /* "posts/post" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/posts/post", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "1");
    ly_set_free(set, NULL);
    set = NULL;

    /* "uint8-numbers", the entries of this (leaf-)list are the union targets freed when
     * limiting the "favorites" sibling runs */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/favorites/uint8-numbers", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "17");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "5");
    ly_set_free(set, NULL);
    set = NULL;

    /* "int8-numbers" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/favorites/int8-numbers", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 1);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "-5");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_non_null(meta);
    assert_string_equal(lyd_get_meta_value(meta), "5");
    ly_set_free(set, NULL);
    set = NULL;

    sr_release_data(data);
    data = NULL;

    /* the datastore root selects no data, as in sr_get_data(), so requesting it returns nothing */
    lp_assert(st, "/", 0, &params, NULL);

    /* draft A.3.8.2, "sublist-limit" of the whole datastore */
    /* the draft example returns "bob" as the only member, being the first one in the A.2 data
     * set, but the entries are ordered by their keys so "alice" is returned; the draft also
     * prints "remaining" 4 for the member list but there are 6 members in the data set so it is 5 */
    lp_assert(st, "/*", 0, &params, EXP_DATASTORE_SUBLIST_LIMIT);

    /* "sublist-limit" is the only parameter usable on a target that is not a "list" or
     * a "leaf-list", the "members" container target limits the same data as the whole datastore */
    lp_assert(st, "/example-social:members", 0, &params, EXP_DATASTORE_SUBLIST_LIMIT);

    /* "sublist-limit" greater than the number of the entries of every (leaf-)list is a no-op,
     * no "remaining" metadata are added */
    params.sublist_limit = 100;
    ret = sr_listpagination_get_data(st->sess, XPATH_ALICE, 0, 0, 0, &params, &data);
    assert_int_equal(ret, SR_ERR_OK);
    assert_non_null(data);

    /* "following" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/following", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 3);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "bob");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_null(meta);
    ly_set_free(set, NULL);
    set = NULL;

    /* "posts/post" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/posts/post", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 2);
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_null(meta);
    ly_set_free(set, NULL);
    set = NULL;

    /* "uint8-numbers" */
    ret = lyd_find_xpath(data->tree, XPATH_ALICE "/favorites/uint8-numbers", &set);
    assert_int_equal(ret, LY_SUCCESS);
    assert_int_equal(set->count, 6);
    assert_string_equal(lyd_get_value(set->dnodes[0]), "17");
    meta = lyd_find_meta(set->dnodes[0]->meta, NULL, "ietf-list-pagination:remaining");
    assert_null(meta);
    ly_set_free(set, NULL);
    set = NULL;

    sr_release_data(data);
    data = NULL;

    /* "sublist-limit" on a target selecting a single (leaf-)list entry is a no-op,
     * it has no descendant (leaf-)lists */
    params.sublist_limit = 1;
    lp_assert(st, XPATH_ALICE_UINT8 "[.='17']", 0, &params, "{\"example-social:uint8-numbers\":[17]}");
}

static void
test_combined_params(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    /* "where" and "limit" combined */
    memset(&params, 0, sizeof params);
    params.where = ". > 7";
    params.limit = 2;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[17,13],"
            "\"@example-social:uint8-numbers\":[{\"ietf-list-pagination:remaining\":1},null]}");

    /* "where" and "offset" combined */
    memset(&params, 0, sizeof params);
    params.where = ". > 7";
    params.offset = 1;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[13,11]}");

    /* "where", "offset" and "limit" combined */
    memset(&params, 0, sizeof params);
    params.where = ". > 7";
    params.offset = 1;
    params.limit = 1;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[13],"
            "\"@example-social:uint8-numbers\":[{\"ietf-list-pagination:remaining\":1}]}");

    /* "where" and "sublist-limit" combined */
    memset(&params, 0, sizeof params);
    params.where = "member-id = 'alice'";
    params.sublist_limit = 2;
    /* the "where" filters the members to "alice", whose sublists are then limited to 2 entries */
    lp_assert(st, XPATH_MEMBERS, 0, &params,
            "{\"example-social:member\":[{"
            "\"member-id\":\"alice\","
            "\"email-address\":\"alice@example.com\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"tagline\":\"Every day is a new day\","
            "\"privacy-settings\":{\"hide-network\":false,\"post-visibility\":\"public\"},"
            /* "following" leaf-list, only the first of 3 entries kept */
            "\"following\":[\"bob\",\"eric\"],"
            "\"@following\":[{\"ietf-list-pagination:remaining\":1},null],"
            /* "post" list, all 2 entries kept so not limited */
            "\"posts\":{\"post\":[{"
            "\"timestamp\":\"2020-07-08T13:12:45Z\","
            "\"title\":\"My first post\","
            "\"body\":\"Hiya all!\"},{"
            "\"timestamp\":\"2020-07-09T01:32:23Z\","
            "\"title\":\"Sleepy...\","
            "\"body\":\"Catch y'all tomorrow.\"}]},"
            "\"favorites\":{"
            /* "uint8-numbers" leaf-list, only the first of 6 entries kept */
            "\"uint8-numbers\":[17,13],"
            "\"@uint8-numbers\":[{\"ietf-list-pagination:remaining\":4},null],"
            /* "int8-numbers" leaf-list, only the first of 6 entries kept */
            "\"int8-numbers\":[-5,-3],"
            "\"@int8-numbers\":[{\"ietf-list-pagination:remaining\":4},null]}}]}");

    /* "offset" and "limit" combined */
    memset(&params, 0, sizeof params);
    params.offset = 1;
    params.limit = 2;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params,
            "{\"example-social:uint8-numbers\":[13,11],"
            "\"@example-social:uint8-numbers\":[{\"ietf-list-pagination:remaining\":3},null]}");

    /* "limit" and "sublist-limit" combined */
    memset(&params, 0, sizeof params);
    params.limit = 2;
    params.sublist_limit = 1;
    lp_assert(st, XPATH_MEMBERS, 0, &params,
            "{\"example-social:member\":[{"
            "\"@\":{\"ietf-list-pagination:remaining\":4},"
            "\"member-id\":\"alice\","
            "\"email-address\":\"alice@example.com\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"tagline\":\"Every day is a new day\","
            "\"privacy-settings\":{\"hide-network\":false,\"post-visibility\":\"public\"},"
            /* "following" leaf-list, only the first of 3 entries kept */
            "\"following\":[\"bob\"],"
            "\"@following\":[{\"ietf-list-pagination:remaining\":2}],"
            /* "post" list, only the first of 2 entries kept */
            "\"posts\":{\"post\":[{"
            "\"@\":{\"ietf-list-pagination:remaining\":1},"
            "\"timestamp\":\"2020-07-08T13:12:45Z\","
            "\"title\":\"My first post\","
            "\"body\":\"Hiya all!\"}]},"
            "\"favorites\":{"
            /* "uint8-numbers" leaf-list, only the first of 6 entries kept */
            "\"uint8-numbers\":[17],"
            "\"@uint8-numbers\":[{\"ietf-list-pagination:remaining\":5}],"
            /* "int8-numbers" leaf-list, only the first of 6 entries kept */
            "\"int8-numbers\":[-5],"
            "\"@int8-numbers\":[{\"ietf-list-pagination:remaining\":5}]}},{"
            "\"member-id\":\"bob\","
            "\"email-address\":\"bob@example.com\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"tagline\":\"Here and now, like never before.\","
            /* "post" list, only the first of 3 entries kept */
            "\"posts\":{\"post\":[{"
            "\"@\":{\"ietf-list-pagination:remaining\":2},"
            "\"timestamp\":\"2020-08-14T03:32:25Z\","
            "\"body\":\"Just got in.\"}]},"
            "\"favorites\":{"
            /* "decimal64-numbers" leaf-list, only the first of 2 entries kept */
            "\"decimal64-numbers\":[\"3.14159\"],"
            "\"@decimal64-numbers\":[{\"ietf-list-pagination:remaining\":1}]}}]}");

    /* "offset" and "sublist-limit" combined */
    memset(&params, 0, sizeof params);
    params.offset = 4;
    params.sublist_limit = 1;
    lp_assert(st, XPATH_MEMBERS, 0, &params,
            "{\"example-social:member\":[{"
            "\"member-id\":\"lin\","
            "\"email-address\":\"lin@example.com\","
            "\"password\":\"$0$1543\","
            "\"privacy-settings\":{\"hide-network\":true,\"post-visibility\":\"followers-only\"},"
            /* "following" leaf-list is system-ordered so its entries are sorted by value,
             * only the first of 3 entries kept */
            "\"following\":[\"alice\"],"
            "\"@following\":[{\"ietf-list-pagination:remaining\":2}]},{"
            "\"member-id\":\"åsa\","
            "\"email-address\":\"asa@users.example.net\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"privacy-settings\":{\"post-visibility\":\"unlisted\"},"
            /* "following" leaf-list, only the first of 2 entries kept */
            "\"following\":[\"alice\"],"
            "\"@following\":[{\"ietf-list-pagination:remaining\":1}]}]}");

    /* "where" matching no entries, other parameters still fine */
    memset(&params, 0, sizeof params);
    params.where = ". > 20";
    params.limit = 2;
    params.sublist_limit = 2;
    lp_assert(st, XPATH_ALICE_UINT8, 0, &params, NULL);

    /* draft A.3.9.1, all the supported parameters used at once; adapted because the draft
     * filters on the config-false "stats" data and uses the unsupported "sort-by" and
     * "direction", here "where" matches alice, bob, eric and joe, "offset" skips alice,
     * "limit" keeps 2 of the 3 remaining members and "sublist-limit" limits their sublists */
    memset(&params, 0, sizeof params);
    params.where = "posts/post[starts-with(timestamp,'2020')]";
    params.offset = 1;
    params.limit = 2;
    params.sublist_limit = 1;
    lp_assert(st, XPATH_MEMBERS, 0, &params,
            "{\"example-social:member\":[{"
            "\"@\":{\"ietf-list-pagination:remaining\":1},"
            "\"member-id\":\"bob\","
            "\"email-address\":\"bob@example.com\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"tagline\":\"Here and now, like never before.\","
            /* "post" list, only the first of 3 entries kept */
            "\"posts\":{\"post\":[{"
            "\"@\":{\"ietf-list-pagination:remaining\":2},"
            "\"timestamp\":\"2020-08-14T03:32:25Z\","
            "\"body\":\"Just got in.\"}]},"
            /* "decimal64-numbers" leaf-list, only the first of 2 entries kept */
            "\"favorites\":{\"decimal64-numbers\":[\"3.14159\"],"
            "\"@decimal64-numbers\":[{\"ietf-list-pagination:remaining\":1}]}},{"
            "\"member-id\":\"eric\","
            "\"email-address\":\"eric@example.com\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"tagline\":\"Go to bed with dreams; wake up with a purpose.\","
            /* "following" leaf-list, only 1 entry so not limited */
            "\"following\":[\"alice\"],"
            /* "post" list, only 1 entry so not limited */
            "\"posts\":{\"post\":[{"
            "\"timestamp\":\"2020-09-17T18:02:04Z\","
            "\"title\":\"Son, brother, husband, father\","
            "\"body\":\"What's your story?\"}]},"
            /* "bits" leaf-list, only the first of 3 entries kept */
            "\"favorites\":{\"bits\":[\"two\"],"
            "\"@bits\":[{\"ietf-list-pagination:remaining\":2}]}}]}");
}

static void
test_max_depth(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    /* "where" and "sublist-limit" combined with "max_depth", the data are paginated on the
     * full depth and only then trimmed so the metadata are generated on the untrimmed data */
    memset(&params, 0, sizeof params);
    params.where = "member-id = 'alice'";
    params.sublist_limit = 1;
    lp_assert(st, XPATH_MEMBERS, 2, &params,
            "{\"example-social:member\":[{"
            "\"member-id\":\"alice\","
            "\"email-address\":\"alice@example.com\","
            "\"password\":\"$0$1543\","
            "\"avatar\":\"BASE64VALUE=\","
            "\"tagline\":\"Every day is a new day\","
            /* "following" leaf-list, only the first of 3 entries kept, the emptied containers
             * ("privacy-settings", "posts", "favorites") are not printed at all */
            "\"following\":[\"bob\"],"
            "\"@following\":[{\"ietf-list-pagination:remaining\":2}]}]}");

    /* depth 1 keeps only the list keys */
    lp_assert(st, XPATH_MEMBERS, 1, &params,
            "{\"example-social:member\":[{\"member-id\":\"alice\"}]}");
}

static void
test_unsupported_params(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    /* "direction" set to "backwards" */
    memset(&params, 0, sizeof params);
    params.direction = SR_LP_BACKWARDS;
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 8, "The \"backwards\" direction is not supported.");

    /* "cursor" set */
    memset(&params, 0, sizeof params);
    params.cursor = "some_cursor";
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 8, "List pagination \"sort-by\", \"locale\", and \"cursor\""
            " parameters are not supported yet.");

    /* "sort_by" set */
    memset(&params, 0, sizeof params);
    params.sort_by = "member-id";
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 8, "List pagination \"sort-by\", \"locale\", and \"cursor\""
            " parameters are not supported yet.");

    /* "locale" set */
    memset(&params, 0, sizeof params);
    params.locale = "en";
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 8, "List pagination \"sort-by\", \"locale\", and \"cursor\""
            " parameters are not supported yet.");
}

static void
test_invalid_params(void **state)
{
    struct state *st = (struct state *)*state;
    sr_listpagination_params_t params;

    memset(&params, 0, sizeof params);
    params.limit = 1;

    /* "limit" on a union of the "member" list and the "uint8-numbers" leaf-list (2 target nodes) */
    lp_assert_error(st, XPATH_MEMBERS " | " XPATH_ALICE_UINT8, &params, 1,
            "can only be used on a single \"list\" or \"leaf-list\" target");

    /* "limit" on a non-list target (container) */
    lp_assert_error(st, "/example-social:members", &params, 1,
            "can only be used on a single \"list\" or \"leaf-list\" target");

    /* "where" expression with an XPath syntax error */
    memset(&params, 0, sizeof params);
    params.where = "member-id == 'alice'";
    lp_assert_error(st, XPATH_MEMBERS, &params, 1,
            "List pagination \"where\" expression \"member-id == 'alice'\" is invalid");

    /* "where" expression using an undefined prefix */
    memset(&params, 0, sizeof params);
    params.where = "nosuchprefix:member-id = 'alice'";
    lp_assert_error(st, XPATH_MEMBERS, &params, 1,
            "List pagination \"where\" expression \"nosuchprefix:member-id = 'alice'\" is invalid");

    /* offset 7 is out of bounds */
    memset(&params, 0, sizeof params);
    params.offset = 7;
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 1, "List pagination \"offset\" value (7) is greater than the number of the target entries (6) (offset-out-of-range)");

    /* "where" on a union of the "member" list and the "uint8-numbers" leaf-list (2 target nodes) */
    memset(&params, 0, sizeof params);
    params.where = "member-id = 'alice'";
    lp_assert_error(st, XPATH_MEMBERS " | " XPATH_ALICE_UINT8, &params, 1,
            "can only be used on a single \"list\" or \"leaf-list\" target");

    /* "offset" on a union of the "member" list and the "uint8-numbers" leaf-list (2 target nodes) */
    memset(&params, 0, sizeof params);
    params.offset = 1;
    lp_assert_error(st, XPATH_MEMBERS " | " XPATH_ALICE_UINT8, &params, 1,
            "can only be used on a single \"list\" or \"leaf-list\" target");

    /* "where" on a non-list target (container) */
    memset(&params, 0, sizeof params);
    params.where = "member-id = 'alice'";
    lp_assert_error(st, "/example-social:members", &params, 1,
            "can only be used on a single \"list\" or \"leaf-list\" target");

    /* "offset" out of bounds after "where" filtered the entries, 3 of the 6 entries match */
    memset(&params, 0, sizeof params);
    params.where = ". > 7";
    params.offset = 4;
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 1,
            "List pagination \"offset\" value (4) is greater than the number of the target entries (3) (offset-out-of-range)");

    /* "offset" on no entries left after "where" filtered them all out */
    memset(&params, 0, sizeof params);
    params.where = ". > 20";
    params.offset = 1;
    lp_assert_error(st, XPATH_ALICE_UINT8, &params, 1,
            "List pagination \"offset\" value (1) is greater than the number of the target entries (0) (offset-out-of-range)");

    /* "offset" on no data matching the target at all */
    memset(&params, 0, sizeof params);
    params.offset = 1;
    lp_assert_error(st, "/example-social:members/member[member-id='nobody']", &params, 1,
            "List pagination \"offset\" value (1) is greater than the number of the target entries (0) (offset-out-of-range)");
}

int
main(void)
{
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_limit),
        cmocka_unit_test(test_offset),
        cmocka_unit_test(test_direction),
        cmocka_unit_test(test_where),
        cmocka_unit_test(test_sublist_limit),
        cmocka_unit_test(test_combined_params),
        cmocka_unit_test(test_max_depth),
        cmocka_unit_test(test_unsupported_params),
        cmocka_unit_test(test_invalid_params),
    };

    setenv("CMOCKA_TEST_ABORT", "1", 1);
    test_init();
    return cmocka_run_group_tests(tests, setup, teardown);
}
