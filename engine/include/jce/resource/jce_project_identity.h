/* Stable, authored product identity metadata; no host or storage ownership. */
#ifndef JCE_PROJECT_IDENTITY_H
#define JCE_PROJECT_IDENTITY_H

#include <jce/os/core/jce_defs.h>
#include <stddef.h>

JCE_EXTERN_C_BEGIN

#define JCE_PROJECT_IDENTITY_HEX_BYTES 32u
#define JCE_PROJECT_IDENTITY_CAPACITY 33u
#define JCE_PROJECT_IDENTITY_JSON_MAX_BYTES (1024u * 1024u)

/** Metadata admission result. No result creates or authorizes a store. */
typedef enum JceProjectIdentityStatus {
    JCE_PROJECT_IDENTITY_ABSENT = 0,
    JCE_PROJECT_IDENTITY_VALID = 1,
    JCE_PROJECT_IDENTITY_INVALID = 2,
    JCE_PROJECT_IDENTITY_CONFLICT = 3
} JceProjectIdentityStatus;

/** Read the optional root "project_id" from exactly json_size bytes.
 * A valid identity is exactly 32 lowercase hexadecimal bytes, not all zero.
 * JSON must be one strict object of 1..JSON_MAX_BYTES bytes. NULL/zero input,
 * raw or decoded NUL, malformed/trailing data, a wrong-typed/invalid identity,
 * multiple decoded-identical identity keys or allocation failure are INVALID.
 * One escaped spelling of the key follows ordinary JSON equivalence. An
 * otherwise valid object without this root key is ABSENT; nested keys and
 * unrelated project fields do not select an identity or get modified.
 *
 * out must hold at least CAPACITY bytes. VALID copies 32 bytes plus terminator;
 * every other result clears out[0] when out is non-NULL and capacity is nonzero.
 * A missing/short output is INVALID, never truncated. json_size never selects
 * strlen behavior. The caller owns both buffers; they may overlap. No input or
 * parsed-tree pointer is retained. Parsing uses the shared Core JSON parser
 * synchronization; this metadata owner adds no separate lock or global setup.
 * Caller buffers must remain valid and must not be concurrently modified. Any
 * allocator-hook or process-locale configuration must finish before JSON use
 * and remain fixed; shared mutable document trees are outside that protection.
 * The bound precedes parsing/allocation; callers own bounded file/PAK reads.
 * This does not validate a project, boot or Bundle carrier's other contract. */
JCE_API JceProjectIdentityStatus JCE_CALL jce_project_identity_parse_json(
    const char *json, size_t json_size, char *out, size_t capacity);

/** Compare two length-delimited identity declarations without allocating.
 * NULL/0 alone means an absent declaration. Any other pointer/length pair must
 * contain exactly 32 valid identity bytes; a terminator is not part of its size.
 * INVALID dominates absence. Two valid unequal identities return CONFLICT;
 * two equal identities return VALID. If either declaration is absent, return
 * ABSENT, including when the other is valid. ABSENT is neither agreement nor
 * permission to use the other declaration as a fallback. No pointers retained;
 * thread-safe with independently valid borrowed input lifetimes. */
JCE_API JceProjectIdentityStatus JCE_CALL jce_project_identity_compare(
    const char *first, size_t first_size,
    const char *second, size_t second_size);

JCE_EXTERN_C_END
#endif
