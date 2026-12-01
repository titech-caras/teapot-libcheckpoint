/* A separately compiled module with either the legacy or extended header. */
#undef TEST_CONTRACT_DENSITY
#ifdef TEST_SECOND_DENSITY
#define TEST_CONTRACT_DENSITY TEST_SECOND_DENSITY
#endif
#include "contract_module_record.c"
