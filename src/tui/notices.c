#include <stdio.h>
#include <string.h>
#include <time.h>
#include "diagnostics.h"
#include "i18n.h"
#include "tui/tui.h"
#include "tui/help.h"
#include "tui/notices.h"
#include "tui/text.h"

enum kind { INFO, ERROR, PROGRESS };
static struct entry { enum kind kind; time_t time; char text[1024]; } entries[32];
static unsigned count, next;
static char active[1024];
static enum kind active_kind;
static uint64_t expires;
static WINDOW *win;

static const char *label(enum kind kind) {
    return tr(kind == ERROR ? "Error" : kind == PROGRESS ? "In progress" : "Success");
}

static void add(enum kind kind, const char *text) {
    text = tr(text ?: "");
    if (!*text) return;
    char safe[1024]; tui_text_short(text, 1000, safe, sizeof(safe));
    struct entry *previous = count ? &entries[(next + 31) % 32] : NULL;
    if (!previous || previous->kind != kind || strcmp(previous->text, safe)) {
        struct entry *entry = &entries[next];
        entry->kind = kind; entry->time = time(NULL);
        snprintf(entry->text, sizeof(entry->text), "%s", safe);
        next = (next + 1) % 32; if (count < 32) count++;
    }
    /* An unacknowledged error remains visible when later work succeeds. */
    if (*active && active_kind == ERROR && kind != ERROR) return;
    snprintf(active, sizeof(active), "%s", safe);
    active_kind = kind;
    expires = kind == INFO ? diagnostics_now_ns() + 2500000000ull : 0;
}

void tui_notice(const char *text) { add(INFO, text); }
void tui_notice_error(const char *text) { add(ERROR, text); }
void tui_notice_progress(const char *text) { add(PROGRESS, text); }
void tui_notices_acknowledge(void) { active[0] = 0; expires = 0; }

bool tui_notices_poll(void) {
    if (expires && diagnostics_now_ns() >= expires) {
        tui_notices_acknowledge(); return true;
    }
    return false;
}

void tui_notices_draw(void) {
    int y = tui.term_height - 3;
    if (y < 1) return;
    if (!win) win = newwin(1, tui.term_width, y, 0);
    else { wresize(win, 1, tui.term_width); mvwin(win, y, 0); }
    if (!win) return;
    werase(win);
    if (*active) {
        char text[1600];
        snprintf(text, sizeof(text), "%s [%s]: %s", label(active_kind),
                 tui_bind_keys(tui_bind_show_notices, NOTHING), active);
        if (active_kind == ERROR) wattron(win, COLOR_PAIR(3) | A_BOLD);
        else if (active_kind == PROGRESS) wattron(win, COLOR_PAIR(2));
        tui_write_text(win, 0, 0, text, tui.term_width - 1);
        wattroff(win, A_COLOR | A_BOLD);
    }
    wnoutrefresh(win);
}

void tui_notices_format(struct wstring *text) {
    wstring_clear(text);
    if (!count) { wstring_appendsz(text, tr("No notifications yet")); return; }
    for (unsigned i = 0; i < count; i++) {
        const struct entry *entry = &entries[(next + 31 - i) % 32];
        struct tm tm; localtime_r(&entry->time, &tm);
        char stamp[16]; strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
        wstring_printf(text, L"%s [%s] ", stamp, label(entry->kind));
        wstring_appendsz(text, entry->text); wstring_appendwc(text, L'\n');
    }
}

void tui_notices_cleanup(void) {
    if (win) delwin(win);
    win = NULL; count = next = 0; tui_notices_acknowledge();
}
