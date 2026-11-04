/*
 * main.c - Geomys: A Gopher browser for classic Macintosh
 * Targeting System 6.0.8 / Macintosh Plus with MacTCP 2.1
 */

#include <Quickdraw.h>
#include <Fonts.h>
#include <Events.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Memory.h>
#include <SegLoad.h>
#include <OSUtils.h>
#include <ToolUtils.h>
#include <Resources.h>
#ifdef GEOMYS_TALKIP
#include "talkip.h"
#endif
#include <Multiverse.h>
#include <string.h>
#include <stdio.h>

#include "main.h"
#include "menus.h"
#include "dialogs.h"
#include "macutil.h"
#include "gopher.h"
#include "gopher_types.h"
#include "browser.h"
#include "content.h"
#include "history.h"
#include "settings.h"
#include "favorites.h"
#ifdef GEOMYS_OFFSCREEN
#include "offscreen.h"
#endif
#ifdef GEOMYS_CACHE
#include "cache.h"
#endif
#include "color.h"
#include "theme.h"
#include "gopher_icons.h"
#include <Files.h>
#ifdef GEOMYS_DOWNLOAD
#include "savefile.h"
#include "imgparse.h"
#endif
#ifdef GEOMYS_TELNET
#include <Gestalt.h>
#include <Files.h>
#include "sysutil.h"
#endif
#ifdef GEOMYS_PRINT
#include "print.h"
#endif
#ifdef GEOMYS_DRAG
#include "drag.h"
#endif

/* Globals */
Boolean g_running = true;
Boolean g_suspended = false;
EventRecord *g_current_event = 0L;
GeomysPrefs g_prefs;

/* Saved system key repeat settings (restored on quit) */
static short saved_key_thresh;
static short saved_key_rep_thresh;

/* Notification Manager — alert user when page loads in background */
static NMRec g_nm_rec;
static Boolean g_nm_posted = false;
static Handle g_nm_icon = 0L;	/* SICN handle for menu bar icon */
static unsigned char g_nm_str[] = "\pGeomys: Page loaded";

#ifdef GEOMYS_PRINT
/* Print-after-load: set by kAEPrintDocuments handler */
static Boolean g_print_after_load = false;
#endif

/* Download progress dialog */
#ifdef GEOMYS_DOWNLOAD
static DialogPtr g_dl_dialog = 0L;
static void dl_progress_open(void);
static void dl_progress_update(long bytes);
static void dl_progress_close(void);
#endif

/* g_window, g_app_state, g_gopher are macros in main.h
 * pointing to active_session fields.
 * g_pending_scroll is also per-session: */
#define g_pending_scroll (active_session->pending_scroll)

/* Forward declarations */
static void init_toolbox(void);
static void init_apple_events(void);
static void create_session_window(BrowserSession *s);
static void init_session(BrowserSession *s);
static void main_event_loop(void);
static void handle_mouse_down(EventRecord *event);
static void handle_key_down(EventRecord *event);
void handle_update(EventRecord *event);
static void handle_activate(EventRecord *event);
/* do_navigate_url declared in main.h */
static void handle_nav_button(short btn_id);
static void handle_action_button(void);
static void update_nav_buttons(void);
void navigate_history_entry(const HistoryEntry *e, short direction);
static void handle_page_loaded(void);
static void calc_std_state(WindowPtr win);
static void restore_title_bar(void);
static void poll_active_session(void);
static void dismiss_modal(DialogPtr dlg);
#if GEOMYS_MAX_WINDOWS > 1
static void poll_all_sessions(void);
#endif

/*
 * Apple Events handlers for System 7 compatibility.
 */
static pascal OSErr
ae_open_app(const AppleEvent *evt, AppleEvent *reply, long refcon)
{
	(void)evt; (void)reply; (void)refcon;
	return noErr;
}

static pascal OSErr
ae_quit_app(const AppleEvent *evt, AppleEvent *reply, long refcon)
{
	(void)evt; (void)reply; (void)refcon;
	g_running = false;
	return noErr;
}

/*
 * ae_read_url_from_doc - Read the first document from an Apple Event
 * and extract a gopher:// URL from its contents.
 * Returns true if a valid gopher:// URL was found.
 */
static Boolean
ae_read_url_from_doc(const AppleEvent *evt, char *url, short url_size)
{
	AEDescList doc_list;
	long count;
	AEKeyword kw;
	DescType rt;
	Size actual;
	FSSpec fspec;
	OSErr err;
	Boolean result = false;

	err = AEGetParamDesc(evt, keyDirectObject,
	    typeAEList, &doc_list);
	if (err != noErr)
		return false;

	err = AECountItems(&doc_list, &count);
	if (err == noErr && count >= 1) {
		err = AEGetNthPtr(&doc_list, 1, typeFSS,
		    &kw, &rt, (Ptr)&fspec, sizeof(fspec),
		    &actual);
		if (err == noErr) {
			short refnum;

			err = FSpOpenDF(&fspec, fsRdPerm,
			    &refnum);
			if (err == noErr) {
				long rd = (long)url_size - 1;
				OSErr read_err;

				read_err = FSRead(refnum, &rd,
				    url);
				FSClose(refnum);
				if (read_err != noErr &&
				    read_err != eofErr)
					rd = 0;
				url[rd] = '\0';

				/* Strip trailing whitespace */
				while (rd > 0 &&
				    (url[rd - 1] == '\r' ||
				    url[rd - 1] == '\n' ||
				    url[rd - 1] == ' '))
					url[--rd] = '\0';

				if (rd > 9 && strncmp(url,
				    "gopher://", 9) == 0)
					result = true;
			}
		}
	}

	AEDisposeDesc(&doc_list);
	return result;
}

static pascal OSErr
ae_open_doc(const AppleEvent *evt, AppleEvent *reply, long refcon)
{
	char url[300];

	(void)reply; (void)refcon;

	if (ae_read_url_from_doc(evt, url, sizeof(url)))
		do_navigate_url(url);

	return noErr;
}

static pascal OSErr
ae_print_doc(const AppleEvent *evt, AppleEvent *reply, long refcon)
{
#ifdef GEOMYS_PRINT
	char url[300];

	(void)reply; (void)refcon;

	if (ae_read_url_from_doc(evt, url, sizeof(url))) {
		g_print_after_load = true;
		do_navigate_url(url);
	}

	return noErr;
#else
	(void)evt; (void)reply; (void)refcon;
	return errAEEventNotHandled;
#endif
}

#ifdef GEOMYS_APPLESCRIPT
/*
 * Custom AppleScript event handlers (System 7+).
 * Event class 'GEOM', events: 'GURL' (navigate), 'gURL' (get URL).
 */
static pascal OSErr
ae_script_navigate(const AppleEvent *evt, AppleEvent *reply,
    long refcon)
{
	DescType rt;
	Size actual;
	char url[300];
	OSErr err;

	(void)reply; (void)refcon;

	err = AEGetParamPtr(evt, keyDirectObject, typeChar,
	    &rt, url, sizeof(url) - 1, &actual);
	if (err != noErr)
		return err;
	url[actual] = '\0';

	if (actual > 9 && strncmp(url, "gopher://", 9) == 0) {
		do_navigate_url(url);
		return noErr;
	}

	return errAEEventNotHandled;
}

static pascal OSErr
ae_script_get_url(const AppleEvent *evt, AppleEvent *reply,
    long refcon)
{
	char uri[300];

	(void)evt; (void)refcon;

	gopher_build_uri(uri, sizeof(uri),
	    g_gopher.cur_host, g_gopher.cur_port,
	    g_gopher.cur_type, g_gopher.cur_selector);

	AEPutParamPtr(reply, keyDirectObject, typeChar,
	    uri, strlen(uri));

	return noErr;
}
#endif /* GEOMYS_APPLESCRIPT */

static void
init_apple_events(void)
{
	long resp;

	if (Gestalt(gestaltAppleEventsAttr, &resp) == noErr &&
	    (resp & 1)) {
		AEInstallEventHandler(kCoreEventClass,
		    kAEOpenApplication,
		    NewAEEventHandlerUPP(ae_open_app), 0L, false);
		AEInstallEventHandler(kCoreEventClass,
		    kAEQuitApplication,
		    NewAEEventHandlerUPP(ae_quit_app), 0L, false);
		AEInstallEventHandler(kCoreEventClass,
		    kAEOpenDocuments,
		    NewAEEventHandlerUPP(ae_open_doc), 0L, false);
		AEInstallEventHandler(kCoreEventClass,
		    kAEPrintDocuments,
		    NewAEEventHandlerUPP(ae_print_doc), 0L, false);

#ifdef GEOMYS_APPLESCRIPT
		/* Custom AppleScript events (System 7+) */
		AEInstallEventHandler('GEOM', 'GURL',
		    NewAEEventHandlerUPP(ae_script_navigate),
		    0L, false);
		AEInstallEventHandler('GEOM', 'gURL',
		    NewAEEventHandlerUPP(ae_script_get_url),
		    0L, false);
#endif
	}
}

int
main(void)
{
	init_toolbox();
	init_apple_events();
#ifdef GEOMYS_DRAG
	drag_init();
#endif

	/* Load preferences before menus so checkmarks are correct */
	prefs_load(&g_prefs);

#ifdef GEOMYS_COLOR
	color_detect();
#endif
#ifdef GEOMYS_THEMES
	theme_init(g_prefs.theme_id);
#endif

	init_menus();

	/* Create first session with window, chrome, and content */
	{
		BrowserSession *s = session_new();
		if (!s) {
			SysBeep(10);
			ExitToShell();
		}
		create_session_window(s);
#if GEOMYS_MAX_WINDOWS > 1
		active_session = s;
#endif
		init_session(s);
	}

	update_menus();

#ifdef GEOMYS_FAVORITES
	/* Initialize favorites menu */
	favorites_init_menu(&g_prefs);
#endif

#ifdef GEOMYS_CACHE
	cache_init();
#endif

	/* Pre-load MacTCP driver so first connection is fast */
	SetCursor(*GetCursor(watchCursor));
	browser_set_status("Loading MacTCP\311");
	{
		GrafPtr save;
		GetPort(&save);
		SetPort(g_window);
		browser_draw_status(g_window);
		SetPort(save);
	}
	conn_init_tcp();
	dns_cache_init();
	InitCursor();

	/* Navigate to home page (or show blank if empty) */
	if (g_prefs.home_url[0])
		do_navigate_url(g_prefs.home_url);
	else
		browser_set_status("Ready");

	/* Save initial state so first window's session has correct
	 * status/URL — matches do_new_window() pattern */
	session_save_state(active_session);

	main_event_loop();
	return 0;
}

static void
init_toolbox(void)
{
	SetApplLimit(LMGetApplLimit() - (1024 * 8));
	MaxApplZone();
	MoreMasters();
	MoreMasters();
	MoreMasters();
	MoreMasters();
	InitGraf(&qd.thePort);
	InitFonts();
	FlushEvents(everyEvent, 0);
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(0L);
	InitCursor();

	/* Save system key repeat and set fast repeat for keyboard nav.
	 * Default PRAM is often ~18 ticks (300ms) between repeats.
	 * We set 2 ticks (33ms) ≈ 30 cps for responsive scrolling. */
	saved_key_thresh = LMGetKeyThresh();
	saved_key_rep_thresh = LMGetKeyRepThresh();
	LMSetKeyThresh(12);		/* 200ms initial delay */
	LMSetKeyRepThresh(2);		/* 33ms repeat = ~30 cps */
}

/*
 * create_session_window - Create the Mac window for a session.
 * Uses cascading position for multi-window builds.
 */
static short g_cascade_count = 0;

static void
create_session_window(BrowserSession *s)
{
	Rect bounds;
	Rect scr;
	short scr_w, scr_h;

	scr = qd.screenBits.bounds;
	scr_w = scr.right - scr.left;
	scr_h = scr.bottom - scr.top;

	/* Enforce minimum dimensions for Mac Plus (512x342) */
	if (scr_w < MIN_WIN_WIDTH)
		scr_w = MIN_WIN_WIDTH;
	if (scr_h < MIN_WIN_HEIGHT)
		scr_h = MIN_WIN_HEIGHT;

#if GEOMYS_MAX_WINDOWS > 1
	{
		short offset;

		/* Reset cascade when this is the only window
		 * (session_new already incremented the count) */
		if (session_count() <= 1)
			g_cascade_count = 0;

		offset = (g_cascade_count % 4) * CASCADE_OFFSET;
		short w = scr_w - 4;
		short h = scr_h - 44;

		g_cascade_count++;
		SetRect(&bounds, scr.left + 2 + offset,
		    scr.top + 42 + offset,
		    scr.left + 2 + offset + w,
		    scr.top + 42 + offset + h);
	}
#else
	SetRect(&bounds, scr.left + 2, scr.top + 42,
	    scr.left + scr_w - 2, scr.top + scr_h - 2);
#endif

	/* procID 8 = zoomDocProc: document window with zoom box + grow box */
	/* Use NewCWindow on color systems for CGrafPort, NewWindow on B&W */
	if (g_has_color_qd) {
		s->window = NewCWindow(0L, &bounds, "\pGeomys", true,
		    8, (WindowPtr)-1L, true, 0L);
	} else {
		s->window = NewWindow(0L, &bounds, "\pGeomys", true,
		    8, (WindowPtr)-1L, true, 0L);
	}

#ifdef GEOMYS_DRAG
	drag_install_handlers(s->window);
#endif
}

/*
 * init_session - Initialize browser chrome, content, gopher, and history
 * for a newly created session. Assumes window already exists.
 */
static void
init_session(BrowserSession *s)
{
	GrafPtr save;

	GetPort(&save);
	SetPort(s->window);
	browser_init(s->window);
	content_init(s->window);
#ifdef GEOMYS_OFFSCREEN
	offscreen_init(s->window);
#endif
	SetPort(save);

	/* Initialize Gopher engine and history */
	gopher_init(&s->gopher);
	s->gopher.conn.dns_server = ip2long(g_prefs.dns_server);
	content_set_page(&s->gopher);
	history_init();

	/* Initialize per-window theme from active session or prefs */
#ifdef GEOMYS_THEMES
#if GEOMYS_MAX_WINDOWS > 1
	if (active_session)
		s->theme_id = active_session->theme_id;
	else
#endif
		s->theme_id = g_prefs.theme_id;
#endif

	/* Save module statics into this session */
	browser_save_state(s);
	content_save_state(s);
	history_save_state(s);
}

/*
 * do_new_window - Create a new browser window (Cmd-N).
 * Allocates a session, creates window, initializes, and
 * navigates to home page.
 */
void
do_new_window(void)
{
	BrowserSession *s;

#if GEOMYS_MAX_WINDOWS > 1 
	/* Save current session state before creating new one */
	if (active_session)
		session_save_state(active_session);
#endif

	s = session_new();
	if (!s) {
		if (session_count() >= GEOMYS_MAX_WINDOWS)
			ParamText(
			    "\pMaximum number of windows "
			    "reached.",
			    "\p", "\p", "\p");
		else
			ParamText(
			    "\pNot enough memory. Try "
			    "closing other windows or "
			    "applications.",
			    "\p", "\p", "\p");
		StopAlert(128, 0L);
		return;
	}

	create_session_window(s);
	if (!s->window) {
		session_destroy(s);
		ParamText(
		    "\pNot enough memory. Try closing "
		    "other windows or applications.",
		    "\p", "\p", "\p");
		StopAlert(128, 0L);
		return;
	}

#if GEOMYS_MAX_WINDOWS > 1
	active_session = s;
#endif

	init_session(s);

	/* Activate address bar so Enter works immediately
	 * without requiring a click first */
	browser_activate(true);

	/* Navigate to home page or show blank */
	if (g_prefs.home_url[0])
		do_navigate_url(g_prefs.home_url);
	else
		browser_set_status("Ready");

	/* Save initial state so session switch restores it */
	session_save_state(s);
}

/*
 * poll_active_session - Poll current session for incoming data.
 * Batches TCP reads with a 4-tick draw deadline to prevent
 * per-read redraws on large directories.
 */
static void
poll_active_session(void)
{
	unsigned long draw_deadline;
	short drain_count = 0;
	Boolean needs_draw = false;
	short prev_rows = 0;

	if (!active_session)
		return;

	if (!g_gopher.receiving)
		return;

	/* Show connecting status during async TCP handshake.
	 * Draw only once per connect — while CONN_STATE_OPENING the
	 * text is identical every tick, so redrawing ~60x/s just
	 * flickers the status bar and burns CPU. Remember the host we
	 * last drew for and skip until it changes; clear it once the
	 * handshake completes so a later reconnect draws again. */
	{
		static char last_conn_host[64];

		if (g_gopher.conn.state == CONN_STATE_OPENING) {
			if (strncmp(last_conn_host, g_gopher.conn.host,
			    sizeof(last_conn_host)) != 0) {
				char msg[80];
				GrafPtr save;

				strncpy(last_conn_host,
				    g_gopher.conn.host,
				    sizeof(last_conn_host) - 1);
				last_conn_host[sizeof(last_conn_host)
				    - 1] = '\0';

				snprintf(msg, sizeof(msg),
				    "Connecting to %.50s\311",
				    g_gopher.conn.host);
				browser_set_status(msg);
				GetPort(&save);
				SetPort(g_window);
				browser_draw_status(g_window);
				SetPort(save);
			}
		} else if (last_conn_host[0]) {
			/* Handshake finished — reset so the next
			 * connect, even to the same host, redraws once. */
			last_conn_host[0] = '\0';
		}
	}

	/* Snapshot row count before draining data so we can
	 * mark only newly-arrived rows dirty, avoiding a
	 * full content redraw each cycle. */
	if (g_gopher.page_type == PAGE_DIRECTORY)
		prev_rows = g_gopher.item_count;
	else
		prev_rows = g_gopher.text_line_count;

	{
		/* Downloads write straight to disk with no
		 * parsing or drawing — allow 16 reads per
		 * iteration (~128KB) with a longer time
		 * budget (6 ticks vs 2 for pages). */
		short drain_max = 4;
		short deadline_ticks = 2;
#ifdef GEOMYS_DOWNLOAD
		if (g_gopher.page_type == PAGE_DOWNLOAD ||
		    g_gopher.page_type == PAGE_IMAGE) {
			drain_max = 16;
			deadline_ticks = 6;
		}
#endif
		draw_deadline = TickCount() + deadline_ticks;
		while (g_gopher.receiving &&
		    drain_count < drain_max) {
			if (gopher_idle(&g_gopher))
				needs_draw = true;
			drain_count++;
			if (TickCount() >= draw_deadline)
				break;
		}
	}

	if (needs_draw) {
		GrafPtr save;
		char prog[80];
		short cur_rows;

#ifdef GEOMYS_DOWNLOAD
		if (g_gopher.page_type == PAGE_DOWNLOAD ||
		    g_gopher.page_type == PAGE_IMAGE) {
			if (!g_dl_dialog)
				dl_progress_open();
			dl_progress_update(
			    g_gopher.dl_written);
		} else
#endif
		{
			/* Manual formatting — avoids snprintf
			 * overhead in this hot path */
			char *p = prog;
			long val;

			/* Copy the 9 visible bytes ("Loading" + the
			 * ellipsis char + a space) WITHOUT the trailing
			 * NUL — copying 10 planted a NUL before the
			 * digits, so strlen stopped short and the count
			 * never rendered. */
			memcpy(p, "Loading\311 ", 9);
			p += 9;

			if (g_gopher.page_type ==
			    PAGE_DIRECTORY)
				val = g_gopher.item_count;
			else
				val = g_gopher.text_len;

			/* Convert number to decimal */
			{
				char digits[12];
				short dc = 0;
				long v = val;

				if (v == 0)
					digits[dc++] = '0';
				else {
					while (v > 0) {
						digits[dc++] =
						    '0' + (v % 10);
						v /= 10;
					}
				}
				while (dc > 0)
					*p++ = digits[--dc];
			}

			if (g_gopher.page_type ==
			    PAGE_DIRECTORY) {
				memcpy(p, " items", 6);
				p += 6;
			} else {
				memcpy(p, " bytes", 6);
				p += 6;
			}
			*p = '\0';
			browser_set_status(prog);
		}

		GetPort(&save);
		SetPort(g_window);
#ifdef GEOMYS_DOWNLOAD
		if (g_gopher.page_type != PAGE_DOWNLOAD &&
		    g_gopher.page_type != PAGE_IMAGE) {
#endif
			/* Mark only newly-arrived rows dirty.
			 * This avoids full-redraw fallback in
			 * content_draw, allowing the shadow
			 * buffer to skip unchanged rows.
			 * First batch (prev_rows==0) needs a
			 * full dirty mark since shadow slots
			 * are zero-initialized and would falsely
			 * match new row 0. */
			if (g_gopher.page_type ==
			    PAGE_DIRECTORY)
				cur_rows = g_gopher.item_count;
			else
				cur_rows =
				    g_gopher.text_line_count;
			if (cur_rows != prev_rows) {
				/* New rows arrived — force full
				 * redraw to ensure all visible
				 * rows render during loading */
				content_mark_all_dirty();
			}

			/* Measure new rows incrementally */
			content_measure_new_rows(
			    g_window, cur_rows);

			content_draw(g_window);
			content_update_scroll(g_window);
#ifdef GEOMYS_DOWNLOAD
		}
#endif
		browser_draw_status(g_window);
		SetPort(save);
	}

	if (!g_gopher.receiving)
		handle_page_loaded();
}

#if GEOMYS_MAX_WINDOWS > 1
/*
 * poll_all_sessions - Poll all sessions for incoming data.
 * Active session gets batched reads and redraws; background
 * sessions are throttled to every 4th tick with no drawing.
 */
static void
poll_all_sessions(void)
{
	BrowserSession *orig = active_session;
	short si;
	static unsigned short bg_tick;

	bg_tick++;
	for (si = 0; si < GEOMYS_MAX_WINDOWS; si++) {
		BrowserSession *bs;

		bs = session_get(si);
		if (!bs || !bs->gopher.receiving)
			continue;

		if (bs == orig) {
			/* Active session: batch reads with draw */
			poll_active_session();
			continue;
		}

		/* Background: throttle */
		if ((bg_tick & 3) != 0)
			continue;

		/* Poll connection only — no drawing */
		(void)gopher_idle(&bs->gopher);
#ifdef GEOMYS_DOWNLOAD
		/* Update download progress even when this
		 * session is in the background */
		if (g_dl_dialog &&
		    (bs->gopher.page_type == PAGE_DOWNLOAD ||
		    bs->gopher.page_type == PAGE_IMAGE)) {
			dl_progress_update(bs->gopher.dl_written);
		}
#endif
		if (!bs->gopher.receiving) {
			/* Page done: switch for handle_page_loaded */
			session_switch_to(bs);
			SetPort(bs->window);
			handle_page_loaded();
		}
	}

	/* Restore original active session */
	if (active_session != orig) {
		session_switch_to(orig);
		if (orig && orig->window)
			SetPort(orig->window);
	}
}
#endif

/*
 * finish_download - Shared cleanup after download/image save completes.
 * Resets download state, restores previous page, title, and redraws.
 */
#ifdef GEOMYS_DOWNLOAD
static void
finish_download(void)
{
	GrafPtr save;

	/* Reset download state */
	g_gopher.dl_refnum = 0;
	g_gopher.dl_written = 0;
	g_gopher.dl_error = false;
	g_gopher.dl_vrefnum = 0;
	g_gopher.dl_filename[0] = 0;

	/* Restore previous page and selector, then redraw */
	g_gopher.page_type = g_gopher.dl_prev_page;
	strncpy(g_gopher.cur_selector, g_gopher.dl_prev_selector,
	    sizeof(g_gopher.cur_selector) - 1);
	g_gopher.cur_selector[sizeof(g_gopher.cur_selector) - 1] = '\0';

	/* Restore title bar from history */
	restore_title_bar();

	/* Redraw entire window and update button state */
	update_nav_buttons();
	GetPort(&save);
	SetPort(g_window);
	content_mark_all_dirty();
	content_draw(g_window);
	content_update_scroll(g_window);
	browser_draw(g_window);
	SetPort(save);
}
#endif

#ifdef GEOMYS_DOWNLOAD
/*
 * handle_download_completed - Handle completion of a file download.
 * Closes file, shows result in status bar, restores previous page.
 */
static void
handle_download_completed(void)
{
	char fname[64];
	char stat[300];
	short flen;

	g_app_state = APP_STATE_IDLE;
	InitCursor();
	dl_progress_close();

	/* Extract C string filename for status */
	flen = g_gopher.dl_filename[0];
	if (flen > 63) flen = 63;
	memcpy(fname, g_gopher.dl_filename + 1, flen);
	fname[flen] = '\0';

	if (g_gopher.dl_refnum) {
		FSClose(g_gopher.dl_refnum);
		FlushVol(0L, g_gopher.dl_vrefnum);
	}

	if (g_gopher.dl_error) {
		/* Write error — delete partial file */
		if (g_gopher.dl_filename[0]) {
			if (g_gopher.dl_parid)
				HDelete(g_gopher.dl_vrefnum,
				    g_gopher.dl_parid, g_gopher.dl_filename);
			else
				FSDelete(g_gopher.dl_filename,
				    g_gopher.dl_vrefnum);
		}
		show_error_alert(
		    "Error writing file. "
		    "The disk may be full.");
	} else if (g_gopher.conn.timed_out &&
	    g_gopher.dl_written == 0) {
		show_error_alert(
		    "The download failed. "
		    "The connection timed out "
		    "before any data was "
		    "received.");
	} else {
		snprintf(stat, sizeof(stat),
		    "Downloaded %s \xD0 %ld bytes",
		    fname, g_gopher.dl_written);
		browser_set_status(stat);
	}

	finish_download();
}

/*
 * handle_image_completed - Handle completion of an image download.
 * Flushes unsniffed header bytes, closes file, shows image info
 * in an alert, then restores previous page.
 */
static void
handle_image_completed(void)
{
	char stat[300];

	g_app_state = APP_STATE_IDLE;
	InitCursor();
	dl_progress_close();

	/* If image was smaller than sniff buffer, the
	 * header bytes weren't written yet — write them
	 * now before closing the file. */
	if (g_gopher.dl_refnum &&
	    !g_gopher.img_sniffed &&
	    g_gopher.img_header_len > 0) {
		long hc = g_gopher.img_header_len;
		OSErr he = FSWrite(g_gopher.dl_refnum,
		    &hc, g_gopher.img_header);
		if (he != noErr)
			g_gopher.dl_error = true;
		g_gopher.dl_written += hc;
	}

	if (g_gopher.dl_refnum) {
		FSClose(g_gopher.dl_refnum);
		FlushVol(0L, g_gopher.dl_vrefnum);
	}

	if (g_gopher.dl_error) {
		if (g_gopher.dl_filename[0]) {
			if (g_gopher.dl_parid)
				HDelete(g_gopher.dl_vrefnum,
				    g_gopher.dl_parid, g_gopher.dl_filename);
			else
				FSDelete(g_gopher.dl_filename,
				    g_gopher.dl_vrefnum);
		}
		show_error_alert(
		    "Error writing file. "
		    "The disk may be full.");
	} else if (g_gopher.conn.timed_out &&
	    g_gopher.dl_written == 0) {
		show_error_alert(
		    "The download failed. "
		    "The connection timed out "
		    "before any data was "
		    "received.");
	} else {
		/* Success — show image info */
		Str255 pmsg;
		char msg[200];
		short fmt;
		unsigned short img_w, img_h;

		fmt = img_detect_format(
		    g_gopher.img_header,
		    g_gopher.img_header_len);

		if (img_parse_dimensions(
		    g_gopher.img_header,
		    g_gopher.img_header_len,
		    fmt, &img_w, &img_h)) {
			snprintf(msg, sizeof(msg),
			    "Image saved. "
			    "Format: %s, "
			    "Size: %ld bytes, "
			    "Dimensions: %u \xD7 %u",
			    img_format_name(
			    g_gopher.img_header,
			    g_gopher.img_header_len,
			    fmt),
			    g_gopher.dl_written,
			    img_w, img_h);
		} else {
			snprintf(msg, sizeof(msg),
			    "Image saved. "
			    "Format: %s, "
			    "Size: %ld bytes",
			    img_format_name(
			    g_gopher.img_header,
			    g_gopher.img_header_len,
			    fmt),
			    g_gopher.dl_written);
		}

		c2pstr(pmsg, msg);
		ParamText(pmsg, "\p", "\p", "\p");
		browser_note_alert();

		snprintf(stat, sizeof(stat),
		    "Image saved \xD0 %ld bytes",
		    g_gopher.dl_written);
		browser_set_status(stat);
	}

	/* Reset image-specific state */
	g_gopher.img_header_len = 0;
	g_gopher.img_sniffed = false;

	finish_download();
}
#endif

/*
 * handle_page_loaded - Handle completion of a Gopher page load.
 * Updates title, address bar, status bar, caches page,
 * and redraws. Must be called with correct session active.
 */
static void
handle_page_loaded(void)
{
	char uri[300];
	GrafPtr save;

#ifdef GEOMYS_DOWNLOAD
	if (g_gopher.page_type == PAGE_DOWNLOAD) {
		handle_download_completed();
		return;
	}
	if (g_gopher.page_type == PAGE_IMAGE) {
		handle_image_completed();
		return;
	}
#endif

	g_app_state = APP_STATE_IDLE;
	InitCursor();

	restore_title_bar();

	/* Update address bar and status */
	gopher_build_uri(uri, sizeof(uri),
	    g_gopher.cur_host, g_gopher.cur_port,
	    g_gopher.cur_type, g_gopher.cur_selector);
	browser_set_url(uri);

	if (g_gopher.conn.timed_out) {
		browser_set_status("Connection timed out");
		g_gopher.conn.timed_out = false;
#ifdef GEOMYS_PRINT
		g_print_after_load = false;
#endif
	} else if (g_gopher.conn.state == CONN_STATE_ERROR) {
		char errmsg[80];
		snprintf(errmsg, sizeof(errmsg),
		    "Could not connect to %.50s",
		    g_gopher.conn.host);
		browser_set_status(errmsg);
#ifdef GEOMYS_PRINT
		g_print_after_load = false;
#endif
	} else if (g_gopher.cur_type == GOPHER_ERROR) {
		browser_set_status("Server Error");
#ifdef GEOMYS_PRINT
		g_print_after_load = false;
#endif
	} else {
		if (g_gopher.page_type == PAGE_DIRECTORY) {
#ifdef GEOMYS_DEBUG
			char diag[80];
			gopher_diag_str(diag, sizeof(diag));
			snprintf(uri, sizeof(uri),
			    "%d items [%s]",
			    g_gopher.item_count, diag);
#else
			snprintf(uri, sizeof(uri),
			    g_gopher.text_truncated ?
			    "Done \xD0 %d items (truncated)" :
			    "Done \xD0 %d items",
			    g_gopher.item_count);
#endif
		} else if (g_gopher.text_truncated)
			snprintf(uri, sizeof(uri),
			    "Done \xD0 %ld bytes (truncated)",
			    g_gopher.text_len);
		else
			snprintf(uri, sizeof(uri),
			    "Done \xD0 %ld bytes",
			    g_gopher.text_len);
		browser_set_status(uri);
	}

	/* Post notification if loading completed in background */
	if (g_suspended && !g_nm_posted) {
		/* Load SICN for menu bar icon (once) */
		if (!g_nm_icon)
			g_nm_icon = GetResource('SICN', 263);  /* Globe */

		memset(&g_nm_rec, 0, sizeof(g_nm_rec));
		g_nm_rec.qType = 8;	/* nmType */
		g_nm_rec.nmMark = 1;
		g_nm_rec.nmSound = (Handle)-1;
		g_nm_rec.nmIcon = g_nm_icon;
		g_nm_rec.nmStr = g_nm_str;
		g_nm_rec.nmResp = 0L;	/* nil — we handle removal on resume */
		NMInstall(&g_nm_rec);
		g_nm_posted = true;
	}

	/* Cache the loaded page */
#ifdef GEOMYS_CACHE
	cache_store(active_session->id,
	    history_current_index(), &g_gopher);
#endif

	/* Update nav button states */
	update_nav_buttons();

	GetPort(&save);
	SetPort(g_window);

	/* Calculate content width for horizontal scrollbar */
	content_recalc_width(g_window);

	/* Update zoom standard state to fit new content */
	calc_std_state(g_window);

	/* Restore deferred scroll position */
	if (g_pending_scroll >= 0) {
		content_update_scroll(g_window);
		content_set_scroll_pos(g_pending_scroll);
		g_pending_scroll = -1;
	}

	/* Force full redraw on page load completion.
	 * Incremental draws during loading may leave the shadow
	 * buffer valid with stale dirty flags, causing the final
	 * draw to skip rows if a hover event set a dirty flag
	 * between intermediate draws. */
	content_mark_all_dirty();
	content_draw(g_window);
	content_update_scroll(g_window);
	browser_draw(g_window);
	SetPort(save);

	/* Persist final state so session switch restores
	 * correct status bar, address bar, and scrollbar */
	session_save_state(active_session);

#ifdef GEOMYS_PRINT
	/* Print Apple Event: print page once loaded */
	if (g_print_after_load) {
		g_print_after_load = false;
		do_print();
	}
#endif
}

static void
main_event_loop(void)
{
	EventRecord event;
	long wait_ticks;

	while (g_running) {
		if (g_suspended) {
			wait_ticks = 60L;
#if GEOMYS_MAX_WINDOWS > 1 
		} else {
			short si;

			wait_ticks = 3L;
			for (si = 0; si < GEOMYS_MAX_WINDOWS; si++) {
				BrowserSession *bs = session_get(si);
				if (bs && bs->gopher.receiving) {
					wait_ticks = 1L;
					break;
				}
			}
#else
		} else if (active_session &&
		    g_app_state == APP_STATE_LOADING) {
			wait_ticks = 1L;
		} else {
			wait_ticks = 3L;
#endif
		}

		WaitNextEvent(everyEvent, &event, wait_ticks, 0L);
#ifdef GEOMYS_TALKIP
		talkip_idle();	/* talkip runs in the app: process datagrams, run timers */
#endif
		/* An open Clipboard window follows the scrap */
		clipboard_window_refresh();

		switch (event.what) {
		case nullEvent:
#if GEOMYS_MAX_WINDOWS > 1
			poll_all_sessions();
#else
			poll_active_session();
#endif

			/* Address bar cursor blink + content cursor update */
			if (!g_suspended && active_session && g_window) {
				GrafPtr save;
				Point mouse_pt;

				GetPort(&save);
				SetPort(g_window);
				browser_idle();

				/* Update cursor based on mouse position */
				GetMouse(&mouse_pt);
				if (!browser_cursor_update(g_window,
				    mouse_pt))
					content_cursor_update(g_window,
					    mouse_pt);

				SetPort(save);
			}
			break;
		case keyDown:
#ifdef GEOMYS_DOWNLOAD
			/* Cmd-. cancels download even with dialog up */
			if (g_dl_dialog &&
			    (event.modifiers & cmdKey) &&
			    (event.message & charCodeMask) == '.') {
				do_cancel_loading();
				break;
			}
#endif
			handle_key_down(&event);
			break;
		case autoKey:
			/* g_window / browser_key below dereference
			 * active_session; after the last window closes it
			 * is genuinely NULL in multi-window builds, so a
			 * held-key repeat would deref NULL / TEKey a freed
			 * handle. Guard exactly as handle_key_down does. */
			if (!active_session)
				break;
			if (!(event.modifiers & cmdKey)) {
				char ak = event.message & charCodeMask;

				if (browser_get_focus() != FOCUS_ADDR_BAR
				    && (ak == 0x1C || ak == 0x1D
				    || ak == 0x1E || ak == 0x1F
				    || ak == 0x0B || ak == 0x0C)) {
					/* Arrow/Page key repeat — scroll */
					handle_key_down(&event);
				} else {
					/* Text repeat in address bar */
					GrafPtr save;

					GetPort(&save);
					SetPort(g_window);
					browser_key(g_window, &event);
					SetPort(save);
				}
			}
			break;
		case mouseDown:
#ifdef GEOMYS_DOWNLOAD
			/* Check for download dialog Stop button */
			if (g_dl_dialog &&
			    IsDialogEvent(&event)) {
				DialogPtr dlg;
				short item;

				if (DialogSelect(&event,
				    &dlg, &item) &&
				    dlg == g_dl_dialog &&
				    item == 1) {
					do_cancel_loading();
				}
				break;
			}
#endif
			handle_mouse_down(&event);
			break;
		case updateEvt:
#ifdef GEOMYS_DOWNLOAD
			/* Let Dialog Manager handle dialog updates */
			if (g_dl_dialog &&
			    IsDialogEvent(&event)) {
				DialogPtr dlg;
				short item;
				DialogSelect(&event, &dlg, &item);
				break;
			}
#endif
			handle_update(&event);
			break;
		case activateEvt:
			handle_activate(&event);
			break;
		case app4Evt:
			if (HiWord(event.message) & (1 << 8)) {
				/* MultiFinder suspend/resume.
				 * Bit 1 (convertClipboardFlag) tells us
				 * to sync the desk scrap with the on-disk
				 * scrap file so clipboard data passes
				 * between apps. */
				Boolean convert_clip =
				    (event.message & (1 << 1)) != 0;
				if (event.message & 1) {
					/* Resume */
					g_suspended = false;
					if (convert_clip) {
						LoadScrap();
					}
					if (g_nm_posted) {
						NMRemove(&g_nm_rec);
						g_nm_posted = false;
					}
				} else {
					g_suspended = true;
					if (convert_clip) {
						UnloadScrap();
					}
				}
			}
			break;
		case kHighLevelEvent:
			AEProcessAppleEvent(&event);
			break;
		}
	}

#ifdef GEOMYS_CACHE
	cache_cleanup();
#endif
#ifdef GEOMYS_OFFSCREEN
	offscreen_cleanup();
#endif
#ifdef GEOMYS_COLOR
	gopher_cicn_cleanup();
#endif

	/* Destroy all remaining sessions (closes connections,
	 * disposes TE/controls/windows, frees gopher data) */
	{
		short i;

		for (i = GEOMYS_MAX_WINDOWS - 1; i >= 0; i--) {
			BrowserSession *s = session_get(i);
			if (s)
				session_destroy(s);
		}
	}

	/* Remove any pending notification */
	if (g_nm_posted) {
		NMRemove(&g_nm_rec);
		g_nm_posted = false;
	}

	/* Restore system key repeat settings */
	LMSetKeyThresh(saved_key_thresh);
	LMSetKeyRepThresh(saved_key_rep_thresh);

	ExitToShell();
}

/* Forward declaration for keyboard refresh shortcut */
static void handle_nav_button(short btn_id);

#ifdef GEOMYS_DOWNLOAD
/*
 * Download progress dialog — open, update, close.
 * Uses SetDialogItemText to update byte count directly
 * rather than ParamText (which would overwrite filename).
 */
static Str255 g_dl_pname;  /* filename for ParamText ^0 */

static void
dl_progress_open(void)
{
	char cname[64];
	short len;
	Str255 pbytes;

	if (g_dl_dialog)
		return;

	/* Convert Pascal dl_filename to C string */
	len = g_gopher.dl_filename[0];
	if (len > 63) len = 63;
	memcpy(cname, g_gopher.dl_filename + 1, len);
	cname[len] = '\0';

	c2pstr(g_dl_pname, cname);
	c2pstr(pbytes, "0");
	ParamText(g_dl_pname, pbytes, "\p", "\p");

	g_dl_dialog = get_modal_dialog(DLOG_DL_PROGRESS_ID);
	if (g_dl_dialog) {
		center_dialog_on_screen(g_dl_dialog);
		ShowWindow((WindowPtr)g_dl_dialog);
		DrawDialog(g_dl_dialog);
	}
}

static void
dl_progress_update(long bytes)
{
	Str255 pbytes;
	char buf[32];
	GrafPtr save;
	short item_type;
	Handle item_h;
	Rect item_rect;

	if (!g_dl_dialog)
		return;

	/* Update byte count — only redraw the text item,
	 * not the entire dialog, to avoid flicker */
	snprintf(buf, sizeof(buf), "%ld bytes received",
	    bytes);
	c2pstr(pbytes, buf);

	GetDialogItem(g_dl_dialog, 3, &item_type,
	    &item_h, &item_rect);
	SetDialogItemText(item_h, pbytes);

	GetPort(&save);
	SetPort((WindowPtr)g_dl_dialog);
	EraseRect(&item_rect);
	TETextBox(buf, (long)strlen(buf),
	    &item_rect, teFlushDefault);
	SetPort(save);
}

static void
dl_progress_close(void)
{
	if (g_dl_dialog) {
		DisposeDialog(g_dl_dialog);
		g_dl_dialog = 0L;

		/* Force full repaint of browser window content.
		 * DisposeDialog adds the dialog rect to the
		 * behind-window's update region, but the
		 * updateEvt may arrive after a direct draw
		 * that doesn't cover the damaged area. */
		if (g_window) {
			GrafPtr save;

			GetPort(&save);
			SetPort(g_window);
			InvalRect(&g_window->portRect);
			SetPort(save);
		}
	}
}
#endif

/*
 * Cancel any in-progress page load or download.
 * Used by Cmd-., Stop button, and Go > Stop menu.
 */
void
do_cancel_loading(void)
{
	char status[80];

	if (g_app_state != APP_STATE_LOADING ||
	    !g_gopher.receiving)
		return;

	conn_close(&g_gopher.conn);
	g_gopher.receiving = false;

#ifdef GEOMYS_DOWNLOAD
	dl_progress_close();
	if (g_gopher.page_type == PAGE_DOWNLOAD ||
	    g_gopher.page_type == PAGE_IMAGE) {
		/* Close and delete partial download file */
		if (g_gopher.dl_refnum) {
			FSClose(g_gopher.dl_refnum);
			FlushVol(0L, g_gopher.dl_vrefnum);
			if (g_gopher.dl_parid)
				HDelete(g_gopher.dl_vrefnum,
				    g_gopher.dl_parid, g_gopher.dl_filename);
			else
				FSDelete(g_gopher.dl_filename,
				    g_gopher.dl_vrefnum);
			g_gopher.dl_refnum = 0;
		}

		snprintf(status, sizeof(status),
		    "Stopped \xD0 %ld bytes",
		    g_gopher.dl_written);

		g_gopher.dl_written = 0;
		g_gopher.dl_error = false;
		g_gopher.dl_vrefnum = 0;
		g_gopher.dl_filename[0] = 0;
		g_gopher.img_header_len = 0;
		g_gopher.img_sniffed = false;

		/* Restore page, selector, and title from before download */
		g_gopher.page_type = g_gopher.dl_prev_page;
		strncpy(g_gopher.cur_selector,
		    g_gopher.dl_prev_selector,
		    sizeof(g_gopher.cur_selector) - 1);
		g_gopher.cur_selector[
		    sizeof(g_gopher.cur_selector) - 1] = '\0';
		restore_title_bar();
	} else
#endif
	if (g_gopher.page_type == PAGE_DIRECTORY) {
		snprintf(status, sizeof(status),
		    "Stopped \xD0 %d items",
		    g_gopher.item_count);
	} else {
		snprintf(status, sizeof(status),
		    "Stopped \xD0 %ld bytes",
		    g_gopher.text_len);
	}

	g_app_state = APP_STATE_IDLE;
#ifdef GEOMYS_PRINT
	g_print_after_load = false;
#endif
	InitCursor();
	browser_set_status(status);
	update_nav_buttons();

	{
		GrafPtr save;

		GetPort(&save);
		SetPort(g_window);
		content_mark_all_dirty();
		content_draw(g_window);
		content_update_scroll(g_window);
		browser_draw(g_window);
		SetPort(save);
	}
}

/*
 * handle_key_down - process keyDown events
 */
static void
handle_key_down(EventRecord *event)
{
	char key;

	key = event->message & charCodeMask;

	/* With no active session, only allow Cmd key shortcuts
	 * (routed through update_menus which handles NULL) */
	if (!active_session) {
		if (event->modifiers & cmdKey) {
			update_menus();
			handle_menu(MenuKey(key));
		}
		return;
	}

	if (event->modifiers & cmdKey) {
		/* Cmd-[ = back, Cmd-] = forward */
		if (key == '[') {
			if (history_can_back()) {
				history_set_scroll(
				    content_get_scroll_pos());
				navigate_history_entry(
				    history_back(), -1);
			}
			return;
		}
		if (key == ']') {
			if (history_can_forward()) {
				history_set_scroll(
				    content_get_scroll_pos());
				navigate_history_entry(
				    history_forward(), 1);
			}
			return;
		}

		/* Cmd-R, Cmd-L, Cmd-. handled via Go menu
		 * through MenuKey below */

		/*
		 * QA test shortcuts — keyboard equivalents for menu
		 * actions that are hard to automate via XTEST.
		 * Only enabled with GEOMYS_DEBUG build flag.
		 */
		/* Cmd+K for clipboard is handled via MenuKey below */

		update_menus();
		handle_menu(MenuKey(key));
		return;
	}

	/* Return/Enter in address bar — navigate */
	if ((key == '\r' || key == '\n' || key == 0x03) &&
	    browser_get_focus() == FOCUS_ADDR_BAR) {
		char url[300];

		browser_get_url(url, sizeof(url));
		if (url[0])
			do_navigate_url(url);
		return;
	}

	/* Tab / Shift-Tab — cycle focus between address bar and content.
	 * When entering content on a directory page, start keyboard
	 * link selection so arrow keys navigate links. */
	if (key == 0x09) {
		if (event->modifiers & shiftKey) {
			if (browser_get_focus() == FOCUS_CONTENT) {
				content_clear_kbd_selection(g_window);
				browser_set_focus(FOCUS_ADDR_BAR);
				browser_activate(true);
			} else {
				browser_set_focus(FOCUS_CONTENT);
				browser_activate(false);
				if (g_gopher.page_type == PAGE_DIRECTORY)
					content_select_next(g_window);
			}
		} else {
			if (browser_get_focus() == FOCUS_ADDR_BAR) {
				browser_set_focus(FOCUS_CONTENT);
				browser_activate(false);
				if (g_gopher.page_type == PAGE_DIRECTORY)
					content_select_next(g_window);
			} else {
				content_clear_kbd_selection(g_window);
				browser_set_focus(FOCUS_ADDR_BAR);
				browser_activate(true);
			}
		}
		return;
	}

	/* Arrow / Page / Home / End — scroll content when not in addr bar */
	if (browser_get_focus() != FOCUS_ADDR_BAR) {
		/* Up/Down: link selection on directory pages if keyboard
		 * nav is active, otherwise scroll. This allows scroll
		 * wheel (mapped to arrow keys by emulators) to scroll
		 * normally when no link is selected. */
		if (key == 0x1E || key == 0x1F) {
			if (g_gopher.page_type == PAGE_DIRECTORY &&
			    content_get_selected_row() >= 0) {
				if (key == 0x1E)
					content_select_prev(g_window);
				else
					content_select_next(g_window);
				return;
			}
		}

		/* Return: follow selected link */
		if ((key == '\r' || key == '\n' || key == 0x03) &&
		    content_get_selected_row() >= 0 &&
		    g_gopher.page_type == PAGE_DIRECTORY) {
			short sel_row = content_get_selected_row();

			content_clear_kbd_selection(g_window);
			content_click_row(g_window, &g_gopher,
			    sel_row);
			return;
		}

		switch (key) {
		case 0x1C:  /* Left arrow */
			content_hscroll_by(-content_hscroll_step());
			return;
		case 0x1D:  /* Right arrow */
			content_hscroll_by(content_hscroll_step());
			return;
		case 0x1E:  /* Up arrow */
			content_vscroll_by(-1);
			return;
		case 0x1F:  /* Down arrow */
			content_vscroll_by(1);
			return;
		case 0x0B:  /* Page Up */
			content_vscroll_by(
			    -content_visible_rows());
			return;
		case 0x0C:  /* Page Down */
			content_vscroll_by(
			    content_visible_rows());
			return;
		case 0x01:  /* Home — top of document */
		case 0x04:  /* End — bottom of document */
		{
			/* content_set_scroll_pos only updates the thumb
			 * and g_scroll_pos; redraw the rows to match, or
			 * the shadow cache desyncs from the new position. */
			GrafPtr save;

			content_set_scroll_pos(key == 0x01 ? 0 : 32767);
			content_mark_all_dirty();
			GetPort(&save);
			SetPort(g_window);
			content_draw(g_window);
			SetPort(save);
			return;
		}
		case 0x1B:  /* Escape — clear keyboard selection */
			content_clear_kbd_selection(g_window);
			return;
		}
	}

	/* Pass to address bar */
	{
		GrafPtr save;

		GetPort(&save);
		SetPort(g_window);
		browser_key(g_window, event);
		SetPort(save);
	}
}

void
do_navigate_url(const char *url)
{
	do_navigate_url_titled(url, 0L);
}

/*
 * Open Location dialog — prompts for a gopher:// URL and navigates.
 * Creates a new window if none exists.
 */
void
do_open_location_dialog(void)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;

	InitCursor();

	if (active_session)
		browser_activate(false);

	dlg = get_modal_dialog(DLOG_OPEN_LOC_ID);
	if (!dlg) {
		if (active_session)
			browser_activate(true);
		return;
	}
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	setup_default_button_outline(dlg, 5);

	/* Select text after "gopher://" prefix for easy typing */
	SelectDialogItemText(dlg, 4, 9, 9);

	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);
	} while (item != 1 && item != 2);

	if (item == 1) {
		char url[300];

		GetDialogItem(dlg, 4, &item_type, &item_h,
		    &item_rect);
		GetDialogItemText(item_h, pstr);
		{
			short len = pstr[0];
			if (len >= (short)sizeof(url))
				len = sizeof(url) - 1;
			memcpy(url, pstr + 1, len);
			url[len] = '\0';
		}

		/* Dispose dialog without touching active_session
		 * (may be NULL). do_navigate_url creates a window. */
		DisposeDialog(dlg);

		if (url[0])
			do_navigate_url(url);
		return;
	}

	DisposeDialog(dlg);
	if (active_session)
		browser_activate(true);
}

/*
 * Navigate to a gopher:// URL string with optional page title.
 * If title is NULL, uses the hostname.
 */
void
do_navigate_url_titled(const char *url, const char *title)
{
	char host[64];
	short port;
	char type;
	char selector[256];
	char uri[300];

	if (!gopher_parse_uri(url, host, sizeof(host),
	    &port, &type, selector, sizeof(selector))) {
		/* Parse failed — this navigation never loads, so a
		 * pending "print after load" flag would otherwise linger
		 * and silently print the next manually-loaded page. */
#ifdef GEOMYS_PRINT
		g_print_after_load = false;
#endif
		return;
	}

	/* Create a window if none exists */
	if (!active_session) {
		do_new_window();
		if (!active_session) {
#ifdef GEOMYS_PRINT
			g_print_after_load = false;
#endif
			return;
		}
	}

	/* Save scroll position before resetting */
	history_set_scroll(content_get_scroll_pos());

	g_app_state = APP_STATE_LOADING;
	content_scroll_to_top();

	/* Show loading state in title bar, address bar, and status bar.
	 * Blank content area immediately so stale content
	 * does not persist while the new page loads. */
	set_wtitlef(g_window, "Loading %.50s\311", host);
	gopher_build_uri(uri, sizeof(uri), host, port, type, selector);
	browser_set_url(uri);
	snprintf(uri, sizeof(uri), "Loading %.50s\311", host);
	browser_set_status(uri);
	{
		GrafPtr save;

		GetPort(&save);
		SetPort(g_window);
		content_erase(g_window);
		content_update_scroll(g_window);
		browser_draw_status(g_window);
		SetPort(save);
	}

	SetCursor(*GetCursor(watchCursor));
	if (!gopher_navigate(&g_gopher, host, port, type, selector)) {
		GrafPtr save;

		InitCursor();

		/* Navigate failed — old page preserved, force redraw */
		g_app_state = APP_STATE_IDLE;
#ifdef GEOMYS_PRINT
		g_print_after_load = false;
#endif

		restore_title_bar();

		browser_set_status("Connection failed");
		GetPort(&save);
		SetPort(g_window);
		content_draw(g_window);
		content_update_scroll(g_window);
		browser_draw_status(g_window);
		SetPort(save);
	} else {
		GrafPtr save;

		/* Success — push to history.
		 * Scroll was saved before content_scroll_to_top.
		 * Invalidate forward cache entries since
		 * history_push clears forward history. */
#ifdef GEOMYS_CACHE
		cache_invalidate_from(active_session->id,
		    history_current_index() + 1);
#endif
		history_push(host, port, type, selector,
		    (title && title[0]) ? title : host,
		    0L);
		update_nav_buttons();
		/* Content area was already blanked by EraseRect
		 * before gopher_navigate(). The idle loop will
		 * progressively draw content and update the
		 * status bar with item counts as data arrives. */
	}
}

/*
 * Refresh the current page — re-fetches without
 * pushing a new history entry.
 */
void
do_refresh(void)
{
	if (!g_gopher.cur_host[0] ||
	    g_app_state != APP_STATE_IDLE)
		return;

#ifdef GEOMYS_CACHE
	cache_invalidate(active_session->id,
	    history_current_index());
#endif

	g_app_state = APP_STATE_LOADING;
	browser_set_status("Loading\311");

	/* Blank content area and show loading status immediately */
	{
		GrafPtr save;

		GetPort(&save);
		SetPort(g_window);
		content_erase(g_window);
		content_update_scroll(g_window);
		browser_draw_status(g_window);
		SetPort(save);
	}

	set_wtitlef(g_window, "Loading %s\311",
	    g_gopher.cur_host);
	SetCursor(*GetCursor(watchCursor));

	if (!gopher_navigate(&g_gopher,
	    g_gopher.cur_host, g_gopher.cur_port,
	    g_gopher.cur_type, g_gopher.cur_selector)) {
		GrafPtr save;

		g_app_state = APP_STATE_IDLE;
		InitCursor();
		browser_set_status("Connection failed");

		GetPort(&save);
		SetPort(g_window);
		content_draw(g_window);
		content_update_scroll(g_window);
		browser_draw_status(g_window);
		SetPort(save);
	} else {
		update_nav_buttons();
		/* Content area was already blanked by EraseRect.
		 * The idle loop handles progressive drawing. */
	}
}



/*
 * restore_title_bar - Restore window title from current history entry.
 * Shows title if available, falls back to host, then "Geomys".
 */
static void
restore_title_bar(void)
{
	const HistoryEntry *he;

	he = history_current();
	if (he && he->title[0])
		set_wtitlef(g_window, "%s", he->title);
	else if (he)
		set_wtitlef(g_window, "%s", he->host);
	else
		set_wtitlef(g_window, "Geomys");
}

/*
 * dismiss_modal - Common cleanup after closing a modal dialog.
 * Disposes the dialog, reactivates the address bar, and
 * invalidates the window behind it so it gets redrawn.
 */
static void
dismiss_modal(DialogPtr dlg)
{
	GrafPtr save;

	DisposeDialog(dlg);
	browser_activate(true);

	GetPort(&save);
	SetPort(g_window);
	InvalRect(&g_window->portRect);
	SetPort(save);
}

/*
 * browser_note_alert - Show ALRT 128 over the browser window and
 * re-invalidate the window afterward so the alert's former rect
 * gets redrawn.  The updateEvt that dismiss_modal (or any prior
 * InvalRect) queued can be consumed by the alert's own draw cycle,
 * leaving no pending update to cover the alert's footprint; a
 * fresh InvalRect here guarantees one.  Callers set ParamText
 * before calling.
 */
void
browser_note_alert(void)
{
	GrafPtr save;

	NoteAlert(128, 0L);

	if (!g_window)
		return;

	GetPort(&save);
	SetPort(g_window);
	InvalRect(&g_window->portRect);
	SetPort(save);
}

/*
 * Search dialog — shown when clicking a Type 7 item
 */
void
do_search_dialog(const char *title, const char *host,
    short port, const char *selector)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;

	InitCursor();

	/* Deactivate address bar so modal dialog gets keystrokes */
	browser_activate(false);

	/* Create dialog behind all windows so it doesn't
	 * draw at the DLOG resource position first —
	 * avoids white rectangle artifact on color displays */
	dlg = get_modal_dialog(DLOG_SEARCH_ID);
	if (!dlg) {
		browser_activate(true);
		return;
	}
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	setup_default_button_outline(dlg, 5);
	SelectDialogItemText(dlg, 4, 0, 0);

	/* Loop until Search or Cancel button clicked */
	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);
	} while (item != 1 && item != 2);

	if (item == 1) {
		char query[256];
		char full_sel[512];

		GetDialogItem(dlg, 4, &item_type, &item_h,
		    &item_rect);
		GetDialogItemText(item_h, pstr);
		{
			short len = pstr[0];
			if (len >= (short)sizeof(query))
				len = sizeof(query) - 1;
			memcpy(query, pstr + 1, len);
			query[len] = '\0';
		}

		dismiss_modal(dlg);

		if (query[0]) {
			char search_title[100];
			char uri[300];

			/* Append query to selector with tab */
			snprintf(full_sel, sizeof(full_sel),
			    "%s\t%s", selector, query);

			/* Create a window if none exists */
			if (!active_session) {
				do_new_window();
				if (!active_session)
					return;
			}

			/* Save scroll before resetting */
			history_set_scroll(
			    content_get_scroll_pos());

			g_app_state = APP_STATE_LOADING;
			content_scroll_to_top();

			/* Show loading state and blank content */
			set_wtitlef(g_window, "Loading %.50s\311",
			    host);
			snprintf(uri, sizeof(uri),
			    "Loading %.50s\311", host);
			browser_set_status(uri);
			{
				GrafPtr save;

				GetPort(&save);
				SetPort(g_window);
				content_erase(g_window);
				content_update_scroll(g_window);
				browser_draw_status(g_window);
				SetPort(save);
			}

			SetCursor(*GetCursor(watchCursor));
			if (gopher_navigate(&g_gopher, host, port,
			    GOPHER_DIRECTORY, full_sel)) {
				GrafPtr save;

#ifdef GEOMYS_CACHE
				cache_invalidate_from(
				    active_session->id,
				    history_current_index() + 1);
#endif
				/* Push to history with query preserved */
				snprintf(search_title,
				    sizeof(search_title),
				    "Search: %s", query);
				history_push(host, port,
				    GOPHER_SEARCH, selector,
				    search_title, query);
				update_nav_buttons();
				/* Idle loop handles progressive draw */
			} else {
				InitCursor();

				/* Navigate failed — restore state */
				g_app_state = APP_STATE_IDLE;

				restore_title_bar();

				browser_set_status("Search failed");
				{
					GrafPtr save;
					GetPort(&save);
					SetPort(g_window);
					content_draw(g_window);
					content_update_scroll(g_window);
					browser_draw_status(g_window);
					SetPort(save);
				}
			}
		}
	} else {
		dismiss_modal(dlg);
	}
}

/*
 * CSO phonebook dialog — shown when clicking a Type 2 item.
 * Prompts for a name to look up, sends CSO query command,
 * displays results as formatted text.
 */
void
do_cso_dialog(const char *title, const char *host,
    short port, const char *selector)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;
	char label[100];

	InitCursor();

	/* Deactivate address bar so modal dialog gets keystrokes */
	browser_activate(false);

	dlg = get_modal_dialog(DLOG_CSO_ID);
	if (!dlg) {
		browser_activate(true);
		return;
	}
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	/* Set label with CSO item name */
	snprintf(label, sizeof(label), "Look up in %.50s:", title);
	c2pstr(pstr, label);
	GetDialogItem(dlg, 3, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

	setup_default_button_outline(dlg, 5);
	SelectDialogItemText(dlg, 4, 0, 0);

	/* Loop until Look Up or Cancel button clicked */
	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);
	} while (item != 1 && item != 2);

	if (item == 1) {
		char query[256];
		char full_sel[512];

		GetDialogItem(dlg, 4, &item_type, &item_h,
		    &item_rect);
		GetDialogItemText(item_h, pstr);
		{
			short len = pstr[0];
			if (len >= (short)sizeof(query))
				len = sizeof(query) - 1;
			memcpy(query, pstr + 1, len);
			query[len] = '\0';
		}

		dismiss_modal(dlg);

		if (query[0]) {
			char cso_title[100];
			char uri[300];

			/* Build CSO command as selector */
			snprintf(full_sel, sizeof(full_sel),
			    "query name=%s\r\nquit", query);

			/* Save scroll before resetting */
			history_set_scroll(
			    content_get_scroll_pos());

			g_app_state = APP_STATE_LOADING;
			content_scroll_to_top();

			/* Show loading state and blank content */
			set_wtitlef(g_window, "Loading %.50s\311",
			    host);
			snprintf(uri, sizeof(uri),
			    "Loading %.50s\311", host);
			browser_set_status(uri);
			{
				GrafPtr save;

				GetPort(&save);
				SetPort(g_window);
				content_erase(g_window);
				content_update_scroll(g_window);
				browser_draw_status(g_window);
				SetPort(save);
			}

			SetCursor(*GetCursor(watchCursor));
			if (gopher_navigate(&g_gopher, host, port,
			    GOPHER_CSO, full_sel)) {
				GrafPtr save;

#ifdef GEOMYS_CACHE
				cache_invalidate_from(
				    active_session->id,
				    history_current_index() + 1);
#endif
				/* Push to history with query */
				snprintf(cso_title,
				    sizeof(cso_title),
				    "CSO: %s", query);
				history_push(host, port,
				    GOPHER_CSO, selector,
				    cso_title, query);
				update_nav_buttons();
				/* Idle loop handles progressive draw */
			} else {
				InitCursor();

				g_app_state = APP_STATE_IDLE;

				restore_title_bar();

				browser_set_status("Lookup failed");
				{
					GrafPtr save;
					GetPort(&save);
					SetPort(g_window);
					content_draw(g_window);
					content_update_scroll(
					    g_window);
					browser_draw_status(
					    g_window);
					SetPort(save);
				}
			}
		}
	} else {
		dismiss_modal(dlg);
	}
}

#ifdef GEOMYS_CLIPBOARD
/*
 * Find in Page dialog — Edit > Find (Cmd+F)
 */
void
do_find_dialog(void)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;
	const char *prev_query;

	InitCursor();

	/* Deactivate address bar so modal dialog gets keystrokes */
	browser_activate(false);

	dlg = get_modal_dialog(DLOG_FIND_ID);
	if (!dlg) {
		browser_activate(true);
		return;
	}
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	/* Pre-fill with previous query if any */
	prev_query = content_find_query();
	if (prev_query && prev_query[0]) {
		c2pstr(pstr, prev_query);
		GetDialogItem(dlg, 4, &item_type, &item_h,
		    &item_rect);
		SetDialogItemText(item_h, pstr);
	}

	setup_default_button_outline(dlg, 5);
	SelectDialogItemText(dlg, 4, 0, 32767);

	/* Loop until Find or Cancel button clicked */
	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter,
		    &item);
	} while (item != 1 && item != 2);

	if (item == 1) {
		char query[64];

		GetDialogItem(dlg, 4, &item_type, &item_h,
		    &item_rect);
		GetDialogItemText(item_h, pstr);
		{
			short len = pstr[0];
			if (len >= (short)sizeof(query))
				len = sizeof(query) - 1;
			memcpy(query, pstr + 1, len);
			query[len] = '\0';
		}

		dismiss_modal(dlg);

		if (query[0])
			content_find(query);
	} else {
		dismiss_modal(dlg);
	}
}
#endif /* GEOMYS_CLIPBOARD */

/*
 * Show a message for non-navigable Gopher types
 */
void
do_type_message(char type, const char *display,
    const char *host, short port)
{
	char msg[200];
	Str255 pmsg;

	(void)host;
	(void)port;

	switch (type) {
	case GOPHER_TELNET:
	case GOPHER_TN3270:
#ifdef GEOMYS_TELNET
		do_telnet_dialog(type, display, host, port, "");
		return;
#else
		snprintf(msg, sizeof(msg),
		    "\"%.60s\" requires a telnet client. "
		    "Use Flynn to connect.", display);
		break;
#endif
	case GOPHER_BINHEX:
	case GOPHER_DOS:
	case GOPHER_UUENCODE:
	case GOPHER_BINARY:
	case GOPHER_DOC:
		snprintf(msg, sizeof(msg),
		    "File downloading is not supported "
		    "in this version of Geomys.");
		break;
	case GOPHER_GIF:
	case GOPHER_IMAGE:
	case GOPHER_PNG:
		snprintf(msg, sizeof(msg),
		    "Image display is not supported "
		    "in this version of Geomys.");
		break;
	case GOPHER_RTF:
		snprintf(msg, sizeof(msg),
		    "RTF document display is not supported "
		    "in this version of Geomys.");
		break;
	case GOPHER_SOUND:
		snprintf(msg, sizeof(msg),
		    "Sound playback is not supported "
		    "in this version of Geomys.");
		break;
	default:
		snprintf(msg, sizeof(msg),
		    "This item type is not supported "
		    "in this version of Geomys.");
		break;
	}

	c2pstr(pmsg, msg);
	ParamText(pmsg, "\p", "\p", "\p");
	browser_note_alert();
}

/*
 * Show a dialog with an external URL from a type h item.
 * The URL is placed in an editable text field so the user
 * can Cmd-C to copy it.  "Copy URL" puts it on the clipboard.
 * On System 7, "Done" attempts to launch a web browser.
 */
void
do_html_url_dialog(const char *url, const char *display)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;

	(void)display;

	InitCursor();
	browser_activate(false);

	dlg = get_modal_dialog(DLOG_HTML_URL_ID);
	if (!dlg) {
		browser_activate(true);
		return;
	}
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	/* Item 2: hidden Cancel (for Escape/Cmd-.) */
	HideDialogItem(dlg, 2);

	/* Set URL in the EditText field (item 5) */
	c2pstr(pstr, url);
	GetDialogItem(dlg, 5, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

#ifndef GEOMYS_CLIPBOARD
	/* No clipboard — hide Copy URL button */
	HideDialogItem(dlg, 3);
#endif

	setup_default_button_outline(dlg, 6);
	SelectDialogItemText(dlg, 5, 0, 32767);

	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);

#ifdef GEOMYS_CLIPBOARD
		if (item == 3) {
			/* Copy URL to clipboard */
			long len = strlen(url);
			ZeroScrap();
			PutScrap(len, 'TEXT', url);
		}
#endif
	} while (item != 1 && item != 2);

	dismiss_modal(dlg);

	/* Modal dialog blocked network polling — drain any
	 * pending data so loading completion is detected. */
	if (g_app_state == APP_STATE_LOADING)
		poll_active_session();

	/* System 7: silently attempt to launch a web browser.
	 * No error if not found — user can paste URL manually. */
	if (item == 1) {
		long sysver;
		if (TrapAvailable(_GestaltDispatch) &&
		    Gestalt(gestaltSystemVersion, &sysver) == noErr
		    && sysver >= 0x0700) {
			FSSpec app_spec;
			LaunchParamBlockRec lpb;
			OSErr err;

			err = FSMakeFSSpec(0, 0,
			    "\pNetscape Navigator\252",
			    &app_spec);
			if (err != noErr)
				err = FSMakeFSSpec(0, 0,
				    "\pNetscape", &app_spec);
			if (err != noErr)
				err = FSMakeFSSpec(0, 0,
				    "\pMacWeb", &app_spec);

			if (err == noErr) {
				memset(&lpb, 0, sizeof(lpb));
				lpb.launchBlockID = extendedBlock;
				lpb.launchEPBLength =
				    extendedBlockLen;
				lpb.launchControlFlags =
				    launchContinue | 0x0800;
				lpb.launchAppSpec = &app_spec;
				lpb.launchAppParameters = 0L;
				LaunchApplication(&lpb);
			}
		}
	}
}

#ifdef GEOMYS_TELNET
/*
 * Show a telnet connection dialog with host, port, and
 * optional login info.  Type T (TN3270) gets an extra note.
 * Copy Host copies "host:port" to the system clipboard.
 * On System 7, attempts to find and launch a telnet app.
 */
void
do_telnet_dialog(char type, const char *display,
    const char *host, short port, const char *selector)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;
	char buf[128];
	Boolean has_login;
	Boolean is_sys7 = false;
	long sysver;

	InitCursor();
	browser_activate(false);

	dlg = get_modal_dialog(DLOG_TELNET_ID);
	if (!dlg) {
		browser_activate(true);
		return;
	}
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	/* Item 2: hidden Cancel (for Escape/Cmd-.) */
	HideDialogItem(dlg, 2);

	/* Item 4: display name */
	snprintf(buf, sizeof(buf), "\xd2%.60s\xd3", display);
	c2pstr(pstr, buf);
	GetDialogItem(dlg, 4, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

	/* Item 6: host (editable for Cmd-C) */
	c2pstr(pstr, host);
	GetDialogItem(dlg, 6, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

	/* Item 8: port */
	snprintf(buf, sizeof(buf), "%d", port);
	c2pstr(pstr, buf);
	GetDialogItem(dlg, 8, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

	/* Item 9 & 10: login — show only if selector non-empty */
	has_login = (selector && selector[0] != '\0');
	if (has_login) {
		c2pstr(pstr, selector);
		GetDialogItem(dlg, 10, &item_type, &item_h,
		    &item_rect);
		SetDialogItemText(item_h, pstr);
	} else {
		/* Hide login label and value */
		HideDialogItem(dlg, 9);
		HideDialogItem(dlg, 10);
	}

	/* Item 13: TN3270 note — only shown for type T */
	if (type == GOPHER_TN3270) {
		/* Hide instructions, show TN3270 note */
		HideDialogItem(dlg, 11);
		c2pstr(pstr,
		    "This server requires a TN3270-compatible "
		    "client.");
		GetDialogItem(dlg, 13, &item_type, &item_h,
		    &item_rect);
		SetDialogItemText(item_h, pstr);
	}

	/* Check for System 7 (for LaunchApplication) */
	if (TrapAvailable(_GestaltDispatch) &&
	    Gestalt(gestaltSystemVersion, &sysver) == noErr &&
	    sysver >= 0x0700)
		is_sys7 = true;

#ifndef GEOMYS_CLIPBOARD
	/* No clipboard — hide Copy Host button */
	HideDialogItem(dlg, 3);
#endif

	setup_default_button_outline(dlg, 12);
	SelectDialogItemText(dlg, 6, 0, 32767);

	/* Dialog event loop */
	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);

#ifdef GEOMYS_CLIPBOARD
		if (item == 3) {
			/* Copy Host: put "host:port" on clipboard */
			long len;
			snprintf(buf, sizeof(buf), "%s:%d",
			    host, port);
			len = strlen(buf);
			ZeroScrap();
			PutScrap(len, 'TEXT', buf);
		}
#endif
	} while (item != 1 && item != 2);

	dismiss_modal(dlg);

	/* System 7: attempt to launch a telnet application
	 * Only if user pressed Done (item 1), not Cancel/Escape */
	if (is_sys7 && item == 1) {
		FSSpec app_spec;
		LaunchParamBlockRec lpb;
		OSErr err;

		/* Look for Flynn (creator 'FLYN') on boot volume */
		err = FSMakeFSSpec(0, 0, "\pFlynn", &app_spec);
		if (err != noErr) {
			/* Try common names */
			err = FSMakeFSSpec(0, 0, "\pNCSA Telnet",
			    &app_spec);
		}

		if (err == noErr) {
			memset(&lpb, 0, sizeof(lpb));
			lpb.launchBlockID = extendedBlock;
			lpb.launchEPBLength = extendedBlockLen;
			lpb.launchControlFlags =
			    launchContinue | 0x0800;
			lpb.launchAppSpec = &app_spec;
			lpb.launchAppParameters = 0L;

			err = LaunchApplication(&lpb);
		}

		if (err != noErr) {
			Str255 emsg;
			c2pstr(emsg,
			    "No telnet application was found. "
			    "To connect, install a telnet "
			    "application such as Flynn.");
			ParamText(emsg, "\p", "\p", "\p");
			browser_note_alert();
		}
	}
}
#endif /* GEOMYS_TELNET */

static void
update_nav_buttons(void)
{
	GrafPtr save;

	browser_set_button_state(NAV_BTN_BACK,
	    history_can_back() ? BTN_ENABLED : BTN_DISABLED);
	browser_set_button_state(NAV_BTN_FORWARD,
	    history_can_forward() ? BTN_ENABLED : BTN_DISABLED);

	/* Update action button: stop during loading,
	 * refresh otherwise (dimmed if no page loaded) */
	if (g_app_state == APP_STATE_LOADING &&
	    g_gopher.receiving) {
		browser_set_action_state(ACTION_STOP);
	} else {
		browser_set_action_state(ACTION_REFRESH);
		browser_set_action_dim(
		    g_gopher.page_type == PAGE_NONE);
	}

	GetPort(&save);
	SetPort(g_window);
	browser_draw_buttons(g_window);
	SetPort(save);
}

/*
 * Navigate to a history entry.
 * direction: -1 = came from back, +1 = came from forward
 */
void
navigate_history_entry(const HistoryEntry *e, short direction)
{
	char uri[300];

	if (!e)
		return;

#ifdef GEOMYS_CACHE
	/* Try cache first for instant back/forward */
	if (cache_retrieve(active_session->id,
	    history_current_index(), &g_gopher)) {
		GrafPtr save;

		/* Cancel any in-progress loading — the active
		 * connection would otherwise append data to the
		 * restored cached page */
		if (g_gopher.conn.state != CONN_STATE_IDLE)
			conn_close(&g_gopher.conn);
		/* conn_close leaves receiving set; with the state now
		 * IDLE, gopher_idle matches no branch and never clears
		 * it, so the event loop would pin wait_ticks=1 and
		 * busy-poll forever. Clear the receive state here. */
		g_gopher.receiving = false;
		g_gopher.selector_sent = false;
		g_app_state = APP_STATE_IDLE;

		content_set_page(&g_gopher);

		gopher_build_uri(uri, sizeof(uri), e->host, e->port,
		    e->type, e->selector);
		browser_set_url(uri);

		/* Copy host/port/selector/type into gopher state */
		strncpy(g_gopher.cur_host, e->host,
		    sizeof(g_gopher.cur_host) - 1);
		g_gopher.cur_host[sizeof(g_gopher.cur_host) - 1] = '\0';
		g_gopher.cur_port = e->port;
		g_gopher.cur_type = e->type;
		strncpy(g_gopher.cur_selector, e->selector,
		    sizeof(g_gopher.cur_selector) - 1);
		g_gopher.cur_selector[sizeof(g_gopher.cur_selector) - 1] = '\0';

		browser_set_status("Done (cached)");

		if (e->title[0])
			set_wtitlef(g_window, "%s", e->title);
		else
			set_wtitlef(g_window, "%s", e->host);

		update_nav_buttons();

		GetPort(&save);
		SetPort(g_window);
		content_recalc_width(g_window);
		content_update_scroll(g_window);
		content_set_scroll_pos(e->scroll_pos);
		content_draw(g_window);
		browser_draw_status(g_window);
		browser_draw(g_window);
		SetPort(save);

		/* Persist state so session switch restores
		 * correct status bar and scroll position */
		session_save_state(active_session);
		return;
	}
#endif

	g_app_state = APP_STATE_LOADING;
	g_pending_scroll = e->scroll_pos;
	content_scroll_to_top();

	set_wtitlef(g_window, "Loading %.50s\311", e->host);
	snprintf(uri, sizeof(uri), "Loading %.50s\311", e->host);
	browser_set_status(uri);

	gopher_build_uri(uri, sizeof(uri), e->host, e->port,
	    e->type, e->selector);
	browser_set_url(uri);

	/* Blank content area and draw loading state */
	{
		GrafPtr save;

		GetPort(&save);
		SetPort(g_window);
		content_erase(g_window);
		content_update_scroll(g_window);
		browser_draw(g_window);
		SetPort(save);
	}

	/* Navigate without pushing to history.
	 * For search/CSO entries, reconstruct the query selector */
	{
		char nav_sel[512];
		const char *sel = e->selector;
		char nav_type = e->type;

		if (e->type == GOPHER_SEARCH && e->query[0]) {
			snprintf(nav_sel, sizeof(nav_sel),
			    "%s\t%s", e->selector, e->query);
			sel = nav_sel;
			nav_type = GOPHER_DIRECTORY;
		} else if (e->type == GOPHER_CSO &&
		    e->query[0]) {
			snprintf(nav_sel, sizeof(nav_sel),
			    "query name=%s\r\nquit",
			    e->query);
			sel = nav_sel;
			nav_type = GOPHER_CSO;
		}

		SetCursor(*GetCursor(watchCursor));
		if (!gopher_navigate(&g_gopher, e->host, e->port,
		    nav_type, sel)) {
		GrafPtr save;

		InitCursor();

		/* Undo the history move */
		if (direction < 0)
			history_undo_back();
		else
			history_undo_forward();

		g_app_state = APP_STATE_IDLE;
		g_pending_scroll = -1;

		restore_title_bar();

		browser_set_status("Connection failed");
		GetPort(&save);
		SetPort(g_window);
		content_draw(g_window);
		content_update_scroll(g_window);
		browser_draw_status(g_window);
		SetPort(save);
		} else {
		/* Idle loop handles progressive draw */
		}
	}

	update_nav_buttons();
}

/*
 * navigate_history_to - Jump directly to a history position.
 * Used by Window menu history list.
 */
void
navigate_history_to(short index)
{
	const HistoryEntry *e;
	short cur = history_current_index();
	short origin = cur;
	short direction;

	e = history_get(index);
	if (!e || index == cur)
		return;

	history_set_scroll(content_get_scroll_pos());

	/* Move position to target */
	direction = (index < cur) ? -1 : 1;
	while (history_current_index() != index) {
		if (direction < 0)
			history_back();
		else
			history_forward();
	}

	navigate_history_entry(e, direction);

	/* navigate_history_entry only undoes a SINGLE step on failure
	 * (history_undo_back/forward), but we may have walked many steps
	 * to reach `index`. If it failed — the position is no longer at
	 * the target — walk all the way back to the origin so Back/
	 * Forward, the Go checkmark, and cache indexing stay consistent
	 * with the page still shown. On success g_pos == index and this
	 * is a no-op. */
	if (history_current_index() != index) {
		while (history_current_index() > origin)
			history_back();
		while (history_current_index() < origin)
			history_forward();
	}
}

/*
 * Home Page dialog (Options > Home Page)
 */
void
do_home_page_dialog(void)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;
	Boolean use_blank;

	dlg = get_modal_dialog(DLOG_HOME_PAGE_ID);
	if (!dlg)
		return;
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	/* Pre-fill URL */
	c2pstr(pstr, g_prefs.home_url);
	GetDialogItem(dlg, 4, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

	/* Set blank checkbox */
	use_blank = (g_prefs.home_url[0] == '\0');
	GetDialogItem(dlg, 5, &item_type, &item_h, &item_rect);
	SetControlValue((ControlHandle)item_h, use_blank ? 1 : 0);

	setup_default_button_outline(dlg, 6);

	/* Disable "Use Current Page" if no page loaded */
	{
		char cur_url[300];
		browser_get_url(cur_url, sizeof(cur_url));
		if (cur_url[0] == '\0') {
			GetDialogItem(dlg, 7, &item_type, &item_h,
			    &item_rect);
			HiliteControl((ControlHandle)item_h, 255);
		}
	}

	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);

		/* Toggle blank checkbox */
		if (item == 5) {
			GetDialogItem(dlg, 5, &item_type, &item_h,
			    &item_rect);
			use_blank = !GetControlValue(
			    (ControlHandle)item_h);
			SetControlValue((ControlHandle)item_h,
			    use_blank ? 1 : 0);
		}

		/* Use Current Page button */
		if (item == 7) {
			char cur_url[300];
			Str255 purl;

			browser_get_url(cur_url, sizeof(cur_url));
			if (cur_url[0] != '\0') {
				c2pstr(purl, cur_url);
				GetDialogItem(dlg, 4, &item_type,
				    &item_h, &item_rect);
				SetDialogItemText(item_h, purl);

				if (use_blank) {
					use_blank = false;
					GetDialogItem(dlg, 5, &item_type,
					    &item_h, &item_rect);
					SetControlValue(
					    (ControlHandle)item_h, 0);
				}
			}
		}
	} while (item != 1 && item != 2);

	if (item == 1) {
		if (use_blank) {
			g_prefs.home_url[0] = '\0';
		} else {
			short len;

			GetDialogItem(dlg, 4, &item_type, &item_h,
			    &item_rect);
			GetDialogItemText(item_h, pstr);
			len = pstr[0];
			if (len >= (short)sizeof(g_prefs.home_url))
				len = sizeof(g_prefs.home_url) - 1;
			memcpy(g_prefs.home_url, pstr + 1, len);
			g_prefs.home_url[len] = '\0';
		}
		prefs_save(&g_prefs);
	}

	DisposeDialog(dlg);
}

void
do_dns_server_dialog(void)
{
	DialogPtr dlg;
	short item;
	short item_type;
	Handle item_h;
	Rect item_rect;
	Str255 pstr;

	dlg = get_modal_dialog(DLOG_DNS_ID);
	if (!dlg)
		return;
	center_dialog_on_screen(dlg);
	SelectWindow((WindowPtr)dlg);

	/* Pre-fill current DNS server */
	c2pstr(pstr, g_prefs.dns_server);
	GetDialogItem(dlg, 4, &item_type, &item_h, &item_rect);
	SetDialogItemText(item_h, pstr);

	setup_default_button_outline(dlg, 5);

	do {
		ModalDialog((ModalFilterUPP)std_dlg_filter, &item);
	} while (item != 1 && item != 2);

	if (item == 1) {
		short len;

		GetDialogItem(dlg, 4, &item_type, &item_h,
		    &item_rect);
		GetDialogItemText(item_h, pstr);
		len = pstr[0];
		if (len >= (short)sizeof(g_prefs.dns_server))
			len = sizeof(g_prefs.dns_server) - 1;
		memcpy(g_prefs.dns_server, pstr + 1, len);
		g_prefs.dns_server[len] = '\0';

		/* Validate — revert to default if invalid */
		if (ip2long(g_prefs.dns_server) == 0) {
			strncpy(g_prefs.dns_server, "1.1.1.1",
			    sizeof(g_prefs.dns_server) - 1);
			g_prefs.dns_server[
			    sizeof(g_prefs.dns_server) - 1] = '\0';
		}
		prefs_save(&g_prefs);

		/* Update DNS server for all active sessions */
		{
			short i;
			for (i = 0; i < GEOMYS_MAX_WINDOWS; i++) {
				BrowserSession *s = session_get(i);
				if (s)
					s->gopher.conn.dns_server =
					    ip2long(g_prefs.dns_server);
			}
		}
	}

	DisposeDialog(dlg);
}

static void
handle_nav_button(short btn_id)
{
	switch (btn_id) {
	case NAV_BTN_BACK:
		history_set_scroll(content_get_scroll_pos());
		navigate_history_entry(history_back(), -1);
		break;
	case NAV_BTN_FORWARD:
		history_set_scroll(content_get_scroll_pos());
		navigate_history_entry(history_forward(), 1);
		break;
	case NAV_BTN_HOME:
		if (g_prefs.home_url[0])
			do_navigate_url(g_prefs.home_url);
		break;
	}
}

/*
 * Handle action button click — dynamic stop/go/refresh.
 */
static void
handle_action_button(void)
{
	switch (browser_get_action_state()) {
	case ACTION_STOP:
		do_cancel_loading();
		break;
	case ACTION_REFRESH:
		if (g_gopher.page_type != PAGE_NONE)
			do_refresh();
		break;
	}
}

/*
 * calc_std_state - Calculate the zoom standard (zoomed-out) state
 * for a window based on current content width.
 *
 * Sets WStateData->stdState to fit content width plus chrome,
 * clamped to screen bounds. Height fills available screen.
 * Per Inside Macintosh: the standard state is the size that
 * can best display the data in the document.
 */
static void
calc_std_state(WindowPtr win)
{
	WStateData **wsd;
	Rect screen, std;
	short content_w, ideal_w, mbar_h;

	if (!win)
		return;

	wsd = (WStateData **)((WindowPeek)win)->dataHandle;
	if (!wsd)
		return;

	/* Screen bounds minus menu bar */
	screen = qd.screenBits.bounds;
	mbar_h = GetMBarHeight();

	/* Content width + scrollbar + 1px border on each side */
	content_w = content_get_max_width();
	if (content_w < 200)
		content_w = 200;
	ideal_w = content_w + SCROLLBAR_WIDTH + 2;

	/* Build standard state rect in global coordinates.
	 * Leave 2px inset from screen edges for aesthetics.
	 * stdState is content region coords, so add title bar
	 * height (19px for zoomDocProc) below menu bar. */
	std.left = screen.left + 2;
	std.top = mbar_h + 19 + 2;
	std.right = std.left + ideal_w;
	std.bottom = screen.bottom - 2;

	/* Clamp to screen width */
	if (std.right > screen.right - 2)
		std.right = screen.right - 2;

	/* Minimum usable size */
	if (std.right - std.left < 200)
		std.right = std.left + 200;

	(*wsd)->stdState = std;
}

static void
handle_mouse_down(EventRecord *event)
{
	WindowPtr win;
	short part;

	part = FindWindow(event->where, &win);

	switch (part) {
	case inMenuBar:
		update_menus();
		handle_menu(MenuSelect(event->where));
		break;
	case inSysWindow:
		SystemClick(event, win);
		break;
	case inDrag:
		DragWindow(win, event->where,
		    &(*LMGetGrayRgn())->rgnBBox);
		break;
	case inGoAway:
		if (TrackGoAway(win, event->where)) {
			/* Clipboard window: close it */
			if (win == clipboard_window_ptr()) {
				clipboard_window_close();
				break;
			}
			{
				BrowserSession *s;

				s = session_from_window(win);
				if (s)
					session_destroy_and_fixup(s);
			}
		}
		break;
	case inZoomIn:
	case inZoomOut:
		if (TrackBox(win, event->where, part)) {
			GrafPtr save;
#if GEOMYS_MAX_WINDOWS > 1
			BrowserSession *gs, *orig;

			gs = session_from_window(win);
			orig = active_session;
			if (gs && gs != active_session)
				session_switch_to(gs);
#endif
			/* Set standard state before zoom so
			 * ZoomWindow uses content-fitted size */
			if (part == inZoomOut)
				calc_std_state(win);
			GetPort(&save);
			SetPort(win);
			EraseRect(&win->portRect);
			ZoomWindow(win, part, win == FrontWindow());
#ifdef GEOMYS_OFFSCREEN
			offscreen_resize(win);
#endif
			content_resize(win);
			InvalRect(&win->portRect);
			SetPort(save);
#if GEOMYS_MAX_WINDOWS > 1
			if (gs)
				session_save_state(gs);
			if (gs && gs != orig && orig)
				session_switch_to(orig);
#endif
		}
		break;
	case inGrow: {
		long new_size;
		Rect limit_rect;
		Rect gray_bounds;

		/* Clipboard window has its own grow handler */
		if (win == clipboard_window_ptr()) {
			clipboard_window_grow(win,
			    event->where);
			break;
		}

		gray_bounds = (*LMGetGrayRgn())->rgnBBox;
		SetRect(&limit_rect, 200, 150,
		    gray_bounds.right - gray_bounds.left,
		    gray_bounds.bottom - gray_bounds.top);
		new_size = GrowWindow(win, event->where,
		    &limit_rect);
		if (new_size != 0) {
			GrafPtr save;
#if GEOMYS_MAX_WINDOWS > 1
			BrowserSession *gs, *orig;

			gs = session_from_window(win);
			orig = active_session;
			if (gs && gs != active_session)
				session_switch_to(gs);
#endif
			SizeWindow(win, LoWord(new_size),
			    HiWord(new_size), true);
#ifdef GEOMYS_OFFSCREEN
			offscreen_resize(win);
#endif
			GetPort(&save);
			SetPort(win);
			content_resize(win);
			InvalRect(&win->portRect);
			SetPort(save);
#if GEOMYS_MAX_WINDOWS > 1
			/* Save resized state so session switch
			 * restores correct layout */
			if (gs)
				session_save_state(gs);
			if (gs && gs != orig && orig)
				session_switch_to(orig);
#endif
		}
		break;
	}
	case inContent:
		if (win != FrontWindow()) {
			SelectWindow(win);
#ifdef GEOMYS_DOWNLOAD
			/* Keep download dialog in front of all
			 * browser windows during active downloads */
			if (g_dl_dialog)
				BringToFront((WindowPtr)g_dl_dialog);
#endif
		} else if (win == clipboard_window_ptr()) {
			clipboard_window_click(win,
			    event->where);
		} else if (session_from_window(win)) {
			Point local_pt;
			GrafPtr save;
			short click_result;

			GetPort(&save);
			SetPort(win);
			local_pt = event->where;
			GlobalToLocal(&local_pt);

			/* Check browser chrome first */
			click_result = browser_click(win, local_pt);
			if (click_result >= 0) {
				/* Nav button clicked */
				handle_nav_button(click_result);
			} else if (click_result == -4) {
				/* Action button (stop/go/refresh) */
				handle_action_button();
			} else if (click_result == -1) {
				/* Check scroll bars first */
				ControlHandle hit_ctl;
				short ctl_part;

				ctl_part = FindControl(local_pt,
				    win, &hit_ctl);

				if (ctl_part &&
				    hit_ctl ==
				    content_get_scrollbar()) {
					content_scroll_click(
					    win, local_pt,
					    ctl_part);
				} else if (ctl_part &&
				    hit_ctl ==
				    content_get_hscrollbar()) {
					content_hscroll_click(
					    win, local_pt,
					    ctl_part);
				} else {
					/* Content area click */
					g_current_event = event;
					content_click(win,
					    local_pt,
					    &g_gopher);
					g_current_event = 0L;
				}
			}
			/* -2 = address bar, -3 = disabled btn — handled */

			SetPort(save);
		}
		break;
	}
}

void
handle_update(EventRecord *event)
{
	WindowPtr win;
	GrafPtr old_port;
	BrowserSession *s;

	win = (WindowPtr)event->message;
	s = session_from_window(win);

	GetPort(&old_port);
	SetPort(win);
	BeginUpdate(win);

	/* Clipboard window update */
	if (win == clipboard_window_ptr()) {
		clipboard_window_update(win);
		EndUpdate(win);
		SetPort(old_port);
		return;
	}

	if (s) {
#if GEOMYS_MAX_WINDOWS > 1
		BrowserSession *orig = active_session;

		if (s != active_session)
			session_switch_to(s);
#endif
		/* Reset clip to full portRect before drawing.
		 * Prevents stale clipRgn (e.g. from a prior
		 * content_draw or hover update) from clipping
		 * out the chrome area during multi-window
		 * update events.
		 *
		 * Note: we draw the full window inside the
		 * BeginUpdate/EndUpdate pair so the Window
		 * Manager update tracking stays correct —
		 * dialogs (ModalDialog, SelectWindow) depend
		 * on this.  The ClipRect to portRect ensures
		 * themed backgrounds redraw fully even when
		 * only part of the window was in the update
		 * region. */
		ClipRect(&win->portRect);

		content_invalidate_shadow();
		content_mark_all_dirty();
		browser_draw(win);
		content_draw(win);
		content_update_scroll(win);
		DrawControls(win);

		/* Draw grow box over scrollbar overlap. */
		{
			Rect clip_r;
			RgnHandle save_clip;

			save_clip = NewRgn();
			GetClip(save_clip);
			SetRect(&clip_r,
			    win->portRect.right - SCROLLBAR_WIDTH,
			    win->portRect.bottom - SCROLLBAR_WIDTH,
			    win->portRect.right + 1,
			    win->portRect.bottom + 1);
			ClipRect(&clip_r);
#ifdef GEOMYS_THEMES
			if (theme_is_dark() && !theme_is_color())
				PaintRect(&clip_r);
			else
#endif
				EraseRect(&clip_r);
			DrawGrowIcon(win);
			SetClip(save_clip);
			DisposeRgn(save_clip);
		}

#if GEOMYS_MAX_WINDOWS > 1
		if (s != orig && orig)
			session_switch_to(orig);
#endif
	} else {
		EraseRect(&win->portRect);
	}

	EndUpdate(win);
	SetPort(old_port);
}

static void
handle_activate(EventRecord *event)
{
	WindowPtr win;
	BrowserSession *s;

	win = (WindowPtr)event->message;
#ifdef GEOMYS_CLIPBOARD
	if (win == clipboard_window_ptr()) {
		clipboard_window_activate(
		    (event->modifiers & activeFlag) != 0);
		return;
	}
#endif
	s = session_from_window(win);
	if (!s)
		return;

	if (event->modifiers & activeFlag) {
		GrafPtr save;

		GetPort(&save);
		SetPort(win);
#if GEOMYS_MAX_WINDOWS > 1
		session_switch_to(s);
#endif
		/* Port must be set to win BEFORE activate
		 * calls — browser_activate draws TE cursor
		 * and content_activate may call content_draw,
		 * both of which need the correct port. */
		browser_activate(true);
#ifdef GEOMYS_CLIPBOARD
		content_activate(win, true);
#endif
		/* Restore scrollbar and force full redraw to
		 * ensure correct content after session switch */
		content_update_scroll(win);
#if GEOMYS_MAX_WINDOWS > 1
		/* Ensure back/forward buttons reflect
		 * this session's history state */
		update_nav_buttons();

		/* Force full redraw with correct session
		 * state — prevents stale content from
		 * previous session showing through */
		InvalRect(&win->portRect);
#endif
		SetPort(save);
	} else {
#if GEOMYS_MAX_WINDOWS > 1
		if (s == active_session) {
#endif
			browser_activate(false);
#ifdef GEOMYS_CLIPBOARD
			content_activate(win, false);
#endif
			/* Dim scrollbars on deactivation (per HIG) */
			{
				ControlHandle sb;

				sb = content_get_scrollbar();
				if (sb)
					HiliteControl(sb, 255);
				sb = content_get_hscrollbar();
				if (sb)
					HiliteControl(sb, 255);
			}
#if GEOMYS_MAX_WINDOWS > 1
			session_save_state(s);
		} else {
			/* active_session already switched (e.g.,
			 * do_new_window). Use session's stored
			 * handles for deactivation visuals. */
			GrafPtr sp;

			GetPort(&sp);
			SetPort(win);
			if (s->addr_te)
				TEDeactivate(s->addr_te);
			if (s->scrollbar)
				HiliteControl(s->scrollbar, 255);
			if (s->hscrollbar)
				HiliteControl(s->hscrollbar, 255);
			SetPort(sp);
		}
#endif
	}
}
