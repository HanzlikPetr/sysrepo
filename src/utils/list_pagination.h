/**
 * @file list_pagination.h
 * @author Petr Hanzlik <Petr.hanzlik@cesnet.cz>
 * @brief Sysrepo helpers for list pagination (ietf-netconf-list-pagination)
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

#ifndef SR_LIST_PAGINATION_H_
#define SR_LIST_PAGINATION_H_

#include <libyang/libyang.h>

#include "sysrepo.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Check list pagination parameters and the target of the query.
 *
 * "sort-by", "locale", and "cursor" parameters and "direction" set to "backwards" are not
 * supported and rejected with ::SR_ERR_UNSUPPORTED. If any other list-level parameter
 * ("where", "offset", or "limit") is used, @p xpath must select a single "list" or
 * "leaf-list" node. It must not be used on a union of nodes, a container, a case node,
 * a leaf, or the datastore root ("/"). Only "sublist-limit" may be used on any target.
 *
 * If "where" is used, its expression is compiled against the schema of the target.
 * Identifiers that do not exist in the schema are not an error, they only never match
 * (draft-ietf-netconf-list-pagination-15, 3.1.1).
 *
 * @param[in] ly_ctx Context to resolve @p xpath in.
 * @param[in] xpath XPath selecting the target nodes.
 * @param[in] params List pagination parameters, NULL for no pagination.
 * @return err_info, NULL on success.
 */
sr_error_info_t *sr_lp_validate_params(const struct ly_ctx *ly_ctx, const char *xpath,
        const sr_listpagination_params_t *params);

/**
 * @brief Apply list pagination parameters on data retrieved by ::sr_get_data.
 *
 * Only "where", "offset", "limit", and "sublist-limit" are applied, in this order (the
 * order of the parameters in the draft). "sort-by", "locale", "cursor", and "direction"
 * set to "backwards" are rejected by ::sr_lp_validate_params.
 *
 * The pagination parameters are evaluated on the full-depth entries and @p max_depth is
 * applied only afterwards, so that "where" can reference any descendants of the entries.
 * "where" is evaluated with the target entries as the context nodes, but only on the
 * retrieved data - references to nodes outside the selected subtrees never match.
 *
 * If "offset" is greater than the number of the target entries, an error with
 * "offset-out-of-range" in the message is returned, to be mapped to the NETCONF
 * error-app-tag. The same applies to a set "offset" when @p data is NULL (the query
 * matched no data).
 *
 * @param[in,out] data Data to apply the pagination on, may end up with an empty tree if all
 * the entries are filtered out.
 * @param[in] xpath XPath used to retrieve @p data, selects the target list/leaf-list entries.
 * @param[in] max_depth Maximum depth of the selected subtrees, 0 for unlimited.
 * @param[in] params List pagination parameters.
 * @return err_info, NULL on success.
 */
sr_error_info_t *sr_lp_apply_pagination(sr_data_t *data, const char *xpath, uint32_t max_depth,
        const sr_listpagination_params_t *params);
#ifdef __cplusplus
}
#endif

#endif /* SR_LIST_PAGINATION_H_ */
