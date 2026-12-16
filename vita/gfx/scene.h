/* Draw a lists.c scene or tools/export_scene.py file with OpenGL. Shared by the Vita application and Mac
 * preview. PES2 has a 60-byte PAL header; PES3 adds four bytes with the NTSC line count (448). After the header:
 * batches, bones (matrices), lights (16 vec4 per set), vertices, indices and each texture's width, height,
 * wrap mode and RGBA. Bones and lights match VU1 inputs. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lists.h"
#include "../aspect.h"

#define WIDTH 960
#define HEIGHT 544
/* Nearest even pixel width to 544 * 4/3; equal 117-pixel side bars. */
#define WIDTH43 726
#define LEFT43 ((WIDTH - WIDTH43) / 2)

/* One program per batch type. CUT discards transparent pixels so they do not hide drawing behind them. */
static const char *DEFINES[] = {"#define SCENE\n", "#define SCENE\n#define CUT\n", "#define PLAYER\n", "#define PLAYER\n#define CUT\n", "#define SHADOW\n", "#define SCENE\n#define FOCUS\n"};

/* On the GS, 128 means 1,0 for color and alpha. */
static const char *VERTEX =
    "attribute vec3 a_pos;\n"
    "#ifdef SCENE\n"
    "#ifdef BONES22\n"
    "uniform mat4 u_bones[22];\n"
    "#else\n"
    "uniform mat4 u_bones;\n"
    "#endif\n"
    "#else\n"
    "uniform mat4 u_bones[22];\n"
    "#endif\n"
    "uniform vec4 u_view, u_uv; uniform vec2 u_fog;\n"
    "varying vec3 v_uvf; varying vec4 v_tint;\n"
    "#ifndef SHADOW\n"
    "attribute vec2 a_uv;\n"
    "#endif\n"
    "#ifdef SCENE\n"
    "attribute vec4 a_tint;\n"
    "#else\n"
    "attribute vec4 a_bone; attribute vec4 a_weight;\n"
    "uniform vec4 u_light[16];\n"
    "#endif\n"
    "#ifdef PLAYER\n"
    "attribute vec3 a_normal;\n"
    "varying float v_shine;\n"
    "#endif\n"
    "void main() {\n"
    "#ifdef SCENE\n"
    "#ifdef BONES22\n"
    "  vec4 p = u_bones[0] * vec4(a_pos, 1.0);\n"
    "#else\n"
    "  vec4 p = u_bones * vec4(a_pos, 1.0);\n"
    "#endif\n"
    "  v_tint = a_tint * (255.0 / 128.0);\n"
    "#else\n"
    "  mat4 bone = u_bones[int(a_bone.x)] * a_weight.x + u_bones[int(a_bone.y)] * a_weight.y\n"
    "            + u_bones[int(a_bone.z)] * a_weight.z + u_bones[int(a_bone.w)] * a_weight.w;\n"
    "  vec4 p = bone * vec4(a_pos, 1.0);\n"
    "#endif\n"
    "#ifdef SHADOW\n"      /* Flatten the mesh onto the ground: more transparent at greater height */
    "  v_tint = vec4(0.0, 0.0, 0.0, clamp(p.y * u_light[5].x + u_light[5].y, u_light[5].z, u_light[5].w) / 128.0);\n"
    "  p = u_light[0] * p.x + u_light[1] * p.y + u_light[2] * p.z + u_light[3];\n"
    "#endif\n"
    "#ifdef PLAYER\n"      /* 0-2: directions; 4-6 and 8-10: colors facing toward/away from each light; 12: softness; 15: shine */
    "  vec4 n = bone * vec4(a_normal, 0.0);\n"
    "  n.xy = (n.xy - u_light[7].xy * n.z) * (vec2(1.0, 1.0) + u_light[7].zw);\n" /* Undo the matrices' projection change in the normal (lists.c) */
    "  vec4 l = u_light[0] * n.x + u_light[1] * n.y + u_light[2] * n.z;\n"
    "  vec3 soft = vec3(1.0, 1.0, 1.0) - u_light[12].xyz;\n"
    "  vec3 d = l.xyz * u_light[12].xyz;\n"
    "  vec3 f = max(d + soft, vec3(0.0, 0.0, 0.0));\n"
    "  vec3 b = max(soft - d, vec3(0.0, 0.0, 0.0));\n"
    "  vec3 c = u_light[4].xyz * f.x + u_light[5].xyz * f.y + u_light[6].xyz * f.z\n"
    "         + u_light[8].xyz * b.x + u_light[9].xyz * b.y + u_light[10].xyz * b.z;\n"
    "  c = (c * u_light[13].xyz + u_light[14].xyz * u_light[3].xyz) / 128.0;\n"
    "  v_tint = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "  v_shine = clamp((l.w * u_light[15].z + u_light[15].w) * u_light[15].x / 255.0, 0.0, 1.0);\n"
    "#endif\n"
    "  gl_Position = vec4(p.x * u_view.x, p.y * u_view.y, p.z * u_view.z + u_view.w, p.z);\n"
    "  v_uvf = vec3(0.0, 0.0, clamp(u_fog.x + u_fog.y / p.z, 0.0, 1.0));\n"
    "#ifndef SHADOW\n"
    "  v_uvf.xy = a_uv * u_uv.xy + u_uv.zw;\n"
    "#endif\n"
    "#ifdef FOCUS\n"      /* Read the already drawn image at the same point */
    "  v_uvf.xy = vec2(p.x * u_view.x, p.y * u_view.y) / p.z * 0.5 + 0.5;\n"
    "#ifdef PILLARBOX\n"
    "  v_uvf.x = (117.0 + v_uvf.x * 726.0) / 960.0;\n"
    "#endif\n"
    "#endif\n"
    "}\n";
/* Blur: mix the image with shifted copies (radius in game pixels), as on the GS. Alpha identifies regions from
 * far to near: focused is 0x7F / 256; up to 0x70 and from 0x90 blur horizontally, up to 0x60 and from 0xA0
 * also vertically. Shortcut: fixed radius; the game increases it during the shot's first 10 frames. */
#define FOCUS_TAP(offset, gain, far, far_zone, near, near_zone) \
    "  t = texture2D(u_map, v_uvf.xy + " offset ");\n" \
    "  c.rgb = mix(c.rgb, min(t.rgb * " gain ", 1.0), z < 0.47 ? (t.a < " far_zone " ? " far " : 0.0) : (t.a > " near_zone " ? " near " : 0.0));\n"
static const char *FRAGMENT =
    "uniform sampler2D u_map; uniform vec3 u_fog_color; uniform float u_fix;\n"
    "varying vec3 v_uvf; varying vec4 v_tint;\n"
    "#ifdef PLAYER\n"
    "varying float v_shine;\n"
    "#endif\n"
    "#ifdef P8\n"      /* Unfiltered indices and 256-color palette: decode the 4 neighbors then filter, as on the GS */
    "uniform sampler2D u_pal; uniform vec4 u_size;\n"     /* Width, height and their inverses */
    "vec4 color_at(vec2 at) { return texture2D(u_pal, vec2(texture2D(u_map, at).r * (255.0 / 256.0) + 0.5 / 256.0, 0.5)); }\n"
    "vec4 texel(vec2 uv) {\n"
    "  vec2 t = uv * u_size.xy - 0.5, f = fract(t), at = (t - f + 0.5) * u_size.zw;\n"
    "  return mix(mix(color_at(at), color_at(at + vec2(u_size.z, 0.0)), f.x),\n"
    "             mix(color_at(at + vec2(0.0, u_size.w)), color_at(at + u_size.zw), f.x), f.y);\n"
    "}\n"
    "#endif\n"
    "void main() {\n"
    "#ifdef FOCUS\n"
    "  vec4 t, c = texture2D(u_map, v_uvf.xy);\n"
    "  float z = c.a;\n"
    "  if (z < 0.47 || z > 0.53) {\n"
    FOCUS_TAP("vec2(0.0028, 0.0)", "1.0", "0.664", "0.47", "0.422", "0.53")
    FOCUS_TAP("vec2(-0.0028, 0.0)", "1.0", "0.398", "0.47", "0.297", "0.53")
    FOCUS_TAP("vec2(0.0, 0.0068)", "1.125", "0.25", "0.41", "0.328", "0.59")
    FOCUS_TAP("vec2(0.0, -0.0068)", "1.125", "0.195", "0.41", "0.25", "0.59")
    "  }\n"
    "  gl_FragColor = vec4(c.rgb, 1.0);\n"
    "#else\n"
    "  vec4 c = v_tint;\n"
    "#ifndef SHADOW\n"
    "#ifdef P8\n"
    "  c = texel(v_uvf.xy) * c;\n"
    "#else\n"
    "  c = texture2D(u_map, v_uvf.xy) * c;\n"
    "#endif\n"
    "  c.a = c.a * (255.0 / 128.0);\n"
    "#endif\n"
    "#ifdef CUT\n"
    "  if (c.a < 0.004) discard;\n"
    "#endif\n"
    "#ifdef PLAYER\n"
    "  c.rgb = min(c.rgb + v_shine, 1.0);\n"
    "#endif\n"
    "  if (u_fix >= 0.0) c.a = u_fix;\n"     /* ALPHA with C=FIX: batch alpha, not pixel alpha */
    "  gl_FragColor = vec4(mix(u_fog_color, c.rgb, v_uvf.z), c.a);\n"
    "#endif\n"
    "}\n";

static const struct { const char *name; int size, type, normalized, offset; } ATTRIBUTES[] = {
    {"a_pos", 3, GL_FLOAT, GL_FALSE, offsetof(Vertex, pos)}, {"a_uv", 2, GL_FLOAT, GL_FALSE, offsetof(Vertex, uv)},
    {"a_tint", 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(Vertex, color)}, {"a_normal", 3, GL_FLOAT, GL_FALSE, offsetof(Vertex, normal)},
    {"a_bone", 4, GL_UNSIGNED_BYTE, GL_FALSE, offsetof(Vertex, bone)}, {"a_weight", 4, GL_FLOAT, GL_FALSE, offsetof(Vertex, weight)}};
#define ATTRIBUTE_COUNT 6

static const Scene *scene;
static GLuint textures[TEXTURES + 1], palettes[TEXTURES], buffers[4], focus_buffer;       /* The last is the image read by FOCUS */
static float sizes[TEXTURES + 1][4];      /* With a palette (GFX_TEX8): width, height and their inverses, for u_size */
static int scene_p8;                      /* Programs decode palettes: GFX_TEX8 when compiling them */
static struct { GLuint id; GLint attributes[ATTRIBUTE_COUNT], bones, light, fog, uv, view, fog_color, fix, size; } programs[PROGRAMS];
static unsigned cur_pool_gen, static_vb_cap, static_ib_cap, uploaded_verts, uploaded_indices;
static float cur_view[4], cur_fog_color[3];
static unsigned scene_view_ver, scene_fog_ver, prog_view_ver[PROGRAMS], prog_fog_ver[PROGRAMS];
static int scene_has_view, scene_has_fog, cur_blend = -1, cur_blend_add = -1, cur_depth = -1, cur_zmask = -1;
static unsigned long long cur_scissor;
static float prog_fix[PROGRAMS], prog_fog[PROGRAMS][2], prog_uv[PROGRAMS][4], prog_size[PROGRAMS][4];
static unsigned prog_attr_enabled[PROGRAMS], prog_has_state[PROGRAMS];

static int scene_focus_ready(void) { return programs[FOCUS].id != 0 && focus_buffer != 0; }

/* Read tools/export_scene.py output. Return NULL, or the error. */
static inline const char *scene_read(const char *path, Scene *s) {
    FILE *f = fopen(path, "rb");
    if (!f) return "Cannot open data file";
    fseek(f, 0, SEEK_END);
    size_t size = ftell(f);
    rewind(f);
    unsigned *h = malloc(size + 4);
    int pes3 = 0;
    int ok = h && fread(h, 1, size, f) == size && size > 60 && (!memcmp(h, "PES2", 4) || (pes3 = !memcmp(h, "PES3", 4))) &&
             h[1] == size && h[2] <= TEXTURES && (!pes3 || (size >= 64 && h[15] == 448));
    fclose(f);
    if (!ok) return "Incomplete or invalid data file";
    memset(s, 0, sizeof *s);
    s->textures = h[2], s->draws = h[3], s->bones = h[4], s->lights = h[5], s->vertices = h[6], s->indices = h[7];
    memcpy(s->view, h + 8, 16), memcpy(s->fog_color, h + 12, 12);
    s->screen_h = pes3 ? h[15] : 512;
    s->draw = (Draw *)(h + 15 + pes3);
    s->bone = (float *)(s->draw + s->draws);
    s->light = s->bone + 16 * s->bones;
    s->vertex = (Vertex *)(s->light + 64 * s->lights);
    s->index = (unsigned short *)(s->vertex + s->vertices);
    unsigned *t = (unsigned *)(s->index + s->indices);
    for (unsigned i = 0; i < s->textures; i++, t += 3 + t[0] * t[1]) s->texture[i] = (Texture){t[0], t[1], t[2], t + 3};
    return NULL;
}

/* Append a new range to the fixed buffer. In vitaGL, glBufferSubData reallocates and copies the whole buffer
 * if used <=4 frames ago, and glMapBuffer(GL_WRITE_ONLY) conflicts with GL_MAP_INVALIDATE_BUFFER_BIT;
 * glMapBufferRange(GL_MAP_WRITE_BIT) writes in place. */
static void scene_pool_upload(GLenum target, size_t off, size_t bytes, const void *src) {
#ifdef __vita__
    if (gfx_flags & GFX_POOL_MAP) {
        void *dst = glMapBufferRange(target, (GLintptr)off, (GLsizeiptr)bytes, GL_MAP_WRITE_BIT);
        if (dst) {
            memcpy(dst, src, bytes);
            glUnmapBuffer(target);
            return;
        }
    }
#endif
    glBufferSubData(target, (GLintptr)off, (GLsizeiptr)bytes, src);
}

/* Return 0 if shaders fail to compile. */
static int scene_setup(void) {
    cur_pool_gen = static_vb_cap = static_ib_cap = uploaded_verts = uploaded_indices = 0;
    scene_view_ver = scene_fog_ver = 0;
    scene_has_view = scene_has_fog = 0;
    cur_blend = cur_blend_add = cur_depth = cur_zmask = -1;
    cur_scissor = 0;
    focus_buffer = 0;
    memset(programs, 0, sizeof programs);
    memset(prog_view_ver, 0, sizeof prog_view_ver);
    memset(prog_fog_ver, 0, sizeof prog_fog_ver);
    memset(prog_attr_enabled, 0, sizeof prog_attr_enabled);
    memset(prog_has_state, 0, sizeof prog_has_state);
    const char *bones_def = (gfx_flags & GFX_BONES22) ? "#define BONES22\n" : "";
    scene_p8 = (gfx_flags & GFX_TEX8) != 0;
    for (int i = 0; i < PROGRAMS; i++) {
        if (i == FOCUS && !(gfx_flags & GFX_FOCUS)) continue;
        GLuint id = programs[i].id = glCreateProgram();
        for (int k = 0; k < 2; k++) {
            const char *source[] = {DEFINES[i], bones_def, scene_p8 && i != FOCUS ? "#define P8\n" : "", aspect_wide ? "" : "#define PILLARBOX\n", k ? FRAGMENT : VERTEX};
            GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
            glShaderSource(s, 5, source, NULL);
            glCompileShader(s);
            glAttachShader(id, s);
        }
        GLint ok = 0;
        glLinkProgram(id);
        glGetProgramiv(id, GL_LINK_STATUS, &ok);
        if (!ok && i == FOCUS) { programs[i].id = 0; continue; }           /* Without blur, with everything else */
        if (!ok) return 0;
        glUseProgram(id);
        for (int k = 0; k < ATTRIBUTE_COUNT; k++) programs[i].attributes[k] = glGetAttribLocation(id, ATTRIBUTES[k].name);
        programs[i].bones = glGetUniformLocation(id, "u_bones");
        programs[i].light = glGetUniformLocation(id, "u_light");
        programs[i].fog = glGetUniformLocation(id, "u_fog");
        programs[i].uv = glGetUniformLocation(id, "u_uv");
        programs[i].view = glGetUniformLocation(id, "u_view");
        programs[i].fog_color = glGetUniformLocation(id, "u_fog_color");
        programs[i].fix = glGetUniformLocation(id, "u_fix");
        programs[i].size = glGetUniformLocation(id, "u_size");
        glUniform1i(glGetUniformLocation(id, "u_map"), 0);
        glUniform1i(glGetUniformLocation(id, "u_pal"), 1);
    }
    glGenBuffers(4, buffers);
    glGenTextures(TEXTURES + 1, textures);
    glGenTextures(TEXTURES, palettes);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if ((gfx_flags & GFX_FOCUS) && programs[FOCUS].id) {
        GLint target;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
        glBindTexture(GL_TEXTURE_2D, textures[TEXTURES]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLuint depth;
        glGenFramebuffers(1, &focus_buffer);
        glGenRenderbuffers(1, &depth);
        glBindFramebuffer(GL_FRAMEBUFFER, focus_buffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[TEXTURES], 0);
        glBindRenderbuffer(GL_RENDERBUFFER, depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, WIDTH, HEIGHT);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        glBindFramebuffer(GL_FRAMEBUFFER, target);
    }
    glViewport(aspect_wide ? 0 : LEFT43, 0, aspect_wide ? WIDTH : WIDTH43, HEIGHT);
    glEnable(GL_DEPTH_TEST);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return 1;
}

/* Upload the scene and new textures to OpenGL: lists.c may then reuse its memory. */
static void scene_load(const Scene *s) {
    scene = s;
    /* The original frame is 4:3 with Y downward: widen the view at the sides. */
    float view[4] = {s->view[0] * 4 / 3 * HEIGHT / WIDTH, -s->view[1], s->view[2], s->view[3]};
    if (!aspect_wide) view[0] = s->view[0];
    if (!scene_has_view || memcmp(cur_view, view, sizeof view)) {
        memcpy(cur_view, view, sizeof view);
        scene_view_ver++;
        scene_has_view = 1;
    }
    if (!scene_has_fog || memcmp(cur_fog_color, s->fog_color, sizeof cur_fog_color)) {
        memcpy(cur_fog_color, s->fog_color, sizeof cur_fog_color);
        scene_fog_ver++;
        scene_has_fog = 1;
    }
    if (!(gfx_flags & GFX_STATE_CACHE)) {
        for (int i = 0; i < PROGRAMS; i++) {
            if (!programs[i].id) continue;
            glUseProgram(programs[i].id);
            glUniform3fv(programs[i].fog_color, 1, s->fog_color);
            glUniform4fv(programs[i].view, 1, view);
        }
    }
    if ((gfx_flags & GFX_POOL) && s->pool_gen) {
        if (s->pool_gen != cur_pool_gen || s->pool_vertex_cap > static_vb_cap || s->pool_index_cap > static_ib_cap) {
            cur_pool_gen = s->pool_gen;
            static_vb_cap = s->pool_vertex_cap, static_ib_cap = s->pool_index_cap;
            uploaded_verts = uploaded_indices = 0;
            glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
            glBufferData(GL_ARRAY_BUFFER, static_vb_cap * sizeof(Vertex), NULL, GL_STATIC_DRAW);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_ib_cap * sizeof(unsigned short), NULL, GL_STATIC_DRAW);
        }
        if (s->pool_vertices > uploaded_verts) {
            size_t off = uploaded_verts * sizeof(Vertex), bytes = (s->pool_vertices - uploaded_verts) * sizeof(Vertex);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
            scene_pool_upload(GL_ARRAY_BUFFER, off, bytes, s->vertex + uploaded_verts);
            uploaded_verts = s->pool_vertices;
        }
        if (s->pool_indices > uploaded_indices) {
            size_t off = uploaded_indices * sizeof(unsigned short), bytes = (s->pool_indices - uploaded_indices) * sizeof(unsigned short);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
            scene_pool_upload(GL_ELEMENT_ARRAY_BUFFER, off, bytes, s->index + uploaded_indices);
            uploaded_indices = s->pool_indices;
        }
        if (s->temp_vertices) {
            glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
            glBufferData(GL_ARRAY_BUFFER, s->temp_vertices * sizeof(Vertex), s->temp_vertex, GL_STREAM_DRAW);
        }
        if (s->temp_indices) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[3]);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, s->temp_indices * sizeof(unsigned short), s->temp_index, GL_STREAM_DRAW);
        }
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
        glBufferData(GL_ARRAY_BUFFER, s->vertices * sizeof *s->vertex, s->vertex, GL_STREAM_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[3]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, s->indices * sizeof *s->index, s->index, GL_STREAM_DRAW);
    }
    for (unsigned i = 0; i < s->textures; i++) {
        const Texture *t = s->texture + i;
        if (!t->pixels) continue;
        GLint filter = t->palette ? GL_NEAREST : GL_LINEAR;         /* With a palette, the shader filters */
        if (t->palette) {
            glBindTexture(GL_TEXTURE_2D, palettes[i]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, t->palette);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            sizes[i][0] = t->w, sizes[i][1] = t->h, sizes[i][2] = 1.0f / t->w, sizes[i][3] = 1.0f / t->h;
        }
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        if (t->palette) glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, t->w, t->h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, t->pixels);
        else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t->w, t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t->pixels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, t->clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, t->clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    }
}

/* Convert GS SCISSOR_1 (512x512, inclusive, Y downward) to glScissor at 960x544 (centered 4:3, Y upward). */
static void scene_apply_scissor(unsigned long long s) {
    int x0 = s & 0x7FF, x1 = s >> 16 & 0x7FF, y0 = s >> 32 & 0x7FF, y1 = s >> 48 & 0x7FF;
    float w43 = HEIGHT * 4.0f / 3.0f, left = (WIDTH - w43) * 0.5f;
    if (!aspect_wide) w43 = WIDTH43, left = LEFT43;
    int sx0 = (int)(left + x0 * w43 / 512.0f + 0.5f);
    int sx1 = (int)(left + (x1 + 1) * w43 / 512.0f + 0.5f);
    float lines = scene->screen_h;
    int sy0 = y1 >= lines - 1 ? 0 : (int)(HEIGHT - (y1 + 1) * (float)HEIGHT / lines + 0.5f);
    int sy1 = y0 <= 0 ? HEIGHT : (int)(HEIGHT - y0 * (float)HEIGHT / lines + 0.5f);
    int left_limit = aspect_wide ? 0 : LEFT43, right_limit = aspect_wide ? WIDTH : LEFT43 + WIDTH43;
    if (sx0 < left_limit) sx0 = left_limit;
    if (sx1 > right_limit) sx1 = right_limit;
    if (sy0 < 0) sy0 = 0;
    if (sy1 > HEIGHT) sy1 = HEIGHT;
    glScissor(sx0, sy0, sx1 > sx0 ? sx1 - sx0 : 0, sy1 > sy0 ? sy1 - sy0 : 0);
}

static void scene_draw(void) {
    if (!aspect_wide) glClearColor(0, 0, 0, 0);
    unsigned program = PROGRAMS, prog_bone[PROGRAMS], prog_bones[PROGRAMS], prog_light[PROGRAMS];
    int cur_buf = -1, cur_tex = -1, use_cache = (gfx_flags & GFX_STATE_CACHE) != 0;
    int use_pool = (gfx_flags & GFX_POOL) && scene->pool_gen;
    for (int i = 0; i < PROGRAMS; i++) prog_bone[i] = prog_light[i] = ~0u, prog_bones[i] = 0;
    /* With blur, draw the preceding content into a texture */
    GLint focus = 0, target = 0;
    if ((gfx_flags & GFX_FOCUS) && scene_focus_ready())
        for (unsigned i = 0; i < scene->draws; i++) focus |= scene->draw[i].program == FOCUS;
    if (focus) glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target), glBindFramebuffer(GL_FRAMEBUFFER, focus_buffer);
    if (!use_cache || cur_scissor) glDisable(GL_SCISSOR_TEST), cur_scissor = 0;
    if (!use_cache || cur_zmask != 1) glDepthMask(1), cur_zmask = 1;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (const Draw *d = scene->draw, *end = d + scene->draws; d < end; d++) {
        if (d->program == FOCUS && !scene_focus_ready()) continue;
        if (focus && d->program == FOCUS) {
            focus = 0;
            glBindFramebuffer(GL_FRAMEBUFFER, target);
            if (!use_cache || cur_scissor) glDisable(GL_SCISSOR_TEST), cur_scissor = 0;
            if (!use_cache || cur_zmask != 1) glDepthMask(1), cur_zmask = 1;
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }
        int is_dyn = !use_pool || (d->first & DRAW_TEMP_BIT) != 0;
        unsigned first = d->first & ~DRAW_TEMP_BIT;
        int prog_changed = d->program != program, buf_changed = is_dyn != cur_buf;
        if (prog_changed) {
            program = d->program;
            glUseProgram(programs[program].id);
            if (use_cache) {
                if (prog_view_ver[program] != scene_view_ver) {
                    glUniform4fv(programs[program].view, 1, cur_view);
                    prog_view_ver[program] = scene_view_ver;
                }
                if (prog_fog_ver[program] != scene_fog_ver) {
                    glUniform3fv(programs[program].fog_color, 1, cur_fog_color);
                    prog_fog_ver[program] = scene_fog_ver;
                }
            }
        }
        if (buf_changed) {
            cur_buf = is_dyn;
            glBindBuffer(GL_ARRAY_BUFFER, buffers[is_dyn ? 2 : 0]);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[is_dyn ? 3 : 1]);
        }
        if (prog_changed || buf_changed) {
            for (int i = 0; i < ATTRIBUTE_COUNT; i++) {
                GLint at = programs[program].attributes[i];
                if (at < 0) continue;
                if (!use_cache || !prog_attr_enabled[program]) glEnableVertexAttribArray(at);
                glVertexAttribPointer(at, ATTRIBUTES[i].size, ATTRIBUTES[i].type, ATTRIBUTES[i].normalized, sizeof(Vertex), (void *)(size_t)ATTRIBUTES[i].offset);
            }
            prog_attr_enabled[program] = 1;
        }
        int want_blend = d->blend != 0;
        if (!use_cache || want_blend != cur_blend) (want_blend ? glEnable : glDisable)(GL_BLEND), cur_blend = want_blend;
        if (!use_cache || want_blend) {
            int want_add = d->blend == 2;
            if (!use_cache || want_add != cur_blend_add) glBlendFunc(GL_SRC_ALPHA, want_add ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA), cur_blend_add = want_add;
        }
        float fix = d->blend >> 8 ? (d->blend & 0xFF) / 128.0f : -1.0f;
        if (!use_cache || !prog_has_state[program] || fix != prog_fix[program]) glUniform1f(programs[program].fix, fix), prog_fix[program] = fix;
        int want_depth = d->depth != 0, want_zmask = d->depth == 1;
        if (!use_cache || want_depth != cur_depth) glDepthFunc(want_depth ? GL_LEQUAL : GL_ALWAYS), cur_depth = want_depth;
        if (!use_cache || want_zmask != cur_zmask) glDepthMask(want_zmask), cur_zmask = want_zmask;
        unsigned long long want_scissor = scene->scissor ? scene->scissor[d - scene->draw] : 0;
        /* GXM viewport transforms do not clip to the viewport rectangle. Keep the 4:3 boundary
         * even when lists.c elides a full-screen GS scissor; intersect explicit scissors above. */
        if (!aspect_wide && !want_scissor) want_scissor = (511ull << 16) | (511ull << 48);
        if (!use_cache || want_scissor != cur_scissor) {
            if (want_scissor) {
                if (!use_cache || !cur_scissor) glEnable(GL_SCISSOR_TEST);
                scene_apply_scissor(want_scissor);
            } else if (!use_cache || cur_scissor) glDisable(GL_SCISSOR_TEST);
            cur_scissor = want_scissor;
        }
        if (program != SHADOW && (!use_cache || (int)d->texture != cur_tex)) {
            if (scene_p8 && d->texture < TEXTURES) glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D, palettes[d->texture]), glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, textures[d->texture]), cur_tex = (int)d->texture;
        }
        if (programs[program].size >= 0 && (!use_cache || !prog_has_state[program] || memcmp(prog_size[program], sizes[d->texture], 16))) {
            glUniform4fv(programs[program].size, 1, sizes[d->texture]);
            memcpy(prog_size[program], sizes[d->texture], 16);
        }
        /* SCENE/SCENE_CUT/FOCUS use one matrix only: vitaGL does not check uniform size and d->bones may be 2. */
        unsigned nbones = (program == SCENE || program == SCENE_CUT || program == FOCUS) ? 1 : d->bones;
        if (nbones > 22) nbones = 22;
        if (!use_cache || d->bone != prog_bone[program] || nbones != prog_bones[program]) {
            glUniformMatrix4fv(programs[program].bones, nbones, GL_FALSE, scene->bone + 16 * d->bone);
            prog_bone[program] = d->bone, prog_bones[program] = nbones;
        }
        if (program != SCENE && program != SCENE_CUT && program != FOCUS && (!use_cache || d->light != prog_light[program])) {
            /* vitaGL does not check size; the compiler may remove unused lights: shadows use 6. */
            glUniform4fv(programs[program].light, program == SHADOW ? 6 : 16, scene->light + 64 * d->light);
            prog_light[program] = d->light;
        }
        if (!use_cache || !prog_has_state[program] || d->fog[0] != prog_fog[program][0] || d->fog[1] != prog_fog[program][1]) {
            glUniform2fv(programs[program].fog, 1, d->fog);
            prog_fog[program][0] = d->fog[0], prog_fog[program][1] = d->fog[1];
        }
        if (program != SHADOW && (!use_cache || !prog_has_state[program] || d->uv[0] != prog_uv[program][0] || d->uv[1] != prog_uv[program][1] ||
                                  d->uv[2] != prog_uv[program][2] || d->uv[3] != prog_uv[program][3])) {
            glUniform4fv(programs[program].uv, 1, d->uv);
            memcpy(prog_uv[program], d->uv, 16);
        }
        prog_has_state[program] = 1;
        if (d->depth == 2) glColorMask(0, 0, 0, 1);                           /* Focus regions: alpha only */
        glDrawElements(GL_TRIANGLES, d->count, GL_UNSIGNED_SHORT, (void *)(size_t)(first * 2));
        if (d->depth == 2) glColorMask(1, 1, 1, 1);
    }
    if (cur_scissor) glDisable(GL_SCISSOR_TEST), cur_scissor = 0;
}
