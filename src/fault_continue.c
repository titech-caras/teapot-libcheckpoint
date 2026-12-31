/* Fault-continue: complete a faulting transient load as if memory held 0 and
 * resume, or drop a faulting transient store. Everything outside a table site
 * rolls back. */
#define _GNU_SOURCE
#include "fault_continue.h"

#include "checkpoint.h"
#include "runtime_contract.h"
#include "shadow_mapping.h"

extern memory_history_t *memory_history_top;

#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <ucontext.h>

#if defined(__aarch64__)
#include <asm/sigcontext.h>
#elif defined(__x86_64__)
#include <string.h>
#include <sys/mman.h>
#endif

#ifndef LIBCHECKPOINT_PROTECTED_SECTION
#define LIBCHECKPOINT_PROTECTED_SECTION
#endif
#ifndef LIBCHECKPOINT_ASSERT_PROTECTED
#define LIBCHECKPOINT_ASSERT_PROTECTED(object)
#endif

#define FC_MODULE_LIMIT 256
#define FC_TABLE_FLAG_SECRET_INDIRECT 0x1

struct fc_module {
    const struct teapot_fc_table *table;
    uintptr_t base;
    uint32_t flags;
#if defined(__x86_64__)
    struct fc_operands *operands; /* The copies' memory operands. */
    struct fc_copy *copies;       /* One for each site; made when the site first faults. */
#endif
};

static struct fc_module fc_modules[FC_MODULE_LIMIT] LIBCHECKPOINT_PROTECTED_SECTION;
static size_t fc_module_count LIBCHECKPOINT_PROTECTED_SECTION;
static size_t fc_site_total LIBCHECKPOINT_PROTECTED_SECTION;
/* A dropped store's DIFT replay still writes the store's label through the
 * store's captured address.  Pointing that capture at this dummy (XOR-ed, so
 * that its shadow is the dummy) drops the label with the value.
 * The replay logs and the rollback restores its write as usual. */
static uint8_t fc_dummy_shadow[128] LIBCHECKPOINT_PROTECTED_SECTION_ALIGNED(128);
LIBCHECKPOINT_ASSERT_PROTECTED(fc_dummy_shadow);
/* A continued load's replay reads its memory label through the load's
 * captured address; pointed here, it reads 0 (the rule: the ordinary load
 * label with memory label 0), and an unmapped or non-canonical shadow of the
 * faulting address is never read.  Nothing writes it. */
static const uint8_t fc_zero_shadow[128] __attribute__((aligned(128)));

/* Point the replay's capture of this site's address at a dummy label area. */
static void fc_redirect_slot(const struct teapot_fc_site *site, const void *dummy) {
    if (site->slot && site->slot <= SCRATCHPAD_SIZE - sizeof(uintptr_t))
        *(uintptr_t *)(scratchpad + site->slot) = (uintptr_t)dummy ^ (uintptr_t)DIFT_XOR_MASK;
}
uint64_t teapot_fc_continued_loads LIBCHECKPOINT_PROTECTED_SECTION;
uint64_t teapot_fc_continued_stores LIBCHECKPOINT_PROTECTED_SECTION;
static uint64_t fc_continued_gens LIBCHECKPOINT_PROTECTED_SECTION;
static uint64_t fc_uncopied LIBCHECKPOINT_PROTECTED_SECTION; /* x64: paths ended at a site without its copy. */
LIBCHECKPOINT_ASSERT_PROTECTED(fc_modules);
LIBCHECKPOINT_ASSERT_PROTECTED(fc_module_count);
LIBCHECKPOINT_ASSERT_PROTECTED(fc_site_total);
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_fc_continued_loads);
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_fc_continued_stores);
LIBCHECKPOINT_ASSERT_PROTECTED(fc_continued_gens);
LIBCHECKPOINT_ASSERT_PROTECTED(fc_uncopied);

#if defined(__x86_64__)
static const int fc_gregs[16] = {
    REG_RAX, REG_RBX, REG_RCX, REG_RDX, REG_RSI, REG_RDI, REG_RSP, REG_RBP,
    REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
};
#elif defined(__aarch64__)
static uintptr_t *fc_fpsimd_register(ucontext_t *uc, unsigned number) {
    struct _aarch64_ctx *head = (struct _aarch64_ctx *)uc->uc_mcontext.__reserved;
    size_t left = sizeof(uc->uc_mcontext.__reserved);
    while (left >= sizeof(*head)) {
        if (head->magic == FPSIMD_MAGIC && head->size >= sizeof(struct fpsimd_context))
            return (uintptr_t *)&((struct fpsimd_context *)head)->vregs[number & 31];
        if (head->magic == 0 || head->size < sizeof(*head) || head->size > left)
            break;
        left -= head->size;
        head = (struct _aarch64_ctx *)((char *)head + head->size);
    }
    return NULL;
}
#endif

/* A self-relative int32 field at table+offset resolves to base+offset+value. */
static uintptr_t fc_at(uintptr_t base, size_t offset) {
    const int32_t value = *(const int32_t *)(base + offset);
    return base + offset + (intptr_t)value;
}

static size_t fc_site_offset(const struct teapot_fc_table *table, size_t index) {
    (void)table;
    return TEAPOT_FC_HEADER_SIZE + index * TEAPOT_FC_SITE_ENTRY_SIZE;
}

static size_t fc_gen_offset(const struct teapot_fc_table *table, size_t index) {
    return TEAPOT_FC_HEADER_SIZE + (size_t)table->site_count * TEAPOT_FC_SITE_ENTRY_SIZE +
           index * TEAPOT_FC_GEN_ENTRY_SIZE;
}

static bool fc_table_valid(const struct teapot_fc_table *table) {
    if (table->magic != TEAPOT_FC_MAGIC || table->version != TEAPOT_FC_VERSION ||
        table->header_size != TEAPOT_FC_HEADER_SIZE ||
        table->site_entry_size != TEAPOT_FC_SITE_ENTRY_SIZE ||
        table->gen_entry_size != TEAPOT_FC_GEN_ENTRY_SIZE)
        return false;
    if (table->site_count > 0x1000000u || table->gen_count > 0x4000000u)
        return false;
    return true;
}

#if defined(__x86_64__)
/* An x64 instruction may calculate with its memory operand, set the flags or
 * load only a part of a vector register.  Such a load, and every
 * read-modify-write, is executed by the CPU itself after a fault: as a copy
 * whose operand is 64 bytes of zeros.  Result and flags are then those of the
 * instruction with memory that holds 0. */
struct fc_operands {
    uint8_t zeros[64];   /* Loads read these; nothing writes them. */
    uint8_t scratch[64]; /* Read-modify-writes; zeroed before each use. */
};
enum fc_form { FC_UNKNOWN, FC_PLAIN, FC_COPIED, FC_REFUSED };
#define FC_COPY_LENGTH 14
struct fc_copy {
    uint8_t code[FC_COPY_LENGTH + 14]; /* The instruction, then jmp *0(%rip) and its target. */
    uint32_t form;                     /* enum fc_form */
};
_Static_assert(sizeof(struct fc_copy) == 32, "fault-continue copy");

/* Loads whose whole effect is their record's destination: mov, movzx, movsx,
 * movsxd and cmovcc into a general register. */
static bool fc_plain_load(unsigned map, uint8_t opcode) {
    if (map == 0)
        return opcode == 0x8a || opcode == 0x8b || opcode == 0x63;
    return map == 1 && ((opcode & 0xf6) == 0xb6 || (opcode & 0xf0) == 0x40);
}

/* Whether the one-byte opcode is followed by a ModRM byte. */
static bool fc_has_modrm(uint8_t opcode) {
    return opcode < 0x40 ? (opcode & 7) < 4 :
        opcode == 0x63 || opcode == 0x69 || opcode == 0x6b || (opcode & 0xf0) == 0x80 ||
        (opcode & 0xfe) == 0xc0 || (opcode & 0xfe) == 0xc6 || (opcode & 0xfc) == 0xd0 ||
        (opcode & 0xf8) == 0xd8 || (opcode & 0xf6) == 0xf6;
}

/* Copy the instruction with `operand` as its RIP-relative memory operand and a
 * jump behind the original.  Refused: no ModRM operand, a gather, or a bit
 * string (the register of `bt %rax, (%rdi)` moves the address). */
static enum fc_form fc_make_copy(uint8_t *out, const uint8_t *in, size_t length, const void *operand) {
    const uint8_t *const limit = out + FC_COPY_LENGTH;
    const uint8_t *const end = in + length;
    unsigned map = 0;
    bool vex = false;
    if (length == 0 || length > 15)
        return FC_REFUSED;
    /* Prefixes; the segment and address-size ones belong to the replaced operand. */
    for (; in < end; in++) {
        if (*in == 0x66 || *in == 0xf0 || *in == 0xf2 || *in == 0xf3)
            *out++ = *in;
        else if ((*in & 0xe7) != 0x26 && *in != 0x64 && *in != 0x65 && *in != 0x67)
            break;
    }
    /* From here on at most 4 + 1 + 1 + 4 bytes before the immediate. */
    if (end - in < 2 || limit - out < 10)
        return FC_REFUSED;
    if ((*in & 0xf0) == 0x40)
        *out++ = *in++;
    size_t head = 0;
    if (*in == 0xc5 || *in == 0xc4 || *in == 0x62) {
        vex = true;
        map = *in == 0xc5 ? 1 : in[1] & (*in == 0xc4 ? 31 : 7);
        head = *in == 0xc5 ? 2 : *in == 0xc4 ? 3 : 4;
    } else if (*in == 0x0f) {
        map = in[1] == 0x38 ? 2 : in[1] == 0x3a ? 3 : 1;
        head = map == 1 ? 1 : 2;
    }
    if ((size_t)(end - in) < head + 2)
        return FC_REFUSED;
    memcpy(out, in, head + 1);
    out += head;
    in += head;
    const uint8_t opcode = *in++, modrm = *in++;
    out++;
    if (!vex && fc_plain_load(map, opcode))
        return FC_PLAIN;
    if (modrm >> 6 == 3 || (map == 0 && !fc_has_modrm(opcode)) ||
        (!vex && map == 1 && (opcode & 0xe7) == 0xa3) || (vex && map == 2 && (opcode & 0xfc) == 0x90))
        return FC_REFUSED;
    unsigned displacement = modrm >> 6 == 1 ? 1 : modrm >> 6 == 2 ? 4 : 0;
    uint8_t base = modrm & 7;
    if (base == 4) {
        if (in == end)
            return FC_REFUSED;
        base = *in++ & 7;
    }
    if (modrm >> 6 == 0 && base == 5)
        displacement = 4;
    if (end - in < (ptrdiff_t)displacement)
        return FC_REFUSED;
    in += displacement;
    const size_t immediate = (size_t)(end - in);
    if (limit - out < (ptrdiff_t)(5 + immediate))
        return FC_REFUSED;
    *out++ = (modrm & 0x38) | 5;
    const int32_t distance = (int32_t)((uintptr_t)operand - (uintptr_t)(out + 4 + immediate));
    memcpy(out, &distance, 4);
    memcpy(out + 4, in, immediate);
    out += 4 + immediate;
    static const uint8_t jump[6] = { 0xff, 0x25, 0, 0, 0, 0 };
    memcpy(out, jump, sizeof(jump));
    const uint64_t after = (uintptr_t)end;
    memcpy(out + sizeof(jump), &after, sizeof(after));
    return FC_COPIED;
}

/* Reserve a page of operands and the room for the copies.  Its pages take
 * memory only where a copy is made.  The room is executable from the start, so
 * a system that does not allow this stops the program here. */
static void fc_reserve_copies(struct fc_module *mod) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t room = (mod->table->site_count * sizeof(struct fc_copy) + page - 1) / page * page;
    if (room == 0)
        return;
    uint8_t *memory = mmap(NULL, page + room, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (memory == MAP_FAILED || mprotect(memory + page, room, PROT_READ | PROT_EXEC) != 0) {
        static const char message[] = "libcheckpoint: fault-continue needs executable memory, which this system refuses\n";
        (void)!write(STDERR_FILENO, message, sizeof(message) - 1);
        abort();
    }
    mod->operands = (void *)memory;
    mod->copies = (void *)(memory + page);
}

/* The site's copy, made now if this is its first fault: its page is writable
 * for that moment, and not executable.  A form that cannot be copied is refused. */
static const struct fc_copy *fc_site_copy(const struct fc_module *mod, const struct teapot_fc_site *site) {
    struct fc_copy *copy = &mod->copies[site - mod->table->sites];
    if (copy->form != FC_UNKNOWN)
        return copy;
    const size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
    void *page = (void *)((uintptr_t)copy & ~(uintptr_t)(page_size - 1));
    const size_t offset = (size_t)((const char *)site - (const char *)mod->base);
    const uintptr_t access = fc_at(mod->base, offset), after = fc_at(mod->base, offset + 4);
    if (mprotect(page, page_size, PROT_READ | PROT_WRITE) != 0)
        return NULL;
    copy->form = site->size > sizeof(mod->operands->zeros) ? FC_REFUSED :
        fc_make_copy(copy->code, (const uint8_t *)access, after - access,
                     site->kind == TEAPOT_FC_KIND_RMW ? mod->operands->scratch : mod->operands->zeros);
    return mprotect(page, page_size, PROT_READ | PROT_EXEC) == 0 ? copy : NULL;
}
#endif

bool teapot_fc_registry_initialize(const void *records_begin, const void *records_end) {
    if (fc_module_count)
        return true;
    const char *p = records_begin;
    while (p < (const char *)records_end) {
        if (*(const uint64_t *)p == 0) {
            p += sizeof(uint64_t);
            continue;
        }
        const struct libcheckpoint_contract_record *record = (const void *)p;
        if (record->magic == TEAPOT_FC_MAGIC) {
            const struct teapot_fc_record *fc = (const void *)p;
            if (fc->version != TEAPOT_FC_VERSION || fc->kind != TEAPOT_FC_RECORD_KIND)
                return false;
            if (fc_module_count == FC_MODULE_LIMIT)
                return false;
            const struct teapot_fc_table *table = (const void *)(uintptr_t)fc->table;
            if (table == NULL || !fc_table_valid(table))
                return false;
            fc_modules[fc_module_count].table = table;
            fc_modules[fc_module_count].base = (uintptr_t)table;
            fc_modules[fc_module_count].flags = table->flags;
#if defined(__x86_64__)
            fc_reserve_copies(&fc_modules[fc_module_count]);
#endif
            fc_site_total += table->site_count;
            fc_module_count++;
            p += sizeof(*fc);
            continue;
        }
        if (record->header_size < sizeof(*record))
            return false;
        size_t size = ((size_t)record->header_size + record->json_size + 7) & ~(size_t)7;
        if (size < sizeof(uint64_t))
            return false;
        p += size;
    }
    return true;
}

static bool fc_find_gen(uintptr_t pc, const struct teapot_fc_gen **out, struct fc_module **module) {
    for (size_t m = 0; m < fc_module_count; m++) {
        struct fc_module *mod = &fc_modules[m];
        const struct teapot_fc_table *t = mod->table;
        if (!t->gen_count)
            continue;
        size_t low = 0, high = t->gen_count;
        while (low < high) {
            size_t mid = low + (high - low) / 2;
            if (fc_at(mod->base, fc_gen_offset(t, mid)) <= pc) low = mid + 1; else high = mid;
        }
        if (low) {
            size_t index = low - 1;
            const size_t offset = fc_gen_offset(t, index);
            const uintptr_t begin = fc_at(mod->base, offset);
            const uintptr_t end = fc_at(mod->base, offset + 4);
            if (pc >= begin && pc < end) {
                *out = (const struct teapot_fc_gen *)(mod->base + offset);
                *module = mod;
                return true;
            }
        }
    }
    return false;
}

static const struct teapot_fc_site *fc_find_site(uintptr_t pc, struct fc_module **module) {
    for (size_t m = 0; m < fc_module_count; m++) {
        struct fc_module *mod = &fc_modules[m];
        const struct teapot_fc_table *t = mod->table;
        if (!t->site_count)
            continue;
        size_t low = 0, high = t->site_count;
        while (low < high) {
            size_t mid = low + (high - low) / 2;
            if (fc_at(mod->base, fc_site_offset(t, mid)) <= pc) low = mid + 1; else high = mid;
        }
        if (low) {
            size_t index = low - 1;
            const size_t offset = fc_site_offset(t, index);
            const uintptr_t access = fc_at(mod->base, offset);
            const uintptr_t after = fc_at(mod->base, offset + 4);
            if (pc >= access && pc < after) {
                *module = mod;
                return (const struct teapot_fc_site *)(mod->base + offset);
            }
        }
    }
    return NULL;
}

static uintptr_t *fc_gpr(ucontext_t *uc, unsigned id) {
#if defined(__x86_64__)
    if (id >= 16)
        return NULL;
    return (uintptr_t *)&uc->uc_mcontext.gregs[fc_gregs[id]];
#elif defined(__aarch64__)
    if (id < 31)
        return (uintptr_t *)&uc->uc_mcontext.regs[id];
    if (id == 31)
        return (uintptr_t *)&uc->uc_mcontext.sp;
    return NULL;
#elif defined(__riscv) && __riscv_xlen == 64
    if (id == 0 || id > 31)
        return NULL;
    return (uintptr_t *)&uc->uc_mcontext.__gregs[id];
#else
    (void)uc; (void)id;
    return NULL;
#endif
}

static void fc_zero_destination(ucontext_t *uc, const struct teapot_fc_site *site, uint8_t dest, bool vector) {
    if (dest == TEAPOT_FC_DEST_NONE)
        return;
    if (vector) {
#if defined(__aarch64__)
        const unsigned size = site->extra ? 1u << (site->extra >> 4 & 7) : 16;
        for (unsigned more = 0; more <= site->part; more++) {
            uintptr_t *reg = fc_fpsimd_register(uc, dest + more);
            if (reg != NULL)
                for (unsigned byte = 0; byte < size; byte++)
                    ((volatile uint8_t *)reg)[(site->extra & 15) * size + byte] = 0;
        }
#else
        (void)uc;
#endif
        return;
    }
    uintptr_t *reg = fc_gpr(uc, dest);
#if defined(__x86_64__)
    static const uintptr_t kept[4] = { 0, ~(uintptr_t)0xff, ~(uintptr_t)0xffff, ~(uintptr_t)0xff00 };
    if (reg != NULL)
        *reg &= kept[site->part & 3];
#else
    (void)site;
    if (reg != NULL)
        *reg = 0;
#endif
}

#if defined(__x86_64__)
/* Whether the condition of a cmovcc holds in the interrupted flags. */
static bool fc_condition(const ucontext_t *uc, unsigned cc) {
    const unsigned long flags = (unsigned long)uc->uc_mcontext.gregs[REG_EFL];
    const bool carry = flags & 1, parity = flags >> 2 & 1, zero = flags >> 6 & 1;
    const bool less = (flags >> 7 & 1) != (flags >> 11 & 1);
    const bool holds[8] = { flags >> 11 & 1, carry, zero, carry || zero, flags >> 7 & 1, parity, less, zero || less };
    return holds[cc >> 1 & 7] != (cc & 1);
}
#endif

static void fc_write_back(ucontext_t *uc, const struct teapot_fc_site *site) {
    uintptr_t *base = site->flags & TEAPOT_FC_WRITEBACK ? fc_gpr(uc, site->base) : NULL;
    if (base == NULL)
        return;
    const uintptr_t *added = site->index != TEAPOT_FC_INDEX_NONE ? fc_gpr(uc, site->index) : NULL;
    *base += added != NULL ? *added : (uintptr_t)(intptr_t)site->writeback;
}

static unsigned fc_tag_id(uint8_t dest, bool vector) {
    if (dest == TEAPOT_FC_DEST_NONE)
        return DIFT_REG_TAGS_SIZE;
#if defined(__x86_64__)
    return vector ? 16u + (dest & 15u) : dest;
#else
    return vector ? DIFT_REG_TAGS_SIZE : dest;
#endif
}

static void fc_write_tag(uint8_t dest, bool vector, dift_tag_t tag) {
    const unsigned id = fc_tag_id(dest, vector);
    if (id < DIFT_REG_TAGS_SIZE)
        dift_reg_tags[id] |= tag;
}

static void fc_queue_tag(uint8_t dest, bool vector, dift_tag_t tag) {
    const unsigned id = fc_tag_id(dest, vector);
    if (id < DIFT_REG_TAGS_SIZE) {
        dift_reg_queued_tags[id] |= tag;
        dift_reg_queue_pending[0] = 1;
    }
}

/* Only inside a registered software-DIFT shadow mapping can the replay's
 * label write have completed.  Elsewhere it faulted and was skipped (its log
 * entry is written first), or the address is not provably writable here: the
 * entry is left to the rollback, which skips a faulting write-back. */
static bool fc_dift_shadow_writable(uintptr_t address, size_t width) {
    uint64_t count = __atomic_load_n(&teapot_shadow_registry_count, __ATOMIC_ACQUIRE);
    if (count > TEAPOT_SHADOW_REGISTRY_CAPACITY)
        count = TEAPOT_SHADOW_REGISTRY_CAPACITY;
    for (uint64_t i = 0; i < count; i++) {
        const struct teapot_shadow_range *range = &teapot_shadow_registry[i];
        if (range->normal_rw_dift && address >= range->start && address < range->end &&
            width <= range->end - address)
            return true;
    }
    return false;
}

/* An entry of the store's own label write, made by its DIFT replay at
 * (address ^ mask) as the replay forms it: written back now, as the rollback
 * would.  Tag-storage (MTE) entries and anything else are left alone. */
static bool fc_undo_label_entry(const memory_history_t *entry, uintptr_t shadow, unsigned size) {
    const uintptr_t logged = (uintptr_t)entry->addr;
    const unsigned width = entry->size;
    if ((width != 1 && width != 2 && width != 4 && width != 8) ||
        logged - shadow >= size || width > size - (logged - shadow) ||
        !fc_dift_shadow_writable(logged, width))
        return false;
    if (width == 1)
        *(volatile uint8_t *)logged = (uint8_t)entry->data;
    else if (width == 2)
        *(volatile uint16_t *)logged = (uint16_t)entry->data;
    else if (width == 4)
        *(volatile uint32_t *)logged = (uint32_t)entry->data;
    else
        *(volatile uint64_t *)logged = entry->data;
    return true;
}

/* The store's own log entries are the newest ones, written just before it
 * (old values a faulting read completed with 0 included): the write never
 * happens, so nothing is to be restored for them.  A store that ends its
 * block has its DIFT replay flushed before it (the replay's block contract),
 * so its label is already written and logged among them: that write is
 * undone too, as a dropped store writes no label (a later replay is
 * redirected through the site's slot instead). */
static void fc_pop_memlog(uintptr_t address, unsigned size) {
    const uintptr_t shadow = address ^ (uintptr_t)DIFT_XOR_MASK;
    while (memory_history_top != NULL && memory_history_top > memory_history) {
        const memory_history_t *entry = memory_history_top - 1;
        if ((uintptr_t)entry->addr - address >= size && !fc_undo_label_entry(entry, shadow, size))
            return;
        memory_history_top--;
    }
}

/* The access's address from its registers: base + extended index * scale + displacement. */
static uintptr_t fc_effective_address(const struct teapot_fc_site *site, ucontext_t *uc) {
    uintptr_t address = (uintptr_t)(intptr_t)site->displacement;
    uintptr_t *base = site->base != TEAPOT_FC_INDEX_NONE ? fc_gpr(uc, site->base) : NULL;
    uintptr_t *index = site->index != TEAPOT_FC_INDEX_NONE ? fc_gpr(uc, site->index) : NULL;
    if (base != NULL)
        address += *base;
    if (index != NULL) {
        uintptr_t value = *index;
        if (site->flags & TEAPOT_FC_INDEX_SXTW)
            value = (uintptr_t)(int64_t)(int32_t)value;
        else if (site->flags & TEAPOT_FC_INDEX_UXTW)
            value = (uint32_t)value;
        address += value * site->scale;
    }
    return address;
}

static bool fc_apply_site(struct fc_module *mod, const struct teapot_fc_site *site,
                          ucontext_t *uc, uintptr_t *pc) {
    const size_t offset = (size_t)((const char *)site - (const char *)mod->base);
    uintptr_t after = fc_at(mod->base, offset + 4);
    bool copied = false;
#if defined(__x86_64__)
    if (site->kind != TEAPOT_FC_KIND_STORE) {
        const struct fc_copy *copy = fc_site_copy(mod, site);
        if (copy == NULL || copy->form == FC_REFUSED) {
            fc_uncopied++;
            return false;
        }
        if (copy->form == FC_COPIED) {
            copied = true;
            after = (uintptr_t)copy->code;
            if (site->kind == TEAPOT_FC_KIND_RMW)
                memset(mod->operands->scratch, 0, sizeof(mod->operands->scratch));
        }
    }
#endif

    if (site->kind == TEAPOT_FC_KIND_STORE || site->kind == TEAPOT_FC_KIND_RMW) {
        teapot_fc_continued_stores++;
        fc_pop_memlog(fc_effective_address(site, uc), site->size ? site->size : 1);
        fc_redirect_slot(site, fc_dummy_shadow);
        fc_write_back(uc, site);
        *pc = after;
        return true;
    }
    teapot_fc_continued_loads++;
    fc_redirect_slot(site, fc_zero_shadow);
#if defined(__x86_64__)
    if (site->extra && !fc_condition(uc, site->extra)) {
        /* No move: the register and its label stay. A 32-bit form clears the upper half all the same. */
        uintptr_t *reg = fc_gpr(uc, site->dest0);
        if (reg != NULL && site->size == 4)
            *reg = (uint32_t)*reg;
        *pc = after;
        return true;
    }
#endif

    dift_tag_t label = 0;
    if (site->flags & TEAPOT_FC_ADDR0)
        label |= dift_reg_tags[site->addr0];
    if (site->flags & TEAPOT_FC_ADDR1)
        label |= dift_reg_tags[site->addr1];
    dift_tag_t extra = 0;
    if (site->flags & TEAPOT_FC_CHECKED) {
        if (label & TAG_ATTACKER)
            extra |= TAG_SECRET;
        if ((label & TAG_ATTACKER_INDIRECT) && (mod->flags & FC_TABLE_FLAG_SECRET_INDIRECT))
            extra |= TAG_SECRET_INDIRECT;
    }
    label |= extra;

    if (!copied) {
        fc_zero_destination(uc, site, site->dest0, site->flags & TEAPOT_FC_DEST0_VECTOR);
        fc_zero_destination(uc, site, site->dest1, site->flags & TEAPOT_FC_DEST1_VECTOR);
    }
    /* The labels in dift_reg_tags are those before the replay of this load's
     * batch, which may also hold the replays of instructions in front of it.
     * They still read the destination's old label (mov rcx, rax; mov rax, [rax]),
     * so the load's label waits in the queue, which the load's own replay
     * applies.  Only a load without a replay (no slot) gets its label directly:
     * a queued one would wait for another load's replay and reach whatever the
     * register holds by then. */
    if (site->slot == 0) {
        fc_write_tag(site->dest0, site->flags & TEAPOT_FC_DEST0_VECTOR, label);
        fc_write_tag(site->dest1, site->flags & TEAPOT_FC_DEST1_VECTOR, label);
    } else if (label) {
        fc_queue_tag(site->dest0, site->flags & TEAPOT_FC_DEST0_VECTOR, label);
        fc_queue_tag(site->dest1, site->flags & TEAPOT_FC_DEST1_VECTOR, label);
    }

    fc_write_back(uc, site);
    *pc = after;
    return true;
}

/* A generated instruction completes alone: its destination reads 0 (on x64
 * only the bytes a byte or word load writes), its write is dropped, or (the
 * MTE check's ldg) the loaded tag equals the pointer's, so the check passes. */
static bool fc_apply_gen(const struct teapot_fc_gen *gen, ucontext_t *uc) {
    const unsigned action = gen->flags & 0xff, dest = (gen->flags >> 8) & 0xff;
    const unsigned width = (gen->flags >> 16) & 0xff;
    if (action == TEAPOT_FC_GEN_SKIP)
        return true;
    if (action == TEAPOT_FC_GEN_TAG) {
        uintptr_t *reg = fc_gpr(uc, dest), *source = fc_gpr(uc, gen->flags >> 24);
        const uintptr_t tag = (uintptr_t)0xf << 56;
        if (reg == NULL || source == NULL)
            return false;
        *reg = (*reg & ~tag) | (*source & tag);
        return true;
    }
    if (action != TEAPOT_FC_GEN_ZERO)
        return false;
    uintptr_t *reg = fc_gpr(uc, dest);
    if (reg != NULL)
        *reg = width == 1 ? *reg & ~(uintptr_t)0xff : width == 2 ? *reg & ~(uintptr_t)0xffff : 0;
    return true;
}

static uintptr_t *fc_pc(ucontext_t *uc) {
#if defined(__x86_64__)
    return (uintptr_t *)&uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    return (uintptr_t *)&uc->uc_mcontext.pc;
#elif defined(__riscv) && __riscv_xlen == 64
#ifndef REG_PC
#define REG_PC 0
#endif
    return (uintptr_t *)&uc->uc_mcontext.__gregs[REG_PC];
#else
    (void)uc;
    return NULL;
#endif
}

static bool fc_memory_fault(int sig, const siginfo_t *info) {
    if (info == NULL || info->si_code <= 0)
        return false;
    if (sig == SIGSEGV)
        return info->si_code == SEGV_MAPERR || info->si_code == SEGV_ACCERR
#if defined(__x86_64__)
            /* x64 reports a non-canonical (or misaligned vector) data address
             * as #GP: SIGSEGV with SI_KERNEL.  At a table PC it is that. */
            || info->si_code == SI_KERNEL
#endif
#ifdef SEGV_MTESERR
            || info->si_code == SEGV_MTESERR
#endif
            ;
    if (sig == SIGBUS)
        return info->si_code == BUS_ADRERR || info->si_code == BUS_ADRALN || info->si_code == BUS_OBJERR
#if defined(__x86_64__)
            /* The same non-canonical data address formed from rsp or rbp
             * raises #SS, which x64 reports as SIGBUS with SI_KERNEL. */
            || info->si_code == SI_KERNEL
#endif
            ;
    return false;
}

bool teapot_fc_try(int sig, siginfo_t *info, void *context) {
    if (!fc_module_count || !fc_memory_fault(sig, info))
        return false;
    ucontext_t *uc = (ucontext_t *)context;
    uintptr_t *pc = fc_pc(uc);
    if (pc == NULL)
        return false;
    struct fc_module *mod = NULL;
    const struct teapot_fc_site *site = fc_find_site(*pc, &mod);
    if (site != NULL)
        return fc_apply_site(mod, site, uc, pc);
    const struct teapot_fc_gen *gen = NULL;
    if (!fc_find_gen(*pc, &gen, &mod) || !fc_apply_gen(gen, uc))
        return false;
    fc_continued_gens++;
    *pc = fc_at(mod->base, (size_t)((const char *)gen - (const char *)mod->base) + 4);
    return true;
}

/* Optional count report: TEAPOT_FC_COUNTS=1 makes the runtime print one
 * already-filtered line at exit. */
static void teapot_fc_print_counts(void) {
    fprintf(stderr, "[teapot], FC_COUNTS modules=%zu sites=%zu loads=%llu stores=%llu sigsegv=%llu gens=%llu uncopied=%llu\n",
            fc_module_count, fc_site_total,
            (unsigned long long)teapot_fc_continued_loads,
            (unsigned long long)teapot_fc_continued_stores,
            (unsigned long long)simulation_statistics.rollback_reason[ROLLBACK_SIGSEGV],
            (unsigned long long)fc_continued_gens,
            (unsigned long long)fc_uncopied);
}

void teapot_fc_register_counts(void) {
    const char *enabled = getenv("TEAPOT_FC_COUNTS");
    if (enabled != NULL && enabled[0] != '\0' && enabled[0] != '0')
        atexit(teapot_fc_print_counts);
}
