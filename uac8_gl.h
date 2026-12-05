#ifndef UAC8_GL_H
#define UAC8_GL_H

#include <stdbool.h>
#include <stdint.h>
#include <gtk/gtk.h>

typedef struct {
    int l_idx;
    int r_idx;
} meter_cfg_t;

GtkWidget *gl_mk_knob(double min_v, double max_v, double def_v, int steps, bool silver,
                      int w_px, int h_px, void (*cb)(int, double), int id);
void       gl_knob_set_val(GtkWidget *w, double v);

GtkWidget *gl_mk_fader(int max_v, int def_v, int h_px, void (*cb)(int, int), int id);
void       gl_fader_set_val(GtkWidget *w, int v);

GtkWidget *gl_mk_meter(meter_cfg_t *cfg, int w_px, int h_px);
GtkWidget *gl_mk_led(int w_px, int h_px, bool square, float r, float g, float b,
                     bool (*query_fn)(int id), void (*click_fn)(int id), int id);
GtkWidget *gl_mk_laptop(int w_px, int h_px);

/* mode: 0=Right arrow, 1=Mixer->OUTPUT L-pipe, 2=Down arrow, 3=48V bracket */
GtkWidget *gl_mk_gfx(int mode, int w_px, int h_px);

#endif /* UAC8_GL_H */
