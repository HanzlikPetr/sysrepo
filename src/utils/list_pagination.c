/**
 * @file list_pagination.c
 * @author Petr Hanzlik <Petr.hanzlik@cesnet.cz>
 * @brief Implementation of list pagination functionality (ietf-list-pagination)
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

#include <inttypes.h>
#include <libyang/libyang.h>
#include <stdlib.h>

#include "common.h"
#include "list_pagination.h"
#include "log.h"
#include "ly_wrap.h"

sr_error_info_t *
sr_lp_validate_params(const struct ly_ctx *ly_ctx, const char *xpath, const sr_listpagination_params_t *params)
{
    sr_error_info_t *err_info = NULL;
    struct ly_set *atoms = NULL, *watoms = NULL, *set = NULL;

    if (!params) {
        /* no pagination */
        goto cleanup;
    }

    /* for now, "cursor" is not supported
    if (params->cursor && (params->where || params->sort_by || params->locale ||
            (params->direction == SR_LP_BACKWARDS) || params->offset)) {
        sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"cursor\" cannot be combined with"
                " \"where\", \"sort-by\", \"locale\", \"direction\", or \"offset\".");
        goto cleanup;
    }*/

    /* for now, "sort-by" and "locale" are not supported
    if (params->locale && !params->sort_by) {
        sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"locale\" requires \"sort-by\" to be set.");
        goto cleanup;
    }*/

    if (params->sort_by || params->locale || params->cursor) {
        /* not implemented yet */
        sr_errinfo_new(&err_info, SR_ERR_UNSUPPORTED, "List pagination \"sort-by\", \"locale\", and \"cursor\""
                " parameters are not supported yet.");
        goto cleanup;
    }

    if (params->direction == SR_LP_BACKWARDS) {
        sr_errinfo_new(&err_info, SR_ERR_UNSUPPORTED, "The \"backwards\" direction is not supported.");
        goto cleanup;
    }

    if (!params->where && !params->sort_by && !params->locale && (params->direction == SR_LP_FORWARDS) &&
            !params->offset && !params->limit && !params->cursor) {
        /* only "sublist-limit" may be used, which is allowed on any target */
        goto cleanup;
    }

    /* validate the xpath, the same way sr_get_data() does */
    if ((err_info = sr_lys_find_xpath_atoms(ly_ctx, xpath, LYS_FIND_NO_MATCH_ERROR, NULL, &atoms))) {
        goto cleanup;
    }

    /* find the schema nodes selected by the xpath */
    if ((err_info = sr_lys_find_xpath(ly_ctx, xpath, 0, NULL, &set))) {
        goto cleanup;
    }

    /* the target must be a single "list" or "leaf-list" */
    if ((set->count != 1) || !(set->snodes[0]->nodetype & (LYS_LIST | LYS_LEAFLIST))) {
        sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"where\", \"sort-by\", \"locale\","
                " \"direction\", \"offset\", \"limit\", and \"cursor\" parameters can only be used on a single"
                " \"list\" or \"leaf-list\" target, but XPath \"%s\" does not select one. Only \"sublist-limit\""
                " can be used on other targets.", xpath);
        goto cleanup;
    }

    if (params->where) {
        /* validate the expression, it is evaluated with the target entries as the context nodes;
         * identifiers not existing in the schema are not an error, they only never match (draft 3.1.1) */
        if (lys_find_xpath_atoms(NULL, set->snodes[0], params->where, 0, &watoms)) {
            sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"where\" expression \"%s\" is"
                    " invalid (%s).", params->where, ly_errmsg(ly_ctx));
            goto cleanup;
        }
    }

cleanup:
    ly_set_free(atoms, NULL);
    ly_set_free(watoms, NULL);
    ly_set_free(set, NULL);
    return err_info;
}

/**
 * @brief Apply the "where" parameter on the target list/leaf-list entries.
 *
 * The expression is evaluated with each target entry as the context node and
 * the entries for which it does not hold are removed.
 *
 * @param[in,out] tree Result data tree to filter.
 * @param[in] xpath XPath used to retrieve the data, selects the target entries.
 * @param[in] where "where" parameter XPath 1.0 boolean expression.
 * @return err_info, NULL on success.
 */
static sr_error_info_t *
sr_lp_apply_where(struct lyd_node **tree, const char *xpath, const char *where)
{
    sr_error_info_t *err_info = NULL;
    struct ly_set *set = NULL;
    struct lyd_node **removed = NULL;
    uint32_t removed_count = 0, i;
    ly_bool result;

    if (!where) {
        /* no filtering */
        goto cleanup;
    }

    if (!*tree) {
        /* no data */
        goto cleanup;
    }

    /* find the target entries */
    if ((err_info = sr_lyd_find_xpath(*tree, xpath, &set))) {
        goto cleanup;
    }

    if (set->count) {
        removed = calloc(set->count, sizeof *removed);
        SR_CHECK_MEM_GOTO(!removed, err_info, cleanup);
    }

    /* evaluate the expression for each entry, remember the ones not matching */
    for (i = 0; i < set->count; ++i) {
        if ((err_info = sr_lyd_eval_xpath(set->dnodes[i], where, &result))) {
            sr_errinfo_free(&err_info);
            sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"where\" expression \"%s\" is"
                    " invalid.", where);
            goto cleanup;
        }
        if (!result) {
            removed[removed_count++] = set->dnodes[i];
        }
    }

    /* unlink and free the filtered-out entries; they are all instances of a single target node,
     * hence siblings, so freeing an entry never frees another removed entry */
    for (i = 0; i < removed_count; ++i) {
        if (removed[i] == *tree) {
            *tree = (*tree)->next;
        }
        if ((err_info = sr_lyd_unlink_tree(removed[i]))) {
            goto cleanup;
        }
        lyd_free_tree(removed[i]);
    }

    if (removed_count && (removed_count == set->count) && *tree) {
        /* no target entries left, remove the whole tree, the same as if the xpath matched no data */
        lyd_free_all(*tree);
        *tree = NULL;
    }

cleanup:
    free(removed);
    ly_set_free(set, NULL);
    return err_info;
}

/**
 * @brief Skip the given number of target entries, used for the "offset" parameter.
 *
 * @param[in,out] tree Data tree to modify, is updated if the whole tree was removed.
 * @param[in] xpath XPath selecting the target list/leaf-list entries.
 * @param[in] offset Number of the target entries to skip.
 * @return err_info, NULL on success.
 */
static sr_error_info_t *
sr_lp_apply_offset(struct lyd_node **tree, const char *xpath, uint32_t offset)
{
    sr_error_info_t *err_info = NULL;
    struct ly_set *set = NULL;
    uint32_t i;

    if (!offset) {
        /* nothing to skip */
        return NULL;
    }

    if (!*tree) {
        /* no data, the offset is out of range */
        sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"offset\" value (%u) is greater than"
                " the number of the target entries (0) (offset-out-of-range).", offset);
        return err_info;
    }

    /* find the target entries */
    if ((err_info = sr_lyd_find_xpath(*tree, xpath, &set))) {
        goto cleanup;
    }

    if (offset > set->count) {
        sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"offset\" value (%u) is greater than"
                " the number of the target entries (%u) (offset-out-of-range).", offset, set->count);
        goto cleanup;
    }

    /* unlink and free the skipped entries; they are all instances of a single target node,
     * hence siblings, so freeing an entry never frees another entry */
    for (i = 0; i < offset; ++i) {
        if (set->dnodes[i] == *tree) {
            *tree = (*tree)->next;
        }
        if ((err_info = sr_lyd_unlink_tree(set->dnodes[i]))) {
            goto cleanup;
        }
        lyd_free_tree(set->dnodes[i]);
    }

    if ((offset == set->count) && *tree) {
        /* all the target entries were skipped, remove the whole tree, the same as if the xpath matched no data */
        lyd_free_all(*tree);
        *tree = NULL;
    }

cleanup:
    ly_set_free(set, NULL);
    return err_info;
}

/**
 * @brief Apply the "limit" parameter on data with the other pagination parameters already applied.
 *
 * @param[in,out] data Data to apply the "limit" on, may end up with fewer target entries.
 * @param[in] xpath XPath used to retrieve @p data, selects the target list/leaf-list entries.
 * @param[in] limit Maximum number of the target entries to keep.
 * @return err_info, NULL on success.
 */
static sr_error_info_t *
sr_lp_apply_limit(sr_data_t *data, const char *xpath, uint32_t limit)
{
    sr_error_info_t *err_info = NULL;
    struct ly_set *set = NULL;
    uint32_t i;
    char buf[11];
    const struct lys_module *mod;

    if (!limit || !data || !data->tree) {
        /* no limit or no data */
        return NULL;
    }

    /* find the target entries */
    if ((err_info = sr_lyd_find_xpath(data->tree, xpath, &set))) {
        goto cleanup;
    }

    if (set->count <= limit) {
        /* all the entries fit into the limit */
        goto cleanup;
    }

    mod = ly_ctx_get_module_implemented(LYD_CTX(data->tree), "ietf-list-pagination");
    if (!mod) {
        sr_errinfo_new(&err_info, SR_ERR_INTERNAL, "Module \"ietf-list-pagination\" is not implemented.");
        goto cleanup;
    }

    /* the annotations describe the result set as a whole, so attach the metadata
     * on the first entry of the target entries
     */
    snprintf(buf, sizeof buf, "%" PRIu32, set->count - limit);
    if ((err_info = sr_lyd_new_meta(set->dnodes[0], mod, "remaining", buf))) {
        goto cleanup;
    }

    /* unlink and free the entries beyond the limit; they are all instances of a single target node,
     * hence siblings, so freeing an entry never frees another entry; the first top-level node cannot
     * be removed because the first target entry is always kept */
    for (i = limit; i < set->count; ++i) {
        if ((err_info = sr_lyd_unlink_tree(set->dnodes[i]))) {
            goto cleanup;
        }
        lyd_free_tree(set->dnodes[i]);
    }

cleanup:
    ly_set_free(set, NULL);
    return err_info;
}

/**
 * @brief Limit the number of the entries of the descendant lists and leaf-lists.
 *
 * The siblings always consist of consecutive runs of nodes with the same schema. Each run
 * that is a list or a leaf-list is truncated to @p sublist_limit entries, then the subtrees
 * of the remaining entries are limited recursively. Every truncated (leaf-)list is annotated
 * with the "remaining" metadata on its first entry, which is always kept.
 *
 * @param[in,out] siblings Siblings to limit the subtrees of.
 * @param[in] mod Module to use for the "remaining" metadata.
 * @param[in] sublist_limit Maximum number of the entries of each (leaf-)list.
 * @return err_info, NULL on success.
 */
static sr_error_info_t *
sr_lp_limit_sublists(struct lyd_node *siblings, const struct lys_module *mod, uint32_t sublist_limit)
{
    sr_error_info_t *err_info = NULL;
    const struct lysc_node *schema;
    struct lyd_node *next, *removed;
    uint32_t i, run_count;
    char buf[11];

    while (siblings) {
        /* address one run of the siblings with the same schema */
        schema = siblings->schema;

        if (schema->nodetype & (LYS_LIST | LYS_LEAFLIST)) {
            /* count the entries of this (leaf-)list */
            run_count = 0;
            for (next = siblings; next && (next->schema == schema); next = next->next) {
                ++run_count;
            }

            if (run_count > sublist_limit) {
                /* annotate the (leaf-)list with the number of the entries beyond the limit,
                 * the collection itself cannot be annotated so the first entry, which is
                 * always kept, is used */
                snprintf(buf, sizeof buf, "%" PRIu32, run_count - sublist_limit);
                if ((err_info = sr_lyd_new_meta(siblings, mod, "remaining", buf))) {
                    goto cleanup;
                }

                /* remove the entries of this (leaf-)list beyond the limit */
                next = siblings;
                for (i = 0; i < sublist_limit; ++i) {
                    next = next->next;
                }
                while (next && (next->schema == schema)) {
                    removed = next;
                    next = next->next;
                    if ((err_info = sr_lyd_unlink_tree(removed))) {
                        goto cleanup;
                    }
                    lyd_free_tree(removed);
                }
            }
        }

        /* limit the subtrees of all the remaining entries of the run */
        for (next = siblings; next && (next->schema == schema); next = next->next) {
            if ((err_info = sr_lp_limit_sublists(lyd_child(next), mod, sublist_limit))) {
                goto cleanup;
            }
        }

        /* skip the whole run */
        while (siblings && (siblings->schema == schema)) {
            siblings = siblings->next;
        }
    }

cleanup:
    return err_info;
}

/**
 * @brief Apply the "sublist-limit" parameter, limiting the entries of all the descendant
 * lists and leaf-lists of the target nodes.
 *
 * @param[in,out] tree Data tree to modify.
 * @param[in] xpath XPath selecting the target nodes.
 * @param[in] sublist_limit Maximum number of the entries of each descendant (leaf-)list.
 * @return err_info, NULL on success.
 */
static sr_error_info_t *
sr_lp_apply_sublist_limit(struct lyd_node *tree, const char *xpath, uint32_t sublist_limit)
{
    sr_error_info_t *err_info = NULL;
    const struct lys_module *mod;
    struct ly_set *set = NULL;
    uint32_t i;

    if (!tree) {
        /* no data */
        return NULL;
    }

    mod = ly_ctx_get_module_implemented(LYD_CTX(tree), "ietf-list-pagination");
    if (!mod) {
        sr_errinfo_new(&err_info, SR_ERR_INTERNAL, "Module \"ietf-list-pagination\" is not implemented.");
        return err_info;
    }

    /* find the target nodes */
    if ((err_info = sr_lyd_find_xpath(tree, xpath, &set))) {
        goto cleanup;
    }

    /* limit the descendant (leaf-)lists of each target node, the target (leaf-)list entries
     * themselves are not limited; iterate in the reverse document order because the target
     * nodes can be nested (a union XPath selecting a node and its descendants) and limiting
     * an ancestor frees its descendants, which need to be processed first, while linked */
    for (i = set->count; i > 0; --i) {
        if ((err_info = sr_lp_limit_sublists(lyd_child(set->dnodes[i - 1]), mod, sublist_limit))) {
            goto cleanup;
        }
    }

cleanup:
    ly_set_free(set, NULL);
    return err_info;
}

sr_error_info_t *
sr_lp_apply_pagination(sr_data_t *data, const char *xpath, uint32_t max_depth,
        const sr_listpagination_params_t *params)
{
    sr_error_info_t *err_info = NULL;
    struct ly_set *set = NULL;
    uint32_t i;

    if (!params) {
        /* no pagination */
        return NULL;
    }

    if (!data) {
        if (params->offset) {
            /* no data at all, the offset is out of range */
            sr_errinfo_new(&err_info, SR_ERR_INVAL_ARG, "List pagination \"offset\" value (%u) is greater than"
                    " the number of the target entries (0) (offset-out-of-range).", params->offset);
        }
        return err_info;
    }

    /* "where" */
    if ((err_info = sr_lp_apply_where(&data->tree, xpath, params->where))) {
        goto cleanup;
    }

    /* "sort-by" and "locale" are not supported (rejected in sr_lp_validate_params()) */

    /* "direction" - backwards is not supported */

    /* "offset" */
    if (params->offset) {
        if ((err_info = sr_lp_apply_offset(&data->tree, xpath, params->offset))) {
            goto cleanup;
        }
    }

    /* "limit" */
    if (params->limit) {
        if ((err_info = sr_lp_apply_limit(data, xpath, params->limit))) {
            goto cleanup;
        }
    }

    /* "sublist-limit" */
    if (params->sublist_limit) {
        if ((err_info = sr_lp_apply_sublist_limit(data->tree, xpath, params->sublist_limit))) {
            goto cleanup;
        }
    }

    /* max_depth */
    if (data->tree && max_depth) {
        /* the data were retrieved with unlimited depth for pagination, trim them to the depth
         * requested, last so that the entries can be filtered and counted (in the future)
         * on the full data */
        if ((err_info = sr_lyd_find_xpath(data->tree, xpath, &set))) {
            goto cleanup;
        }
        for (i = 0; i < set->count; ++i) {
            sr_lyd_trim_depth(set->dnodes[i], max_depth);
        }
    }

cleanup:
    ly_set_free(set, NULL);
    return err_info;
}
