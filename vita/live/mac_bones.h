/* Host-only raw matrix capture. Read after live_frame joins both EE halves.
 * Records: eight little-endian u32s (frame, model node, kind, bone, address,
 * player slot + 1 or 0, active, byte count), then payload. Kind 0 ends a frame.
 * Kind 1 is the world bone matrix, 2 the GPU palette, 3 the model transform.
 * No hashes or float tolerances: tools/test_split_bones.py compares every byte. */
static u32 bones_word(const u8 *ram, u32 at) {
    u32 value;
    if (at > (32u << 20) - 4) { fprintf(stderr, "Invalid bone pointer: %08x\n", at); exit(1); }
    memcpy(&value, ram + at, 4);
    return value;
}
static void bones_record(FILE *f, const u8 *ram, u32 frame, u32 node, u32 kind,
                         u32 index, u32 at, u32 slot, u32 active, u32 size) {
    u32 header[] = {frame, node, kind, index, at, slot, active, size};
    if (size > (32u << 20) || at > (32u << 20) - size ||
        fwrite(header, sizeof header, 1, f) != 1 || fwrite(ram + at, 1, size, f) != size) {
        fputs("Cannot write bone capture\n", stderr); exit(1);
    }
}
static void bones_frame(FILE *f, const u8 *ram, u32 frame) {
    u32 models[23];
    for (u32 i = 0; i < 23; i++) {
        u32 player = bones_word(ram, 0x58E5B4u + i * 576);
        u32 model = player ? bones_word(ram, player) : 0;
        models[i] = model ? bones_word(ram, model + 16) : 0;
    }
    u32 nodes = 0;
    for (u32 list = 0; list < 4; list++)
        for (u32 p = bones_word(ram, 0x510FF0u + list * 4); p; p = bones_word(ram, p + 304)) {
            if (++nodes > 64 || p > (32u << 20) - 308) { fputs("Invalid model list\n", stderr); exit(1); }
            u32 slot = 0, active = ram[p];
            for (u32 i = 0; i < 23; i++) if (models[i] == p) slot = i + 1;
            bones_record(f, ram, frame, p, 3, 0, p + 80, slot, active, 64);
            u32 entry = bones_word(ram, p + 36), skeleton = entry ? bones_word(ram, entry + 4) : 0;
            u32 bone = skeleton ? bones_word(ram, skeleton) : 0, count = 0;
            for (; bone; bone = bones_word(ram, bone + 260)) {
                if (++count > 256 || bone > (32u << 20) - 268) { fputs("Invalid bone list\n", stderr); exit(1); }
                bones_record(f, ram, frame, p, 1, count - 1, bone, slot, active, 64);
            }
            u32 mesh = bones_word(ram, p + 44);
            if (mesh) {
                u32 buffer = bones_word(ram, mesh + 4), layout = bones_word(ram, mesh);
                u32 palette = buffer ? bones_word(ram, buffer + 28) : 0;
                u32 size = layout ? bones_word(ram, layout + 12) : 0;
                if (size > 256) { fputs("Invalid palette size\n", stderr); exit(1); }
                if (palette && size) bones_record(f, ram, frame, p, 2, 0, palette, slot, active, size * 64);
            }
        }
    bones_record(f, ram, frame, 0, 0, 0, 0, 0, 0, 0);
}
