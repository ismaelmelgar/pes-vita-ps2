/* Mac preview of what main.c draws on Vita, using the same code and shaders. cc -O2 -DGL_SILENCE_DEPRECATION
 * vita/gfx/preview.c vita/gfx/lists.c vita/aspect.c -framework OpenGL -o build/preview; build/preview build/scene.bin
 * build/preview.bmp (from tools/export_scene.py); build/preview build/lists.bin build/preview-%d.bmp (from
 * tools/export_lists.py: one image per frame). */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include "scene.h"
#include "replay.h"

static int save(const char *path) {
    static unsigned char pixels[WIDTH * HEIGHT * 4];
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
    for (size_t i = 3; i < sizeof pixels; i += 4) pixels[i] = 255;
    unsigned header[] = {0x4D420000, 54 + sizeof pixels, 0, 54, 40, WIDTH, HEIGHT, 32 << 16 | 1, 0, sizeof pixels, 0, 0, 0, 0};
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    fwrite((char *)header + 2, 1, 54, f);
    fwrite(pixels, 1, sizeof pixels, f);
    printf("%s: OpenGL error %d\n", path, glGetError());
    return fclose(f) != 0;
}

int main(int argc, char **argv) {
    if (argc != 3) { fputs("usage: preview DATOS SALIDA.bmp\n", stderr); return 1; }
    static Scene file;
    char magic[4] = {0};
    FILE *f = fopen(argv[1], "rb");
    if (f) fread(magic, 1, 4, f), fclose(f);
    int lists = !memcmp(magic, "PESL", 4);
    const char *error = lists ? replay_read(argv[1]) : scene_read(argv[1], &file);
    if (error) { fprintf(stderr, "%s: %s\n", error, argv[1]); return 1; }
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint n;
    if (CGLChoosePixelFormat(attributes, &format, &n) || CGLCreateContext(format, NULL, &context)) { fputs("no OpenGL\n", stderr); return 1; }
    CGLSetCurrentContext(context);
    GLuint target, frame, depth;
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, target, 0);
    glGenRenderbuffersEXT(1, &depth);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, depth);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, WIDTH, HEIGHT);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, depth);
    if (getenv("GFX_FLAGS")) gfx_flags = strtoul(getenv("GFX_FLAGS"), NULL, 0);      /* For example, debug.txt variants */
    if (!lists) gfx_flags &= ~GFX_TEX8;             /* tools/export_scene.py scenes contain RGBA */
    if (!scene_setup()) { fputs("shaders failed to compile\n", stderr); return 1; }
    int failed = 0;
    for (unsigned i = 0; i < (lists ? frame_count : 1); i++) {
        char path[1024];
        snprintf(path, sizeof path, argv[2], i + 1);
        scene_load(lists ? replay(i) : &file);
        scene_draw();
        failed |= save(path);
    }
    replay_warnings(stdout);
    return failed;
}
