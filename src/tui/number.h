#pragma once
#include "tui/tui.h"
#include "pw/graph.h"

typedef int (*tui_number_apply_t)(double value);
void tui_number_open(const char *label, const char *unit, double value, double minimum,
                     double maximum, bool integer, tui_number_apply_t apply);
void tui_number_edit_control(uint32_t id, const char *name);
bool tui_number_active(void);
struct tui_menu *tui_number_menu(void);
bool tui_number_key(wint_t key);
void tui_number_mouse(const MEVENT *event);
void tui_number_draw(void);
void tui_number_close(void);
double tui_parameter_adjustment(wint_t key);
bool tui_parameter_reset_key(wint_t key);
double tui_parameter_step(const struct graph_node *node, const struct graph_control *control);
const char *tui_parameter_unit(const char *name);
void tui_parameter_hint(struct tui_menu *menu, const char *extras);
