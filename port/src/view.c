/*
 * Screen composition. Every scene draws in the original's logical "retina"
 * coordinates: 640x960, or 640x1136 in tall mode (the iPhone 5 / 4-inch layout,
 * DisplayManager DisplayType 1). The scene target is created at the size it is
 * shown on screen and the scene draws into it through SDL_RenderSetScale, so
 * sprites, video and text are resampled once, straight to output pixels (the
 * old fixed 640x960 target was upscaled as a whole, which looked soft on phones).
 *
 * The target is shown centred and scaled to fit the window. On screens taller
 * or wider than the logical aspect, the bars are filled with a blurred,
 * darkened copy of the backdrop - the song video in game, the scene itself in
 * the menus - instead of black. On phones (iOS, Android) the bars stay black in
 * game and the menu blur is dimmer.
 *
 * Tall mode (re_notes §6, DisplayManager @0x7b8e4, SceneManager AdjustDisplay):
 * on 4-inch devices the original keeps menus at 640x960 centred and, in the game
 * and the PV view with the "mirroring" option, uses 640x1136 with
 * GetBottomOfs = 176: everything below the score moves down by 176 px.
 * view_playfield() reproduces that with a viewport offset by 176.
 *
 * Window/touch coordinates are mapped back to logical space through the same
 * rectangle (view_window_to_logical). If render targets are unavailable the
 * renderer falls back to SDL's logical-size letterboxing.
 */
#include "mf.h"

#include <math.h>
#include <string.h>

#define BLUR1_W 160
#define BLUR1_H 240
#define BLUR2_W 40
#define BLUR2_H 60

static struct {
    SDL_Texture *scene, *blur1, *blur2;
    int tex_w, tex_h;   /* current scene target size in pixels */
    SDL_Rect dst;       /* where the scene lands, in output pixels */
    int out_w, out_h;   /* window size in pixels (cached while a target is bound) */
    int lh;             /* logical height: LOGICAL_H or TALL_H */
    int want_lh;
    bool ok;
} V;

static SDL_Texture *target(SDL_Renderer *ren, int w, int h) {
    /* RGBA32 = GL's native order: with a BGRA (ARGB8888) target SDL's GLES2 renderer
       colour-swaps RGBA textures but not its YUV shader, so the movie came out R<->B */
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
    if (t) SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    return t;
}

static void measure_output(SDL_Renderer *ren) {
    /* only valid with no target bound: SDL_GetRendererOutputSize reports the bound target's size */
    if (SDL_GetRenderTarget(ren)) return;
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(ren, &w, &h) == 0 && w > 0 && h > 0) { V.out_w = w; V.out_h = h; }
}

bool view_init(SDL_Renderer *ren) {
    view_quit();
    V.lh = V.want_lh = LOGICAL_H;
    measure_output(ren);
    if (V.out_w <= 0) { V.out_w = LOGICAL_W; V.out_h = LOGICAL_H; }
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(ren, &info) == 0 && (info.flags & SDL_RENDERER_TARGETTEXTURE)) {
        V.scene = target(ren, LOGICAL_W, LOGICAL_H);
        V.tex_w = LOGICAL_W;
        V.tex_h = LOGICAL_H;
        V.blur1 = target(ren, BLUR1_W, BLUR1_H);
        V.blur2 = target(ren, BLUR2_W, BLUR2_H);
    }
    V.ok = V.scene && V.blur1 && V.blur2;
    if (!V.ok) {
        log_msg("view: no render targets, using plain letterboxing");
        SDL_RenderSetLogicalSize(ren, LOGICAL_W, LOGICAL_H);
    }
    return V.ok;
}

void view_quit(void) {
    if (V.scene) SDL_DestroyTexture(V.scene);
    if (V.blur1) SDL_DestroyTexture(V.blur1);
    if (V.blur2) SDL_DestroyTexture(V.blur2);
    memset(&V, 0, sizeof V);
}

static void update_layout(void) {
    int ow = V.out_w > 0 ? V.out_w : LOGICAL_W, oh = V.out_h > 0 ? V.out_h : V.lh;
    float s = fminf((float)ow / LOGICAL_W, (float)oh / V.lh);
    V.dst.w = (int)lroundf(LOGICAL_W * s);
    V.dst.h = (int)lroundf(V.lh * s);
    V.dst.x = (ow - V.dst.w) / 2;
    V.dst.y = (oh - V.dst.h) / 2;
}

bool view_active(void) { return V.ok; }

/* Tall mode (640x1136) is requested per frame by main.c for the game / PV view */
void view_set_tall(bool tall) { V.want_lh = tall ? TALL_H : LOGICAL_H; }
int view_height(void) { return V.lh ? V.lh : LOGICAL_H; }
int view_bottom_ofs(void) { return view_height() - LOGICAL_H; }   /* DisplayManager GetBottomOfs */
float view_output_aspect(void) { return V.out_w > 0 ? (float)V.out_h / (float)V.out_w : 1.5f; }

void view_playfield(SDL_Renderer *ren, bool on) {
    /* GetBottomOfs: the playfield of the original 640x960 layout, moved down to the bottom of the
       tall screen. A viewport translates (and clips to) the 640x960 area. */
    if (on && view_bottom_ofs() > 0) {
        SDL_Rect vp = {0, view_bottom_ofs(), LOGICAL_W, LOGICAL_H};
        SDL_RenderSetViewport(ren, &vp);
    } else {
        SDL_RenderSetViewport(ren, NULL);
    }
}

void view_begin(SDL_Renderer *ren) {
    if (!V.ok) {
        if (V.lh != V.want_lh) { V.lh = V.want_lh; SDL_RenderSetLogicalSize(ren, LOGICAL_W, V.lh); }
        return;
    }
    measure_output(ren);
    V.lh = V.want_lh;
    update_layout();
    /* render at the on-screen size (never below the logical size, so screenshots keep full detail) */
    int tw = V.dst.w > LOGICAL_W ? V.dst.w : LOGICAL_W;
    int th = (int)lroundf((float)tw * V.lh / LOGICAL_W);
    if (tw != V.tex_w || th != V.tex_h) {
        SDL_Texture *t = target(ren, tw, th);
        if (t) {
            SDL_DestroyTexture(V.scene);
            V.scene = t;
            V.tex_w = tw;
            V.tex_h = th;
        }
    }
    SDL_SetRenderTarget(ren, V.scene);   /* resets viewport and scale for the target */
    SDL_RenderSetScale(ren, (float)V.tex_w / LOGICAL_W, (float)V.tex_h / V.lh);
    SDL_RenderSetViewport(ren, NULL);
}

void view_present(SDL_Renderer *ren, SDL_Texture *backdrop) {
    if (!V.ok) { SDL_RenderPresent(ren); return; }
    SDL_RenderSetViewport(ren, NULL);
    SDL_SetRenderTarget(ren, NULL);
    SDL_RenderSetScale(ren, 1.0f, 1.0f);
    measure_output(ren);
    update_layout();
    bool bars = V.dst.w < V.out_w - 1 || V.dst.h < V.out_h - 1;
#if defined(MF_IOS) || defined(__ANDROID__)
    /* phones (mostly OLED): pure black bars during rhythm gameplay so moving blur never distracts,
       and a subtle dim blur only on menus */
    bool draw_blur = bars && !backdrop;
    const Uint8 blur_mod = 48;
#else
    bool draw_blur = bars;
    const Uint8 blur_mod = 120;
#endif
    if (draw_blur) {   /* two linear downscales make a cheap, stable blur */
        SDL_SetRenderTarget(ren, V.blur1);
        SDL_RenderCopy(ren, backdrop ? backdrop : V.scene, NULL, NULL);
        SDL_SetRenderTarget(ren, V.blur2);
        SDL_RenderCopy(ren, V.blur1, NULL, NULL);
        SDL_SetRenderTarget(ren, NULL);
    }
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    if (draw_blur) {
        float c = fmaxf((float)V.out_w / LOGICAL_W, (float)V.out_h / V.lh);
        SDL_Rect cover = {0, 0, (int)lroundf(LOGICAL_W * c), (int)lroundf(V.lh * c)};
        cover.x = (V.out_w - cover.w) / 2;
        cover.y = (V.out_h - cover.h) / 2;
        SDL_SetTextureColorMod(V.blur2, blur_mod, blur_mod, blur_mod);
        SDL_RenderCopy(ren, V.blur2, NULL, &cover);
    }
    SDL_RenderCopy(ren, V.scene, NULL, &V.dst);
    SDL_RenderPresent(ren);
}

void view_window_to_logical(SDL_Renderer *ren, float wx, float wy, float *lx, float *ly) {
    if (!V.ok) {
        SDL_RenderWindowToLogical(ren, (int)wx, (int)wy, lx, ly);
        return;
    }
    measure_output(ren);
    update_layout();
    int ww = 0, wh = 0;
    SDL_GetWindowSize(SDL_RenderGetWindow(ren), &ww, &wh);
    float px = ww > 0 ? wx * V.out_w / ww : wx, py = wh > 0 ? wy * V.out_h / wh : wy;   /* points -> pixels */
    *lx = (px - V.dst.x) * LOGICAL_W / (float)V.dst.w;
    *ly = (py - V.dst.y) * V.lh / (float)V.dst.h;
}

void view_capture_size(SDL_Renderer *ren, int *w, int *h) {
    if (V.ok) { *w = V.tex_w; *h = V.tex_h; return; }   /* reads the scene target */
    SDL_GetRendererOutputSize(ren, w, h);
}
