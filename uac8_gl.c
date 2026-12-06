#include "uac8_gl.h"
#include "uac8_proto.h"
#include <epoxy/gl.h>
#include <math.h>
#include <string.h>

extern int  uac8_get_active_bus(void);
extern bool uac8_is_updating_ui(void);
extern void uac8_get_meter_chan(int idx, uint8_t *out_val, uint8_t *out_hold, bool *out_over);
extern void uac8_clear_meter_over(int l_idx, int r_idx);
extern void uac8_get_conn_loopback(bool *out_conn, bool *out_lb);

#define MAX_PRIMS 128

typedef struct {
    float x, y, w, h;
    float p0, p1, p2, p3;
    float r0, g0, b0, a0;
    float r1, g1, b1, a1;
    float br, bg, bb, bw;
    float type, glyph, pad0, pad1;
} gl_prim_t;

typedef struct {
    GdkGLContext *ctx;
    GLuint prog, vao, vbo;
    GLint  u_res, u_count, u_data, u_font;
    float  bg_r, bg_g, bg_b;
} gl_ctx_res_t;

static gl_prim_t g_prims[MAX_PRIMS];
static int g_prim_cnt = 0;

/* 5x7 bitmap font (fader scale: 0:+ 1:- 2:0 3:6 4:~[inf]) */
static const GLuint FONT_BITS[5][2] = {
    { 1020032u,   132u }, /* + */
    { 1015808u,     0u }, /* - */
    {  714286u, 14899u }, /* 0 */
    {  492620u, 14897u }, /* 6 */
    {  698368u,    10u }  /* ~ (∞) */
};

static const char *VS_SRC =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "    v_uv = a_pos;\n"
    "    gl_Position = vec4(a_pos * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char *FS_SRC =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "out vec4 frag_col;\n"
    "uniform vec2 u_res;\n"
    "uniform vec4 u_data[128];\n"
    "uniform int u_count;\n"
    "uniform uvec2 u_font[5];\n"
    "\n"
    "float sd_seg(vec2 p, vec2 a, vec2 b) {\n"
    "    vec2 pa = p - a, ba = b - a;\n"
    "    float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);\n"
    "    return length(pa - ba * h);\n"
    "}\n"
    "\n"
    "float sd_tri(vec2 p, vec2 p0, vec2 p1, vec2 p2) {\n"
    "    vec2 e0 = p1 - p0, e1 = p2 - p1, e2 = p0 - p2;\n"
    "    vec2 v0 = p - p0,  v1 = p - p1,  v2 = p - p2;\n"
    "    vec2 pq0 = v0 - e0 * clamp(dot(v0, e0) / dot(e0, e0), 0.0, 1.0);\n"
    "    vec2 pq1 = v1 - e1 * clamp(dot(v1, e1) / dot(e1, e1), 0.0, 1.0);\n"
    "    vec2 pq2 = v2 - e2 * clamp(dot(v2, e2) / dot(e2, e2), 0.0, 1.0);\n"
    "    float s = sign(e0.x * e2.y - e0.y * e2.x);\n"
    "    vec2 d = min(min(vec2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),\n"
    "                     vec2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),\n"
    "                     vec2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));\n"
    "    return -sqrt(d.x) * sign(d.y);\n"
    "}\n"
    "\n"
    "void main() {\n"
    "    vec2 px = vec2(v_uv.x * u_res.x, (1.0 - v_uv.y) * u_res.y);\n"
    "    vec4 out_c = vec4(0.0);\n"
    "    for (int i = 0; i < u_count; i++) {\n"
    "        int base = i * 6;\n"
    "        vec4 b0 = u_data[base + 0];\n"
    "        vec4 b1 = u_data[base + 1];\n"
    "        vec4 c0 = u_data[base + 2];\n"
    "        vec4 c1 = u_data[base + 3];\n"
    "        vec4 bd = u_data[base + 4];\n"
    "        vec4 tp = u_data[base + 5];\n"
    "        int kind = int(tp.x + 0.5);\n"
    "        vec4 col = vec4(0.0);\n"
    "        if (kind == 0) {\n"
    "            vec2 half_s = b0.zw * 0.5;\n"
    "            vec2 d = abs(px - (b0.xy + half_s)) - half_s;\n"
    "            float dist = max(d.x, d.y);\n"
    "            if (dist <= 0.5) {\n"
    "                float t = clamp((px.y - b0.y) / max(b0.w, 1.0), 0.0, 1.0);\n"
    "                vec4 fill = mix(c0, c1, t);\n"
    "                if (bd.w > 0.0 && dist > -bd.w) fill = vec4(bd.rgb, fill.a);\n"
    "                col = vec4(fill.rgb, fill.a * clamp(0.5 - dist, 0.0, 1.0));\n"
    "            }\n"
    "        } else if (kind == 1) {\n"
    "            float dist = length(px - b0.xy) - b0.z;\n"
    "            if (dist <= 1.0) {\n"
    "                float t = clamp(((px.x - b0.x) + (px.y - b0.y)) / max(b0.z * 2.8, 1.0) + 0.5, 0.0, 1.0);\n"
    "                vec4 fill = mix(c0, c1, t);\n"
    "                if (bd.w > 0.0 && dist > -bd.w) fill = vec4(bd.rgb, fill.a);\n"
    "                col = vec4(fill.rgb, fill.a * clamp(0.7 - dist, 0.0, 1.0));\n"
    "            }\n"
    "        } else if (kind == 2) {\n"
    "            vec2 rel = px - b0.xy;\n"
    "            float r_dist = abs(length(rel) - b0.z) - b0.w * 0.5;\n"
    "            float ang = atan(rel.y, rel.x);\n"
    "            if (ang < 0.0) ang += 6.2831853;\n"
    "            bool in_ang = (ang >= b1.x || ang <= b1.y);\n"
    "            if (in_ang && r_dist <= 0.7) {\n"
    "                col = vec4(c0.rgb, c0.a * clamp(0.6 - r_dist, 0.0, 1.0));\n"
    "            }\n"
    "        } else if (kind == 3) {\n"
    "            float dist = sd_seg(px, b0.xy, b0.zw) - b1.x * 0.5;\n"
    "            if (dist <= 0.7) {\n"
    "                col = vec4(c0.rgb, c0.a * clamp(0.6 - dist, 0.0, 1.0));\n"
    "            }\n"
    "        } else if (kind == 4) {\n"
    "            vec2 rel = (px - b0.xy) / b0.zw;\n"
    "            if (rel.x >= 0.0 && rel.x < 1.0 && rel.y >= 0.0 && rel.y < 1.0) {\n"
    "                int gx = int(rel.x * 5.0);\n"
    "                int gy = int(rel.y * 7.0);\n"
    "                int bit = gy * 5 + gx;\n"
    "                uvec2 gb = u_font[clamp(int(tp.y + 0.5), 0, 4)];\n"
    "                uint word = (bit < 20) ? gb.x : gb.y;\n"
    "                uint shift = uint((bit < 20) ? bit : (bit - 20));\n"
    "                if (((word >> shift) & 1u) != 0u) col = c0;\n"
    "            }\n"
    "        } else if (kind == 5) {\n"
    "            float dist = sd_tri(px, b0.xy, b0.zw, b1.xy);\n"
    "            if (dist <= 0.7) {\n"
    "                col = vec4(c0.rgb, c0.a * clamp(0.6 - dist, 0.0, 1.0));\n"
    "            }\n"
    "        }\n"
    "        out_c = mix(out_c, col, col.a);\n"
    "    }\n"
    "    frag_col = out_c;\n"
    "}\n";

static GLuint compile_sh(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

static gl_ctx_res_t *ensure_ctx_res(GtkWidget *w, float bg_r, float bg_g, float bg_b)
{
    gl_ctx_res_t *res = g_object_get_data(G_OBJECT(w), "gl_ctx_res");
    if (!res) {
        res = g_new0(gl_ctx_res_t, 1);
        res->bg_r = bg_r;
        res->bg_g = bg_g;
        res->bg_b = bg_b;
        g_object_set_data_full(G_OBJECT(w), "gl_ctx_res", res, g_free);
    }
    GdkGLContext *cur_ctx = gtk_gl_area_get_context(GTK_GL_AREA(w));
    if (cur_ctx && (res->prog == 0 || res->ctx != cur_ctx)) {
        res->ctx = cur_ctx;
        GLuint vs = compile_sh(GL_VERTEX_SHADER, VS_SRC);
        GLuint fs = compile_sh(GL_FRAGMENT_SHADER, FS_SRC);
        res->prog = glCreateProgram();
        glAttachShader(res->prog, vs);
        glAttachShader(res->prog, fs);
        glLinkProgram(res->prog);
        glDeleteShader(vs);
        glDeleteShader(fs);

        res->u_res   = glGetUniformLocation(res->prog, "u_res");
        res->u_count = glGetUniformLocation(res->prog, "u_count");
        res->u_data  = glGetUniformLocation(res->prog, "u_data");
        res->u_font  = glGetUniformLocation(res->prog, "u_font");

        const float quad[12] = { 0,0, 1,0, 1,1, 0,0, 1,1, 0,1 };
        glGenVertexArrays(1, &res->vao);
        glGenBuffers(1, &res->vbo);
        glBindVertexArray(res->vao);
        glBindBuffer(GL_ARRAY_BUFFER, res->vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    }
    return res;
}

static void on_gl_realize(GtkWidget *w, gpointer d)
{
    (void)d;
    gtk_gl_area_make_current(GTK_GL_AREA(w));
    if (gtk_gl_area_get_error(GTK_GL_AREA(w)) != NULL) return;
    gl_ctx_res_t *res = g_object_get_data(G_OBJECT(w), "gl_ctx_res");
    if (res) ensure_ctx_res(w, res->bg_r, res->bg_g, res->bg_b);
}

static void on_gl_resize(GtkWidget *w, gint width, gint height, gpointer d)
{
    (void)width; (void)height; (void)d;
    gtk_gl_area_queue_render(GTK_GL_AREA(w));
}

static void on_gl_unrealize(GtkWidget *w, gpointer d)
{
    (void)d;
    gl_ctx_res_t *res = g_object_get_data(G_OBJECT(w), "gl_ctx_res");
    if (!res || res->prog == 0) return;
    gtk_gl_area_make_current(GTK_GL_AREA(w));
    if (res->vbo)  { glDeleteBuffers(1, &res->vbo); res->vbo = 0; }
    if (res->vao)  { glDeleteVertexArrays(1, &res->vao); res->vao = 0; }
    if (res->prog) { glDeleteProgram(res->prog); res->prog = 0; }
    res->ctx = NULL;
}

static void on_gl_state_flags(GtkWidget *w, GtkStateFlags prev, gpointer d) { (void)prev; (void)d; gtk_gl_area_queue_render(GTK_GL_AREA(w)); }

static void setup_gl_widget(GtkWidget *gl, float bg_r, float bg_g, float bg_b)
{
    gtk_gl_area_set_required_version(GTK_GL_AREA(gl), 3, 3);
    gtk_gl_area_set_has_alpha(GTK_GL_AREA(gl), FALSE);
    gtk_gl_area_set_auto_render(GTK_GL_AREA(gl), TRUE);
    ensure_ctx_res(gl, bg_r, bg_g, bg_b);
    g_signal_connect(gl, "realize", G_CALLBACK(on_gl_realize), NULL);
    g_signal_connect(gl, "resize", G_CALLBACK(on_gl_resize), NULL);
    g_signal_connect(gl, "unrealize", G_CALLBACK(on_gl_unrealize), NULL);
    g_signal_connect(gl, "state-flags-changed", G_CALLBACK(on_gl_state_flags), NULL);
}

static void begin_frame(GtkWidget *w, int *out_lw, int *out_lh, int *out_pw, int *out_ph)
{
    GtkAllocation a;
    gtk_widget_get_allocation(w, &a);
    int sc = gtk_widget_get_scale_factor(w);
    *out_lw = a.width; *out_lh = a.height;
    *out_pw = a.width * sc; *out_ph = a.height * sc;
    g_prim_cnt = 0;
}

static void flush_prims(GtkWidget *w, int lw, int lh, int pw, int ph)
{
    if (lw <= 0 || lh <= 0 || pw <= 0 || ph <= 0) { g_prim_cnt = 0; return; }
    if (gtk_gl_area_get_error(GTK_GL_AREA(w)) != NULL) { g_prim_cnt = 0; return; }

    gl_ctx_res_t *res = ensure_ctx_res(w, 0.84f, 0.85f, 0.87f);
    if (!res || res->prog == 0) { g_prim_cnt = 0; return; }

    glViewport(0, 0, pw, ph);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    if (!gtk_widget_is_sensitive(w) && res->bg_r > 0.80f) glClearColor(0.784f, 0.796f, 0.824f, 1.0f); else glClearColor(res->bg_r, res->bg_g, res->bg_b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glUseProgram(res->prog);
    glBindVertexArray(res->vao);
    glUniform2f(res->u_res, (float)lw, (float)lh);
    glUniform2uiv(res->u_font, 5, &FONT_BITS[0][0]);

    int idx = 0;
    while (idx < g_prim_cnt) {
        int batch = g_prim_cnt - idx;
        if (batch > 21) batch = 21;
        glUniform1i(res->u_count, batch);
        glUniform4fv(res->u_data, batch * 6, (const float *)&g_prims[idx]);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        idx += batch;
    }
    glBindVertexArray(0);
    glUseProgram(0);
    g_prim_cnt = 0;
}

static void push_rect(float x, float y, float w, float h,
                      float r0, float g0, float b0, float a0,
                      float r1, float g1, float b1, float a1,
                      float br, float bg, float bb, float bw)
{
    if (g_prim_cnt >= MAX_PRIMS) return;
    g_prims[g_prim_cnt++] = (gl_prim_t){
        x, y, w, h, 0,0,0,0, r0,g0,b0,a0, r1,g1,b1,a1, br,bg,bb,bw, 0.0f,0,0,0
    };
}

static void push_circle(float cx, float cy, float r,
                        float r0, float g0, float b0, float a0,
                        float r1, float g1, float b1, float a1,
                        float br, float bg, float bb, float bw)
{
    if (g_prim_cnt >= MAX_PRIMS) return;
    g_prims[g_prim_cnt++] = (gl_prim_t){
        cx, cy, r, 0, 0,0,0,0, r0,g0,b0,a0, r1,g1,b1,a1, br,bg,bb,bw, 1.0f,0,0,0
    };
}

static void push_arc(float cx, float cy, float r, float thick, float a_start, float a_end,
                     float cr, float cg, float cb, float ca)
{
    if (g_prim_cnt >= MAX_PRIMS) return;
    g_prims[g_prim_cnt++] = (gl_prim_t){
        cx, cy, r, thick, a_start, a_end, 0,0, cr,cg,cb,ca, cr,cg,cb,ca, 0,0,0,0, 2.0f,0,0,0
    };
}

static void push_line(float x0, float y0, float x1, float y1, float thick,
                      float cr, float cg, float cb, float ca)
{
    if (g_prim_cnt >= MAX_PRIMS) return;
    g_prims[g_prim_cnt++] = (gl_prim_t){
        x0, y0, x1, y1, thick, 0,0,0, cr,cg,cb,ca, cr,cg,cb,ca, 0,0,0,0, 3.0f,0,0,0
    };
}

static void push_tri(float x0, float y0, float x1, float y1, float x2, float y2,
                     float cr, float cg, float cb, float ca)
{
    if (g_prim_cnt >= MAX_PRIMS) return;
    g_prims[g_prim_cnt++] = (gl_prim_t){
        x0, y0, x1, y1, x2, y2, 0,0, cr,cg,cb,ca, cr,cg,cb,ca, 0,0,0,0, 5.0f,0,0,0
    };
}

static int char_to_glyph(char c)
{
    switch (c) {
        case '+': return 0; case '-': return 1; case '0': return 2;
        case '6': return 3; case '~': return 4; default:  return -1;
    }
}

static void push_text(float x, float y, float scale, const char *s, float cr, float cg, float cb)
{
    float gw = 5.0f * scale, gh = 7.0f * scale, adv = 6.0f * scale;
    for (int i = 0; s[i]; i++) {
        int g = char_to_glyph(s[i]);
        if (g >= 0 && g_prim_cnt < MAX_PRIMS) {
            g_prims[g_prim_cnt++] = (gl_prim_t){
                x + i * adv, y, gw, gh, 0,0,0,0, cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0,0,0,0, 4.0f,(float)g,0,0
            };
        }
    }
}

/* ================= 1. Rotary Knob ================= */
typedef struct {
    double val, acc_v, min_v, max_v, def_v, last_y;
    int steps, id;
    bool silver, dragging;
    void (*cb)(int id, double val);
} gl_knob_t;

void gl_knob_set_val(GtkWidget *w, double v)
{
    gl_knob_t *k = g_object_get_data(G_OBJECT(w), "gl_knob");
    if (!k || k->dragging) return;
    k->val = v < k->min_v ? k->min_v : (v > k->max_v ? k->max_v : v);
    k->acc_v = k->val;
    gtk_gl_area_queue_render(GTK_GL_AREA(w));
}

static gboolean on_gl_knob_render(GtkGLArea *area, GdkGLContext *ctx, gpointer d)
{
    (void)ctx;
    gl_knob_t *k = (gl_knob_t *)d;
    int lw, lh, pw, ph;
    begin_frame(GTK_WIDGET(area), &lw, &lh, &pw, &ph);

    float cx = lw * 0.5f, cy = lh * 0.5f + (k->steps == 8 ? 4.0f : 0.0f);
    float r = (k->steps == 8) ? 23.0f : (fminf((float)lw, (float)lh) * 0.40f);
    int cur = (int)lround(k->val);
    bool sens = gtk_widget_is_sensitive(GTK_WIDGET(area));

    if (k->steps == 8) {
        /* 8-step EFFECT rotary: clean white arc + 4 group dividers + indicator dots */
        push_arc(cx, cy, r + 8.5f, 8.0f, 0.72f * (float)M_PI, 0.28f * (float)M_PI,
                 0.93f, 0.94f, 0.96f, 0.95f);
        for (int i = 0; i < 8; i++) {
            float ang = (0.76f + (i / 7.0f) * 1.48f) * (float)M_PI;
            bool act = (cur == i);
            float dx = cx + cosf(ang) * (r + 8.5f);
            float dy = cy + sinf(ang) * (r + 8.5f);
            push_circle(dx, dy, act ? 2.7f : 1.7f,
                        act ? 0.98f : 0.36f, act ? 0.48f : 0.38f, act ? 0.0f : 0.42f, 1.0f,
                        act ? 0.98f : 0.36f, act ? 0.48f : 0.38f, act ? 0.0f : 0.42f, 1.0f,
                        0,0,0,0);
            if (i == 1 || i == 3 || i == 5) {
                float sang = (0.76f + ((i + 0.5f) / 7.0f) * 1.48f) * (float)M_PI;
                push_line(cx + cosf(sang) * (r + 4.5f), cy + sinf(sang) * (r + 4.5f),
                          cx + cosf(sang) * (r + 12.5f), cy + sinf(sang) * (r + 12.5f),
                          1.2f, 0.35f, 0.37f, 0.40f, 1.0f);
            }
        }
    } else {
        push_arc(cx, cy, r + 2.8f, 1.3f, 0.75f * (float)M_PI, 0.25f * (float)M_PI,
                 sens ? 0.38f : 0.62f, sens ? 0.40f : 0.64f, sens ? 0.44f : 0.68f, 1.0f);
    }

    float norm = (k->max_v > k->min_v) ? (float)((k->val - k->min_v) / (k->max_v - k->min_v)) : 0.0f;
    float ang = ((k->steps == 8 ? 0.76f : 0.75f) + norm * (k->steps == 8 ? 1.48f : 1.50f)) * (float)M_PI;

    if (sens) push_circle(cx, cy + 1.5f, r, 0,0,0,0.38f, 0,0,0,0.38f, 0,0,0,0);
    if (!sens) {
        push_circle(cx, cy, r, 0.79f,0.81f,0.84f,1.0f, 0.69f,0.71f,0.75f,1.0f, 0.56f,0.58f,0.62f,1.0f);
        push_line(cx + cosf(ang) * (r * 0.22f), cy + sinf(ang) * (r * 0.22f), cx + cosf(ang) * (r * 0.90f), cy + sinf(ang) * (r * 0.90f), 2.0f, 0.52f, 0.54f, 0.58f, 1.0f);
    } else if (k->silver) {
        push_circle(cx, cy, r, 0.98f,0.99f,1.00f,1.0f, 0.54f,0.57f,0.62f,1.0f, 0.16f,0.17f,0.19f,1.0f);
        push_circle(cx, cy, r * 0.76f, 0.86f,0.88f,0.91f,0.65f, 0.66f,0.69f,0.74f,0.65f, 0,0,0,0);
        push_line(cx + cosf(ang) * (r * 0.20f), cy + sinf(ang) * (r * 0.20f),
                  cx + cosf(ang) * (r * 0.90f), cy + sinf(ang) * (r * 0.90f),
                  2.2f, 0.10f, 0.11f, 0.13f, 1.0f);
    } else {
        push_circle(cx, cy, r, 0.34f,0.36f,0.40f,1.0f, 0.09f,0.10f,0.12f,1.0f, 0.10f,0.11f,0.13f,1.0f);
        push_line(cx + cosf(ang) * (r * 0.22f), cy + sinf(ang) * (r * 0.22f),
                  cx + cosf(ang) * (r * 0.90f), cy + sinf(ang) * (r * 0.90f),
                  2.2f, 0.97f, 0.98f, 1.00f, 1.0f);
    }

    flush_prims(GTK_WIDGET(area), lw, lh, pw, ph);
    return TRUE;
}

static void knob_notify(GtkWidget *w, gl_knob_t *k, double nv)
{
    if (nv < k->min_v) nv = k->min_v;
    if (nv > k->max_v) nv = k->max_v;
    k->acc_v = nv;
    double qv = (k->steps > 0) ? round(nv) : nv;
    if (fabs(qv - k->val) > 1e-6) {
        k->val = qv;
        gtk_gl_area_queue_render(GTK_GL_AREA(w));
        if (k->cb && !uac8_is_updating_ui()) k->cb(k->id, k->val);
    }
}

static gboolean on_gl_knob_press(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    if (!gtk_widget_is_sensitive(w)) return FALSE;
    gl_knob_t *k = (gl_knob_t *)d;
    if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
        k->dragging = false;
        knob_notify(w, k, k->def_v);
        return TRUE;
    }
    if (ev->button == 1) {
        k->dragging = true;
        k->last_y = ev->y;
        k->acc_v = k->val;
    }
    return TRUE;
}

static gboolean on_gl_knob_rel(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    (void)w; (void)ev;
    ((gl_knob_t *)d)->dragging = false;
    return TRUE;
}

static gboolean on_gl_knob_mot(GtkWidget *w, GdkEventMotion *ev, gpointer d)
{
    gl_knob_t *k = (gl_knob_t *)d;
    if (k->dragging) {
        double sens = (k->steps > 0) ? 90.0 : 120.0;
        if (ev->state & GDK_SHIFT_MASK) sens *= 5.0;
        double dy = k->last_y - ev->y;
        k->last_y = ev->y;
        knob_notify(w, k, k->acc_v + (dy / sens) * (k->max_v - k->min_v));
    }
    return TRUE;
}

static gboolean on_gl_knob_scr(GtkWidget *w, GdkEventScroll *ev, gpointer d)
{
    if (!gtk_widget_is_sensitive(w)) return FALSE;
    gl_knob_t *k = (gl_knob_t *)d;
    bool fine = (ev->state & GDK_SHIFT_MASK) != 0;
    double step = (k->steps > 0) ? 1.0 : (fine ? 1.0 : ((k->max_v - k->min_v) > 100.0 ? 4.0 : 2.0));
    double dy = (ev->direction == GDK_SCROLL_UP) ? 1.0 : (ev->direction == GDK_SCROLL_DOWN ? -1.0 : -ev->delta_y);
    if (dy != 0.0) knob_notify(w, k, k->val + (dy > 0 ? step : -step));
    return TRUE;
}

GtkWidget *gl_mk_knob(double min_v, double max_v, double def_v, int steps, bool silver,
                      int w_px, int h_px, void (*cb)(int, double), int id)
{
    GtkWidget *gl = gtk_gl_area_new();
    setup_gl_widget(gl, 0.85f, 0.86f, 0.88f);
    gtk_widget_set_size_request(gl, w_px, h_px);
    gtk_widget_set_halign(gl, GTK_ALIGN_CENTER);
    gtk_widget_add_events(gl, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK | GDK_SCROLL_MASK);

    gl_knob_t *k = g_new0(gl_knob_t, 1);
    *k = (gl_knob_t){ def_v, def_v, min_v, max_v, def_v, 0, steps, id, silver, false, cb };
    g_object_set_data_full(G_OBJECT(gl), "gl_knob", k, g_free);
    g_signal_connect(gl, "render", G_CALLBACK(on_gl_knob_render), k);
    g_signal_connect(gl, "button-press-event", G_CALLBACK(on_gl_knob_press), k);
    g_signal_connect(gl, "button-release-event", G_CALLBACK(on_gl_knob_rel), k);
    g_signal_connect(gl, "motion-notify-event", G_CALLBACK(on_gl_knob_mot), k);
    g_signal_connect(gl, "scroll-event", G_CALLBACK(on_gl_knob_scr), k);
    return gl;
}

/* ================= 2. Vertical Fader ================= */
typedef struct {
    int val, max_v, def_v, id;
    double acc_v, last_y;
    bool dragging;
    void (*cb)(int id, int val);
} gl_fader_t;

void gl_fader_set_val(GtkWidget *w, int v)
{
    gl_fader_t *f = g_object_get_data(G_OBJECT(w), "gl_fader");
    if (!f || f->dragging) return;
    f->val = v < 0 ? 0 : (v > f->max_v ? f->max_v : v);
    f->acc_v = f->val;
    gtk_gl_area_queue_render(GTK_GL_AREA(w));
}

static gboolean on_gl_fader_render(GtkGLArea *area, GdkGLContext *ctx, gpointer d)
{
    (void)ctx;
    gl_fader_t *f = (gl_fader_t *)d;
    int lw, lh, pw, ph;
    begin_frame(GTK_WIDGET(area), &lw, &lh, &pw, &ph);

    float top = 11.0f, bot = (float)lh - 11.0f, span = bot - top;
    float tx = lw * 0.5f + 5.0f;
    bool sens = gtk_widget_is_sensitive(GTK_WIDGET(area));
    float tc_r = sens ? 0.12f : 0.56f, tc_g = sens ? 0.13f : 0.58f, tc_b = sens ? 0.15f : 0.62f;

    for (int i = 0; i <= 10; i++) {
        float y = top + (span * i) / 10.0f;
        push_line(tx - 9.0f, y, tx + 8.0f, y, 1.0f, sens ? 0.42f : 0.66f, sens ? 0.44f : 0.68f, sens ? 0.48f : 0.72f, 1.0f);
    }

    if (f->max_v == 200) {
        float y0 = bot - (150.0f / 200.0f) * span;
        push_line(tx - 10.0f, y0, tx + 9.0f, y0, 1.4f, sens ? 0.85f : 0.60f, sens ? 0.40f : 0.62f, sens ? 0.05f : 0.66f, 1.0f);
        push_text(1.0f, top - 3.5f, 1.0f, "+6", tc_r, tc_g, tc_b);
        push_text(4.0f, y0  - 3.5f, 1.0f, "0",  tc_r, tc_g, tc_b);
    } else {
        push_text(4.0f, top - 3.5f, 1.0f, "0",  tc_r, tc_g, tc_b);
    }
    push_text(1.0f, bot - 3.5f, 1.0f, "-~", tc_r, tc_g, tc_b);

    push_rect(tx - 2.0f, top, 4.0f, span, sens ? 0.07f : 0.60f, sens ? 0.08f : 0.62f, sens ? 0.09f : 0.66f, 1.0f, sens ? 0.07f : 0.60f, sens ? 0.08f : 0.62f, sens ? 0.09f : 0.66f, 1.0f, 0,0,0,0);

    float cy = bot - ((float)f->val / f->max_v) * span;
    push_rect(tx - 7.5f, cy - 9.0f, 15.0f, 18.0f,
              sens ? 0.96f : 0.80f, sens ? 0.97f : 0.82f, sens ? 0.99f : 0.85f, 1.0f, sens ? 0.44f : 0.70f, sens ? 0.47f : 0.72f, sens ? 0.52f : 0.76f, 1.0f, sens ? 0.14f : 0.56f, sens ? 0.15f : 0.58f, sens ? 0.18f : 0.62f, 1.0f);
    push_line(tx - 6.5f, cy, tx + 6.5f, cy, 1.8f, sens ? 0.08f : 0.52f, sens ? 0.09f : 0.54f, sens ? 0.11f : 0.58f, 1.0f);

    flush_prims(GTK_WIDGET(area), lw, lh, pw, ph);
    return TRUE;
}

static void fader_apply(GtkWidget *w, gl_fader_t *f, double nv)
{
    if (nv < 0.0) nv = 0.0;
    if (nv > f->max_v) nv = f->max_v;
    f->acc_v = nv;
    int iv = (int)lround(nv);
    if (iv != f->val) {
        f->val = iv;
        gtk_gl_area_queue_render(GTK_GL_AREA(w));
        if (f->cb && !uac8_is_updating_ui()) f->cb(f->id, f->val);
    }
}

static gboolean on_gl_fader_press(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    if (!gtk_widget_is_sensitive(w)) return FALSE;
    gl_fader_t *f = (gl_fader_t *)d;
    if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
        f->dragging = false;
        fader_apply(w, f, f->def_v);
        return TRUE;
    }
    if (ev->button == 1) {
        GtkAllocation a; gtk_widget_get_allocation(w, &a);
        double top = 11.0, bot = a.height - 11.0, span = bot - top;
        double cy = bot - ((double)f->val / f->max_v) * span;
        f->dragging = true;
        f->last_y = ev->y;
        if (fabs(ev->y - cy) > 12.0 && !(ev->state & GDK_SHIFT_MASK))
            fader_apply(w, f, ((bot - ev->y) / span) * f->max_v);
        else
            f->acc_v = f->val;
    }
    return TRUE;
}

static gboolean on_gl_fader_rel(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    (void)w; (void)ev;
    ((gl_fader_t *)d)->dragging = false;
    return TRUE;
}

static gboolean on_gl_fader_mot(GtkWidget *w, GdkEventMotion *ev, gpointer d)
{
    gl_fader_t *f = (gl_fader_t *)d;
    if (f->dragging) {
        GtkAllocation a; gtk_widget_get_allocation(w, &a);
        double span = (a.height - 22.0);
        if (span < 20.0) span = 20.0;
        if (ev->state & GDK_SHIFT_MASK) span *= 5.0;
        double dy = f->last_y - ev->y;
        f->last_y = ev->y;
        fader_apply(w, f, f->acc_v + (dy / span) * f->max_v);
    }
    return TRUE;
}

static gboolean on_gl_fader_scr(GtkWidget *w, GdkEventScroll *ev, gpointer d)
{
    if (!gtk_widget_is_sensitive(w)) return FALSE;
    gl_fader_t *f = (gl_fader_t *)d;
    int step = (ev->state & GDK_SHIFT_MASK) ? 1 : 3;
    double dy = (ev->direction == GDK_SCROLL_UP) ? 1.0 : (ev->direction == GDK_SCROLL_DOWN ? -1.0 : -ev->delta_y);
    if (dy != 0.0) fader_apply(w, f, f->val + (dy > 0 ? step : -step));
    return TRUE;
}

GtkWidget *gl_mk_fader(int max_v, int def_v, int h_px, void (*cb)(int, int), int id)
{
    GtkWidget *gl = gtk_gl_area_new();
    setup_gl_widget(gl, 0.84f, 0.85f, 0.87f);
    gtk_widget_set_size_request(gl, 36, h_px);
    gtk_widget_set_halign(gl, GTK_ALIGN_CENTER);
    gtk_widget_add_events(gl, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK | GDK_SCROLL_MASK);

    gl_fader_t *f = g_new0(gl_fader_t, 1);
    *f = (gl_fader_t){ def_v, max_v, def_v, id, def_v, 0, false, cb };
    g_object_set_data_full(G_OBJECT(gl), "gl_fader", f, g_free);
    g_signal_connect(gl, "render", G_CALLBACK(on_gl_fader_render), f);
    g_signal_connect(gl, "button-press-event", G_CALLBACK(on_gl_fader_press), f);
    g_signal_connect(gl, "button-release-event", G_CALLBACK(on_gl_fader_rel), f);
    g_signal_connect(gl, "motion-notify-event", G_CALLBACK(on_gl_fader_mot), f);
    g_signal_connect(gl, "scroll-event", G_CALLBACK(on_gl_fader_scr), f);
    return gl;
}

/* ================= 3. 8-Segment LED Meter ================= */
static gboolean on_gl_meter_render(GtkGLArea *area, GdkGLContext *ctx, gpointer d)
{
    (void)ctx;
    meter_cfg_t *m = (meter_cfg_t *)d;
    int lw, lh, pw, ph;
    begin_frame(GTK_WIDGET(area), &lw, &lh, &pw, &ph);

    int li = m->l_idx, ri = m->r_idx;
    if (li == -2) { li = 46 + uac8_get_active_bus() * 2; ri = li + 1; }
    bool st = (ri >= 0);

    uint8_t vl = 0, hl = 0, vr = 0, hr = 0;
    bool ol = false, or_ = false;
    uac8_get_meter_chan(li, &vl, &hl, &ol);
    if (st) uac8_get_meter_chan(ri, &vr, &hr, &or_);
    bool sens = gtk_widget_is_sensitive(GTK_WIDGET(area));
    if (!sens) { vl = hl = vr = hr = 0; ol = or_ = false; }

    push_rect(0, 0, (float)lw, (float)lh,
              sens ? 0.06f : 0.36f, sens ? 0.07f : 0.38f, sens ? 0.08f : 0.42f, 1.0f,
              sens ? 0.06f : 0.36f, sens ? 0.07f : 0.38f, sens ? 0.08f : 0.42f, 1.0f,
              0.24f, 0.26f, 0.30f, 1.0f);

    float pad_x = 3.0f, pad_y = 3.0f, gap = 3.0f;
    float inner_w = (float)lw - pad_x * 2.0f;
    float sh = ((float)lh - pad_y * 2.0f) / 8.0f;
    float bw = st ? ((inner_w - gap) * 0.5f) : inner_w;

    for (int c = 0; c < (st ? 2 : 1); c++) {
        uint8_t v = (c == 0) ? vl : vr;
        uint8_t h = (c == 0) ? hl : hr;
        bool ov   = (c == 0) ? ol : or_;
        float bx  = pad_x + c * (bw + gap);

        for (int s = 0; s < 8; s++) {
            float y = (float)lh - pad_y - (s + 1) * sh;
            bool on = (s == 7) ? (ov || v >= 8)
                               : ((s < v) || (h > 0 && h <= 7 && s == h - 1));

            float cr, cg, cb;
            if (on) {
                if (s == 7)      { cr = 1.00f; cg = 0.14f; cb = 0.14f; }
                else if (s == 6) { cr = 1.00f; cg = 0.66f; cb = 0.06f; }
                else if (s == 5) { cr = 0.78f; cg = 0.96f; cb = 0.12f; }
                else             { cr = 0.12f; cg = 0.92f; cb = 0.30f; }
            } else {
                if (s == 7)      { cr = 0.26f; cg = 0.11f; cb = 0.11f; }
                else if (s == 6) { cr = 0.25f; cg = 0.19f; cb = 0.09f; }
                else             { cr = 0.12f; cg = 0.22f; cb = 0.15f; }
            }
            if (!sens) { cr = 0.44f; cg = 0.46f; cb = 0.50f; }
            push_rect(bx, y + 1.0f, bw, sh - 2.0f, cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0,0,0,0);
        }
    }

    flush_prims(GTK_WIDGET(area), lw, lh, pw, ph);
    return TRUE;
}

static gboolean on_gl_meter_click(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    (void)ev;
    meter_cfg_t *m = (meter_cfg_t *)d;
    int li = m->l_idx, ri = m->r_idx;
    if (li == -2) { li = 46 + uac8_get_active_bus() * 2; ri = li + 1; }
    uac8_clear_meter_over(li, ri);
    gtk_gl_area_queue_render(GTK_GL_AREA(w));
    return TRUE;
}

GtkWidget *gl_mk_meter(meter_cfg_t *cfg, int w_px, int h_px)
{
    GtkWidget *gl = gtk_gl_area_new();
    setup_gl_widget(gl, 0.06f, 0.07f, 0.08f);
    gtk_widget_set_size_request(gl, w_px, h_px);
    gtk_widget_set_halign(gl, GTK_ALIGN_CENTER);
    gtk_widget_add_events(gl, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(gl, "render", G_CALLBACK(on_gl_meter_render), cfg);
    g_signal_connect(gl, "button-press-event", G_CALLBACK(on_gl_meter_click), cfg);
    return gl;
}

/* ================= 4. Generic OpenGL LED (CLIP / SR / CLOCK) ================= */
typedef struct {
    bool square;
    float r, g, b;
    bool (*query_fn)(int id);
    void (*click_fn)(int id);
    int id;
} gl_led_t;

static gboolean on_gl_led_render(GtkGLArea *area, GdkGLContext *ctx, gpointer d)
{
    (void)ctx;
    gl_led_t *l = (gl_led_t *)d;
    int lw, lh, pw, ph;
    begin_frame(GTK_WIDGET(area), &lw, &lh, &pw, &ph);

    bool on = l->query_fn ? l->query_fn(l->id) : false;
    float cr = on ? l->r : 0.25f;
    float cg = on ? l->g : 0.22f;
    float cb = on ? l->b : 0.22f;

    if (l->square) {
        push_rect(1.0f, 1.0f, (float)lw - 2.0f, (float)lh - 2.0f,
                  cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0.12f,0.13f,0.15f,1.0f);
    } else {
        push_circle((float)lw * 0.5f, (float)lh * 0.5f, fminf((float)lw, (float)lh) * 0.42f,
                    cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0.12f,0.12f,0.14f,0.8f);
    }
    flush_prims(GTK_WIDGET(area), lw, lh, pw, ph);
    return TRUE;
}

static gboolean on_gl_led_press(GtkWidget *w, GdkEventButton *ev, gpointer d)
{
    (void)ev;
    gl_led_t *l = (gl_led_t *)d;
    if (l->click_fn) {
        l->click_fn(l->id);
        gtk_gl_area_queue_render(GTK_GL_AREA(w));
    }
    return TRUE;
}

GtkWidget *gl_mk_led(int w_px, int h_px, bool square, float r, float g, float b,
                     bool (*query_fn)(int id), void (*click_fn)(int id), int id)
{
    GtkWidget *gl = gtk_gl_area_new();
    setup_gl_widget(gl, 0.85f, 0.86f, 0.88f);
    gtk_widget_set_size_request(gl, w_px, h_px);
    gl_led_t *l = g_new0(gl_led_t, 1);
    *l = (gl_led_t){ square, r, g, b, query_fn, click_fn, id };
    g_object_set_data_full(G_OBJECT(gl), "gl_led", l, g_free);
    g_signal_connect(gl, "render", G_CALLBACK(on_gl_led_render), l);
    if (click_fn) {
        gtk_widget_add_events(gl, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(gl, "button-press-event", G_CALLBACK(on_gl_led_press), l);
    }
    return gl;
}

/* ================= 5. COMPUTER Laptop Icon ================= */
static gboolean on_gl_laptop_render(GtkGLArea *area, GdkGLContext *ctx, gpointer d)
{
    (void)ctx; (void)d;
    int lw, lh, pw, ph;
    begin_frame(GTK_WIDGET(area), &lw, &lh, &pw, &ph);

    bool conn = false, lb = false;
    uac8_get_conn_loopback(&conn, &lb);

    float cx = lw * 0.5f, cy = 14.5f;
    float cr = conn ? 0.98f : 0.55f, cg = conn ? 0.55f : 0.58f, cb = conn ? 0.08f : 0.63f;
    float lr = lb   ? 0.98f : 0.55f, lg = lb   ? 0.55f : 0.58f, lb_b = lb ? 0.08f : 0.63f;

    /* Left: INPUT -> PC */
    push_line(cx - 63.0f, cy, cx - 44.0f, cy, 2.2f, cr, cg, cb, 1.0f);
    push_line(cx - 36.0f, cy, cx - 23.0f, cy, 2.2f, cr, cg, cb, 1.0f);
    push_tri(cx - 24.0f, cy - 4.5f, cx - 24.0f, cy + 4.5f, cx - 17.5f, cy, cr, cg, cb, 1.0f);
    push_circle(cx - 40.0f, cy, 3.8f,
                conn ? 0.98f : 0.26f, conn ? 0.55f : 0.22f, conn ? 0.08f : 0.20f, 1.0f,
                conn ? 0.75f : 0.18f, conn ? 0.35f : 0.16f, conn ? 0.02f : 0.15f, 1.0f,
                0.15f, 0.16f, 0.18f, 1.0f);

    /* Bottom: PC -> DAW 1/2 */
    push_line(cx, cy + 11.5f, cx, cy + 17.5f, 2.2f, cr, cg, cb, 1.0f);
    push_tri(cx - 4.5f, cy + 16.5f, cx + 4.5f, cy + 16.5f, cx, cy + 22.5f, cr, cg, cb, 1.0f);

    /* Right: MAIN OUT -> LOOPBACK U-turn -> PC */
    push_line(cx + 26.0f, cy + 18.5f, cx + 58.0f, cy + 18.5f, 2.0f, lr, lg, lb_b, 1.0f);
    push_line(cx + 58.0f, cy + 18.5f, cx + 58.0f, cy, 2.0f, lr, lg, lb_b, 1.0f);
    push_line(cx + 58.0f, cy, cx + 44.0f, cy, 2.2f, lr, lg, lb_b, 1.0f);
    push_line(cx + 36.0f, cy, cx + 23.0f, cy, 2.2f, lr, lg, lb_b, 1.0f);
    push_tri(cx + 24.0f, cy - 4.5f, cx + 24.0f, cy + 4.5f, cx + 17.5f, cy, lr, lg, lb_b, 1.0f);
    push_circle(cx + 40.0f, cy, 3.8f,
                lb ? 0.98f : 0.26f, lb ? 0.55f : 0.22f, lb ? 0.08f : 0.20f, 1.0f,
                lb ? 0.75f : 0.18f, lb ? 0.35f : 0.16f, lb ? 0.02f : 0.15f, 1.0f,
                0.15f, 0.16f, 0.18f, 1.0f);

    /* Laptop */
    push_rect(cx - 16.0f, cy - 10.5f, 32.0f, 18.0f,
              0.38f, 0.40f, 0.44f, 1.0f, 0.22f, 0.24f, 0.27f, 1.0f, 0.10f, 0.11f, 0.13f, 1.0f);
    push_rect(cx - 13.5f, cy - 8.0f, 27.0f, 13.0f,
              0.55f, 0.58f, 0.62f, 1.0f, 0.32f, 0.34f, 0.38f, 1.0f, 0, 0, 0, 0);
    push_rect(cx - 20.0f, cy + 7.5f, 40.0f, 3.5f,
              0.82f, 0.84f, 0.87f, 1.0f, 0.48f, 0.50f, 0.55f, 1.0f, 0.14f, 0.15f, 0.18f, 1.0f);

    flush_prims(GTK_WIDGET(area), lw, lh, pw, ph);
    return TRUE;
}

GtkWidget *gl_mk_laptop(int w_px, int h_px)
{
    GtkWidget *gl = gtk_gl_area_new();
    setup_gl_widget(gl, 0.85f, 0.86f, 0.88f);
    gtk_widget_set_size_request(gl, w_px, h_px);
    gtk_widget_set_halign(gl, GTK_ALIGN_CENTER);
    g_signal_connect(gl, "render", G_CALLBACK(on_gl_laptop_render), NULL);
    return gl;
}

/* ================= 6. Vector Signal Arrows & Brackets ================= */
static gboolean on_gl_gfx_render(GtkGLArea *area, GdkGLContext *ctx, gpointer d)
{
    (void)ctx;
    int mode = GPOINTER_TO_INT(d);
    int lw, lh, pw, ph;
    begin_frame(GTK_WIDGET(area), &lw, &lh, &pw, &ph);

    float w = (float)lw, h = (float)lh;
    float cx = w * 0.5f, cy = h * 0.5f;
    bool sens = gtk_widget_is_sensitive(GTK_WIDGET(area));
    float cr = sens ? 0.42f : 0.66f, cg = sens ? 0.45f : 0.68f, cb = sens ? 0.50f : 0.72f;

    if (mode == 0) {
        /* INPUT -> COMPUTER thick right arrow */
        push_rect(0.0f, cy - 2.5f, w - 7.0f, 5.0f, cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0,0,0,0);
        push_tri(w - 8.0f, cy - 6.5f, w - 8.0f, cy + 6.5f, w - 1.0f, cy, cr,cg,cb,1.0f);
    } else if (mode == 1) {
        /* MIXER -> OUTPUT thick right arrow */
        float y = h * 0.72f;
        push_rect(0.0f, y - 3.0f, w - 8.0f, 6.0f, cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0,0,0,0);
        push_tri(w - 9.0f, y - 7.5f, w - 9.0f, y + 7.5f, w - 1.0f, y, cr,cg,cb,1.0f);
    } else if (mode == 2) {
        /* Channel strip -> Mixer thick down arrow */
        push_rect(cx - 2.5f, 0.0f, 5.0f, h - 6.0f, cr,cg,cb,1.0f, cr,cg,cb,1.0f, 0,0,0,0);
        push_tri(cx - 6.5f, h - 7.0f, cx + 6.5f, h - 7.0f, cx, h - 0.5f, cr,cg,cb,1.0f);
    } else if (mode == 3) {
        /* 48V(1-4) / 48V(5-8) group bracket */
        float x0 = w * 0.12f, x1 = w * 0.88f;
        push_line(x0, 2.0f, x0, cy, 1.3f, 0.35f,0.37f,0.41f,1.0f);
        push_line(x1, 2.0f, x1, cy, 1.3f, 0.35f,0.37f,0.41f,1.0f);
        push_line(x0, cy, x1, cy, 1.3f, 0.35f,0.37f,0.41f,1.0f);
        } else if (mode >= 4) {
        GtkWidget *tb = gtk_widget_get_ancestor(GTK_WIDGET(area), GTK_TYPE_TOGGLE_BUTTON);
        bool act = (sens && tb) ? gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(tb)) : false;
        if (!sens) { push_rect(0.0f, 0.0f, w, h, 0.68f,0.70f,0.74f,1.0f, 0.64f,0.66f,0.70f,1.0f, 0.52f,0.54f,0.58f,1.0f); } else
        push_rect(0.0f, 0.0f, w, h, act ? 1.00f : 0.28f, act ? 0.93f : 0.30f, act ? 0.35f : 0.34f, 1.0f, act ? 0.98f : 0.18f, act ? 0.75f : 0.20f, act ? 0.18f : 0.23f, 1.0f, 0.12f, 0.14f, 0.18f, 1.0f);
        float ir = act ? 0.04f : 0.90f, ig = act ? 0.10f : 0.92f, ib = act ? 0.16f : 0.95f;
        if (mode == 4) {
            push_rect(cx - 3.6f, cy - 1.5f, 4.4f, 3.0f, ir,ig,ib,1.0f, ir,ig,ib,1.0f, 0,0,0,0);
            push_rect(cx + 0.8f, cy - 2.2f, 1.2f, 4.4f, ir,ig,ib,1.0f, ir,ig,ib,1.0f, 0,0,0,0);
            push_line(cx + 2.0f, cy, cx + 4.1f, cy, 1.5f, ir,ig,ib,1.0f);
        } else if (mode == 5) {
            push_line(cx - 3.5f, cy + 2.8f, cx - 0.5f, cy - 2.2f, 1.6f, ir,ig,ib,1.0f);
            push_line(cx - 0.5f, cy - 2.2f, cx + 3.6f, cy - 2.2f, 1.6f, ir,ig,ib,1.0f);
        } else if (mode == 6) {
            push_arc(cx, cy, 3.0f, 1.3f, 0.0f, 6.30f, ir,ig,ib,1.0f);
            push_line(cx - 3.1f, cy + 3.1f, cx + 3.1f, cy - 3.1f, 1.4f, ir,ig,ib,1.0f);
        }
    }

    flush_prims(GTK_WIDGET(area), lw, lh, pw, ph);
    return TRUE;
}

GtkWidget *gl_mk_gfx(int mode, int w_px, int h_px)
{
    GtkWidget *gl = gtk_gl_area_new();
    float bg = (mode <= 1) ? 0.78f : (mode >= 4 ? 0.90f : 0.84f);
    setup_gl_widget(gl, bg, bg + 0.01f, bg + 0.03f);
    gtk_widget_set_size_request(gl, w_px, h_px);
    if (mode == 2) gtk_widget_set_halign(gl, GTK_ALIGN_CENTER);
    g_signal_connect(gl, "render", G_CALLBACK(on_gl_gfx_render), GINT_TO_POINTER(mode));
    return gl;
}
