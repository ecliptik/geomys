/*
 * gopher.c - RFC 1436 Gopher protocol engine
 */

#include <Memory.h>
#include <Quickdraw.h>
#include <Events.h>
#include <Windows.h>
#include <Dialogs.h>
#include <ToolUtils.h>
#include <Files.h>
#include <Multiverse.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "gopher.h"
#include "connection.h"
#include "dialogs.h"
#include "macutil.h"
#include "main.h"
#ifdef GEOMYS_DOWNLOAD
#include "imgparse.h"
#endif
#ifdef GEOMYS_HTML
#include "html.h"
#endif
#ifdef GEOMYS_GOPHER_PLUS
#include "gopherplus.h"
#endif

/* Forward declarations */
static void gopher_parse_line(GopherState *gs, const char *line, short len);
static void gopher_process_data(GopherState *gs);
static void cso_process_data(GopherState *gs, char *buf, short len);
static Boolean gopher_ensure_text_buf(GopherState *gs);
static void gopher_flush_partial_dir_line(GopherState *gs);

#ifdef GEOMYS_DEBUG
/* Diagnostic counters for directory parsing */
static struct {
	short lines_total;    /* lines with \n found */
	short lines_empty;    /* skipped (line_len == 0 after CR strip) */
	short lines_parsed;   /* passed to gopher_parse_line */
	short lines_capped;   /* rejected by GOPHER_MAX_ITEMS */
	short alloc_fails;    /* item array growth failures */
	short reads;          /* conn_idle reads processed */
} g_diag;
#endif

void
gopher_init(GopherState *gs)
{
	memset(gs, 0, sizeof(GopherState));
	gs->conn.dns_server = 0x01010101UL;  /* 1.1.1.1 default */
	gs->cso_last_entry = -1;
}

/*
 * Free the line wrap index (built by content.c over text_lines).
 */
void
gopher_free_wrap(GopherState *gs)
{
	if (gs->wrap_first) {
		DisposePtr((Ptr)gs->wrap_first);
		gs->wrap_first = 0L;
	}
	gs->wrap_cap = 0;
	gs->wrap_lines = 0;
	gs->wrap_rows = 0;
	gs->wrap_width = 0;
	gs->wrap_text_len = -1;
}

void
gopher_cleanup(GopherState *gs)
{
	if (gs->conn.state != CONN_STATE_IDLE)
		conn_close(&gs->conn);

	if (gs->items) {
		DisposePtr((Ptr)gs->items);
		gs->items = 0L;
	}
	if (gs->text_buf) {
		DisposePtr(gs->text_buf);
		gs->text_buf = 0L;
	}
	if (gs->text_lines) {
		DisposePtr((Ptr)gs->text_lines);
		gs->text_lines = 0L;
	}
	gopher_free_wrap(gs);
#ifdef GEOMYS_GOPHER_PLUS
	if (gs->gplus_cache) {
		DisposePtr((Ptr)gs->gplus_cache);
		gs->gplus_cache = 0L;
	}
	if (gs->gplus_ask_form) {
		DisposePtr((Ptr)gs->gplus_ask_form);
		gs->gplus_ask_form = 0L;
	}
#endif
}

/*
 * Free current page content, keeping connection state.
 */
static void
gopher_clear_page(GopherState *gs)
{
	if (gs->items) {
		DisposePtr((Ptr)gs->items);
		gs->items = 0L;
	}
	gs->item_count = 0;
	gs->item_capacity = 0;
	gs->utf8_confirmed = false;
	gs->utf8_scan_pos = 0;
	gs->utf8_scan_item = 0;

	if (gs->text_buf) {
		DisposePtr(gs->text_buf);
		gs->text_buf = 0L;
	}
	gs->text_len = 0;

	if (gs->text_lines) {
		DisposePtr((Ptr)gs->text_lines);
		gs->text_lines = 0L;
	}
	gs->text_line_count = 0;
	gopher_free_wrap(gs);

#ifdef GEOMYS_DOWNLOAD
	if (gs->dl_refnum) {
		FSClose(gs->dl_refnum);
		gs->dl_refnum = 0;
	}
	gs->dl_written = 0;
	gs->dl_error = false;
	gs->dl_vrefnum = 0;
	gs->dl_filename[0] = 0;
#endif

#ifdef GEOMYS_HTML
	html_init(gs);
#endif

#ifdef GEOMYS_GOPHER_PLUS
	if (gs->gplus_cache) {
		DisposePtr((Ptr)gs->gplus_cache);
		gs->gplus_cache = 0L;
	}
	gs->gplus_active = false;
	gs->gplus_status_parsed = false;
	if (gs->gplus_ask_form) {
		DisposePtr((Ptr)gs->gplus_ask_form);
		gs->gplus_ask_form = 0L;
	}
#endif

	gs->page_type = PAGE_NONE;
	gs->line_len = 0;

#ifdef GEOMYS_DEBUG
	memset(&g_diag, 0, sizeof(g_diag));
#endif
}

Boolean
gopher_navigate(GopherState *gs, const char *host, unsigned short port,
    char type, const char *selector)
{
	Boolean ok;
	GopherItem *new_items = 0L;
	char *new_text = 0L;
	long *new_lines = 0L;
	short new_page_type;
	char host_copy[64];
	char sel_copy[256];

	/* host and selector may point into the current page's items
	 * array, which gopher_clear_page frees below. Copy them into
	 * locals up front so later reads can't dereference freed
	 * memory (use-after-free). */
	strncpy(host_copy, host, sizeof(host_copy) - 1);
	host_copy[sizeof(host_copy) - 1] = '\0';
	strncpy(sel_copy, selector, sizeof(sel_copy) - 1);
	sel_copy[sizeof(sel_copy) - 1] = '\0';

	/* Close any existing connection */
	if (gs->conn.state != CONN_STATE_IDLE)
		conn_close(&gs->conn);

	/* Allocate new page buffers BEFORE clearing old page.
	 * If connection fails, old page content is preserved.
	 * If allocation fails, free old page and retry — better
	 * to lose the back-page than fail the navigation. */
	if (type == GOPHER_DIRECTORY || type == GOPHER_SEARCH ||
	    type == '\0') {
		new_page_type = PAGE_DIRECTORY;
		new_items = (GopherItem *)NewPtr(
		    (long)sizeof(GopherItem) * GOPHER_INIT_ITEMS);
		if (!new_items) {
			gopher_clear_page(gs);
			new_items = (GopherItem *)NewPtr(
			    (long)sizeof(GopherItem) *
			    GOPHER_INIT_ITEMS);
			if (!new_items)
				return false;
		}
	} else if (type == GOPHER_TEXT || type == GOPHER_ERROR
	    || type == GOPHER_CSO
#ifdef GEOMYS_HTML
	    || type == GOPHER_HTML
#endif
	    ) {
#ifdef GEOMYS_HTML
		new_page_type = (type == GOPHER_HTML) ?
		    PAGE_HTML : PAGE_TEXT;
#else
		new_page_type = PAGE_TEXT;
#endif
		new_text = NewPtr(GOPHER_TEXT_INIT_SIZE);
		if (!new_text) {
			gopher_clear_page(gs);
			new_text = NewPtr(GOPHER_TEXT_INIT_SIZE);
			if (!new_text)
				return false;
		}
		new_lines = (long *)NewPtr(
		    (long)GOPHER_INIT_TEXT_LINES * sizeof(long));
		if (!new_lines) {
			gopher_clear_page(gs);
			new_lines = (long *)NewPtr(
			    (long)GOPHER_INIT_TEXT_LINES *
			    sizeof(long));
			if (!new_lines) {
				DisposePtr(new_text);
				return false;
			}
		}
		new_lines[0] = 0;  /* first line starts at offset 0 */
#ifdef GEOMYS_DOWNLOAD
	} else if (type == GOPHER_BINHEX || type == GOPHER_DOS ||
	    type == GOPHER_UUENCODE || type == GOPHER_BINARY ||
	    type == GOPHER_DOC || type == GOPHER_SOUND ||
	    type == GOPHER_RTF) {
		/* Download types: no buffer allocation — data goes
		 * straight to disk via FSWrite in process_data */
		new_page_type = PAGE_DOWNLOAD;
	} else if (type == GOPHER_GIF || type == GOPHER_IMAGE ||
	    type == GOPHER_PNG) {
		/* Image types: sniff header first, then stream to
		 * disk. File is already open from do_image_save. */
		new_page_type = PAGE_IMAGE;
#endif
	} else {
		new_page_type = PAGE_DIRECTORY;
		new_items = (GopherItem *)NewPtr(
		    (long)sizeof(GopherItem) * GOPHER_INIT_ITEMS);
		if (!new_items) {
			gopher_clear_page(gs);
			new_items = (GopherItem *)NewPtr(
			    (long)sizeof(GopherItem) *
			    GOPHER_INIT_ITEMS);
			if (!new_items)
				return false;
		}
	}

	/* Start async connect — returns true when handshake begins */
	ok = conn_connect(&gs->conn, host_copy, port, 0L);
	if (!ok) {
		/* Connection failed — free new buffers, keep old page */
		if (new_items)
			DisposePtr((Ptr)new_items);
		if (new_text)
			DisposePtr(new_text);
		if (new_lines)
			DisposePtr((Ptr)new_lines);
		return false;
	}

	/* Async connect started — clear old page and switch.
	 * For downloads/images, preserve old page data so the
	 * directory listing stays visible during the download. */
#ifdef GEOMYS_DOWNLOAD
	if (new_page_type == PAGE_DOWNLOAD ||
	    new_page_type == PAGE_IMAGE) {
		gs->dl_prev_page = gs->page_type;
		strncpy(gs->dl_prev_selector,
		    gs->cur_selector,
		    sizeof(gs->dl_prev_selector) - 1);
		gs->dl_prev_selector[
		    sizeof(gs->dl_prev_selector) - 1] = '\0';
		gs->page_type = new_page_type;
		gs->line_len = 0;
#ifdef GEOMYS_GOPHER_PLUS
		gs->gplus_active = false;
		gs->gplus_status_parsed = false;
#endif
	} else
#endif
	{
		gopher_clear_page(gs);

		/* Zero new items buffer to prevent stale data if
		 * item_count is ever inconsistent */
		if (new_items)
			memset(new_items, 0,
			    (long)sizeof(GopherItem) *
			    GOPHER_INIT_ITEMS);

		gs->page_type = new_page_type;
		gs->items = new_items;
		gs->item_capacity = new_items ?
		    GOPHER_INIT_ITEMS : 0;
		gs->text_buf = new_text;
		gs->text_buf_capacity = new_text ?
		    GOPHER_TEXT_INIT_SIZE : 0;
		gs->text_lines = new_lines;
		gs->text_lines_capacity = new_lines ?
		    GOPHER_INIT_TEXT_LINES : 0;
		gs->text_line_count = new_lines ? 1 : 0;
		gs->text_truncated = false;
		gs->text_line_start = true;
	}

#ifdef GEOMYS_DOWNLOAD
	/* Reset image sniff state for PAGE_IMAGE */
	if (new_page_type == PAGE_IMAGE) {
		gs->img_header_len = 0;
		gs->img_sniffed = false;
	}
#endif

	/* Save selector for deferred send (async connect).
	 * Always saved into cur_selector so we don't need a
	 * separate send_selector buffer. */
	strncpy(gs->cur_selector, sel_copy,
	    sizeof(gs->cur_selector) - 1);
	gs->cur_selector[sizeof(gs->cur_selector) - 1] = '\0';

	/* Save remaining request info.
	 * For downloads/images, keep the previous page's host,
	 * port, and type so the address bar, cache, and history
	 * stay correct after the download completes. */
#ifdef GEOMYS_DOWNLOAD
	if (new_page_type != PAGE_DOWNLOAD &&
	    new_page_type != PAGE_IMAGE) {
#endif
		strncpy(gs->cur_host, host_copy,
		    sizeof(gs->cur_host) - 1);
		gs->cur_host[sizeof(gs->cur_host) - 1] = '\0';
		gs->cur_port = port;
		gs->cur_type = type;
#ifdef GEOMYS_DOWNLOAD
	}
#endif

	gs->selector_sent = false;
	gs->receiving = true;
	return true;
}

Boolean
gopher_idle(GopherState *gs)
{
	if (!gs->receiving)
		return false;

	/* Poll async connect */
	if (gs->conn.state == CONN_STATE_OPENING) {
		short r = conn_connect_poll(&gs->conn);
		if (r == 1)
			return false;  /* still connecting */
		if (r < 0) {
			gs->receiving = false;
			return true;   /* signal error */
		}
		/* Connected — send selector now */
		{
#ifdef GEOMYS_GOPHER_PLUS
			const char *sel = gs->cur_selector;
			char gp_sel[384];
			Boolean is_ask = false;

			if (gs->gplus_ask_form) {
				snprintf(gp_sel,
				    sizeof(gp_sel),
				    "%s\t+\t1",
				    gs->cur_selector);
				sel = gp_sel;
				gs->gplus_active = true;
				gs->gplus_status_parsed =
				    false;
				is_ask = true;
			} else if (gs->gplus_view[0]) {
				snprintf(gp_sel,
				    sizeof(gp_sel),
				    "%s\t+%s",
				    gs->cur_selector,
				    gs->gplus_view);
				sel = gp_sel;
				gs->gplus_view[0] = '\0';
				gs->gplus_active = true;
				gs->gplus_status_parsed =
				    false;
			}
			if (conn_send_selector(&gs->conn,
			    sel) != noErr) {
#else
			if (conn_send_selector(&gs->conn,
			    gs->cur_selector) != noErr) {
#endif
				conn_close(&gs->conn);
				gs->receiving = false;
				return true;
			}
#ifdef GEOMYS_GOPHER_PLUS
			/* Send +ASK form field values */
			if (is_ask && gs->gplus_ask_form) {
				GopherPlusAskForm *af =
				    (GopherPlusAskForm *)
				    gs->gplus_ask_form;
				short fi;
				char line[256];

				for (fi = 0;
				    fi < af->field_count;
				    fi++) {
					GopherPlusAskField *f =
					    &af->fields[fi];
					short ll;

					switch (f->type) {
					case ASK_TYPE_ASK:
					case ASK_TYPE_ASKP:
					case ASK_TYPE_ASKL:
						ll = snprintf(line,
						    sizeof(line),
						    "%s\r\n",
						    f->default_val);
						break;
					case ASK_TYPE_CHOOSE:
						if (f->selected >= 0
						    && f->selected <
						    f->choice_count)
							ll = snprintf(
							    line,
							    sizeof(line),
							    "%s\r\n",
							    f->choices[
							    f->selected
							    ]);
						else
							ll = snprintf(
							    line,
							    sizeof(line),
							    "\r\n");
						break;
					case ASK_TYPE_SELECT:
						ll = snprintf(line,
						    sizeof(line),
						    "%d\r\n",
						    f->selected ?
						    1 : 0);
						break;
					default:
						ll = snprintf(line,
						    sizeof(line),
						    "\r\n");
						break;
					}
					conn_send(&gs->conn,
					    line, ll);
				}
				conn_send(&gs->conn,
				    ".\r\n", 3);
				DisposePtr(
				    (Ptr)gs->gplus_ask_form);
				gs->gplus_ask_form = 0L;
			}
#endif
		}
		gs->selector_sent = true;
		return true;  /* signal transition to receiving */
	}

	if (gs->conn.state == CONN_STATE_DONE ||
	    gs->conn.state == CONN_STATE_ERROR) {
		if (gs->conn.state == CONN_STATE_DONE)
			gopher_flush_partial_dir_line(gs);
		gs->receiving = false;
		return true;  /* final update */
	}

	if (gs->conn.state != CONN_STATE_RECEIVING)
		return false;

	conn_idle(&gs->conn);

	if (gs->conn.read_len > 0) {
#ifdef GEOMYS_DEBUG
		g_diag.reads++;
#endif
		gopher_process_data(gs);
		gs->conn.read_len = 0;
		return true;
	}

	/* Check if connection closed after idle */
	if (gs->conn.state == CONN_STATE_DONE ||
	    gs->conn.state == CONN_STATE_ERROR) {
		if (gs->conn.state == CONN_STATE_DONE)
			gopher_flush_partial_dir_line(gs);
		gs->receiving = false;
		return true;
	}

	return false;
}

/*
 * True if the heap can give a page buffer `extra` more bytes and
 * still keep GOPHER_HEAP_RESERVE free for the Toolbox.
 */
static Boolean
gopher_heap_has_room(long extra)
{
	return FreeMem() - extra >= GOPHER_HEAP_RESERVE;
}

/*
 * Double the text_buf capacity up to GOPHER_TEXT_BUFSIZ.
 * Returns true on success, false if allocation fails.
 * Non-static: shared with the HTML renderer (html.c).
 */
Boolean
gopher_grow_text_buf(GopherState *gs)
{
	long new_cap = gs->text_buf_capacity * 2;
	char *new_buf;

	if (new_cap > GOPHER_TEXT_BUFSIZ)
		new_cap = GOPHER_TEXT_BUFSIZ;
	if (!gopher_heap_has_room(new_cap - gs->text_buf_capacity))
		return false;
	new_buf = NewPtr(new_cap);
	if (new_buf) {
		memcpy(new_buf, gs->text_buf, gs->text_len);
		DisposePtr(gs->text_buf);
		gs->text_buf = new_buf;
		gs->text_buf_capacity = new_cap;
		return true;
	}
	return false;
}

/*
 * Double the text_lines capacity up to GOPHER_MAX_TEXT_LINES.
 * Returns true on success, false if allocation fails.
 * Non-static: shared with the HTML renderer (html.c).
 */
Boolean
gopher_grow_text_lines(GopherState *gs)
{
	short new_lc = gs->text_lines_capacity * 2;
	long *new_tl;

	if (new_lc > GOPHER_MAX_TEXT_LINES)
		new_lc = GOPHER_MAX_TEXT_LINES;
	if (!gopher_heap_has_room((long)(new_lc -
	    gs->text_lines_capacity) * sizeof(long)))
		return false;
	new_tl = (long *)NewPtr((long)new_lc * sizeof(long));
	if (new_tl) {
		memcpy(new_tl, gs->text_lines,
		    (long)gs->text_line_count * sizeof(long));
		DisposePtr((Ptr)gs->text_lines);
		gs->text_lines = new_tl;
		gs->text_lines_capacity = new_lc;
		return true;
	}
	return false;
}

/*
 * Ensure a text buffer exists before switching a page to PAGE_TEXT.
 * Directory / search / Gopher+ ASK requests allocate only `items`,
 * leaving text_buf NULL and text_buf_capacity 0; writing text into
 * that state computes a zero/negative capacity and corrupts the heap.
 * Allocates text_buf (and the line index) on demand. Returns true if
 * a usable text buffer is present, false if allocation failed (in
 * which case the caller must NOT switch to PAGE_TEXT).
 */
static Boolean
gopher_ensure_text_buf(GopherState *gs)
{
	if (gs->text_buf && gs->text_buf_capacity > 0)
		return true;

	gs->text_buf = NewPtr(GOPHER_TEXT_INIT_SIZE);
	if (!gs->text_buf) {
		gs->text_buf_capacity = 0;
		return false;
	}
	gs->text_buf_capacity = GOPHER_TEXT_INIT_SIZE;
	gs->text_len = 0;
	gs->utf8_confirmed = false;
	gs->utf8_scan_pos = 0;
	gs->utf8_scan_item = 0;
	gs->text_buf[0] = '\0';
	gs->text_truncated = false;
	gs->text_line_start = true;

	if (!gs->text_lines) {
		gs->text_lines = (long *)NewPtr(
		    (long)GOPHER_INIT_TEXT_LINES * sizeof(long));
		if (gs->text_lines) {
			gs->text_lines_capacity = GOPHER_INIT_TEXT_LINES;
			gs->text_lines[0] = 0;
			gs->text_line_count = 1;
		} else {
			gs->text_lines_capacity = 0;
			gs->text_line_count = 0;
		}
	}
	return true;
}

/*
 * Flush a directory line left buffered in line_buf when the server
 * closes the connection without a trailing newline (or omits the
 * ".\r\n" terminator). Strips a trailing CR and skips a lone "."
 * terminator. No-op unless we are parsing a directory with a pending
 * partial line.
 */
static void
gopher_flush_partial_dir_line(GopherState *gs)
{
	if (gs->page_type != PAGE_DIRECTORY || gs->line_len <= 0)
		return;

	if (gs->line_buf[gs->line_len - 1] == '\r')
		gs->line_len--;
	gs->line_buf[gs->line_len] = '\0';

	if (gs->line_len == 1 && gs->line_buf[0] == '.') {
		gs->line_len = 0;
		return;
	}

	if (gs->line_len > 0)
		gopher_parse_line(gs, gs->line_buf, gs->line_len);
	gs->line_len = 0;
}

/*
 * Process received data incrementally, buffering partial lines.
 */
static void
gopher_process_data(GopherState *gs)
{
	char *buf = gs->conn.read_buf;
	short len = gs->conn.read_len;

#ifdef GEOMYS_GOPHER_PLUS
	/* Strip Gopher+ status line from content response.
	 * Accumulates in line_buf until newline found.
	 * +-- = error, +-1/+-2 = success. */
	if (gs->gplus_active && !gs->gplus_status_parsed) {
		while (len > 0) {
			char c = *buf++;

			len--;
			if (c == '\n') {
				if (gs->line_len > 0 &&
				    gs->line_buf[gs->line_len - 1]
				    == '\r')
					gs->line_len--;
				gs->line_buf[gs->line_len] = '\0';

				/* +-- error: show as text. A directory /
				 * search / ASK request allocated only
				 * `items`, so text_buf may be NULL — only
				 * switch to PAGE_TEXT once a text buffer
				 * exists, otherwise the text path would
				 * compute a zero/negative capacity and
				 * smash the heap. */
				if (gs->line_len >= 3 &&
				    gs->line_buf[0] == '+' &&
				    gs->line_buf[1] == '-' &&
				    gs->line_buf[2] == '-') {
					if (gopher_ensure_text_buf(gs)) {
						gs->gplus_active = false;
						gs->page_type = PAGE_TEXT;
					}
				}

				gs->gplus_status_parsed = true;
				gs->line_len = 0;
				break;
			}
			if (gs->line_len <
			    (short)sizeof(gs->line_buf) - 1)
				gs->line_buf[gs->line_len++] = c;
		}
		if (!gs->gplus_status_parsed || len <= 0)
			return;
	}
#endif

#ifdef GEOMYS_DOWNLOAD
	if (gs->page_type == PAGE_DOWNLOAD) {
		long count = (long)len;
		OSErr err = FSWrite(gs->dl_refnum, &count, buf);
		if (err != noErr)
			gs->dl_error = true;
		gs->dl_written += count;
		return;
	}

	if (gs->page_type == PAGE_IMAGE) {
		/* First: fill the sniff buffer (26 bytes) */
		if (gs->img_header_len < IMG_HEADER_SIZE) {
			short need = IMG_HEADER_SIZE -
			    gs->img_header_len;
			short copy = (len < need) ? len : need;

			memcpy(gs->img_header + gs->img_header_len,
			    buf, copy);
			gs->img_header_len += copy;
			buf += copy;
			len -= copy;

			if (gs->img_header_len >= IMG_HEADER_SIZE) {
				gs->img_sniffed = true;

				/* Write header to disk immediately
				 * so the saved file is complete */
				if (gs->dl_refnum) {
					long hc = gs->img_header_len;
					OSErr he = FSWrite(
					    gs->dl_refnum,
					    &hc, gs->img_header);
					if (he != noErr)
						gs->dl_error = true;
					gs->dl_written += hc;
				}
			}
		}

		/* Stream remaining data to disk if file is open */
		if (len > 0 && gs->dl_refnum) {
			long count = (long)len;
			OSErr err = FSWrite(gs->dl_refnum,
			    &count, buf);
			if (err != noErr)
				gs->dl_error = true;
			gs->dl_written += count;
		}
		return;
	}
#endif

#ifdef GEOMYS_HTML
	if (gs->page_type == PAGE_HTML) {
		html_process_data(gs, buf, len);
		return;
	}
#endif

	/* CSO phonebook: line-based parsing into text buffer */
	if (gs->page_type == PAGE_TEXT &&
	    gs->cur_type == GOPHER_CSO) {
		cso_process_data(gs, buf, len);
		return;
	}

	if (gs->page_type == PAGE_TEXT) {
		/* Text mode: bulk-copy with memchr/memcpy instead
		 * of byte-at-a-time processing.  Strips \r, converts
		 * \n to \r (Mac line ending), records line starts.
		 * Buffer grows from GOPHER_TEXT_INIT_SIZE to
		 * GOPHER_TEXT_BUFSIZ as needed. */
		char *p = buf;
		char *end = buf + len;
		long avail, cap;

		while (p < end) {
			char *nl = (char *)memchr(p, '\n',
			    end - p);
			char *chunk_end = nl ? nl : end;
			short chunk_len = chunk_end - p;
			short copy_len = chunk_len;

			/* Strip trailing \r (from \r\n endings) */
			if (copy_len > 0 &&
			    p[copy_len - 1] == '\r')
				copy_len--;

			/* RFC 1436: at the start of a text line, a lone
			 * "." terminates the stream and a leading ".."
			 * is byte-stuffing for a real ".". */
			if (gs->text_line_start) {
				if (nl && copy_len == 1 && p[0] == '.') {
					gs->receiving = false;
					conn_close(&gs->conn);
					gs->conn.state = CONN_STATE_DONE;
					gs->text_buf[gs->text_len] = '\0';
					return;
				}
				if (copy_len >= 2 && p[0] == '.' &&
				    p[1] == '.') {
					p++;
					copy_len--;
				}
			}
			gs->text_line_start = false;

			cap = gs->text_buf_capacity;

			/* Grow text_buf if needed */
			if (gs->text_len + copy_len + 2 > cap &&
			    cap < GOPHER_TEXT_BUFSIZ) {
				if (gopher_grow_text_buf(gs))
					cap = gs->text_buf_capacity;
			}

			/* Copy chunk to text_buf */
			if (copy_len > 0) {
				avail = cap - 1 -
				    gs->text_len;
				if (copy_len > avail) {
					copy_len = (short)avail;
					gs->text_truncated = true;
				}

				/* Fast path: no interior \r — use
				 * memcpy (common case for normal
				 * Gopher text) */
				if (!memchr(p, '\r', copy_len)) {
					memcpy(gs->text_buf +
					    gs->text_len,
					    p, copy_len);
					gs->text_len += copy_len;
				} else {
					/* Slow path: strip \r */
					short ci;
					for (ci = 0; ci < copy_len;
					    ci++) {
						if (p[ci] != '\r' &&
						    gs->text_len <
						    cap - 1)
							gs->text_buf[
							    gs->text_len++
							    ] = p[ci];
					}
				}
			}

			if (nl) {
				/* Emit Mac line ending */
				if (gs->text_len < cap - 1) {
					gs->text_buf[
					    gs->text_len++] = '\r';

					/* Grow text_lines if needed */
					if (gs->text_lines &&
					    gs->text_line_count >=
					    gs->text_lines_capacity &&
					    gs->text_lines_capacity <
					    GOPHER_MAX_TEXT_LINES)
						gopher_grow_text_lines(gs);

					if (gs->text_lines &&
					    gs->text_line_count <
					    gs->text_lines_capacity) {
						gs->text_lines[
						    gs->text_line_count
						    ] = gs->text_len;
						gs->text_line_count++;
					}
				}
				/* Next chunk begins a new line. */
				gs->text_line_start = true;
				p = nl + 1;
			} else {
				break;
			}
		}
		gs->text_buf[gs->text_len] = '\0';
		return;
	}

	/* Directory mode: bulk line scanning with memchr */
	{
		char *p = buf;
		char *end = buf + len;

		while (p < end) {
			char *nl = (char *)memchr(p, '\n', end - p);
			char *chunk_end = nl ? nl : end;
			short chunk_len = (short)(chunk_end - p);
			short space = (short)sizeof(gs->line_buf) - 1
			    - gs->line_len;

			if (chunk_len > space)
				chunk_len = space;
			if (chunk_len > 0) {
				memcpy(gs->line_buf + gs->line_len,
				    p, chunk_len);
				gs->line_len += chunk_len;
			}

			if (nl) {
				/* Strip trailing CR */
				if (gs->line_len > 0 &&
				    gs->line_buf[gs->line_len - 1] == '\r')
					gs->line_len--;
				gs->line_buf[gs->line_len] = '\0';

#ifdef GEOMYS_DEBUG
				g_diag.lines_total++;
#endif

				/* Check for terminating "." */
				if (gs->line_len == 1 &&
				    gs->line_buf[0] == '.') {
					gs->receiving = false;
					conn_close(&gs->conn);
					gs->conn.state = CONN_STATE_DONE;
					return;
				}

				if (gs->line_len > 0) {
					gopher_parse_line(gs,
					    gs->line_buf,
					    gs->line_len);
#ifdef GEOMYS_DEBUG
					g_diag.lines_parsed++;
#endif
				}
#ifdef GEOMYS_DEBUG
				else {
					g_diag.lines_empty++;
				}
#endif

				gs->line_len = 0;
				p = nl + 1;
			} else {
				break;
			}
		}
	}
}

/*
 * cso_append_text - Append a string to the text buffer with Mac
 * line endings.  Grows the buffer if needed.  Shared helper for
 * CSO response formatting.
 */
static void
cso_append_text(GopherState *gs, const char *str, short slen)
{
	long cap = gs->text_buf_capacity;

	/* Grow text_buf if needed */
	if (gs->text_len + slen + 2 > cap &&
	    cap < GOPHER_TEXT_BUFSIZ) {
		if (gopher_grow_text_buf(gs))
			cap = gs->text_buf_capacity;
	}

	if (gs->text_len + slen >= cap)
		slen = (short)(cap - 1 - gs->text_len);
	if (slen <= 0)
		return;

	memcpy(gs->text_buf + gs->text_len, str, slen);
	gs->text_len += slen;
	gs->text_buf[gs->text_len] = '\0';
}

/*
 * cso_end_line - Emit a Mac line ending (\r) and record line
 * start in text_lines index.
 */
static void
cso_end_line(GopherState *gs)
{
	long cap = gs->text_buf_capacity;

	if (gs->text_len >= cap - 1)
		return;

	gs->text_buf[gs->text_len++] = '\r';

	/* Record new line start — grow index if needed */
	if (!gs->text_lines)
		return;

	if (gs->text_line_count >= gs->text_lines_capacity &&
	    gs->text_lines_capacity < GOPHER_MAX_TEXT_LINES)
		gopher_grow_text_lines(gs);

	if (gs->text_line_count < gs->text_lines_capacity) {
		gs->text_lines[gs->text_line_count] =
		    gs->text_len;
		gs->text_line_count++;
	}
}

/*
 * cso_parse_line - Parse a single CSO response line.
 * Format: -200:entry:field: value  (data)
 *         200:Ok.                  (success)
 *         5xx:error message        (error)
 *
 * Extracts "field: value" from data lines, inserts blank
 * lines between entries, shows errors inline.
 */
static void
cso_parse_line(GopherState *gs, const char *line, short len)
{
	const char *p = line;
	const char *end = line + len;
	short code;
	short entry;
	const char *field_start;

	if (len == 0)
		return;

	/* Parse numeric status code (3 digits max) */
	code = 0;
	if (*p == '-') p++;  /* negative = more data */
	while (p < end && *p >= '0' && *p <= '9' &&
	    code < 1000) {
		code = code * 10 + (*p - '0');
		p++;
	}

	/* Success completion — ignore */
	if (code >= 200 && code < 300 && line[0] != '-')
		return;

	/* Error codes (4xx, 5xx) — display inline */
	if (code >= 400) {
		if (*p == ':') p++;
		cso_append_text(gs, "Error: ",  7);
		if (p < end)
			cso_append_text(gs, p, end - p);
		cso_end_line(gs);
		return;
	}

	/* Data line: -200:entry:field: value */
	if (code < 200 || line[0] != '-')
		return;  /* unknown format — skip */

	if (p >= end || *p != ':')
		return;
	p++;  /* skip ':' after code */

	/* Parse entry number (bounded to prevent overflow) */
	entry = 0;
	while (p < end && *p >= '0' && *p <= '9' &&
	    entry < 10000) {
		entry = entry * 10 + (*p - '0');
		p++;
	}

	/* Insert blank line between different entries */
	if (gs->cso_last_entry >= 0 &&
	    entry != gs->cso_last_entry) {
		cso_end_line(gs);
	}
	gs->cso_last_entry = entry;

	if (p >= end || *p != ':')
		return;
	p++;  /* skip ':' after entry number */

	/* Rest is "field: value" — emit as-is, trimming
	 * leading whitespace from field name */
	field_start = p;
	while (field_start < end && *field_start == ' ')
		field_start++;

	if (field_start < end)
		cso_append_text(gs, field_start,
		    end - field_start);
	cso_end_line(gs);
}

/*
 * cso_process_data - Line-buffered CSO response processor.
 * Accumulates data in gs->line_buf, parses complete lines.
 */
static void
cso_process_data(GopherState *gs, char *buf, short len)
{
	short i;

	/* Reset entry tracker on fresh page */
	if (gs->text_len == 0)
		gs->cso_last_entry = -1;

	for (i = 0; i < len; i++) {
		char c = buf[i];

		if (c == '\n') {
			/* Strip trailing CR */
			if (gs->line_len > 0 &&
			    gs->line_buf[gs->line_len - 1] == '\r')
				gs->line_len--;
			gs->line_buf[gs->line_len] = '\0';

			if (gs->line_len > 0)
				cso_parse_line(gs,
				    gs->line_buf,
				    gs->line_len);

			gs->line_len = 0;
		} else {
			if (gs->line_len <
			    (short)sizeof(gs->line_buf) - 1)
				gs->line_buf[gs->line_len++] = c;
		}
	}

	gs->text_buf[gs->text_len] = '\0';
}

/*
 * Parse a single Gopher directory line:
 * type_char display \t selector \t host \t port
 */
static void
gopher_parse_line(GopherState *gs, const char *line, short len)
{
	GopherItem *item;
	const char *p, *end;
	const char *fields[5];
	short field_lens[5];
	short field = 0;
	short copy_len;

	if (gs->item_count >= GOPHER_MAX_ITEMS) {
#ifdef GEOMYS_DEBUG
		g_diag.lines_capped++;
#endif
		gs->text_truncated = true;
		return;
	}

	/* Grow items array if full — try in-place resize first
	 * to avoid peak memory of old+new arrays simultaneously */
	if (gs->item_count >= gs->item_capacity) {
		short new_cap;
		long new_size;

		new_cap = gs->item_capacity * 2;
		if (new_cap > GOPHER_MAX_ITEMS)
			new_cap = GOPHER_MAX_ITEMS;
		new_size = (long)sizeof(GopherItem) * new_cap;

		if (!gopher_heap_has_room(new_size -
		    (long)sizeof(GopherItem) * gs->item_capacity)) {
#ifdef GEOMYS_DEBUG
			g_diag.alloc_fails++;
#endif
			gs->text_truncated = true;
			return;  /* keep the reserve — stop adding */
		}

		SetPtrSize((Ptr)gs->items, new_size);
		if (MemError() == noErr) {
			gs->item_capacity = new_cap;
		} else {
			GopherItem *new_items;

			/* Compact heap to maximize contiguous space */
			CompactMem(new_size);
			new_items = (GopherItem *)NewPtr(new_size);
			if (!new_items) {
#ifdef GEOMYS_DEBUG
				g_diag.alloc_fails++;
#endif
				gs->text_truncated = true;
				return;  /* out of memory — stop adding */
			}
			memcpy(new_items, gs->items,
			    (long)sizeof(GopherItem) *
			    gs->item_count);
			DisposePtr((Ptr)gs->items);
			gs->items = new_items;
			gs->item_capacity = new_cap;
		}
	}

	item = &gs->items[gs->item_count];
	memset(item, 0, sizeof(GopherItem));

	/* First character is the type */
	item->type = line[0];

	/* Split remaining into tab-separated fields:
	 * display \t selector \t host \t port [\t plus] */
	p = line + 1;
	end = line + len;

	fields[0] = p;
	field_lens[0] = 0;
	field = 0;

	while (p < end && field < 4) {
		if (*p == '\t') {
			field_lens[field] = p - fields[field];
			field++;
			fields[field] = p + 1;
			field_lens[field] = 0;
		}
		p++;
	}
	/* Last field goes to end of line */
	if (field < 5)
		field_lens[field] = end - fields[field];

	/* Copy display text */
	copy_len = field_lens[0];
	if (copy_len > (short)sizeof(item->display) - 1)
		copy_len = sizeof(item->display) - 1;
	memcpy(item->display, fields[0], copy_len);
	item->display[copy_len] = '\0';

	/* Copy selector */
	if (field >= 1) {
		copy_len = field_lens[1];
		if (copy_len > (short)sizeof(item->selector) - 1)
			copy_len = sizeof(item->selector) - 1;
		memcpy(item->selector, fields[1], copy_len);
		item->selector[copy_len] = '\0';
	}

	/* Copy host */
	if (field >= 2) {
		copy_len = field_lens[2];
		if (copy_len > (short)sizeof(item->host) - 1)
			copy_len = sizeof(item->host) - 1;
		memcpy(item->host, fields[2], copy_len);
		item->host[copy_len] = '\0';
	}

	/* Parse port — validate 1..65535 and store unsigned so high
	 * ports (>=32768) are preserved instead of collapsing. */
	if (field >= 3) {
		int p = atoi(fields[3]);
		if (p <= 0 || p > 65535)
			p = GOPHER_DEFAULT_PORT;
		item->port = (unsigned short)p;
	}
	if (item->port == 0)
		item->port = GOPHER_DEFAULT_PORT;

#ifdef GEOMYS_GOPHER_PLUS
	/* Detect Gopher+ support: 5th tab field starting with '+' */
	item->score = -1;
	item->has_plus = 0;
	if (field >= 4) {
		/* There's a 5th field — check for '+' */
		if (field_lens[4] > 0 && fields[4][0] == '+')
			item->has_plus = 1;
	}

	/* Extract inline score from display text.
	 * Veronica-2 pattern: trailing "(Score: NNN)" */
	if (item->type != GOPHER_INFO) {
		short dlen = strlen(item->display);
		short di;

		for (di = dlen - 1; di >= 8; di--) {
			if (item->display[di] == ')' &&
			    di >= 10) {
				/* Scan back for "(Score: " */
				const char *s =
				    item->display + di;
				short val = 0, mult = 1;
				short digits_left = 3;
				Boolean found = false;

				s--;  /* before ')' */
				while (s > item->display &&
				    *s >= '0' && *s <= '9' &&
				    digits_left > 0) {
					val += (*s - '0') * mult;
					mult *= 10;
					found = true;
					digits_left--;
					s--;
				}
				if (found && s >= item->display + 7 &&
				    strncmp(s - 7, "(Score: ", 8) == 0) {
					if (val > 100) val = 100;
					item->score = val;
					/* Trim score from display */
					s -= 7;
					while (s > item->display &&
					    *(s - 1) == ' ')
						s--;
					item->display[s -
					    item->display] = '\0';
				}
				break;
			}
		}
	}
#endif

	gs->item_count++;
}

/*
 * Parse a gopher:// URI per RFC 4266.
 * Format: gopher://host[:port][/type[selector]]
 */
Boolean
gopher_parse_uri(const char *uri, char *host, short host_size,
    short *port, char *type, char *selector, short sel_size)
{
	const char *p, *host_start, *host_end;
	short len;

	/* Skip scheme */
	if (strncmp(uri, "gopher://", 9) == 0)
		p = uri + 9;
	else
		p = uri;  /* bare hostname */

	/* Parse host */
	host_start = p;
	host_end = 0L;

	while (*p && *p != ':' && *p != '/')
		p++;

	host_end = p;
	len = host_end - host_start;
	if (len <= 0 || len >= host_size)
		return false;
	memcpy(host, host_start, len);
	host[len] = '\0';

	/* Parse optional port. Range-check as an int (1..65535)
	 * before narrowing so a high port is not seen as a negative
	 * short and rewritten to the default. The stored bit pattern
	 * round-trips correctly through the unsigned-short navigate
	 * and build_uri paths. */
	*port = GOPHER_DEFAULT_PORT;
	if (*p == ':') {
		int pnum;

		p++;
		pnum = atoi(p);
		if (pnum < 1 || pnum > 65535)
			pnum = GOPHER_DEFAULT_PORT;
		*port = (short)(unsigned short)pnum;
		while (*p && *p != '/')
			p++;
	}

	/* Parse type and selector */
	*type = GOPHER_DIRECTORY;
	selector[0] = '\0';

	if (*p == '/') {
		p++;
		if (*p) {
			*type = *p;
			p++;
			/* Rest is selector */
			len = strlen(p);
			if (len >= sel_size)
				len = sel_size - 1;
			memcpy(selector, p, len);
			selector[len] = '\0';
		}
	}

	return true;
}

void
gopher_build_uri(char *uri, short uri_size, const char *host,
    unsigned short port, char type, const char *selector)
{
	if (port != GOPHER_DEFAULT_PORT)
		snprintf(uri, uri_size, "gopher://%s:%u/%c%s",
		    host, (unsigned int)port, type, selector);
	else if (selector[0] || type != GOPHER_DIRECTORY)
		snprintf(uri, uri_size, "gopher://%s/%c%s",
		    host, type, selector);
	else
		snprintf(uri, uri_size, "gopher://%s",
		    host);
}

#ifdef GEOMYS_DEBUG
void
gopher_diag_str(char *buf, short buf_size)
{
	snprintf(buf, buf_size,
	    "L:%d P:%d E:%d C:%d A:%d R:%d",
	    g_diag.lines_total, g_diag.lines_parsed,
	    g_diag.lines_empty, g_diag.lines_capped,
	    g_diag.alloc_fails, g_diag.reads);
}
#endif
