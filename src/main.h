/*
 * main.h - Geomys: Gopher browser for classic Macintosh
 * Global declarations, menu IDs, constants
 */

#ifndef MAIN_H
#define MAIN_H

/* Menu bar resource ID */
#define MBAR_ID             128

/* Menu resource IDs */
#define APPLE_MENU_ID       128
#define FILE_MENU_ID        129
#define EDIT_MENU_ID        130
#define FAVORITES_MENU_ID   131
#define OPTIONS_MENU_ID     132
#define WINDOW_MENU_ID      133
#define GO_MENU_ID          134
#define FONT_MENU_ID        135
#define STYLE_MENU_ID       136
#define THEME_MENU_ID       137
#define SIZE_MENU_ID        138
#define DIRECTORY_MENU_ID   140

/* Directory menu items */
#define DIR_ITEM_HOME           1   /* Geomys Home */
#define DIR_ITEM_WHAT_IS        2   /* What is Gopher? */
/* separator = 3 */
#define DIR_ITEM_SDF            4   /* Super-Dimensional Fortress */
#define DIR_ITEM_FLOODGAP       5   /* Floodgap Systems */
#define DIR_ITEM_CIRCUMLUNAR    6   /* Circumlunar Universe */
#define DIR_ITEM_BITREICH       7   /* Bitreich */
#define DIR_ITEM_HNGOPHER       8   /* HN Gopher */
/* separator = 9 */
#define DIR_ITEM_VERONICA       10  /* Search Veronica-2 */

/* Go menu items */
#define GO_MENU_BACK        1
#define GO_MENU_FORWARD     2
#define GO_MENU_HOME        3
/* separator = 4 */
#define GO_MENU_REFRESH     5
#define GO_MENU_STOP        6

/* Window menu items (dynamic: items 3+ are window list) */
#define WIN_MENU_HEADER     1
/* separator = 2 */
#define WIN_MENU_FIRST_WIN  3

/* Apple menu items */
#define APPLE_MENU_ABOUT    1

/* File menu items */
#define FILE_MENU_NEW        1
#define FILE_MENU_OPEN       2
#define FILE_MENU_CLOSE      3
/* separator = 4 */
#define FILE_MENU_GETINFO    5
/* separator = 6 */
#define FILE_MENU_SAVE_AS    7
/* separator = 8 */
#define FILE_MENU_PAGE_SETUP 9
#define FILE_MENU_PRINT      10
/* separator = 11 */
#define FILE_MENU_QUIT       12

/* Edit menu items */
#define EDIT_MENU_UNDO      1
/* separator = 2 */
#define EDIT_MENU_CUT       3
#define EDIT_MENU_COPY      4
#define EDIT_MENU_PASTE     5
#define EDIT_MENU_CLEAR     6
/* separator = 7 */
#define EDIT_MENU_SELALL    8
/* separator = 9 */
#define EDIT_MENU_FIND      10
#define EDIT_MENU_FIND_AGAIN 11
/* separator = 12 */
#define EDIT_MENU_SHOW_CLIP 13

/* Favorites menu items */
#define FAV_MENU_MANAGE     1
#define FAV_MENU_ADD        2

/* Options menu items */
#define OPT_MENU_FONT       1   /* hierarchical submenu trigger */
#define OPT_MENU_SIZE       2   /* hierarchical submenu trigger */
#define OPT_MENU_STYLE      3   /* hierarchical submenu trigger */
#define OPT_MENU_THEME      4   /* hierarchical submenu trigger */
/* separator = 5 */
#define OPT_MENU_DETAILS    6   /* "Show/Hide Details" toggle */
#define OPT_MENU_STATUS_BAR 7   /* "Show/Hide Status Bar" toggle */
#define OPT_MENU_WRAP       8   /* "Wrap Long Lines" checkmark */
/* separator = 9 */
#ifdef GEOMYS_GOPHER_PLUS
#define OPT_MENU_GOPHER_PLUS 10 /* "Turn Gopher+ On/Off" toggle */
/* separator = 11 */
#define OPT_MENU_HOME       12
#define OPT_MENU_DNS        13
#else
/* Gopher+ items deleted at startup; Home/DNS shift up */
#define OPT_MENU_HOME       10
#define OPT_MENU_DNS        11
#endif

/* Font submenu items */
#define FONT_MONACO         1
#define FONT_GENEVA         2
#define FONT_CHICAGO        3
#define FONT_COURIER        4
#define FONT_NEWYORK        5
/* System 7+ fonts (appended dynamically by init_menus) */
#define FONT_HELVETICA      6
#define FONT_TIMES          7
#define FONT_PALATINO       8

/* Size submenu items */
#define SIZE_9              1
#define SIZE_10             2
#define SIZE_12             3
#define SIZE_14             4

/* Page Style submenu items (1-based; must match MENU 136 in geomys.r
 * and the STYLE_* values in settings.h) */
#define STYLE_ITEM_TURBOGOPHER  1
#define STYLE_ITEM_UMN_CURSES   2
#define STYLE_ITEM_XGOPHER      3
#define STYLE_ITEM_PCGOPHER     4
#define STYLE_ITEM_RFC1436      5
#define STYLE_ITEM_COUNT        5

/* Theme submenu items */
#define THEME_ITEM_LIGHT           1
#define THEME_ITEM_DARK            2
/* separator = 3 */
#define THEME_ITEM_SOLARIZED_L     4
#define THEME_ITEM_SOLARIZED_D     5
#define THEME_ITEM_TOKYO_L         6
#define THEME_ITEM_TOKYO_D         7
#define THEME_ITEM_AMBER_CRT       8
#define THEME_ITEM_SYSTEM7         9
#define THEME_ITEM_DRACULA         10
#define THEME_ITEM_NORD            11
#define THEME_ITEM_GREEN           12
#define THEME_ITEM_CLASSIC         13
#define THEME_ITEM_MONOKAI         14
#define THEME_ITEM_GRUVBOX         15
#define THEME_ITEM_LAST            15

/* Dialog resource IDs */
#define DLOG_ABOUT_ID       130
#define DLOG_SEARCH_ID      132
#define DLOG_HOME_PAGE_ID   133
#define DLOG_FAVORITES_ID   134
#define DLOG_EDIT_FAV_ID    135
#define DLOG_FIND_ID        137
#define DLOG_HTML_URL_ID    138
#define DLOG_DL_PROGRESS_ID 139
#define DLOG_TELNET_ID      140
#define DLOG_DNS_ID         141
#define DLOG_CSO_ID         142
#define DLOG_GETINFO_ID     143
#define DLOG_VIEW_SELECT_ID 144
#define DLOG_OPEN_LOC_ID    145
/* Minimum window dimensions (Mac Plus: 512x342) */
#define MIN_WIN_WIDTH       512
#define MIN_WIN_HEIGHT      342

/* Default Gopher home page */
#define DEFAULT_HOME_HOST   ""
#define DEFAULT_HOME_URL    ""

/* Application state */
#define APP_STATE_IDLE      0
#define APP_STATE_LOADING   1

/* Window update handler (used by dialog filters for bg redraw) */
void handle_update(EventRecord *event);

/* Functions callable from menus and content click handlers */
void do_new_window(void);
void do_navigate_url_titled(const char *url, const char *title);
void do_navigate_url(const char *url);  /* title = NULL */
void do_open_location_dialog(void);
void do_search_dialog(const char *title, const char *host,
    short port, const char *selector);
void do_cso_dialog(const char *title, const char *host,
    short port, const char *selector);
void do_type_message(char type, const char *display,
    const char *host, short port);
void do_home_page_dialog(void);
void do_dns_server_dialog(void);
void do_html_url_dialog(const char *url, const char *display);
#ifdef GEOMYS_TELNET
void do_telnet_dialog(char type, const char *display,
    const char *host, short port, const char *selector);
#endif
void do_find_dialog(void);
#ifdef GEOMYS_GOPHER_PLUS
void do_getinfo_dialog(void);
#endif
void do_cancel_loading(void);
void navigate_history_to(short index);

/* Show ALRT 128 with current ParamText and re-invalidate the
 * browser window so the alert's former rect is redrawn. */
void browser_note_alert(void);

/* Globals (defined in main.c) */
extern Boolean g_running;
extern Boolean g_suspended;
extern EventRecord *g_current_event;  /* current event for drag support */

/*
 * Per-session state accessed through active_session.
 * For GEOMYS_MAX_WINDOWS == 1 these are direct struct access
 * with zero overhead (active_session is a compile-time macro).
 */
#include "session.h"
#define g_window     (active_session->window)
#define g_app_state  (active_session->app_state)
#define g_gopher     (active_session->gopher)

#endif /* MAIN_H */
