/* Convert game VIF1/GIF drawing lists to the scene drawn by scene.h. No OpenGL. Per frame: lists_start,
 * lists_vif and lists_gif in game order, then lists_end. See docs/GRAPHICS.md. */
#pragma once
#include <stddef.h>

#define TEXTURES 256                  /* On the Mac, up to 122 per frame (04); on Vita, more than 128 in replay 01 */
#define DRAW_TEMP_BIT 0x80000000u     /* In Draw.first: indices in the temporary frame buffer, not the fixed buffer */
enum { SCENE, SCENE_CUT, PLAYER, PLAYER_CUT, SHADOW, FOCUS, PROGRAMS };

/* Runtime variants selected through ux0:data/pes6vita/debug.txt (see vita/live/README.md). */
enum {
    GFX_POOL        = 1 << 0,         /* Fixed GPU vertex/index buffer (otherwise upload everything each frame) */
    GFX_POOL_MAP    = 1 << 1,         /* On Vita, append to the fixed buffer with glMapBufferRange(WRITE) instead of glBufferSubData */
    GFX_TEX_CACHE   = 1 << 2,         /* Content cache of already swizzled images in lists.c */
    GFX_FOCUS       = 1 << 3,         /* Close-up blur (FBO + FOCUS shader + alpha regions) */
    GFX_FLAT        = 1 << 4,         /* New flat elements (near clipping, 16:9, pause transparency) */
    GFX_STATE_CACHE = 1 << 5,         /* State and uniform cache in scene.h */
    GFX_BONES22     = 1 << 6,         /* Use uniform mat4 u_bones[22] in SCENE/SCENE_CUT/FOCUS too */
    GFX_TEX8        = 1 << 7,         /* Paletted textures: 8-bit indices and palette, decoded and filtered in the shader */
    GFX_MESH_CACHE  = 1 << 8,         /* Reuse mesh order and GIF/VU1 batch state between frames */
    GFX_DEFAULT     = GFX_POOL | GFX_POOL_MAP | GFX_TEX_CACHE | GFX_FOCUS | GFX_FLAT | GFX_STATE_CACHE | GFX_MESH_CACHE
};
extern unsigned gfx_flags;

typedef struct { unsigned program, texture, blend, depth, bone, bones, light; float fog[2], uv[4]; unsigned first, count; } Draw;
typedef struct { float pos[3], uv[2]; unsigned char color[4]; float normal[3]; unsigned char bone[4]; float weight[4]; } Vertex;
/* Without pixels, the texture is unchanged. With palette (256 colors), pixels holds w*h byte indices, not RGBA. */
typedef struct { unsigned w, h, clamp; const unsigned *pixels, *palette; } Texture;
typedef struct {
    float view[4], fog_color[3];
    unsigned screen_h;                    /* GS lines: 512 (PAL) or 448 (the game's NTSC 60 Hz mode) */
    unsigned draws, bones, lights, vertices, indices, textures;
    Draw *draw;
    float *bone, *light;                  /* Matrices; 16 vec4 per light set */
    Vertex *vertex;
    unsigned short *index;
    Texture texture[TEXTURES];
    unsigned pool_gen, pool_vertices, pool_indices, pool_vertex_cap, pool_index_cap;
    unsigned temp_vertices, temp_indices;
    Vertex *temp_vertex;
    unsigned short *temp_index;
    unsigned long long *scissor;          /* GS SCISSOR_1 register per batch (0: full screen), or NULL for file scenes */
} Scene;

/* Unsupported drawing: skip the batch and record its value here. Accumulated since lists_init. */
#define WARNINGS 16
typedef struct { const char *text; unsigned long long value; unsigned times; } Warning;
extern Warning lists_warnings[WARNINGS];

void lists_init(const void *vram);                     /* The 4 MB video memory */
/* Invalidate the scene from two frames ago: the previous one stays intact and can be uploaded to OpenGL on
 * another thread while this one is prepared. They share the fixed vertex buffer, which only grows; before
 * clearing, call lists_before_clear if present. */
void lists_start(void);
extern void (*lists_before_clear)(void);
void lists_vif(const void *data, size_t size);         /* May read up to 4 bytes past the end */
void lists_gif(const void *data, size_t size);
const Scene *lists_end(void);
/* Optional, set by whoever fills the sends (vita/live/live.c): when lists_vif data at p starts a range whose lists_hash is
 * already known (the copy thread hashed it as it copied it), returns 1 with its size and hash. Lets a cached mesh be
 * confirmed without rereading it. Calls come in increasing p within one frame. */
extern int (*lists_known)(const void *p, unsigned *bytes, unsigned long long *hash);
unsigned long long lists_hash(const void *data, size_t size);   /* hash of size bytes (a multiple of 16) */
