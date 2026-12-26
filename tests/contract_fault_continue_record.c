/* A second record in the contract section: a fault-continue table of the
 * version before this runtime's, as an older Teapot would emit it. */
#include "fault_continue.h"

__attribute__((used, section("teapot_contract"), aligned(8)))
static const struct teapot_fc_record old_fault_continue_record = {
    .magic = TEAPOT_FC_MAGIC, .version = TEAPOT_FC_VERSION - 1, .kind = TEAPOT_FC_RECORD_KIND,
    .header_size = sizeof(struct teapot_fc_record),
};
