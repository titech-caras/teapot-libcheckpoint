/* Independent C decision model; no production implementation is called.
 * density j: 2^j samples per doubling [2^k, 2^(k+1)) of a visit count. */
#include <stdint.h>

static uint64_t model_hash(uint64_t key, unsigned octave, unsigned bucket, uint64_t seed) {
    uint64_t x = (key ^ seed) * UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 31;
    x += octave * UINT64_C(0x94d049bb133111eb) + bucket * UINT64_C(0xd1b54a32d192ed03);
    x ^= x >> 29;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    return x ^ (x >> 32);
}

static unsigned model_octave(unsigned count) {
    unsigned e = 0;
    while ((2u << e) <= count)
        ++e;
    return e;
}

static int model_decision(struct teapot_nested_site *s, uint64_t index,
                          unsigned outcome, unsigned depth, uint32_t *generation,
                          uint64_t seed, unsigned density) {
    if (depth == 6)
        return 0;
    if (!depth) {
        unsigned c = s->arch[outcome];
        if (c != 0xffff)
            s->arch[outcome] = ++c;
        if (!c || c == 0xffff)
            return 0;
        /* 2^j evenly spaced roots per octave: the low k - j bits are zero. */
        unsigned e = model_octave(c);
        unsigned spacing = e > density ? 1u << (e - density) : 1;
        if (c % spacing)
            return 0;
        if (++*generation == 0)
            ++*generation;
        return 1;
    }
    if (s->gen != *generation) {
        s->gen = *generation;
        s->tree[0] = s->tree[1] = 0;
    }
    unsigned t = s->tree[outcome];
    if (t != 0xffff)
        s->tree[outcome] = ++t;
    if (t == 0xffff)
        return 0;
    unsigned e = model_octave(t);
    if (e <= density)
        return 1;
    /* One hashed visit in each of the 2^j sub-buckets of size 2^(k - j). */
    unsigned size = 1u << (e - density), offset = t - (1u << e);
    uint64_t key = ((uint64_t)*generation << 24) ^ (index << 1) ^ outcome;
    return offset % size == model_hash(key, e, offset / size, seed) % size;
}
