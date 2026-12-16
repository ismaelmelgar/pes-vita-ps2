/* Host-only dependency audit. The counterfactual never writes production EE memory. */
#include "ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_SIZE (32u << 20)
#define STACK_BEGIN 0x1FC0000u
#define TEX0_ADDRESS 0x50AD80u
#define EXAMPLES 8

static u32 *owner, *seen;
static u8 initial[RAM_SIZE];
static EE *audit_cpu;
static u32 id, first, pass, list, model, number, counts[4], deps, changed;
static u32 sample_address[EXAMPLES], sample_writer[EXAMPLES], sample_count;
static int active, probe_on, captured;
static u32 midpoint;
static u8 *probe_ram, probe_spr[0x4000];
static u32 probe_binds, tex_diffs, size_diffs, byte_diffs;
static u64 first_tex, first_probe_tex;
static u32 first_bytes, first_probe_bytes, first_key1, first_key2;

void draw_audit_begin(EE *c, u32 which) {
    audit_cpu = c;
    if (!owner) {
        owner = calloc(RAM_SIZE, sizeof *owner);
        seen = calloc(RAM_SIZE, sizeof *seen);
        if (!owner || !seen) abort();
    }
    pass++;
    list = which;
    first = id + 1;
    number = 0;
    probe_on = getenv("DRAW_AUDIT_PROBE") != NULL;
    const char *mid = getenv("DRAW_AUDIT_MID");
    midpoint = mid ? (u32)atoi(mid) : 12;
    if (probe_on && list == 1) {
        if (!probe_ram) probe_ram = malloc(RAM_SIZE);
        if (!probe_ram) abort();
        /* Bones/model inputs are already prepared when DrawModelList starts. A full
         * copy avoids assuming which texture headers/nodes belong to the cache. */
        memcpy(probe_ram, c->ram, RAM_SIZE);
        memcpy(probe_spr, c->spr, sizeof probe_spr);
    }
}

void draw_audit_model(EE *c, u32 node) {
    (void)c;
    model = node;
    id++;
    number++;
    memset(counts, 0, sizeof counts);
    deps = changed = sample_count = 0;
    probe_binds = tex_diffs = size_diffs = byte_diffs = 0;
    captured = 0;
    first_tex = first_probe_tex = 0;
    first_bytes = first_probe_bytes = first_key1 = first_key2 = 0;
    active = 1;
}

void draw_audit_event(unsigned event) {
    if (active && event < 4) counts[event]++;
}

void draw_audit_write(EE *c, u32 address, const void *value, unsigned size) {
    if (!active || address >= RAM_SIZE || size > STACK_BEGIN || address > STACK_BEGIN - size) return;
    if (!c) c = audit_cpu;
    for (unsigned k = 0; k < size; k++) {
        u32 at = address + k;
        if (owner[at] < first) initial[at] = c->ram[at];
        /* Even a same-value store kills the previous iteration's ownership. */
        owner[at] = id;
        if (c->ram[at] != ((const u8 *)value)[k]) changed++;
    }
}

void draw_audit_read(EE *c, u32 address, unsigned size) {
    if (!active || address >= RAM_SIZE || size > STACK_BEGIN || address > STACK_BEGIN - size) return;
    if (!c) c = audit_cpu;
    for (unsigned k = 0; k < size; k++) {
        u32 at = address + k, writer = owner[at];
        /* Only count changed values from another iteration of this pass. Counts
         * are distinct bytes per reader model, not distinct bytes per frame. */
        if (writer < first || writer == id || seen[at] == id || c->ram[at] == initial[at]) continue;
        seen[at] = id;
        deps++;
        if (sample_count < EXAMPLES) {
            sample_address[sample_count] = at;
            sample_writer[sample_count++] = writer - first + 1;
        }
    }
}

void draw_audit_end(EE *c) {
    (void)c;
    if (!active) return;
    active = 0;
    fprintf(stderr, "DRAW_AUDIT {\"pass\":%u,\"list\":%u,\"iteration\":%u,\"model\":\"%08x\","
            "\"binds\":%u,\"allocs\":%u,\"flushes\":%u,\"uploads\":%u,\"raw_bytes\":%u,"
            "\"changed_bytes\":%u,\"examples\":[",
            pass, list, number, model, counts[0], counts[1], counts[2], counts[3], deps, changed);
    for (u32 k = 0; k < sample_count; k++)
        fprintf(stderr, "%s[\"%08x\",%u]", k ? "," : "", sample_address[k], sample_writer[k]);
    fprintf(stderr, "],\"probe_binds\":%u,\"tex0_diffs\":%u,\"size_diffs\":%u,\"packet_diffs\":%u,"
            "\"first_actual_tex0\":\"%016llx\",\"first_private_tex0\":\"%016llx\","
            "\"first_actual_bytes\":%u,\"first_private_bytes\":%u,\"first_key1\":\"%08x\",\"first_key2\":\"%08x\"}\n",
            probe_binds, tex_diffs, size_diffs, byte_diffs, (unsigned long long)first_tex,
            (unsigned long long)first_probe_tex, first_bytes, first_probe_bytes, first_key1, first_key2);
}

static u8 *probe_mmio(EE *c, u32 address) {
    (void)c;
    fprintf(stderr, "Probe unexpectedly accessed MMIO %08x\n", address);
    abort();
}

static void probe_syscall(EE *c) {
    /* The counterfactual models texture decisions, not the scheduler. WaitSema and
     * SignalSema have no kernel state here. Do not pump real disc/DMA jobs from
     * the private clone (the real binding still does so through live.c). */
    u32 call = c->r[3] & 255;
    if (call != 0x44 && call != 0x42) {
        fprintf(stderr, "Unexpected probe syscall %02x\n", call);
        abort();
    }
}

static const u8 *packet_at(EE *c, u32 address, u32 size) {
    if (address < RAM_SIZE && size <= RAM_SIZE - address) return c->ram + address;
    if (address >= 0x70000000u && address - 0x70000000u <= 0x4000u &&
        size <= 0x4000u - (address - 0x70000000u)) return c->spr + address - 0x70000000u;
    fprintf(stderr, "Unexpected packet span %08x + %u\n", address, size);
    abort();
}

void draw_audit_bind(EE *c, void (*real)(EE *)) {
    if (!probe_on || !active || list != 1 || number <= midpoint) {
        real(c);
        return;
    }
    EE speculative = *c;
    speculative.ram = probe_ram;
    speculative.spr = probe_spr;
    speculative.mmio = probe_mmio;
    speculative.syscall = probe_syscall;
    u32 dst = c->r[4], key1 = c->r[5], key2 = c->r[6];
    /* Replay the same actual suffix keys in order, evolving only its private
     * cache. Instrumentation must not attribute speculative writes to the main. */
    active = 0;
    real(&speculative);
    active = 1;
    u64 private_tex;
    memcpy(&private_tex, probe_ram + TEX0_ADDRESS, sizeof private_tex);
    u32 private_size = speculative.r[2] - dst;
    real(c);
    u64 tex;
    memcpy(&tex, c->ram + TEX0_ADDRESS, sizeof tex);
    u32 size = c->r[2] - dst;
    int packet_diff = private_size != size ||
        memcmp(packet_at(c, dst, size), packet_at(&speculative, dst, private_size), size);
    probe_binds++;
    tex_diffs += tex != private_tex;
    size_diffs += size != private_size;
    byte_diffs += packet_diff != 0;
    if ((tex != private_tex || packet_diff) && !captured) {
        captured = 1;
        first_tex = tex;
        first_probe_tex = private_tex;
        first_bytes = size;
        first_probe_bytes = private_size;
        first_key1 = key1;
        first_key2 = key2;
    }
}
