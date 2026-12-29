#pragma once

#include <stddef.h>
#include "errors.h"
#include "vm_obj.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * JSON serialization and deserialization for VM objects (vm_obj.h / vm_obj_dyn.h).
 *
 *   vm_obj_to_json    serializes any VM object (scalar, string, array, or nested folder tree) into compact UTF-8 JSON.
 *   vm_obj_from_json  parses a UTF-8 JSON value into a newly allocated dynamic VM object tree (vm_obj_dyn_new /
 *                     vm_obj_dyn_adopt). The caller takes ownership of the returned root by linking it into a pointer
 *                     cell (`vm_obj_link_direct`) or freeing it with `vm_obj_dyn_release`.
 */

/**
 * @brief Serializes @p obj into compact NUL-terminated JSON in @p out (at most @p max_len bytes including NUL).
 *
 * Mapping:
 *   - Single scalar (U8/U32/I32/F/B): JSON number or true/false (non-finite float -> null).
 *   - Text (VM_OBJ_STR): JSON escaped string "..." up to payload_size or the first NUL byte.
 *   - Scalar array (count > 1, or made of a JSON array; non-STR): JSON array [v0,v1,...].
 *   - Pointer container (VM_OBJ_PTR):
 *       * Made of a JSON array: JSON array [val0,val1,...] (NULL slots as null; a single NULL slot is an empty array: []).
 *       * Else if any non-NULL child carries a name tag: JSON object {"tag":val,...} (NULL slots omitted).
 *       * Otherwise (untagged children): JSON array [val0,val1,...] (NULL slots as null).
 *       * All-NULL container: "{}".
 *
 * @param[in]  obj     Root VM object to serialize.
 * @param[out] out     Destination buffer (must have max_len >= 2).
 * @param[in]  max_len Capacity of @p out in bytes (including NUL terminator).
 * @param[out] out_len Optional: receives byte length written (excluding NUL).
 * @return err_h NULL on success, ERR_NULL_PTR / ERR_BAD_ARG / ERR_RANGE (buffer full) / ERR_VM_OBJ_OWNERSHIP (depth).
 */
MUST_USE err_h vm_obj_to_json(vm_obj_h obj, char* out, size_t max_len, size_t* out_len);

/**
 * @brief Parses a JSON UTF-8 document into a dynamic VM object tree.
 *
 * Mapping:
 *   - JSON object {...} -> dynamic VM_OBJ_PTR folder whose children carry their JSON key as their VM object name tag
 *                          (keys longer than VM_OBJ_NAME_MAX fail with ERR_VM_OBJ_NAME_TOO_LONG).
 *                          An empty object {} becomes a 1-slot NULL VM_OBJ_PTR.
 *   - JSON array [...]  -> compact VM_OBJ_I32 / VM_OBJ_F / VM_OBJ_B array when all elements are homogeneous scalars,
 *                          otherwise a dynamic VM_OBJ_PTR container of untagged children. The object is marked as a list
 *                          (vm_obj_head_t.f.list), so [5] stays an array and is not the value 5. An empty array [] becomes
 *                          a 1-slot NULL VM_OBJ_PTR, the same as [null].
 *   - JSON string "..." -> dynamic VM_OBJ_STR (NUL-terminated, unescaped UTF-8).
 *   - JSON number       -> dynamic VM_OBJ_I32 (exact int32 literal) or VM_OBJ_F (float / exponent / out of int32).
 *   - JSON boolean      -> dynamic VM_OBJ_B (1 or 0).
 *   - JSON null         -> NULL slot inside an object/array; rejected with ERR_BAD_ARG at top level.
 *
 * On any failure, all dynamically allocated nodes are released and *out is set to NULL.
 *
 * @param[out] out  Receives the newly allocated unowned root object handle (NULL on error).
 * @param[in]  json Pointer to JSON UTF-8 bytes (need not be NUL-terminated).
 * @param[in]  len  Byte length of @p json.
 * @return err_h NULL on success, or an error handle.
 */
MUST_USE err_h vm_obj_from_json(vm_obj_h* out, const char* json, size_t len);

#ifdef __cplusplus
}
#endif
