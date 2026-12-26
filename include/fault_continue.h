#pragma once

/* Fault-continue tables (rewrite-time option --fault-continue).
 *
 * A module that enables the option carries one table in teapot_fault_continue
 * and one small record in the teapot_contract section.  The record points at
 * the table, so the linker keeps the table even under --gc-sections.  Every
 * PC is stored relative to its own field and resolved at start-up, as with the
 * fault-site tables.
 *
 * Two sorted record arrays are emitted:
 *   site: one per transient load/store/RMW access.  It covers the access
 *         instruction itself (access_pc..after_pc) and carries the address
 *         computation, the destination registers and the label class.
 *   gen:  one per generated memory instruction in the pre-access
 *         instrumentation of a site (memlog old-value read, ASan/MTE check,
 *         policy shadow read, DIFT replay).  A fault there completes only
 *         that instruction: a load into one register reads 0, a write is
 *         dropped, and execution goes on through the rest of the
 *         instrumentation (which restores the registers it saved) to the
 *         access, which faults in turn if its address is bad.
 */
#define TEAPOT_FC_MAGIC 0x43465054u /* "TPFC" */
#define TEAPOT_FC_RECORD_KIND 3
#define TEAPOT_FC_VERSION 3 /* 3: a load's DIFT replay always follows it, so its label can wait for the replay. */
#define TEAPOT_FC_HEADER_SIZE 32
#define TEAPOT_FC_SITE_ENTRY_SIZE 32
#define TEAPOT_FC_GEN_ENTRY_SIZE 16

#define TEAPOT_FC_KIND_LOAD 1
#define TEAPOT_FC_KIND_STORE 2
#define TEAPOT_FC_KIND_RMW 3

#define TEAPOT_FC_CHECKED 0x01
#define TEAPOT_FC_WRITEBACK 0x02
#define TEAPOT_FC_DEST0_VECTOR 0x04
#define TEAPOT_FC_DEST1_VECTOR 0x08
#define TEAPOT_FC_ADDR0 0x10
#define TEAPOT_FC_ADDR1 0x20
#define TEAPOT_FC_INDEX_SXTW 0x40 /* AArch64: the index is a sign-extended W register */
#define TEAPOT_FC_INDEX_UXTW 0x80 /* AArch64: the index is a zero-extended W register */
#define TEAPOT_FC_DEST_NONE 0xff
#define TEAPOT_FC_INDEX_NONE 0xff
#define TEAPOT_FC_DEST_VECTOR 0x80

/* gen.flags: action (bits 0-7), destination DIFT id (8-15), width (16-23),
 * source DIFT id (24-31, TEAPOT_FC_GEN_TAG only). */
#define TEAPOT_FC_GEN_ZERO 1 /* a load into one register: it reads 0 */
#define TEAPOT_FC_GEN_SKIP 2 /* a write, or a load that 0 leaves unchanged */
#define TEAPOT_FC_GEN_TAG 3  /* AArch64 ldg: the destination takes the source's tag bits 59:56 */

#ifndef __ASSEMBLER__
#include <stdbool.h>
#include <stdint.h>
#include <signal.h>

struct teapot_fc_site {
    int32_t access_pc;  /* Relative to this field. */
    int32_t after_pc;   /* End of the whole instrumented site. */
    int32_t displacement;
    uint8_t kind, flags;
    uint8_t base, index, scale; /* Address computation; DIFT register ids. */
    uint8_t addr0, addr1;       /* Tag sources; 0xff = absent. */
    uint8_t dest0, dest1;       /* 0xff = none; high bit = vector. */
    uint8_t size;
    int16_t writeback;          /* With WRITEBACK, an index and scale 0, the index register is added instead. */
    uint32_t slot;              /* Scratchpad byte offset of the replay's captured address, or 0. */
    /* What of the destination the load writes.
     * x64: part 0 the register, 1 its low byte, 2 its low word, 3 ah/bh/ch/dh; extra 0x10 | cc for cmovcc.
     * AArch64 vectors: part more registers after dest0; extra 0 whole registers, or one lane:
     * 0x80 | log2(bytes) << 4 | index. */
    uint8_t part, extra;
};
_Static_assert(sizeof(struct teapot_fc_site) == TEAPOT_FC_SITE_ENTRY_SIZE, "fault-continue site entry");

struct teapot_fc_gen {
    int32_t begin_pc, end_pc; /* Relative to their own fields. */
    uint32_t site;            /* The access it instruments (diagnostics only). */
    uint32_t flags;           /* TEAPOT_FC_GEN_* action, destination, width. */
};
_Static_assert(sizeof(struct teapot_fc_gen) == TEAPOT_FC_GEN_ENTRY_SIZE, "fault-continue gen entry");

struct teapot_fc_table {
    uint32_t magic;
    uint16_t version, header_size;
    uint32_t site_entry_size, site_count;
    uint32_t gen_entry_size, gen_count;
    uint32_t flags;
    uint32_t reserved;
    struct teapot_fc_site sites[];
};
_Static_assert(sizeof(struct teapot_fc_table) == TEAPOT_FC_HEADER_SIZE, "fault-continue header");

/* Appended to teapot_contract, inside the section the keeper note retains. */
struct teapot_fc_record {
    uint32_t magic;
    uint16_t version, kind;
    uint32_t header_size;
    uint32_t count;
    uint32_t flags;
    uint32_t reserved;
    uint64_t table;
};
_Static_assert(sizeof(struct teapot_fc_record) == 32, "fault-continue record");

/* Called after the contract walk, before simulation.  Returns false (and
 * leaves the runtime inert) only when the build has no fault-continue code. */
bool teapot_fc_registry_initialize(const void *records_begin, const void *records_end);
/* Consume a synchronous fault at a table PC.  Returns true when the signal
 * handler must simply return with the ucontext ready to resume. */
bool teapot_fc_try(int sig, siginfo_t *info, void *ucontext);
/* TEAPOT_FC_COUNTS=1 prints continued load/store counts at exit. */
void teapot_fc_register_counts(void);
#endif
