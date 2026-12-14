#pragma once

#include <ncurses.h>

#include "tui/menu.h"
#include "collections/list.h"
#include "collections/wstring.h"
#include "events.h"

struct peak_meter;

enum tui_tab_type {
    PLAYBACK,
    RECORDING,
    INPUT_DEVICES,
    OUTPUT_DEVICES,
    CARDS,

    TUI_TAB_TYPE_COUNT,
};

struct tui_tab {
    enum tui_tab_type type;
    struct list items;
    struct tui_tab_item *focused;
    int scroll_pos;
    bool user_changed_focus;
};

enum tui_sidebar_view { TUI_SIDEBAR_NONE, TUI_SIDEBAR_HELP, TUI_SIDEBAR_NOTICES, TUI_SIDEBAR_DETAILS };

struct tui {
    int term_height, term_width;

    WINDOW *bar_win;
    WINDOW *pad_win;

    bool menu_active;
    bool routing_active;
    enum tui_sidebar_view sidebar;
    struct tui_menu *menu;

    int tabs_count, tab_index;
    struct tui_tab *tabs;

    struct spa_source *stdin_source;
    bool update_triggered;
    struct spa_source *update_source;
    bool resize_triggered;
    struct spa_source *resize_source;
    struct spa_source *peak_source;

    struct event_hook *pipewire_hook;
};

enum tui_tab_item_draw_mask {
    TUI_TAB_ITEM_DRAW_NOTHING = 0,
    TUI_TAB_ITEM_DRAW_EVERYTHING = ~0,

    TUI_TAB_ITEM_DRAW_DESCRIPTION = 1 << 0,
    TUI_TAB_ITEM_DRAW_DECORATIONS = 1 << 1,
    TUI_TAB_ITEM_DRAW_CHANNELS = 1 << 2,
    TUI_TAB_ITEM_DRAW_ROUTES = 1 << 3,
    TUI_TAB_ITEM_DRAW_PROFILES = 1 << 4,
    TUI_TAB_ITEM_DRAW_BORDERS = 1 << 5,
    TUI_TAB_ITEM_DRAW_BLANKS = 1 << 6,
    TUI_TAB_ITEM_DRAW_PEAK = 1 << 7,
};

enum tui_tab_item_type {
    TUI_TAB_ITEM_TYPE_NODE,
    TUI_TAB_ITEM_TYPE_DEVICE,
};

struct tui_tab_item {
    int pos, height;
    bool focused;

    enum tui_tab_item_type type;
    union {
        struct tui_tab_item_node_data {
            uint32_t id;
            struct node *node;

            bool is_default;

            struct wstring info, description;

            bool muted;
            bool replacing, channels_pending;
            struct peak_meter *meter;

            unsigned n_channels;
            bool unlocked_channels;
            unsigned focused_channel;
            struct channel_info {
                char *name;
                float volume;
            } *channels;

            unsigned n_routes;
            struct route_info {
                int32_t index;
                struct wstring name, description;
            } *routes;
            struct route_info *active_route;
        } node;
        struct tui_tab_item_device_data {
            uint32_t id;
            struct device *dev;

            struct wstring info, description;

            unsigned n_profiles;
            struct profile_info {
                int32_t index;
                struct wstring name, description;
            } *profiles;
            struct profile_info *active_profile;
        } device;
    } as;

    struct event_hook *hook;

    int tab_index;
    struct list link;
};

extern struct tui tui;

bool tui_init(void);
void tui_cleanup(void);
void tui_disable_button_motion_tracking(void);

/* binds */
union tui_bind_data;
typedef void (*tui_bind_func_t)(union tui_bind_data data);

enum tui_direction { UP, DOWN };
void tui_bind_change_focus(union tui_bind_data data);
void tui_bind_change_volume(union tui_bind_data data);
void tui_bind_change_tab(union tui_bind_data data);

void tui_bind_set_volume(union tui_bind_data data);
void tui_bind_set_tab(union tui_bind_data data);
void tui_bind_set_tab_index(union tui_bind_data data);

enum tui_change_mode { ENABLE, DISABLE, TOGGLE };
void tui_bind_change_mute(union tui_bind_data data);
void tui_bind_change_channel_lock(union tui_bind_data data);

enum tui_nothing { NOTHING };
void tui_bind_focus_first(union tui_bind_data data);
void tui_bind_focus_last(union tui_bind_data data);
void tui_bind_confirm_selection(union tui_bind_data data);
void tui_bind_cancel_selection(union tui_bind_data data);
void tui_bind_quit_or_cancel_selection(union tui_bind_data data);
void tui_bind_quit(union tui_bind_data data);

void tui_bind_set_default(union tui_bind_data data);
void tui_bind_select_route(union tui_bind_data data);
void tui_bind_select_target(union tui_bind_data data);
void tui_bind_select_profile(union tui_bind_data data);
void tui_bind_toggle_routing(union tui_bind_data data);
void tui_bind_toggle_language(union tui_bind_data data);
void tui_bind_show_help(union tui_bind_data data);
int tui_content_height(void);
int tui_content_width(void);
void tui_relayout(void);
void tui_menu_attach(struct tui_menu *menu);
void tui_menu_attach_node(struct tui_menu *menu, uint32_t id);
void tui_finish_effect_replacements(void);
void tui_bind_manage_audio(union tui_bind_data data);
void tui_bind_manage_effects(union tui_bind_data data);
void tui_bind_manage_scenes(union tui_bind_data data);
struct scene_job;
void tui_scene_load_job(struct scene_job *job, const char *label);
void tui_bind_manage_routing_rules(union tui_bind_data data);
void tui_bind_save_routing_batch(union tui_bind_data data);
void tui_bind_manage_monitors(union tui_bind_data data);
void tui_bind_diagnostics(union tui_bind_data data);
void tui_bind_manage_recording(union tui_bind_data data);
void tui_bind_manage_automation(union tui_bind_data data);
void tui_bind_manage_maintenance(union tui_bind_data data);
void tui_notice(const char *message);
void tui_notice_error(const char *message);
void tui_notice_progress(const char *message);
void tui_bind_show_notices(union tui_bind_data data);
void tui_bind_show_details(union tui_bind_data data);
void tui_bind_edit_display_name(union tui_bind_data data);
void tui_bind_edit_note(union tui_bind_data data);
void tui_bind_parameter_adjust(union tui_bind_data data);
void tui_bind_parameter_reset(union tui_bind_data data);
void tui_bind_monitor_solo(union tui_bind_data data);
void tui_bind_monitor_listen(union tui_bind_data data);
void tui_bind_monitor_clear_solo(union tui_bind_data data);

union tui_bind_data {
    enum tui_direction direction;
    enum tui_change_mode change_mode;
    enum tui_tab_type tab;
    enum tui_nothing nothing;
    float volume;
    int index;
};

struct tui_bind {
    union tui_bind_data data;
    tui_bind_func_t func;
};
