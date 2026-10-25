/* Stce's fixture: a component of another engine ABI (99), refused for it */
#include "nsc/nsc.h"
static const nsc_desc desc = {.magic = NSC_MAGIC, .abi = 99, .id = "abi99", .uid = "abi99", .name = "abi99", .max_voices = 10};
static const nsc_component comp = {.desc = &desc};
NSC_EXPORT const nsc_component* nsc_entry(void) { return &comp; }
