/*
 * content.c - Scrollable content area rendering
 */

#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Memory.h>
#include <ToolUtils.h>
#include <Multiverse.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#include "content.h"
#include "browser.h"
#include "gopher.h"
#include "gopher_types.h"
#include "main.h"
#include "settings.h"
#include "session.h"
#include "savefile.h"
#include "theme.h"
#include "color.h"
#include "gopher_icons.h"
#include "wrap.h"
#ifdef GEOMYS_OFFSCREEN
#include "offscreen.h"
#endif
#ifdef GEOMYS_CP437
#include "cp437.h"
#include "glyphs.h"
#endif
#include "utf8.h"
#ifdef GEOMYS_DRAG
#include "drag.h"
#endif
#ifdef GEOMYS_GOPHER_PLUS
#include "gopherplus.h"
#endif

#define CONTENT_LEFT_MARGIN  2  /* px from content rect left edge */

/* Module state */
static ControlHandle g_scrollbar = 0L;
static ControlHandle g_hscrollbar = 0L;
static short g_scroll_pos = 0;      /* first visible row */
static short g_hscroll_pos = 0;     /* first visible pixel column */
static short g_content_max_width = 0; /* max line width in pixels */
static short g_measured_rows = 0;    /* rows measured incrementally */
static GopherState *g_page = 0L;    /* current page to render */
static short g_row_height = ROW_HEIGHT_DEFAULT;  /* dynamic row height */
static short g_baseline_off = 2;  /* baseline offset from row bottom */
static short g_font_id = 4;         /* current font (Monaco) */
static short g_font_size = 9;       /* current font size */
static short g_cell_width = 6;      /* cached CharWidth('M') */
static short g_cell_baseline = 9;   /* cached font ascent */
static CursHandle g_hand_cursor = 0L;  /* hand cursor for links */
#ifdef GEOMYS_CLIPBOARD
static CursHandle g_ibeam_cursor = 0L; /* I-beam cursor for text */
#endif
static short g_hover_row = -1;         /* currently highlighted row, -1 = none */
static short g_hover_status_row = -1;  /* last row shown in status bar hover */
static short g_selected_row = -1;      /* keyboard-selected row, -1 = none */
static short g_in_full_draw = 0;       /* 1 during content_draw loop — skip per-row clip/restore */
static RgnHandle g_clip_rgn = 0L;     /* pre-allocated clip save/restore region */
static RgnHandle g_scroll_rgn = 0L;   /* pre-allocated scroll update region */

/* Dirty-row tracking: skip redrawing rows that haven't changed */
static unsigned char g_dirty[GOPHER_MAX_ITEMS]; /* per-row dirty flag */
static short g_dirty_all = 1;          /* 1 = redraw all rows */
static short g_dirty_count = 0;        /* number of individually dirty rows */

/* Cached visible_rows result — avoids recomputing Rect per call */
static short g_vis_rows_cache = 0;
static short g_vis_rows_valid = 0;

/* Shadow buffer: per-row state for change detection */
#define SHADOW_MAX_ROWS  64   /* max visible rows tracked */
typedef struct {
	short item_index;     /* absolute row index drawn here */
	short hover_flag;     /* was this row hovered? */
	short sel_start;      /* selection start col (-1 = none) */
	short sel_end;        /* selection end col */
} ShadowRow;
static ShadowRow g_shadow[SHADOW_MAX_ROWS];
static short g_shadow_valid;  /* 1 if shadow state is populated */

/*
 * shadow_needs_draw - Check if a row's state has changed since last draw.
 * Returns 1 if the row needs redrawing, 0 if shadow matches.
 * sel_cached: 1 if normalized selection bounds are valid.
 */
static short
shadow_needs_draw(short slot, short row_index, short hover_flag,
    short sel_cached, short norm_sr, short norm_sc,
    short norm_er, short norm_ec)
{
	ShadowRow cur;

	if (!g_shadow_valid || slot >= SHADOW_MAX_ROWS)
		return 1;

	cur.item_index = row_index;
	cur.hover_flag = hover_flag;
	cur.sel_start = -1;
	cur.sel_end = -1;

	if (sel_cached && row_index >= norm_sr &&
	    row_index <= norm_er) {
		cur.sel_start = (row_index == norm_sr) ?
		    norm_sc : 0;
		cur.sel_end = (row_index == norm_er) ?
		    norm_ec : 32767;
	}

	if (cur.item_index == g_shadow[slot].item_index &&
	    cur.hover_flag == g_shadow[slot].hover_flag &&
	    cur.sel_start == g_shadow[slot].sel_start &&
	    cur.sel_end == g_shadow[slot].sel_end)
		return 0;

	return 1;
}

/*
 * shadow_update - Record current row state in shadow buffer.
 */
static void
shadow_update(short slot, short row_index, short hover_flag,
    short sel_cached, short norm_sr, short norm_sc,
    short norm_er, short norm_ec)
{
	if (slot >= SHADOW_MAX_ROWS)
		return;

	g_shadow[slot].item_index = row_index;
	g_shadow[slot].hover_flag = hover_flag;
	g_shadow[slot].sel_start = -1;
	g_shadow[slot].sel_end = -1;

	if (sel_cached && row_index >= norm_sr &&
	    row_index <= norm_er) {
		g_shadow[slot].sel_start =
		    (row_index == norm_sr) ? norm_sc : 0;
		g_shadow[slot].sel_end =
		    (row_index == norm_er) ? norm_ec : 32767;
	}
}

/*
 * port_save_set - Save current port and switch to win's port.
 * Returns saved GrafPtr for later SetPort(save) restore.
 */
static GrafPtr
port_save_set(WindowPtr win)
{
	GrafPtr save;
	GetPort(&save);
	SetPort(win);
	return save;
}

/*
 * content_restore_port_defaults - Reset theme colors and font to system
 * defaults. Prevents themed colors/fonts from leaking into chrome.
 */
static void
content_restore_port_defaults(void)
{
	theme_restore_colors();
	TextFont(systemFont);
	TextSize(12);
}

#ifdef GEOMYS_CLIPBOARD
/* Selection state */
static Selection g_sel;
static short g_win_active = 1;  /* window active flag for selection dimming */
static char g_sel_text_buf[256]; /* temp buffer for selection redraw */

/* Find in page state */
static char g_find_query[64];     /* last search term */
static short g_find_last_row;     /* row of last match (-1 = none) */
static short g_find_active;       /* 1 = have an active search */

/* Forward declarations for selection helpers */
short content_row_text(short row, char *buf, short bufsiz);
static short pixel_to_col(short row, short pixel_x, WindowPtr win);
static short col_to_pixel(short row, short col, WindowPtr win);
static void sel_normalize(short *sr, short *sc, short *er, short *ec);
#endif

/* Scroll bar action procs */
static pascal void scroll_action(ControlHandle ctl, short part);
static pascal void hscroll_action(ControlHandle ctl, short part);
static ControlActionUPP g_scroll_upp = 0L;
static ControlActionUPP g_hscroll_upp = 0L;

/* Forward declaration */
static void content_calc_max_width(WindowPtr win);
static void content_update_hscroll(WindowPtr win);

/* Page type being shown: during downloads the previous page's data
 * is preserved, so use dl_prev_page and scrolling/drawing still work. */
static short
cur_page_type(void)
{
	short ptype;

	if (!g_page)
		return -1;
	ptype = g_page->page_type;
#ifdef GEOMYS_DOWNLOAD
	if (ptype == PAGE_DOWNLOAD || ptype == PAGE_IMAGE)
		ptype = g_page->dl_prev_page;
#endif
	return ptype;
}

static Boolean
is_text_type(short ptype)
{
	return ptype == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || ptype == PAGE_HTML
#endif
	    ;
}

/*
 * ---- Line wrap (Options > Wrap Long Lines) ----
 * The break rule and index live in wrap.c; wrap_sync (below) decides
 * when to wrap, at what width, and keeps scrolling in step.
 */

/* True when the current page is drawn wrapped */
static Boolean
wrap_active(void)
{
	extern GeomysPrefs g_prefs;

	return g_prefs.wrap_lines && g_page && g_page->wrap_first &&
	    g_page->wrap_width > 0 && is_text_type(cur_page_type());
}

/* Count total rows in current page */
static short
count_rows(void)
{
	short ptype;

	if (!g_page)
		return 0;
	ptype = cur_page_type();
	if (ptype == PAGE_DIRECTORY)
		return g_page->item_count;
	if (is_text_type(ptype))
		return wrap_active() ? g_page->wrap_rows :
		    g_page->text_line_count;
	return 0;
}

/*
 * text_row_span - screen row `row` of a text page: sets *start and
 * returns the row's length in bytes. Unwrapped, a row is a line.
 */
static short
text_row_span(short row, const char **start)
{
	if (wrap_active())
		return wrap_row_span(g_page, row, start);
	return wrap_text_line(g_page, row, start);
}

static Boolean
wrap_page_utf8(void)
{
#ifdef GEOMYS_UTF8
	return g_page->utf8_confirmed ? true : false;
#else
	return false;
#endif
}

/* Forget the page's wrap layout (it is rebuilt on the next sync) */
static void
wrap_invalidate(void)
{
	if (g_page) {
		g_page->wrap_lines = 0;
		g_page->wrap_rows = 0;
		g_page->wrap_width = 0;
		g_page->wrap_text_len = -1;
	}
	wrap_forget_cursor();
}

static Boolean wrap_sync(WindowPtr win);

void
content_mark_dirty(short row)
{
	if (row >= 0 && row < GOPHER_MAX_ITEMS) {
		if (!g_dirty[row])
			g_dirty_count++;
		g_dirty[row] = 1;
	}
}

void
content_mark_all_dirty(void)
{
	g_dirty_all = 1;
	g_dirty_count = 0;
	g_shadow_valid = 0;
	g_vis_rows_valid = 0;
}

/* How many rows fit in the visible content area (cached) */
static short
visible_rows(WindowPtr win)
{
	if (!g_vis_rows_valid) {
		Rect r;

		content_get_rect(win, &r);
		g_vis_rows_cache = (r.bottom - r.top) / g_row_height;
		g_vis_rows_valid = 1;
	}
	return g_vis_rows_cache;
}

void
content_init(WindowPtr win)
{
	Rect sb_rect;
	Rect content_r;

	browser_get_content_rect(win, &content_r);

	/* Create vertical scroll bar — extends alongside both
	 * content area and status bar, ends at grow box.
	 * The +1 shares border pixel with grow box top. */
	SetRect(&sb_rect,
	    win->portRect.right - SCROLLBAR_WIDTH,
	    content_r.top - 1,
	    win->portRect.right + 1,
	    win->portRect.bottom - SCROLLBAR_WIDTH + 1);

	g_scrollbar = NewControl(win, &sb_rect, "\p", true,
	    0, 0, 0, scrollBarProc, 0L);

	g_scroll_upp = NewControlActionUPP(scroll_action);
	g_scroll_pos = 0;

	/* Create horizontal scroll bar — below status bar,
	 * left of grow box. Matches Finder scrollbar geometry:
	 * top aligns with grow box top, right frame shares
	 * border pixel with grow box left edge. */
	SetRect(&sb_rect,
	    -1,
	    win->portRect.bottom - SCROLLBAR_WIDTH,
	    win->portRect.right - SCROLLBAR_WIDTH + 1,
	    win->portRect.bottom + 1);

	g_hscrollbar = NewControl(win, &sb_rect, "\p", true,
	    0, 0, 0, scrollBarProc, 0L);

	g_hscroll_upp = NewControlActionUPP(hscroll_action);
	g_hscroll_pos = 0;
	g_content_max_width = 0;

	/* Load hand cursor for hovering over links */
	g_hand_cursor = GetCursor(129);
#ifdef GEOMYS_CLIPBOARD
	/* Load I-beam cursor for text selection */
	g_ibeam_cursor = GetCursor(iBeamCursor);
#endif

	/* Pre-allocate reusable clip save/restore region.
	 * Avoids per-row NewRgn/DisposeRgn overhead.
	 * Guard against re-alloc — content_init runs again on window
	 * reopen and the regions are module-shared (P2-10 leak). */
	if (!g_clip_rgn)
		g_clip_rgn = NewRgn();
	if (!g_scroll_rgn)
		g_scroll_rgn = NewRgn();

	/* Initialize font from prefs */
	{
		extern GeomysPrefs g_prefs;
		g_font_id = g_prefs.font_id;
		g_font_size = g_prefs.font_size;
		content_update_font();
	}
}

void
content_cleanup(void)
{
	if (g_clip_rgn) {
		DisposeRgn(g_clip_rgn);
		g_clip_rgn = 0L;
	}
	if (g_scroll_rgn) {
		DisposeRgn(g_scroll_rgn);
		g_scroll_rgn = 0L;
	}
	if (g_hscrollbar) {
		DisposeControl(g_hscrollbar);
		g_hscrollbar = 0L;
	}
	if (g_scrollbar) {
		DisposeControl(g_scrollbar);
		g_scrollbar = 0L;
	}
	g_page = 0L;
}

void
content_set_page(GopherState *gs)
{
	g_page = gs;
	wrap_invalidate();
	g_scroll_pos = 0;
	g_hscroll_pos = 0;
	g_content_max_width = 0;
	g_measured_rows = 0;
	g_hover_row = -1;
	g_hover_status_row = -1;
	content_mark_all_dirty();
	g_shadow_valid = 0;
#ifdef GEOMYS_CLIPBOARD
	/* Clear selection on page change */
	g_sel.active = 0;
	g_sel.selecting = 0;
	g_sel.word_mode = 0;
	g_sel.last_click_ticks = 0;
	/* Reset find state on page change */
	g_find_active = 0;
	g_find_last_row = -1;
#endif
}

void
content_get_rect(WindowPtr win, Rect *r)
{
	Rect browser_r;

	browser_get_content_rect(win, &browser_r);
	/* Exclude scrollbar column */
	SetRect(r, browser_r.left, browser_r.top,
	    win->portRect.right - SCROLLBAR_WIDTH,
	    browser_r.bottom);
}

void
content_update_scroll(WindowPtr win)
{
	short total, vis, max_val;

	if (!g_scrollbar)
		return;

	wrap_sync(win);
	total = count_rows();
	vis = visible_rows(win);
	max_val = total - vis;
	if (max_val < 0)
		max_val = 0;

	SetControlMaximum(g_scrollbar, max_val);
	SetControlValue(g_scrollbar, g_scroll_pos);

	/* Dim if nothing to scroll */
	HiliteControl(g_scrollbar, max_val > 0 ? 0 : 255);

	/* Update horizontal scrollbar */
	content_update_hscroll(win);
}

#ifdef GEOMYS_CP437
/*
 * cp437_translate_if_needed - Single-pass CP437 to Mac Roman translation.
 * Scans for high bytes; if none found, returns 0 (caller should use original).
 * If found, translates entire line into dst and returns output length.
 * dst must be at least 256 bytes.
 */
static short
cp437_translate_if_needed(char *dst, const char *src, short len)
{
	short i, out = 0;
	short first_high = -1;

	/* Scan for first high byte */
	for (i = 0; i < len; i++) {
		if ((unsigned char)src[i] > 0x7F) {
			first_high = i;
			break;
		}
	}
	if (first_high < 0)
		return 0;  /* pure ASCII — use original */

	/* Copy ASCII prefix, then translate from first high byte */
	if (first_high > 0) {
		if (first_high > 255) first_high = 255;
		memcpy(dst, src, first_high);
		out = first_high;
	}
	for (i = first_high; i < len && out < 255; i++) {
		unsigned char ch = (unsigned char)src[i];
		const CP437Entry *e = &cp437_table[ch];

		switch (e->method) {
		case CP437_ASCII:
		case CP437_MACROMAN:
			dst[out++] = (char)e->value;
			break;
		case CP437_GLYPH: {
			const GlyphInfo *gi =
			    glyph_get_info(e->value);
			dst[out++] = (gi && gi->copy_char) ?
			    gi->copy_char : '?';
			break;
		}
		default:
			dst[out++] = ' ';
			break;
		}
	}
	return out;
}
#endif /* GEOMYS_CP437 */

/*
 * text_transcode_if_needed - unified draw-time transcode hook.
 * Tries UTF-8 first (modern Gopher servers); if the line is valid
 * multi-byte UTF-8 it is transcoded to Mac Roman + ASCII into dst and
 * the output length (>= 0) is returned.  Otherwise falls back to the
 * CP437 translator.  Returns 0 when there is nothing to do (pure ASCII
 * or no transcoder compiled) and the caller should draw the raw bytes.
 * dst must hold at least min(len, dstcap) bytes.
 *
 * Only compiled when at least one transcoder is enabled; in the minimal
 * preset (UTF8 and CP437 both off) the call sites are likewise compiled
 * out, so this would otherwise be an unused static function.
 */
#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
#ifdef GEOMYS_UTF8
/*
 * page_utf8_confirmed - has the current page shown it is UTF-8?
 *
 * Lines are drawn in any order, so the decision is per page, not per
 * line: scan whatever text (or directory titles) has arrived since the
 * last call, and latch gs->utf8_confirmed on the first clean 3/4-byte
 * or Latin-1 sequence.  Until then the 2-byte CP437 guard stays on.
 * The cursors are reset wherever a page is cleared or restored.
 */
static short
page_utf8_confirmed(GopherState *gs)
{
	short found = 0;

	if (!gs)
		return 0;
	if (gs->utf8_confirmed)
		return 1;

	if (gs->text_buf && gs->utf8_scan_pos < gs->text_len)
		gs->utf8_scan_pos += utf8_scan_confirm(
		    gs->text_buf + gs->utf8_scan_pos,
		    gs->text_len - gs->utf8_scan_pos, &found);

	while (!found && gs->items && gs->utf8_scan_item < gs->item_count) {
		const char *d = gs->items[gs->utf8_scan_item++].display;

		utf8_scan_confirm(d, (long)strlen(d), &found);
	}

	if (found)
		gs->utf8_confirmed = true;
	return found;
}
#endif

static short
text_transcode_if_needed(char *dst, short dstcap, const char *src, short len)
{
#ifdef GEOMYS_UTF8
	short n = utf8_transcode_line(dst, dstcap, src, len,
	    page_utf8_confirmed(g_page));
	if (n >= 0)
		return n;
#endif
#ifdef GEOMYS_CP437
	(void)dstcap;
	return cp437_translate_if_needed(dst, src, len);
#else
	(void)dst; (void)dstcap; (void)src; (void)len;
	return 0;
#endif
}
#endif /* GEOMYS_UTF8 || GEOMYS_CP437 */

/*
 * draw_selection_rect - highlight a selection region using
 * theme sel_bg/sel_fg on color systems, or InvertRect on mono.
 * Fills the rect with sel_bg, then redraws the row text clipped
 * to the selection rect using sel_fg for true inverse theming.
 */
#ifdef GEOMYS_CLIPBOARD
static void
draw_selection_rect(Rect *inv_r, short row_index,
    short y, WindowPtr win,
    const char *row_text, short row_text_len)
{
#ifdef GEOMYS_THEMES
#ifdef GEOMYS_COLOR
	if (offscreen_is_color()) {
		const ThemeColors *st = theme_current();
		if (st) {
			Rect cr;
			const char *text;
			short text_len;
			short text_x;

			/* Fill selection background */
			theme_set_bg(&st->sel_bg);
			EraseRect(inv_r);
			theme_set_fg(&st->sel_fg);

			/* Use pre-formatted text if provided,
			 * otherwise fetch it */
			if (row_text && row_text_len > 0) {
				text = row_text;
				text_len = row_text_len;
			} else {
				char row_buf[256];

				text_len = content_row_text(
				    row_index, row_buf,
				    sizeof(row_buf));
				if (text_len > 0) {
					memcpy(g_sel_text_buf,
					    row_buf, text_len);
					g_sel_text_buf[text_len]
					    = '\0';
					text = g_sel_text_buf;
				} else {
					text = 0L;
				}
			}

			/* Redraw text clipped to selection.
			 * During full draw, content_draw() owns
			 * g_clip_rgn — use content rect to
			 * restore clip instead of the region.
			 * Outside full draw, save/restore via
			 * g_clip_rgn as usual. */
			if (text && text_len > 0) {
				content_get_rect(win, &cr);
				if (!g_in_full_draw && g_clip_rgn)
					GetClip(g_clip_rgn);
				ClipRect(inv_r);

				text_x = cr.left + CONTENT_LEFT_MARGIN -
				    g_hscroll_pos;
				MoveTo(text_x, y - g_baseline_off);
				DrawText((Ptr)text, 0, text_len);

				if (g_in_full_draw)
					ClipRect(&cr);
				else if (g_clip_rgn)
					SetClip(g_clip_rgn);
			}

			theme_reset_cache();
			return;
		}
	}
#endif
#endif
	/* Mono fallback: plain inversion */
	InvertRect(inv_r);
}
#endif /* GEOMYS_CLIPBOARD */

/*
 * Style tag lookups. Each returns a string suitable for insertion as the
 * row's type prefix/suffix, modeled after a historical Gopher client.
 */

/* UMN curses client tag dictionary — verbatim from the gopher(1)
 * manpage. Tags are appended AFTER the display name in the authentic
 * style (directories use a trailing "/" instead of a bracket). Text
 * and info render bare — classic Unix "plain files need no tag". */
static const char *
umn_tag(char type)
{
	switch (type) {
	case GOPHER_CSO:       return "<CSO>";
	case GOPHER_BINHEX:    return "<HQX>";
	case GOPHER_DOS:       return "<PC Bin>";
	case GOPHER_UUENCODE:  return "<UU>";
	case GOPHER_SEARCH:    return "<?>";
	case GOPHER_TELNET:    return "<TEL>";
	case GOPHER_BINARY:    return "<Bin>";
	case GOPHER_TN3270:    return "<3270>";
	case GOPHER_GIF:
	case GOPHER_IMAGE:
	case GOPHER_PNG:       return "<Picture>";
	case GOPHER_DOC:
	case GOPHER_RTF:       return "<MIME>";
	case GOPHER_HTML:      return "<HTML>";
	case GOPHER_SOUND:     return "<)";
	default:               return 0L;
	}
}

/* Xgopher 1.3 prefix dictionary — from xgopher.1.3/conf.h (Allan
 * Tuchman, UIUC). All prefixes are exactly 6 chars so the name column
 * stays aligned. Built-in types use xgopher's own tags; extended
 * types (BinHex, DOS, UU, HTML, DOC, RTF, PNG, MIME) use the same
 * 3-char lowercase pattern. */
static const char *
xgopher_prefix(char type)
{
	switch (type) {
	case GOPHER_TEXT:      return "      ";  /* 6 spaces, bare */
	case GOPHER_DIRECTORY: return "\xC8     ";  /* » + 5 spaces */
	case GOPHER_CSO:       return "<cso> ";
	case GOPHER_SEARCH:    return "<idx> ";
	case GOPHER_TELNET:    return "<tel> ";
	case GOPHER_TN3270:    return "<tn3> ";
	case GOPHER_BINARY:    return "<bin> ";
	case GOPHER_IMAGE:
	case GOPHER_GIF:
	case GOPHER_PNG:       return "<img> ";
	case GOPHER_SOUND:     return "<snd> ";
	/* Extended types — follow the same 3-char lowercase pattern. */
	case GOPHER_BINHEX:    return "<hqx> ";
	case GOPHER_DOS:       return "<dos> ";
	case GOPHER_UUENCODE:  return "<uue> ";
	case GOPHER_HTML:      return "<htm> ";
	case GOPHER_DOC:       return "<doc> ";
	case GOPHER_RTF:       return "<rtf> ";
	case GOPHER_ERROR:
	default:               return "< ? > ";
	}
}

/* PC Gopher II v1.05 single-char brackets. v1.05 only defined
 * <F> <D> <S> <P> <T>; the rest are extrapolated in the same style
 * so modern Gopherspace is legible (<B> bin, <I> image, etc.). */
static char
pcgopher_tag_char(char type)
{
	switch (type) {
	case GOPHER_TEXT:       return 'F';
	case GOPHER_DIRECTORY:  return 'D';
	case GOPHER_CSO:        return 'P';
	case GOPHER_ERROR:      return '!';
	case GOPHER_BINHEX:
	case GOPHER_DOS:
	case GOPHER_UUENCODE:
	case GOPHER_BINARY:     return 'B';
	case GOPHER_SEARCH:     return 'S';
	case GOPHER_TELNET:
	case GOPHER_TN3270:     return 'T';
	case GOPHER_GIF:
	case GOPHER_IMAGE:
	case GOPHER_PNG:        return 'I';
	case GOPHER_HTML:       return 'H';
	case GOPHER_SOUND:      return 'M';
	case GOPHER_DOC:
	case GOPHER_RTF:        return 'F';
	default:                return '?';
	}
}

/*
 * format_row_text - Build formatted row string for a directory item.
 *
 * Produces a style-appropriate prefix, the item's display name, and a
 * style-appropriate suffix. Five styles are supported, each mimicking a
 * classic Gopher client convention:
 *
 *   TurboGopher  — 3-space indent; icon drawn separately by caller
 *   UMN Curses   — "[N]  name" line-numbered rows, dirs get "/",
 *                  other types get trailing " <Tag>"
 *   Xgopher      — xgopher 1.3 emulation: "» " dirs, lowercase
 *                  <bin>/<cso>/<tel>/<img>/<snd> bracket prefixes
 *   PC Gopher II — fixed "<X> " prefix (single-char bracket)
 *   RFC 1436     — raw RFC 1436 type char in "<X> " prefix
 *
 * out_split: if non-NULL, receives the name/metadata split position.
 * out_label_len: if non-NULL, receives the byte count at the start of
 *   the output that should be rendered in label color (the type tag
 *   itself, excluding padding). 0 means no label-colored portion.
 * row_num: 1-based row number for UMN Curses "[N]" prefix. 0 means
 *   no number; used by callers that don't have row context.
 * Uses memcpy for prefixes — avoids snprintf overhead on 68000.
 */
static short
format_row_text(GopherItem *item, short page_style, char *buf,
    short bufsiz, short *out_split, short *out_label_len,
    short row_num)
{
	const char *disp = item->display;
	short dlen = strlen(disp);
	short split_pos = -1;
	short name_len, li, pos, avail;
	short label_len = 0;
	Boolean is_info = (item->type == GOPHER_INFO);
#ifdef GEOMYS_GOPHER_PLUS
	extern GeomysPrefs g_prefs;
#endif
#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
	/* Function scope so a transcoded name survives past the
	 * transcode block into the memcpy below (P2-6). */
	char xname[256];
#endif

	/* Find split point: first run of 2+ spaces separates
	 * name from metadata (skip info lines — plain text may
	 * have natural double spaces e.g. after periods) */
	if (!is_info) {
		for (li = 1; li < dlen - 1; li++) {
			if (disp[li] == ' ' &&
			    disp[li + 1] == ' ') {
				split_pos = li;
				break;
			}
		}
	}

	if (out_split)
		*out_split = split_pos;

	name_len = (split_pos > 0) ? split_pos : dlen;

	if (bufsiz <= 0) {
		if (out_label_len)
			*out_label_len = 0;
		return 0;
	}

	pos = 0;

	/* Info lines render bare in most styles. RFC 1436 wraps the
	 * "i" character for every row (protocol inspection) and UMN
	 * Curses needs to indent info rows to align with the numbered
	 * rows' name column, so both fall through to the switch. */
	if (is_info && page_style != STYLE_UMN_CURSES &&
	    page_style != STYLE_RFC1436) {
		short indent;

		if (page_style == STYLE_TURBOGOPHER)
			indent = 3;
		else
			indent = 4;

		if (pos + indent < bufsiz) {
			memcpy(buf + pos, "      ", indent);
			pos += indent;
		}
	} else {
#ifdef GEOMYS_GOPHER_PLUS
		/* Score prefix for search results: "[NNN] ".
		 * Skip in TurboGopher (the icon is drawn at column 0 and
		 * would overlap) and Xgopher (fixed 6-char prefix column
		 * has no room). */
		if (g_prefs.gopher_plus && g_page &&
		    g_page->cur_type == GOPHER_SEARCH &&
		    item->score >= 0 &&
		    page_style != STYLE_TURBOGOPHER &&
		    page_style != STYLE_XGOPHER &&
		    page_style != STYLE_UMN_CURSES &&
		    pos + 6 < bufsiz) {
			short sv = item->score;

			if (sv > 100) sv = 100;
			buf[pos++] = '[';
			if (sv >= 100)
				buf[pos++] = '0' + sv / 100;
			else
				buf[pos++] = ' ';
			if (sv >= 10)
				buf[pos++] = '0' +
				    (sv / 10) % 10;
			else
				buf[pos++] = ' ';
			buf[pos++] = '0' + sv % 10;
			buf[pos++] = ']';
		}
#endif

		switch (page_style) {
		case STYLE_TURBOGOPHER:
			/* 3-space text indent; icon drawn by caller.
			 * Fits the 11-px small-font and 16-px large-font
			 * icons with one pixel-column of space before
			 * the name — matches TurboGopher's tight pairing. */
			if (pos + 3 < bufsiz) {
				memcpy(buf + pos, "   ", 3);
				pos += 3;
			}
			break;

		case STYLE_UMN_CURSES:
			/* UMN curses emulation: "[N]" bracket prefix using
			 * the row's absolute 1-based position in the menu,
			 * then the name, then "/" or " <Tag>" suffix below.
			 * 1- and 2-digit numbers share a 5-char field for
			 * alignment; 3+ digit numbers expand the field by 1
			 * each (always ≥1 trailing space). Info rows get a
			 * 5-space indent so their text aligns with names. */
			if (row_num > 0 && pos + 7 < bufsiz) {
				short n = row_num;
				short nd;
				short field_w;
				short tail;

				if (n >= 1000) nd = 4;
				else if (n >= 100) nd = 3;
				else if (n >= 10) nd = 2;
				else nd = 1;

				buf[pos++] = '[';
				if (nd >= 4)
					buf[pos++] = '0' + (n / 1000);
				if (nd >= 3)
					buf[pos++] = '0' + ((n / 100) % 10);
				if (nd >= 2)
					buf[pos++] = '0' + ((n / 10) % 10);
				buf[pos++] = '0' + (n % 10);
				buf[pos++] = ']';
				label_len = nd + 2;  /* "[N..N]" */

				/* Field width: 5 for 1-2 digits, then
				 * nd+2+1 for 3+ digits (min 1 trailing). */
				field_w = (nd <= 2) ? 5 : (nd + 3);
				tail = field_w - (nd + 2);
				while (tail-- > 0 &&
				    pos + 1 < bufsiz)
					buf[pos++] = ' ';
			} else if (pos + 5 < bufsiz) {
				/* Info row or no number: 5-space indent. */
				memcpy(buf + pos, "     ", 5);
				pos += 5;
			}
			break;

		case STYLE_XGOPHER: {
			/* xgopher 1.3 emulation: 6-char fixed prefix for
			 * every type — "»     " for directories, "<xxx> "
			 * lowercase brackets for everything else. Plain
			 * text renders bare (6 spaces). */
			const char *p = xgopher_prefix(item->type);

			if (p && pos + 6 < bufsiz) {
				memcpy(buf + pos, p, 6);
				pos += 6;
				/* Label color portion: the tag only. */
				if (item->type == GOPHER_TEXT)
					label_len = 0;
				else if (item->type == GOPHER_DIRECTORY)
					label_len = 1;  /* "»" */
				else
					label_len = 5;  /* "<xxx>" */
			}
			break;
		}

		case STYLE_PCGOPHER: {
			/* "<X> " — single-char bracket + 1-space padding.
			 * Fixed 4-char prefix keeps the name column aligned. */
			char tag = pcgopher_tag_char(item->type);

			if (pos + 4 < bufsiz) {
				buf[pos++] = '<';
				buf[pos++] = tag;
				buf[pos++] = '>';
				buf[pos++] = ' ';
				label_len = 3;
			}
			break;
		}

		case STYLE_RFC1436:
			/* "<X> " — raw RFC 1436 type character wrapped
			 * uniformly in angle brackets for every row. */
			if (pos + 4 < bufsiz) {
				buf[pos++] = '<';
				buf[pos++] = item->type ?
				    item->type : '?';
				buf[pos++] = '>';
				buf[pos++] = ' ';
				label_len = 3;
			}
			break;

		default:
			/* Unknown style (shouldn't happen). Render bare. */
			if (pos + 4 < bufsiz) {
				memcpy(buf + pos, "    ", 4);
				pos += 4;
			}
			break;
		}
	}

	/* Transcode the display NAME (only) before truncation/copy so
	 * directory titles with umlauts/accents render as Mac Roman
	 * instead of UTF-8 (or CP437) mojibake.  Style prefixes/suffixes
	 * are ASCII and are never touched.  Info rows ('i') flow through
	 * here too.  Pure-ASCII names return 0 and keep the original disp. */
#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
	{
		short xn = text_transcode_if_needed(xname, sizeof(xname),
		    disp, name_len);

		if (xn > 0) {
			disp = xname;
			name_len = xn;
		}
	}
#endif

	/* Append name portion */
	avail = bufsiz - pos - 1;  /* leave room for NUL */
	if (name_len > avail)
		name_len = avail;
	if (name_len > 0) {
		memcpy(buf + pos, disp, name_len);
		pos += name_len;
	}

	/* Style-specific suffix after the name */
	if (!is_info) {
		if (page_style == STYLE_UMN_CURSES) {
			if (item->type == GOPHER_DIRECTORY) {
				if (pos + 1 < bufsiz)
					buf[pos++] = '/';
			} else {
				const char *tag = umn_tag(item->type);

				if (tag) {
					short tlen = strlen(tag);

					avail = bufsiz - pos - 2;
					if (tlen > avail)
						tlen = avail;
					if (pos + 1 < bufsiz)
						buf[pos++] = ' ';
					if (tlen > 0) {
						memcpy(buf + pos,
						    tag, tlen);
						pos += tlen;
					}
				}
			}
		}
	}

	buf[pos] = '\0';
	if (out_label_len)
		*out_label_len = label_len;
	return pos;
}

#if defined(GEOMYS_THEMES) && defined(GEOMYS_COLOR)
/*
 * set_item_fg_color - Set QuickDraw foreground color based on item type.
 * Extracts the repeated type-to-color selection pattern.
 */
static void
set_item_fg_color(const ThemeColors *t, char type)
{
	if (type == GOPHER_ERROR)
		theme_set_fg(&t->link_error);
	else if (type == GOPHER_SEARCH)
		theme_set_fg(&t->link_search);
	else if (gopher_type_is_download(type))
		theme_set_fg(&t->link_download);
	else if (gopher_type_navigable(type) ||
	    type == GOPHER_HTML)
		theme_set_fg(&t->link);
	else
		theme_set_fg(&t->link_external);
}
#endif

#ifdef GEOMYS_THEMES
/*
 * theme_erase_row - Erase a row with theme-appropriate background.
 * Handles three code paths: Color QD + theme, mono dark + theme, fallback.
 * Sets foreground to theme text color on color path.
 * is_hover: highlight with hover_bg instead of bg (directory rows only).
 */
static void
theme_erase_row(const Rect *erase_r, short is_hover,
    const ThemeColors *t)
{
	short did_erase = 0;

	if (t) {
#ifdef GEOMYS_COLOR
		if (offscreen_is_color()) {
			if (is_hover)
				theme_set_bg(&t->hover_bg);
			else
				theme_set_bg(&t->bg);
			theme_set_fg(&t->text);
			EraseRect(erase_r);
			did_erase = 1;
		} else
#endif
		if (t->is_dark) {
			PaintRect(erase_r);
			TextMode(srcBic);
			did_erase = 1;
		}
	}
	if (!did_erase)
		EraseRect(erase_r);
}

#endif /* GEOMYS_THEMES */

#ifdef GEOMYS_CLIPBOARD
/*
 * content_draw_selection - Draw selection highlighting for a row.
 * Shared helper for both directory and text row drawing.
 * row_index: the absolute row index (item index or line index).
 * y: baseline y position for the row.
 * r: the content rect for clipping bounds.
 * text/text_len: pre-formatted row text (0L/0 for text rows).
 *
 * Guarded by GEOMYS_CLIPBOARD only (not GEOMYS_THEMES): it is called
 * from the row draw paths whenever clipboard/selection is compiled in,
 * and uses no theme-only helpers (draw_selection_rect handles the
 * mono/color split internally). Keeping it under THEMES broke the
 * --no-themes link (P1-11).
 */
static void
content_draw_selection(WindowPtr win, short row_index,
    short y, const Rect *r, const char *text, short text_len)
{
	short sr, sc, er, ec;

	if (!g_sel.active || !g_win_active)
		return;

	sr = g_sel.anchor_row;
	sc = g_sel.anchor_col;
	er = g_sel.extent_row;
	ec = g_sel.extent_col;
	sel_normalize(&sr, &sc, &er, &ec);

	if (row_index >= sr && row_index <= er) {
		Rect inv_r;
		short x1, x2;

		if (sr == er) {
			x1 = col_to_pixel(row_index, sc, win);
			x2 = col_to_pixel(row_index, ec, win);
		} else if (row_index == sr) {
			x1 = col_to_pixel(row_index, sc, win);
			x2 = r->right;
		} else if (row_index == er) {
			x1 = r->left;
			x2 = col_to_pixel(row_index, ec, win);
		} else {
			x1 = r->left;
			x2 = r->right;
		}

		if (x2 > x1) {
			SetRect(&inv_r, x1,
			    y - g_row_height, x2, y);
			draw_selection_rect(&inv_r, row_index,
			    y, win, text, text_len);
		}
	}
}
#endif /* GEOMYS_CLIPBOARD */

/* Draw a single directory row.
 * Self-contained — sets clip, font, erases, draws.
 * row_index is the absolute index in g_page->items[].
 * content_r: pre-computed content rect (avoids per-row recomputation).
 * theme: pre-fetched theme pointer (avoids per-row theme_current() call). */
static void
content_draw_row(WindowPtr win, short row_index,
    const Rect *content_r, const void *theme)
{
	Rect r, erase_r;
	short y, content_width;
	GopherItem *item;
	char line[256];
	short len, text_width, split_pos, label_len;
	Str255 ps;
	extern GeomysPrefs g_prefs;
#ifdef GEOMYS_THEMES
	const ThemeColors *t = (const ThemeColors *)theme;
#else
	(void)theme;
#endif

	if (!g_page || g_page->page_type != PAGE_DIRECTORY)
		return;
	if (row_index < 0 || row_index >= g_page->item_count)
		return;

	r = *content_r;

	/* Skip if not visible */
	if (row_index < g_scroll_pos ||
	    row_index >= g_scroll_pos + visible_rows(win))
		return;

	if (!g_in_full_draw && g_clip_rgn) {
		GetClip(g_clip_rgn);
		ClipRect(&r);
	}

	y = r.top + (row_index - g_scroll_pos + 1)
	    * g_row_height;

	SetRect(&erase_r, r.left, y - g_row_height,
	    r.right, y);

#ifdef GEOMYS_THEMES
	theme_erase_row(&erase_r,
	    (row_index == g_hover_row), t);
#ifdef GEOMYS_COLOR
	/* Override foreground per item type (directory rows) */
	if (offscreen_is_color() && t) {
		GopherItem *ti = &g_page->items[row_index];

		if (ti->type != GOPHER_INFO)
			set_item_fg_color(t, ti->type);
	}
#endif
#else
	EraseRect(&erase_r);
#endif

	TextFont(g_font_id);
	TextSize(g_font_size);
	content_width = r.right - r.left - CONTENT_LEFT_MARGIN * 2;

	item = &g_page->items[row_index];

	/* Format line with style prefix (memcpy-based) */
	label_len = 0;
	{
		/* UMN Curses numbers non-info rows by their absolute
		 * position in the menu (info lines count in the index
		 * but don't display their own bracket — the gap is how
		 * you can tell the real UMN client has skipped them). */
		short rn = 0;

		if (g_prefs.page_style == STYLE_UMN_CURSES &&
		    item->type != GOPHER_INFO)
			rn = row_index + 1;
		len = format_row_text(item, g_prefs.page_style, line,
		    sizeof(line), &split_pos, &label_len, rn);
	}
	if (len > 255) len = 255;

	/* Measure name width — only the hover underline (one row) and
	 * the Show Details metadata layout consume it, so skip the
	 * TextWidth trap for every other drawn row (PERF-4). */
	if (row_index == g_hover_row ||
	    (split_pos > 0 && g_prefs.show_details))
		text_width = TextWidth(line, 0, len);
	else
		text_width = 0;

	/* Draw with horizontal offset —
	 * ClipRect handles clipping automatically.
	 * Styles with a label-colored type tag (UMN Curses/Xgopher/
	 * PC Gopher II/RFC 1436) draw the tag in label color,
	 * then the name in link color. TurboGopher reports label_len
	 * of 0 because the icon carries the type cue instead. */
#if defined(GEOMYS_THEMES) && defined(GEOMYS_COLOR)
	if (offscreen_is_color() &&
	    item->type != GOPHER_INFO) {
		if (t && label_len > 0) {
			Str255 lps;
			short name_start = label_len;

			if (name_start > len)
				name_start = len;

			/* Draw label in label color */
			theme_set_fg(&t->label);
			lps[0] = name_start;
			memcpy(lps + 1, line, name_start);
			MoveTo(r.left + CONTENT_LEFT_MARGIN -
			    g_hscroll_pos, y - g_baseline_off);
			DrawString(lps);

			/* Draw remainder (padding + name + suffix)
			 * in link color */
			set_item_fg_color(t, item->type);
			if (len > name_start) {
				ps[0] = len - name_start;
				memcpy(ps + 1,
				    line + name_start,
				    len - name_start);
				DrawString(ps);
			}
		} else if (t) {
			/* No label portion (TurboGopher or bare row):
			 * whole text in link color */
			set_item_fg_color(t, item->type);
			ps[0] = len;
			memcpy(ps + 1, line, len);
			MoveTo(r.left + CONTENT_LEFT_MARGIN -
			    g_hscroll_pos, y - g_baseline_off);
			DrawString(ps);
		} else {
			ps[0] = len;
			memcpy(ps + 1, line, len);
			MoveTo(r.left + CONTENT_LEFT_MARGIN -
			    g_hscroll_pos, y - g_baseline_off);
			DrawString(ps);
		}
	} else
#endif
	{
		ps[0] = len;
		memcpy(ps + 1, line, len);
		MoveTo(r.left + CONTENT_LEFT_MARGIN - g_hscroll_pos,
		    y - g_baseline_off);
		DrawString(ps);
	}

	/* Draw icon for TurboGopher style */
	if (g_prefs.page_style == STYLE_TURBOGOPHER &&
	    item->type != GOPHER_INFO) {
		short ix, iy, inv;

		ix = r.left + CONTENT_LEFT_MARGIN - g_hscroll_pos;
		inv = 0;
#ifdef GEOMYS_THEMES
		/* Mono dark: use srcBic to
		 * draw white icons on black
		 * background */
		if (theme_is_dark() &&
		    !theme_is_color())
			inv = 1;
#if defined(GEOMYS_COLOR)
		if (offscreen_is_color() && t) {
			theme_set_fg(&t->label);
			inv = 0;
		}
#endif
#endif
		/* Use 16x16 SICN for larger fonts,
		 * 11x11 bitmaps for small fonts */
		if (g_row_height >= 16) {
			short sid;
			sid = gopher_sicn_for_type(
			    item->type);
			if (sid) {
				iy = y - g_row_height +
				    (g_row_height -
				    16) / 2;
#if defined(GEOMYS_COLOR)
				/* Skip cicn on dark themes —
				 * cicn has hardcoded colors
				 * that lack contrast. Use SICN
				 * with theme fg instead. */
				if (!offscreen_is_color() ||
				    (t && t->is_dark) ||
				    !gopher_cicn_draw(
				    sid, ix, iy))
#endif
				gopher_sicn_draw(sid,
				    ix, iy, inv);
			}
		} else {
			const GopherIcon *gi;
			gi = gopher_icon_for_type(
			    item->type);
			if (gi) {
				iy = y - g_row_height +
				    (g_row_height -
				    gi->height) / 2;
				gopher_icon_draw(gi,
				    ix, iy, inv);
			}
		}
	}

	/* Draw metadata right-aligned when Show
	 * Details is on and metadata exists.
	 * Metadata stays fixed at right edge
	 * (not affected by hscroll). */
	if (split_pos > 0 && g_prefs.show_details) {
		const char *disp = item->display;
		short dlen = strlen(disp);
		const char *rp = disp + split_pos;
		short right_len, right_w;
		short right_avail;
		short ellipsis_w;

		ellipsis_w = TextWidth("\xC9", 0, 1);

		/* Skip padding spaces */
		while (*rp == ' ' && rp < disp + dlen)
			rp++;
		right_len = dlen - (rp - disp);

		if (right_len > 0 && right_len < 100) {
			char right_buf[100];

			right_avail = content_width -
			    text_width - 4;

			/* Bail before any measurement/truncation when
			 * there is no room even for the ellipsis — the
			 * metadata would be discarded anyway (PERF-2). */
			if (right_avail > ellipsis_w) {
				right_w = TextWidth(rp, 0,
				    right_len);

				/* Truncate metadata from right with
				 * ellipsis if needed. Binary-search the
				 * longest prefix that fits instead of
				 * shrinking one char at a time (PERF-2). */
				if (right_w > right_avail &&
				    right_len > 1) {
					short mw = right_avail
					    - ellipsis_w;
					short lo = 1;
					short hi = right_len;
					short fit = 1;

					memcpy(right_buf, rp,
					    right_len);
					while (lo <= hi) {
						short mid =
						    (lo + hi) / 2;
						if (TextWidth(right_buf,
						    0, mid) <= mw) {
							fit = mid;
							lo = mid + 1;
						} else {
							hi = mid - 1;
						}
					}
					right_len = fit;
					right_buf[right_len] =
					    '\xC9';
					right_len++;
					right_w = TextWidth(
					    right_buf, 0,
					    right_len);
					rp = right_buf;
				}

				/* Right-align metadata */
#ifdef GEOMYS_THEMES
#ifdef GEOMYS_COLOR
				if (t && offscreen_is_color())
					theme_set_fg(
					    &t->metadata);
#endif
#endif
				ps[0] = right_len;
				memcpy(ps + 1, rp,
				    right_len);
				MoveTo(r.right - 4 -
				    right_w, y - g_baseline_off);
				DrawString(ps);
			}
		}
	}

	/* Underline on hover */
	{
		short show_underline;

		show_underline = (row_index == g_hover_row);

		if (show_underline) {
			/* line now contains only prefix + name
			 * (no metadata), so underline it all */
#ifdef GEOMYS_THEMES
#ifdef GEOMYS_COLOR
			if (t && t->is_dark && offscreen_is_color()) {
				/* Color GWorld dark: set pen to
				 * text color for visible underline */
				theme_set_fg(&t->text);
			} else
#endif
			if (t && t->is_dark && !theme_is_color()) {
				/* Mono dark: pen is black on black bg.
				 * Use patBic to draw white underline
				 * matching the srcBic text. */
				PenMode(patBic);
			}
#endif
			MoveTo(r.left + CONTENT_LEFT_MARGIN - g_hscroll_pos,
			    y - 1);
			LineTo(r.left + CONTENT_LEFT_MARGIN - g_hscroll_pos +
			    text_width, y - 1);
#ifdef GEOMYS_THEMES
			if (t && t->is_dark && !theme_is_color())
				PenNormal();
#endif
		}
	}

#ifdef GEOMYS_CLIPBOARD
	content_draw_selection(win, row_index, y, &r, line, len);
#endif

	/* Keyboard selection focus ring */
	if (row_index == g_selected_row) {
		PenState pen_save;
		Rect ring_r;

		GetPenState(&pen_save);
		PenSize(1, 1);
		PenPat(&qd.gray);
		SetRect(&ring_r, r.left + 1, y - g_row_height,
		    r.right - 1, y);
		FrameRect(&ring_r);
		SetPenState(&pen_save);
	}

#ifdef GEOMYS_THEMES
	/* Restore normal text mode if dark theme used srcBic */
	if (theme_is_dark() && !theme_is_color())
		TextMode(srcOr);
#endif

	/* Restore port defaults after themed row draw */
	if (!g_in_full_draw)
		content_restore_port_defaults();

	if (!g_in_full_draw && g_clip_rgn)
		SetClip(g_clip_rgn);
}

/* Draw a single text row by index.
 * Self-contained — sets clip, font, erases, draws.
 * Uses text_lines[] for O(1) offset lookup.
 * content_r: pre-computed content rect (avoids per-row recomputation).
 * theme: pre-fetched theme pointer (avoids per-row theme_current() call). */
static void
content_draw_text_row(WindowPtr win, short line_index,
    const Rect *content_r, const void *theme)
{
	Rect r, erase_r;
	short y;
	const char *line_start;
	short line_len;

	if (!g_page || (g_page->page_type != PAGE_TEXT
#ifdef GEOMYS_HTML
	    && g_page->page_type != PAGE_HTML
#endif
	    ))
		return;
	if (!g_page->text_buf || !g_page->text_lines)
		return;
	/* line_index is a screen row: a source line, or one piece of
	 * a wrapped line */
	if (line_index < 0 ||
	    line_index >= count_rows())
		return;

	r = *content_r;

	/* Skip if not visible */
	if (line_index < g_scroll_pos ||
	    line_index >= g_scroll_pos + visible_rows(win))
		return;

	if (!g_in_full_draw && g_clip_rgn) {
		GetClip(g_clip_rgn);
		ClipRect(&r);
	}

	y = r.top + (line_index - g_scroll_pos + 1)
	    * g_row_height;

	/* Erase this row */
	SetRect(&erase_r, r.left, y - g_row_height,
	    r.right, y);

#ifdef GEOMYS_THEMES
	theme_erase_row(&erase_r, 0,
	    (const ThemeColors *)theme);
#else
	(void)theme;
	EraseRect(&erase_r);
#endif

	TextFont(g_font_id);
	TextSize(g_font_size);

	/* Get the row's bytes (whole line, or a wrapped piece) */
	line_len = text_row_span(line_index, &line_start);

#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
	{
		char xlated[256];
		short xlen = line_len;

		if (xlen > 255) xlen = 255;
		/* Try UTF-8, then CP437; 0 means draw raw bytes. */
		xlen = text_transcode_if_needed(xlated, sizeof(xlated),
		    line_start, xlen);
		if (xlen > 0) {
			MoveTo(r.left + CONTENT_LEFT_MARGIN - g_hscroll_pos, y - g_baseline_off);
			DrawText(xlated, 0, xlen);
		} else
#endif
		{
			MoveTo(r.left + CONTENT_LEFT_MARGIN - g_hscroll_pos, y - g_baseline_off);
			DrawText((Ptr)line_start, 0, line_len);
		}
#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
	}
#endif

#ifdef GEOMYS_CLIPBOARD
	content_draw_selection(win, line_index, y, &r, 0L, 0);
#endif

#ifdef GEOMYS_THEMES
	/* Restore normal text mode if dark theme used srcBic */
	if (theme_is_dark() && !theme_is_color())
		TextMode(srcOr);
#endif

	/* Restore port defaults after themed row draw */
	if (!g_in_full_draw)
		content_restore_port_defaults();

	if (!g_in_full_draw && g_clip_rgn)
		SetClip(g_clip_rgn);
}

void
content_draw(WindowPtr win)
{
	Rect r, erase_r;
	short i, start_row, end_row;
	short last_y;
	short eff_page_type;      /* effective page type for rendering */
	const void *draw_theme;   /* pre-fetched theme for row draws */
#ifdef GEOMYS_CLIPBOARD
	short norm_sr = -1, norm_sc = -1;
	short norm_er = -1, norm_ec = -1;
	short sel_cached = 0;
#endif
#ifdef GEOMYS_OFFSCREEN
	short use_offscreen;
	short dirty_lo = 32767;  /* lowest drawn row (screen pos) */
	short dirty_hi = -1;     /* highest drawn row (screen pos) */
#endif

	/* Rewrap first if the width, font or text changed; it can
	 * change the row count, so the scroll bar follows. */
	if (wrap_sync(win))
		content_update_scroll(win);

	/* If no explicit dirty marks, treat as full redraw.
	 * This ensures callers that don't mark dirty still
	 * get correct behavior (backward compatible). */
	if (!g_dirty_all) {
		if (g_dirty_count == 0) {
			g_dirty_all = 1;
			/* No explicit dirty marks — caller wants a
			 * full redraw.  Invalidate shadow to prevent
			 * stale slot data from skipping new rows
			 * (e.g. after page transition during load). */
			g_shadow_valid = 0;
		}
	}

	content_get_rect(win, &r);

#ifdef GEOMYS_THEMES
	theme_reset_cache();
#endif
	draw_theme = theme_current();

	/* Bail before redirecting the port to the offscreen buffer —
	 * an early return after offscreen_begin would leave the port
	 * pointed at the invisible GWorld with g_active stuck (P1-12). */
	if (!g_clip_rgn)
		return;

#ifdef GEOMYS_OFFSCREEN
	use_offscreen = offscreen_is_ready();
	if (use_offscreen) {
		if (!offscreen_begin(win))
			use_offscreen = 0;
	}
#endif

	/* Clip to content area (excluding scrollbar) */
	GetClip(g_clip_rgn);
	ClipRect(&r);

	/* Erase each row as we draw to reduce flicker.
	 * Full EraseRect at top causes visible flash. */

	if (!g_page) {
#ifdef GEOMYS_THEMES
		{
			const ThemeColors *t = theme_current();
			if (t) {
#ifdef GEOMYS_COLOR
				if (offscreen_is_color())
					theme_set_bg(&t->bg);
#endif
			}
		}
#endif
		EraseRect(&r);
#ifdef GEOMYS_OFFSCREEN
		/* Restore clip BEFORE offscreen_end so it
		 * applies to the correct port (GWorld when
		 * offscreen is active, window otherwise).
		 * Restoring after offscreen_end would set
		 * the window's clip to the GWorld's clip. */
		SetClip(g_clip_rgn);
		if (use_offscreen)
			offscreen_end(win, &r);
#else
		SetClip(g_clip_rgn);
#endif
		content_restore_port_defaults();
		return;
	}

	/* Determine effective page type for rendering.
	 * During downloads, previous page data is preserved —
	 * use dl_prev_page so the directory/text still draws. */
	eff_page_type = g_page->page_type;
#ifdef GEOMYS_DOWNLOAD
	if (eff_page_type == PAGE_DOWNLOAD ||
	    eff_page_type == PAGE_IMAGE)
		eff_page_type = g_page->dl_prev_page;
#endif

	start_row = g_scroll_pos;
	end_row = start_row + visible_rows(win);
	last_y = r.top;

#ifdef GEOMYS_CLIPBOARD
	/* Cache normalized selection once before the draw
	 * loop — avoids calling sel_normalize() per row */
	if (g_sel.active) {
		norm_sr = g_sel.anchor_row;
		norm_sc = g_sel.anchor_col;
		norm_er = g_sel.extent_row;
		norm_ec = g_sel.extent_col;
		sel_normalize(&norm_sr, &norm_sc,
		    &norm_er, &norm_ec);
		sel_cached = 1;
	}
#endif

	g_in_full_draw = 1;

	if (eff_page_type == PAGE_DIRECTORY) {
		if (end_row > g_page->item_count)
			end_row = g_page->item_count;

		for (i = start_row; i < end_row; i++) {
			short slot = i - start_row;
			short need_draw;

			need_draw = g_dirty_all ||
			    (i < GOPHER_MAX_ITEMS && g_dirty[i]);

			if (need_draw &&
			    !shadow_needs_draw(slot, i,
			    (i == g_hover_row),
#ifdef GEOMYS_CLIPBOARD
			    sel_cached, norm_sr, norm_sc,
			    norm_er, norm_ec
#else
			    0, -1, -1, -1, -1
#endif
			    ))
				need_draw = 0;

			if (need_draw) {
				content_draw_row(win, i, &r,
				    draw_theme);
#ifdef GEOMYS_OFFSCREEN
				if (slot < dirty_lo)
					dirty_lo = slot;
				if (slot > dirty_hi)
					dirty_hi = slot;
#endif
				shadow_update(slot, i,
				    (i == g_hover_row),
#ifdef GEOMYS_CLIPBOARD
				    sel_cached, norm_sr,
				    norm_sc, norm_er,
				    norm_ec
#else
				    0, -1, -1, -1, -1
#endif
				    );
			}
		}

		if (end_row > start_row)
			last_y = r.top + (end_row - start_row)
			    * g_row_height;
	} else if (eff_page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || eff_page_type == PAGE_HTML
#endif
	    ) {
		short text_end;

		if (!g_page->text_buf || !g_page->text_lines)
			goto done;

		text_end = count_rows();
		if (end_row > text_end)
			end_row = text_end;

		for (i = start_row; i < end_row; i++) {
			short slot = i - start_row;
			short need_draw;

			need_draw = g_dirty_all ||
			    (i < GOPHER_MAX_ITEMS && g_dirty[i]);

			if (need_draw &&
			    !shadow_needs_draw(slot, i, 0,
#ifdef GEOMYS_CLIPBOARD
			    sel_cached, norm_sr, norm_sc,
			    norm_er, norm_ec
#else
			    0, -1, -1, -1, -1
#endif
			    ))
				need_draw = 0;

			if (need_draw) {
				content_draw_text_row(win, i, &r,
				    draw_theme);
#ifdef GEOMYS_OFFSCREEN
				if (slot < dirty_lo)
					dirty_lo = slot;
				if (slot > dirty_hi)
					dirty_hi = slot;
#endif
				shadow_update(slot, i, 0,
#ifdef GEOMYS_CLIPBOARD
				    sel_cached, norm_sr,
				    norm_sc, norm_er,
				    norm_ec
#else
				    0, -1, -1, -1, -1
#endif
				    );
			}
		}

		if (end_row > start_row)
			last_y = r.top + (end_row - start_row)
			    * g_row_height;
	}

	g_in_full_draw = 0;

	/* Erase empty area below last row */
	if (last_y < r.bottom) {
#ifdef GEOMYS_OFFSCREEN
		/* Tail erase extends the dirty region to
		 * cover the bottom — force full blit */
		dirty_hi = 32767;
#endif
		SetRect(&erase_r, r.left, last_y,
		    r.right, r.bottom);
#ifdef GEOMYS_THEMES
		{
			const ThemeColors *t = theme_current();
			if (t) {
#ifdef GEOMYS_COLOR
				if (offscreen_is_color())
					theme_set_bg(&t->bg);
				else
#endif
				if (t->is_dark) {
					PaintRect(&erase_r);
					goto skip_tail_erase;
				}
			}
		}
#endif
		EraseRect(&erase_r);
#ifdef GEOMYS_THEMES
	skip_tail_erase:
		;
#endif
	}

done:
	g_in_full_draw = 0;

	/* Erase empty space below last visible row with
	 * theme background so dark themes don't show white
	 * gaps after update events or short pages. */
#ifdef GEOMYS_THEMES
	{
		short total_rows = count_rows();
		short last_y = r.top + (total_rows - g_scroll_pos)
		    * g_row_height;
		if (last_y < r.bottom) {
			Rect gap;
			SetRect(&gap, r.left, last_y,
			    r.right, r.bottom);
#ifdef GEOMYS_COLOR
			if (offscreen_is_color()) {
				const ThemeColors *t =
				    (const ThemeColors *)draw_theme;
				if (t) {
					theme_set_bg(&t->bg);
					EraseRect(&gap);
				}
			} else
#endif
			if (theme_is_dark() && !theme_is_color())
				PaintRect(&gap);
		}
	}
#endif

	/* Clear dirty flags after drawing */
	if (g_dirty_all) {
		memset(g_dirty, 0, sizeof(g_dirty));
		g_dirty_all = 0;
	} else {
		short di;
		for (di = start_row;
		    di < end_row && di < GOPHER_MAX_ITEMS; di++)
			g_dirty[di] = 0;
	}
	g_dirty_count = 0;

	/* Mark shadow as valid after a complete draw pass */
	g_shadow_valid = 1;

	SetClip(g_clip_rgn);

#ifdef GEOMYS_OFFSCREEN
	/* Blit offscreen content to screen.
	 * Partial blit: if <= 20 rows drawn, blit only
	 * the union rect of dirty rows. Otherwise full. */
	if (use_offscreen) {
		if (dirty_hi >= 0 &&
		    (dirty_hi - dirty_lo + 1) <= 20) {
			Rect partial;
			SetRect(&partial, r.left,
			    r.top + dirty_lo * g_row_height,
			    r.right,
			    r.top + (dirty_hi + 1) *
			    g_row_height);
			/* Clamp to content rect */
			if (partial.top < r.top)
				partial.top = r.top;
			if (partial.bottom > r.bottom)
				partial.bottom = r.bottom;
			offscreen_end(win, &partial);
		} else {
			offscreen_end(win, &r);
		}
	}
#endif

	/* Restore port state so themed colors and content font
	 * don't leak into chrome (nav bar, title bar, buttons).
	 * Must be AFTER offscreen_end so we restore the window
	 * port, not the GWorld. */
	content_restore_port_defaults();

}

/*
 * navigate_gopher_item - Unified type dispatch for navigating a Gopher item.
 * Handles Search, CSO, HTML, Telnet, Download, Image, and navigable types.
 * Returns true if navigation was initiated.
 * Callers handle InvertRect feedback and drag detection.
 */
static Boolean
navigate_gopher_item(WindowPtr win, GopherItem *item)
{
	/* Type 7 (Search) — show query dialog */
	if (item->type == GOPHER_SEARCH) {
		do_search_dialog(item->display,
		    item->host, item->port,
		    item->selector);
		content_draw(win);
		return true;
	}

	/* Type 2 (CSO) — show phonebook query dialog */
	if (item->type == GOPHER_CSO) {
		do_cso_dialog(item->display,
		    item->host, item->port,
		    item->selector);
		content_draw(win);
		return true;
	}

	/* HTML type — extract URL or fetch as text */
	if (item->type == GOPHER_HTML) {
		if (strncmp(item->selector, "URL:", 4) == 0) {
			do_html_url_dialog(item->selector + 4,
			    item->display);
			content_draw(win);
			return true;
		}
		if (strncmp(item->selector, "GET ", 4) == 0) {
			char url[300];
			snprintf(url, sizeof(url),
			    "http://%s:%d%s",
			    item->host, item->port,
			    item->selector + 4);
			do_html_url_dialog(url, item->display);
			content_draw(win);
			return true;
		}
		/* Bare HTML — fetch and render */
		{
			char uri[300];
			gopher_build_uri(uri, sizeof(uri),
			    item->host, item->port,
#ifdef GEOMYS_HTML
			    GOPHER_HTML,
#else
			    GOPHER_TEXT,
#endif
			    item->selector);
			do_navigate_url_titled(uri,
			    item->display[0] ?
			    item->display : item->host);
			return true;
		}
	}

#ifdef GEOMYS_TELNET
	/* Telnet types — show connection dialog */
	if (item->type == GOPHER_TELNET ||
	    item->type == GOPHER_TN3270) {
		do_telnet_dialog(item->type, item->display,
		    item->host, item->port,
		    item->selector);
		content_draw(win);
		return true;
	}
#endif

#ifdef GEOMYS_DOWNLOAD
	/* Download types — save to disk */
	if (item->type == GOPHER_BINHEX ||
	    item->type == GOPHER_DOS ||
	    item->type == GOPHER_UUENCODE ||
	    item->type == GOPHER_BINARY ||
	    item->type == GOPHER_DOC ||
	    item->type == GOPHER_SOUND ||
	    item->type == GOPHER_RTF) {
		do_download_file(item);
		return true;
	}

	/* Image types — save to disk with header sniffing */
	if (item->type == GOPHER_GIF ||
	    item->type == GOPHER_IMAGE ||
	    item->type == GOPHER_PNG) {
		do_image_save(item);
		return true;
	}
#endif

	/* Navigable types — build URI and navigate */
	if (gopher_type_navigable(item->type)) {
		char uri[300];
		char clean_name[80];
		const char *d;
		short ni;

		gopher_build_uri(uri, sizeof(uri),
		    item->host, item->port,
		    item->type, item->selector);

		/* Extract clean name from display text */
		d = item->display;
		ni = 0;
		while (*d && ni < 78) {
			if (*d == '\t')
				break;
			if (*d == ' ' && *(d + 1) == ' ')
				break;
			clean_name[ni++] = *d;
			d++;
		}
		while (ni > 0 && clean_name[ni - 1] == ' ')
			ni--;
		clean_name[ni] = '\0';

		do_navigate_url_titled(uri,
		    clean_name[0] ? clean_name :
		    item->host);
		return true;
	}

	/* Non-navigable types — show info message */
	do_type_message(item->type, item->display,
	    item->host, item->port);
	content_draw(win);
	return true;
}

#ifdef GEOMYS_CLIPBOARD
/* Selection slop threshold in pixels — movement beyond this
 * turns a click into a drag/selection */
#define SEL_SLOP  3

/* Hit-test / selection origin from the content rect left edge.
 * Must equal CONTENT_LEFT_MARGIN (the draw-path origin) so selection
 * highlights and click->column mapping line up with the glyphs (P2-4). */
#define TEXT_X_OFFSET  CONTENT_LEFT_MARGIN

/*
 * content_row_text - get the display text for a given row.
 * For directory: formatted prefix+name (matching draw logic).
 * For text: raw line text.
 * Returns length of text placed in buf.
 */
short
content_row_text(short row, char *buf, short bufsiz)
{
	extern GeomysPrefs g_prefs;

	if (!g_page)
		return 0;

	if (g_page->page_type == PAGE_DIRECTORY) {
		GopherItem *item;

		if (row < 0 || row >= g_page->item_count)
			return 0;

		item = &g_page->items[row];
		{
			short rn = 0;

			if (g_prefs.page_style == STYLE_UMN_CURSES &&
			    item->type != GOPHER_INFO)
				rn = row + 1;
			return format_row_text(item,
			    g_prefs.page_style, buf, bufsiz,
			    0L, 0L, rn);
		}

	} else if (g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || g_page->page_type == PAGE_HTML
#endif
	    ) {
		const char *line_start;
		short line_len;

		if (row < 0 || row >= count_rows())
			return 0;
		if (!g_page->text_buf ||
		    !g_page->text_lines)
			return 0;

		line_len = text_row_span(row, &line_start);
		if (line_len >= bufsiz)
			line_len = bufsiz - 1;

#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
		/* Transcode so copied/searched text matches what the
		 * text-file draw path renders (UTF-8 then CP437).  0 means
		 * use the raw bytes.  Output never grows past the input. */
		{
			char xlated[256];
			short xn;

			xn = text_transcode_if_needed(xlated, sizeof(xlated),
			    line_start, line_len);
			if (xn > 0) {
				if (xn >= bufsiz)
					xn = bufsiz - 1;
				memcpy(buf, xlated, xn);
				buf[xn] = '\0';
				return xn;
			}
		}
#endif

		memcpy(buf, line_start, line_len);
		buf[line_len] = '\0';
		return line_len;
	}

	return 0;
}

/*
 * pixel_to_col - convert pixel x offset to character column.
 * Uses CharWidth to accumulate widths; returns nearest
 * character boundary. Must be called with correct port/font.
 */
static short
pixel_to_col(short row, short pixel_x, WindowPtr win)
{
	char buf[256];
	short len, i, accum, cw;
	Rect r;

	content_get_rect(win, &r);
	pixel_x -= (r.left + TEXT_X_OFFSET);
	pixel_x += g_hscroll_pos;  /* adjust for hscroll */
	if (pixel_x <= 0)
		return 0;

	len = content_row_text(row, buf, sizeof(buf));
	if (len <= 0)
		return 0;

	TextFont(g_font_id);
	TextSize(g_font_size);

	accum = 0;
	for (i = 0; i < len; i++) {
		cw = CharWidth(buf[i]);
		if (accum + cw / 2 > pixel_x)
			return i;
		accum += cw;
	}
	return len;
}

/*
 * col_to_pixel - convert character column to pixel x.
 * Returns x in local coordinates. Must have correct font set.
 */
static short
col_to_pixel(short row, short col, WindowPtr win)
{
	char buf[256];
	short len;
	Rect r;

	content_get_rect(win, &r);
	len = content_row_text(row, buf, sizeof(buf));
	if (col <= 0 || len <= 0)
		return r.left + TEXT_X_OFFSET;
	if (col > len)
		col = len;

	TextFont(g_font_id);
	TextSize(g_font_size);

	return r.left + TEXT_X_OFFSET - g_hscroll_pos +
	    TextWidth(buf, 0, col);
}

/* Normalize selection: ensure start <= end in reading order */
static void
sel_normalize(short *sr, short *sc, short *er, short *ec)
{
	if (*sr > *er ||
	    (*sr == *er && *sc > *ec)) {
		short tmp;

		tmp = *sr; *sr = *er; *er = tmp;
		tmp = *sc; *sc = *ec; *ec = tmp;
	}
}

/* Check if ticks are within double-click time */
static short
is_double_click(unsigned long now, short row, short col)
{
	unsigned long dbltime;

	dbltime = LMGetDoubleTime();
	return (g_sel.last_click_ticks &&
	    (now - g_sel.last_click_ticks) < dbltime &&
	    row == g_sel.last_click_row &&
	    (col - g_sel.last_click_col <= 2) &&
	    (g_sel.last_click_col - col <= 2));
}

/*
 * sel_find_word_bounds - find word boundaries at column
 * position on a row. Scans for contiguous non-space run.
 * Sets start_col and end_col (end is one past last char).
 */
static void
sel_find_word_bounds(short row, short col,
    short *start_col, short *end_col)
{
	char buf[256];
	short len, i;

	len = content_row_text(row, buf, sizeof(buf));
	if (len <= 0 || col >= len) {
		*start_col = 0;
		*end_col = len > 0 ? len : 0;
		return;
	}

	/* If clicked on a space, select just that space */
	if (buf[col] == ' ') {
		*start_col = col;
		*end_col = col + 1;
		return;
	}

	/* Scan left for word start */
	i = col;
	while (i > 0 && buf[i - 1] != ' ')
		i--;
	*start_col = i;

	/* Scan right for word end */
	i = col;
	while (i < len && buf[i] != ' ')
		i++;
	*end_col = i;
}

/*
 * sel_row_pixel_range - compute pixel x1,x2 for a row's
 * selection columns. Returns the pixel range for the
 * selection on this row given the normalized start/end
 * columns and whether this is the first/last/middle row.
 */
static void
sel_row_pixel_range(short rr, short sel_sr, short sel_sc,
    short sel_er, short sel_ec, WindowPtr win,
    const Rect *cr, short *x1, short *x2)
{
	if (sel_sr == sel_er) {
		/* Single row: col range */
		*x1 = col_to_pixel(rr, sel_sc, win);
		*x2 = col_to_pixel(rr, sel_ec, win);
	} else if (rr == sel_sr) {
		/* First row: start_col to EOL */
		*x1 = col_to_pixel(rr, sel_sc, win);
		*x2 = cr->right;
	} else if (rr == sel_er) {
		/* Last row: BOL to end_col */
		*x1 = cr->left;
		*x2 = col_to_pixel(rr, sel_ec, win);
	} else {
		/* Middle row: full width */
		*x1 = cr->left;
		*x2 = cr->right;
	}
}

/*
 * invert_xor_delta - XOR the symmetric difference between
 * old and new selection pixel ranges on a single row.
 * Used on monochrome systems where InvertRect is self-
 * inverting. Avoids full row redraws entirely.
 *
 * Cases:
 *   1. Row was not selected, now is: invert new range
 *   2. Row was selected, now is not: invert old range
 *   3. Both selected, ranges differ: invert the deltas
 */
static void
invert_xor_delta(short old_x1, short old_x2,
    short new_x1, short new_x2, short y_top, short y_bot)
{
	Rect delta_r;

	if (old_x1 == 0 && old_x2 == 0) {
		/* Case 1: newly selected — invert all */
		if (new_x2 > new_x1) {
			SetRect(&delta_r, new_x1, y_top,
			    new_x2, y_bot);
			InvertRect(&delta_r);
		}
		return;
	}

	if (new_x1 == 0 && new_x2 == 0) {
		/* Case 2: deselected — un-invert all */
		if (old_x2 > old_x1) {
			SetRect(&delta_r, old_x1, y_top,
			    old_x2, y_bot);
			InvertRect(&delta_r);
		}
		return;
	}

	/* Case 3: both selected — XOR the differences.
	 * The old and new ranges overlap; invert only
	 * the non-overlapping parts (symmetric diff). */

	/* Left delta: if start moved */
	if (old_x1 != new_x1) {
		short lo = old_x1 < new_x1 ?
		    old_x1 : new_x1;
		short hi = old_x1 > new_x1 ?
		    old_x1 : new_x1;
		if (hi > lo) {
			SetRect(&delta_r, lo, y_top,
			    hi, y_bot);
			InvertRect(&delta_r);
		}
	}

	/* Right delta: if end moved */
	if (old_x2 != new_x2) {
		short lo = old_x2 < new_x2 ?
		    old_x2 : new_x2;
		short hi = old_x2 > new_x2 ?
		    old_x2 : new_x2;
		if (hi > lo) {
			SetRect(&delta_r, lo, y_top,
			    hi, y_bot);
			InvertRect(&delta_r);
		}
	}
}

/* Begin tracking selection drag. Redraws rows as selection
 * extends. Returns 1 if the mouse moved beyond slop
 * (i.e. user is dragging), 0 if released without moving
 * (i.e. a click). Tracks character-level positions.
 *
 * Uses XOR delta rendering on monochrome to avoid flash:
 * instead of erase-draw-invert per row, only InvertRect
 * the changed pixel regions. On color systems, falls back
 * to clipped row redraws with offscreen buffering. */
static short
track_content_drag(WindowPtr win, Point start_pt, short start_row)
{
	Point pt;
	Point last_pt;
	short row, col, prev_row, prev_col;
	short total;
	short dragged = 0;
	short use_xor;
	Rect r;
	RgnHandle save_clip;

	content_get_rect(win, &r);
	total = count_rows();
	prev_row = start_row;
	prev_col = g_sel.anchor_col;

	/* Impossible first sample so the initial GetMouse always
	 * processes (PERF-7 stationary-mouse skip). */
	last_pt.h = -32000;
	last_pt.v = -32000;

	/* Determine if we can use the fast XOR path.
	 * XOR works on mono where InvertRect is used for
	 * selection. Color themes use sel_bg/sel_fg colors,
	 * so XOR would produce wrong colors. */
	use_xor = 1;
#ifdef GEOMYS_COLOR
	if (offscreen_is_color()) {
		const ThemeColors *t = theme_current();
		if (t)
			use_xor = 0;
	}
#endif

	/* Save/restore clip in a PRIVATE region. The nested row-draw
	 * helpers reuse g_clip_rgn for their own save/restore, so
	 * sharing it here would let them clobber the saved window clip
	 * and leave the window clipped to the content rect (P1-14). */
	save_clip = NewRgn();
	if (!save_clip)
		return 0;
	GetClip(save_clip);
	ClipRect(&r);

	TextFont(g_font_id);
	TextSize(g_font_size);

	while (StillDown()) {
		GetMouse(&pt);

		/* Skip the per-sample pixel_to_col recompute when the
		 * mouse hasn't moved since the last sample (PERF-7). */
		if (pt.h == last_pt.h && pt.v == last_pt.v)
			continue;
		last_pt = pt;

		/* Check slop */
		if (!dragged) {
			short dx = pt.h - start_pt.h;
			short dy = pt.v - start_pt.v;

			if (dx < 0) dx = -dx;
			if (dy < 0) dy = -dy;
			if (dx < SEL_SLOP && dy < SEL_SLOP)
				continue;
			dragged = 1;
			g_hover_row = -1;  /* clear hover */
		}

		row = g_scroll_pos +
		    (pt.v - r.top) / g_row_height;
		if (row < 0) row = 0;
		if (row >= total) row = total - 1;

		col = pixel_to_col(row, pt.h, win);

		if (row == prev_row && col == prev_col)
			continue;

		/* Update extent and redraw changed rows */
		{
			short old_sr, old_sc, old_er, old_ec;
			short new_sr, new_sc, new_er, new_ec;
			short rr, lo, hi;

			/* Old visible range */
			old_sr = g_sel.anchor_row;
			old_sc = g_sel.anchor_col;
			old_er = g_sel.extent_row;
			old_ec = g_sel.extent_col;
			sel_normalize(&old_sr, &old_sc,
			    &old_er, &old_ec);

			if (g_sel.word_mode) {
				if (row < g_sel.word_anchor_start ||
				    (row == g_sel.word_anchor_start &&
				    col < g_sel.anchor_col)) {
					g_sel.extent_row = row;
					g_sel.extent_col = col;
				} else {
					g_sel.extent_row = row;
					g_sel.extent_col = col;
				}
			} else {
				g_sel.extent_row = row;
				g_sel.extent_col = col;
			}

			/* New visible range */
			new_sr = g_sel.anchor_row;
			new_sc = g_sel.anchor_col;
			new_er = g_sel.extent_row;
			new_ec = g_sel.extent_col;
			sel_normalize(&new_sr, &new_sc,
			    &new_er, &new_ec);

			/* Process only rows where selection
			 * state actually changed */
			lo = old_sr < new_sr ?
			    old_sr : new_sr;
			hi = old_er > new_er ?
			    old_er : new_er;

			for (rr = lo; rr <= hi; rr++) {
				short old_in, new_in;
				short osc, oec, nsc, nec;
				short y;

				/* Was this row in old sel? */
				old_in = (rr >= old_sr &&
				    rr <= old_er);
				/* Is it in new sel? */
				new_in = (rr >= new_sr &&
				    rr <= new_er);

				if (!old_in && !new_in)
					continue;

				/* Compute old col range */
				if (old_in) {
					osc = (rr == old_sr) ?
					    old_sc : 0;
					oec = (rr == old_er) ?
					    old_ec : 32767;
				} else {
					osc = 0; oec = 0;
				}

				/* Compute new col range */
				if (new_in) {
					nsc = (rr == new_sr) ?
					    new_sc : 0;
					nec = (rr == new_er) ?
					    new_ec : 32767;
				} else {
					nsc = 0; nec = 0;
				}

				/* Skip if identical */
				if (old_in == new_in &&
				    osc == nsc && oec == nec)
					continue;

				/* Skip rows not visible */
				if (rr < g_scroll_pos ||
				    rr > g_scroll_pos +
				    visible_rows(win))
					continue;

				y = r.top + (rr - g_scroll_pos
				    + 1) * g_row_height;

				if (use_xor) {
					/* Mono XOR delta path:
					 * invert only changed
					 * pixels — no erase,
					 * no redraw, no flash */
					short ox1 = 0, ox2 = 0;
					short nx1 = 0, nx2 = 0;

					if (old_in)
						sel_row_pixel_range(
						    rr, old_sr,
						    old_sc, old_er,
						    old_ec, win, &r,
						    &ox1, &ox2);
					if (new_in)
						sel_row_pixel_range(
						    rr, new_sr,
						    new_sc, new_er,
						    new_ec, win, &r,
						    &nx1, &nx2);

					invert_xor_delta(
					    ox1, ox2, nx1, nx2,
					    y - g_row_height, y);
				} else {
					/* Color path: full row
					 * redraw (themed colors
					 * require erase+draw) */
					if (g_page->page_type ==
					    PAGE_DIRECTORY)
						content_draw_row(
						    win, rr, &r,
						    theme_current());
					else
						content_draw_text_row(
						    win, rr, &r,
						    theme_current());
				}
			}
		}

		prev_row = row;
		prev_col = col;
	}

	SetClip(save_clip);
	DisposeRgn(save_clip);

	/* Invalidate shadow so next content_draw() fully
	 * resyncs with the current selection state */
	g_shadow_valid = 0;

	return dragged;
}

void
content_invalidate_shadow(void)
{
	g_shadow_valid = 0;
}

/* Handle a click that was determined to be navigation
 * (not a drag/selection) on a directory row. */
static Boolean
do_directory_navigate(WindowPtr win, GopherState *gs,
    short clicked_row)
{
	Rect r;
	GopherItem *item;
	Rect hilite_r;
	short y_off;

	content_get_rect(win, &r);
	item = &gs->items[clicked_row];

	/* Info lines are not clickable */
	if (item->type == GOPHER_INFO)
		return false;

#ifdef GEOMYS_DRAG
	/* Drag detection: if Drag Manager available and item is
	 * navigable, track mouse for drag threshold before navigating */
	if (drag_available() && g_current_event &&
	    gopher_type_navigable(item->type)) {
		Point start_pt, pt;
		short dx, dy;

		start_pt.h = g_current_event->where.h;
		start_pt.v = g_current_event->where.v;
		GlobalToLocal(&start_pt);

		while (StillDown()) {
			GetMouse(&pt);
			dx = pt.h - start_pt.h;
			dy = pt.v - start_pt.v;
			if (dx < 0) dx = -dx;
			if (dy < 0) dy = -dy;

			if (dx > 3 || dy > 3) {
				/* Threshold exceeded — start drag */
				char uri[300];

				gopher_build_uri(uri, sizeof(uri),
				    item->host, item->port,
				    item->type, item->selector);

				y_off = (clicked_row - g_scroll_pos)
				    * g_row_height;
				SetRect(&hilite_r,
				    r.left, r.top + y_off,
				    r.right,
				    r.top + y_off + g_row_height);

				drag_start_url(win, g_current_event,
				    uri, &hilite_r);
				return false;
			}
		}
		/* Mouse released without drag — fall through to navigate */
	}
#endif

	/* Inverse highlight feedback */
	y_off = (clicked_row - g_scroll_pos) * g_row_height;
	SetRect(&hilite_r,
	    r.left, r.top + y_off,
	    r.right, r.top + y_off + g_row_height);
	InvertRect(&hilite_r);

	return navigate_gopher_item(win, item);
}
#endif /* GEOMYS_CLIPBOARD */

Boolean
content_click_row(WindowPtr win, GopherState *gs, short row)
{
#ifdef GEOMYS_CLIPBOARD
	return do_directory_navigate(win, gs, row);
#else
	GopherItem *item;

	if (!gs || row < 0 || row >= gs->item_count)
		return false;
	item = &gs->items[row];
	if (item->type == GOPHER_INFO)
		return false;
	return navigate_gopher_item(win, item);
#endif
}

Boolean
content_click(WindowPtr win, Point local_pt, GopherState *gs)
{
	Rect r;
	short clicked_row;
	short total;

	content_get_rect(win, &r);
	if (!PtInRect(local_pt, &r))
		return false;

	/* Clear keyboard selection on mouse click */
	if (g_selected_row >= 0)
		content_clear_kbd_selection(win);

	browser_set_focus(FOCUS_CONTENT);
#ifdef GEOMYS_CLIPBOARD
	/* Deactivate addr bar cursor when focus moves to content */
	browser_activate(false);
#endif

	if (!gs || gs->page_type == PAGE_NONE)
		return false;

	total = count_rows();
	if (total == 0)
		return false;

	clicked_row = g_scroll_pos +
	    (local_pt.v - r.top) / g_row_height;
	if (clicked_row < 0 || clicked_row >= total)
		return false;

	/* Track clicked row for menu enable (e.g. Get Info) */
	g_selected_row = clicked_row;

#ifdef GEOMYS_CLIPBOARD
	{
		unsigned long now = TickCount();
		short clicked_col;
		short was_double;
		short dragged;

		clicked_col = pixel_to_col(clicked_row,
		    local_pt.h, win);

		/* Clear previous selection */
		if (g_sel.active)
			content_clear_selection(win);

		/* Check for double-click */
		was_double = is_double_click(now,
		    clicked_row, clicked_col);

		if (was_double) {
			/* Double-click: word selection */
			short wsc, wec;

			sel_find_word_bounds(clicked_row,
			    clicked_col, &wsc, &wec);
			g_sel.active = 1;
			g_sel.selecting = 1;
			g_sel.anchor_row = clicked_row;
			g_sel.anchor_col = wsc;
			g_sel.extent_row = clicked_row;
			g_sel.extent_col = wec;
			g_sel.word_mode = 1;
			g_sel.word_anchor_start = wsc;
			g_sel.word_anchor_end = wec;
			g_hover_row = -1;

			/* Redraw to show word highlight */
			if (gs->page_type == PAGE_DIRECTORY)
				content_draw_row(win,
				    clicked_row, &r,
				    theme_current());
			else
				content_draw_text_row(win,
				    clicked_row, &r,
				    theme_current());

			/* Track drag extension */
			track_content_drag(win, local_pt,
			    clicked_row);
			g_sel.selecting = 0;

			/* Record for next double-click */
			g_sel.last_click_ticks = now;
			g_sel.last_click_row = clicked_row;
			g_sel.last_click_col = clicked_col;
			return false;
		}

		/* Single click — start selection and track */
		g_sel.active = 1;
		g_sel.selecting = 1;
		g_sel.anchor_row = clicked_row;
		g_sel.anchor_col = clicked_col;
		g_sel.extent_row = clicked_row;
		g_sel.extent_col = clicked_col;
		g_sel.word_mode = 0;

		dragged = track_content_drag(win, local_pt,
		    clicked_row);
		g_sel.selecting = 0;

		/* Record for double-click detection */
		g_sel.last_click_ticks = now;
		g_sel.last_click_row = clicked_row;
		g_sel.last_click_col = clicked_col;

		if (dragged) {
			/* Mouse moved — selection drag */
			return false;
		}

		/* No drag — this was a click. Clear the
		 * proto-selection. */
		g_sel.active = 0;

		/* For directory pages, navigate */
		if (gs->page_type == PAGE_DIRECTORY)
			return do_directory_navigate(win, gs,
			    clicked_row);

		/* Text pages: click does nothing (no nav) */
		return false;
	}
#else
	/* Non-clipboard build: original behavior */
	if (gs->page_type != PAGE_DIRECTORY)
		return false;

	{
		GopherItem *item = &gs->items[clicked_row];
		Rect hilite_r;

		if (item->type == GOPHER_INFO)
			return false;

		SetRect(&hilite_r,
		    r.left,
		    r.top + (clicked_row - g_scroll_pos)
		    * g_row_height,
		    r.right,
		    r.top + (clicked_row - g_scroll_pos)
		    * g_row_height + g_row_height);
		InvertRect(&hilite_r);

		return navigate_gopher_item(win, item);
	}
#endif /* GEOMYS_CLIPBOARD */
}

void
content_scroll_click(WindowPtr win, Point local_pt, short part)
{
	if (!g_scrollbar)
		return;

	if (part == inThumb) {
		GrafPtr save;

		TrackControl(g_scrollbar, local_pt, 0L);
		g_scroll_pos = GetControlValue(g_scrollbar);
		g_hover_row = -1;
		content_mark_all_dirty();

		/* Redraw after thumb release */
		save = port_save_set(win);
		content_draw(win);
		SetPort(save);
	} else {
		TrackControl(g_scrollbar, local_pt, g_scroll_upp);
	}
}

/*
 * content_line_scroll - fast single-line vertical scroll via ScrollRect.
 * Assumes g_scroll_pos already holds the NEW position, delta is +1
 * (scrolled down) or -1 (scrolled up), g_page is a directory/text/html
 * page, and the port is already set to win. Shifts the content rect and
 * redraws only the newly exposed row(s). Shared by the scrollbar-arrow
 * action proc and keyboard single-line scrolling (PERF-3).
 */
static void
content_line_scroll(WindowPtr win, short delta)
{
	Rect cr;
	short vis = visible_rows(win);
	const void *st;
#ifdef GEOMYS_OFFSCREEN
	Rect partial;
	short use_offscreen;
#endif

	content_get_rect(win, &cr);

#ifdef GEOMYS_THEMES
	/* Set background to black before ScrollRect so
	 * exposed area fills dark, not white */
	if (theme_is_dark() && !theme_is_color())
		BackPat(&qd.black);
#endif

	ScrollRect(&cr, 0, -delta * g_row_height, g_scroll_rgn);

#ifdef GEOMYS_THEMES
	if (theme_is_dark() && !theme_is_color())
		BackPat(&qd.white);
#endif

	/* Draw exposed rows through offscreen buffer
	 * to prevent flicker on real 68000 hardware */
	st = theme_current();
#ifdef GEOMYS_OFFSCREEN
	use_offscreen = offscreen_is_ready();
	if (use_offscreen) {
		/* Blit rect covers only exposed rows */
		partial = cr;
		if (delta > 0) {
			partial.top = cr.top +
			    (vis - 1) * g_row_height;
		} else {
			partial.bottom = cr.top + g_row_height;
		}
		offscreen_begin(win);
	}
#endif
	if (g_page->page_type == PAGE_DIRECTORY) {
		if (delta > 0) {
			content_draw_row(win,
			    g_scroll_pos + vis - 1, &cr, st);
			content_draw_row(win,
			    g_scroll_pos + vis, &cr, st);
		} else {
			content_draw_row(win, g_scroll_pos, &cr, st);
		}
	} else {
		if (delta > 0) {
			content_draw_text_row(win,
			    g_scroll_pos + vis - 1, &cr, st);
			content_draw_text_row(win,
			    g_scroll_pos + vis, &cr, st);
		} else {
			content_draw_text_row(win,
			    g_scroll_pos, &cr, st);
		}
	}
#ifdef GEOMYS_OFFSCREEN
	if (use_offscreen)
		offscreen_end(win, &partial);
#endif
}

static pascal void
scroll_action(ControlHandle ctl, short part)
{
	short new_pos, max_val, delta;
	WindowPtr win;
	GrafPtr save;

	new_pos = g_scroll_pos;
	max_val = GetControlMaximum(ctl);
	win = (*ctl)->contrlOwner;

	switch (part) {
	case inUpButton:
		new_pos--;
		break;
	case inDownButton:
		new_pos++;
		break;
	case inPageUp:
		new_pos -= visible_rows(win);
		break;
	case inPageDown:
		new_pos += visible_rows(win);
		break;
	default:
		return;
	}

	if (new_pos < 0)
		new_pos = 0;
	if (new_pos > max_val)
		new_pos = max_val;

	if (new_pos == g_scroll_pos)
		return;

	delta = new_pos - g_scroll_pos;
	g_scroll_pos = new_pos;
	g_hover_row = -1;  /* clear hover on scroll */
	content_mark_all_dirty();
	SetControlValue(ctl, new_pos);

	save = port_save_set(win);

	if ((delta == 1 || delta == -1) &&
	    g_page && (g_page->page_type == PAGE_DIRECTORY ||
	    g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || g_page->page_type == PAGE_HTML
#endif
	    )) {
		/* Line scroll — reuse the ScrollRect fast path */
		content_line_scroll(win, delta);
	} else {
		/* Page/thumb scroll — full redraw with
		 * offscreen buffering for flicker-free
		 * rendering (partial CopyBits keeps it fast) */
		content_draw(win);
	}

	SetPort(save);
}

void
content_resize(WindowPtr win)
{
	Rect sb_rect, content_r;

	content_mark_all_dirty();
	browser_get_content_rect(win, &content_r);

	/* Reposition vertical scrollbar — extends alongside
	 * content and status bar, ends at grow box */
	if (g_scrollbar) {
		SetRect(&sb_rect,
		    win->portRect.right - SCROLLBAR_WIDTH,
		    content_r.top - 1,
		    win->portRect.right + 1,
		    win->portRect.bottom - SCROLLBAR_WIDTH + 1);

		MoveControl(g_scrollbar, sb_rect.left,
		    sb_rect.top);
		SizeControl(g_scrollbar,
		    sb_rect.right - sb_rect.left,
		    sb_rect.bottom - sb_rect.top);
	}

	/* Reposition horizontal scrollbar — below status bar,
	 * left of grow box */
	if (g_hscrollbar) {
		SetRect(&sb_rect,
		    -1,
		    win->portRect.bottom - SCROLLBAR_WIDTH,
		    win->portRect.right - SCROLLBAR_WIDTH + 1,
		    win->portRect.bottom + 1);

		MoveControl(g_hscrollbar, sb_rect.left,
		    sb_rect.top);
		SizeControl(g_hscrollbar,
		    sb_rect.right - sb_rect.left,
		    sb_rect.bottom - sb_rect.top);
	}

	content_update_scroll(win);
}

ControlHandle
content_get_scrollbar(void)
{
	return g_scrollbar;
}

ControlHandle
content_get_hscrollbar(void)
{
	return g_hscrollbar;
}

void
content_scroll_to_top(void)
{
	g_scroll_pos = 0;
	g_hscroll_pos = 0;
	g_selected_row = -1;
	/* Every caller is starting a new page load into the same
	 * GopherState, so content_set_page never runs. Drop the
	 * width watermark and max too, or the incremental measure
	 * skips the new page's first rows (they sit below the old
	 * page's watermark) and keeps the old page's width, leaving
	 * long text lines with no horizontal scroll range. */
	g_measured_rows = 0;
	g_content_max_width = 0;
	content_mark_all_dirty();
	if (g_scrollbar)
		SetControlValue(g_scrollbar, 0);
	if (g_hscrollbar)
		SetControlValue(g_hscrollbar, 0);
}

short
content_get_scroll_pos(void)
{
	return g_scroll_pos;
}

void
content_set_scroll_pos(short pos)
{
	short max_val;

	if (!g_scrollbar)
		return;

	max_val = GetControlMaximum(g_scrollbar);
	if (pos < 0)
		pos = 0;
	if (pos > max_val)
		pos = max_val;

	g_scroll_pos = pos;
	SetControlValue(g_scrollbar, pos);
}

/*
 * content_vscroll_by - scroll vertically by delta rows.
 * Positive = down, negative = up. Clamps to [0, max].
 */
void
content_vscroll_by(short delta)
{
	short new_pos, max_val, eff_delta;
	WindowPtr win;
	GrafPtr save;

	if (!g_scrollbar)
		return;

	max_val = GetControlMaximum(g_scrollbar);
	new_pos = g_scroll_pos + delta;

	if (new_pos < 0)
		new_pos = 0;
	if (new_pos > max_val)
		new_pos = max_val;

	if (new_pos == g_scroll_pos)
		return;

	/* Effective delta may differ from the request after clamping. */
	eff_delta = new_pos - g_scroll_pos;
	g_scroll_pos = new_pos;
	g_hover_row = -1;  /* clear hover on scroll */
	/* Mark all dirty (also invalidates the shadow) so the next full
	 * content_draw resyncs after the ScrollRect shift — mirrors the
	 * scrollbar-arrow path's bookkeeping. */
	content_mark_all_dirty();
	SetControlValue(g_scrollbar, new_pos);

	win = (*g_scrollbar)->contrlOwner;
	save = port_save_set(win);

	/* Single-line scroll (held arrow key) — use the ScrollRect fast
	 * path instead of a full-page redraw (PERF-3). */
	if ((eff_delta == 1 || eff_delta == -1) && g_page &&
	    (g_page->page_type == PAGE_DIRECTORY ||
	    g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || g_page->page_type == PAGE_HTML
#endif
	    )) {
		content_line_scroll(win, eff_delta);
	} else {
		content_draw(win);
	}

	SetPort(save);
}

/*
 * content_visible_rows - return number of rows visible in
 * the content area.
 */
short
content_visible_rows(void)
{
	WindowPtr win;

	if (!g_scrollbar)
		return 1;

	win = (*g_scrollbar)->contrlOwner;
	return visible_rows(win);
}

void
content_update_font(void)
{
	FontInfo fi;
	GrafPtr save;
	extern GeomysPrefs g_prefs;

	g_font_id = g_prefs.font_id;
	g_font_size = g_prefs.font_size;

	/* Reset horizontal scroll so content starts from
	 * the left edge after a font/size change */
	g_hscroll_pos = 0;
	if (g_hscrollbar)
		SetControlValue(g_hscrollbar, 0);

	/* Font/size/style change invalidates every measured width, so
	 * drop the incremental watermark and accumulated max — the
	 * caller always follows with content_recalc_width, which now
	 * resumes from g_measured_rows and would otherwise skip rows
	 * that must be re-measured at the new metrics (PERF-1). */
	g_measured_rows = 0;
	g_content_max_width = 0;

	content_mark_all_dirty();

	/* Measure row height from font metrics */
	GetPort(&save);
	if (g_window) {
		SetPort(g_window);
		TextFont(g_font_id);
		TextSize(g_font_size);
		GetFontInfo(&fi);
		g_row_height = fi.ascent + fi.descent + fi.leading;
		/* Baseline offset must accommodate the font's
		 * descent so glyphs like [ ] aren't clipped. */
		g_baseline_off = fi.descent;
		if (g_baseline_off < 2)
			g_baseline_off = 2;
		if (g_row_height < 10)
			g_row_height = 10;
		g_cell_width = CharWidth('M');
		g_cell_baseline = fi.ascent;
		SetPort(save);
	}
}

/*
 * wrap_sync - bring the wrap index in line with the pref, the page,
 * the window width and the font, extending it over newly arrived
 * lines. When the layout changes (wrap turned on or off, or a rewrap
 * at a new width or font) the top source line stays in view and
 * row-based state (selection, hover, horizontal scroll) is reset.
 * Returns true if the row count or layout changed.
 */
static Boolean
wrap_sync(WindowPtr win)
{
	extern GeomysPrefs g_prefs;
	GopherState *gs = g_page;
	Boolean was, now, want, utf8;
	Boolean relayout = false, changed = false;
	short top_line, avail, max_top, old_rows;
	Rect r;
	GrafPtr save;

	if (!gs || !win)
		return false;

	was = wrap_active();
	top_line = was ? wrap_line_of_row(gs, g_scroll_pos) : g_scroll_pos;

	want = g_prefs.wrap_lines && is_text_type(cur_page_type()) &&
	    gs->text_buf && gs->text_lines && gs->text_line_count > 0;

	if (!want) {
		if (gs->wrap_first)
			gopher_free_wrap(gs);
	} else {
		content_get_rect(win, &r);
		avail = r.right - r.left - CONTENT_LEFT_MARGIN * 2;
		save = port_save_set(win);
		wrap_load_widths(g_font_id, g_font_size);
		SetPort(save);
		if (avail < wrap_widest())
			avail = wrap_widest();
		utf8 = wrap_page_utf8();

		/* New width, font or encoding, or the text was replaced
		 * rather than appended to: wrap again from line 0 */
		if (gs->wrap_width != avail ||
		    gs->wrap_font_id != g_font_id ||
		    gs->wrap_font_size != g_font_size ||
		    gs->wrap_utf8 != utf8 ||
		    gs->text_line_count < gs->wrap_lines ||
		    gs->text_len < gs->wrap_text_len) {
			if (gs->wrap_width != 0)
				relayout = true;
			gs->wrap_lines = 0;
			gs->wrap_rows = 0;
			gs->wrap_text_len = -1;
			gs->wrap_width = avail;
			gs->wrap_font_id = g_font_id;
			gs->wrap_font_size = g_font_size;
			gs->wrap_utf8 = utf8;
			wrap_forget_cursor();
		}
		if (gs->wrap_lines != gs->text_line_count ||
		    gs->wrap_text_len != gs->text_len) {
			old_rows = gs->wrap_rows;
			wrap_extend(gs);
			if (gs->wrap_rows != old_rows) {
				content_mark_all_dirty();
				changed = true;
			}
		}
	}

	now = wrap_active();
	if (was == now && !relayout)
		return changed;

	/* Layout changed: keep the top source line at the top */
	wrap_forget_cursor();
	if (now)
		g_scroll_pos = top_line < gs->wrap_lines ?
		    gs->wrap_first[top_line] : gs->wrap_rows;
	else
		g_scroll_pos = top_line;
	max_top = count_rows() - visible_rows(win);
	if (max_top < 0)
		max_top = 0;
	if (g_scroll_pos > max_top)
		g_scroll_pos = max_top;
	if (g_scroll_pos < 0)
		g_scroll_pos = 0;

	g_hscroll_pos = 0;
	g_measured_rows = 0;
	g_content_max_width = 0;
	if (!now)
		content_calc_max_width(win);

	g_hover_row = -1;
	g_selected_row = -1;
#ifdef GEOMYS_CLIPBOARD
	g_sel.active = 0;
	g_sel.selecting = 0;
	g_find_last_row = -1;
#endif
	content_invalidate_shadow();
	content_mark_all_dirty();
	return true;
}

/*
 * content_wrap_changed - apply a change to the Wrap Long Lines pref
 * to the front window: rewrap (or unwrap), fix both scroll bars and
 * redraw. Other windows catch up when they next draw.
 */
void
content_wrap_changed(WindowPtr win)
{
	GrafPtr save;

	if (!win)
		return;
	save = port_save_set(win);
	wrap_sync(win);
	content_update_scroll(win);
	content_draw(win);
	SetPort(save);
}

/*
 * content_row_continues - true if screen row `row` is a wrapped piece
 * whose source line goes on in the next row. Copy joins such rows
 * without a line break.
 */
Boolean
content_row_continues(short row)
{
	short line;

	if (!wrap_active() || row < 0 || row + 1 >= g_page->wrap_rows)
		return false;
	line = wrap_line_of_row(g_page, row);
	return row + 1 < g_page->wrap_first[line + 1];
}

void
content_recalc_width(WindowPtr win)
{
	content_calc_max_width(win);
	content_update_hscroll(win);
}

/*
 * content_erase - Clear content area with theme-correct background.
 * Uses PaintRect (black) for mono dark themes, EraseRect otherwise.
 */
void
content_erase(WindowPtr win)
{
	Rect cr;

#ifdef GEOMYS_CLIPBOARD
	/* Clear selection state so stale highlights don't appear
	 * when new page content is drawn after navigation. */
	g_sel.active = 0;
	g_sel.selecting = 0;
	g_sel.word_mode = 0;
#endif

	content_get_rect(win, &cr);
#ifdef GEOMYS_THEMES
	if (theme_is_dark() && !theme_is_color()) {
		PaintRect(&cr);
	} else
#ifdef GEOMYS_COLOR
	if (theme_is_color()) {
		const ThemeColors *t = theme_current();
		if (t) {
			theme_set_bg(&t->bg);
			EraseRect(&cr);
		} else
			EraseRect(&cr);
	} else
#endif
#endif
		EraseRect(&cr);
}

short
content_row_height(void)
{
	return g_row_height;
}

short
content_get_max_width(void)
{
	/* Wrapped text fills any width: zoom to the full screen */
	if (wrap_active())
		return 32000;
	return g_content_max_width;
}

void
content_cursor_update(WindowPtr win, Point local_pt)
{
	Rect r;
	short hit_row;
	short new_hover = -1;
	const void *th = theme_current();

	content_get_rect(win, &r);

	/* Only change cursor if mouse is in content area */
	if (!PtInRect(local_pt, &r)) {
		if (g_hover_row >= 0) {
			short old_hover = g_hover_row;

			g_hover_row = -1;
			content_draw_row(win, old_hover, &r, th);
		}
		/* Restore base status when mouse leaves content */
		if (g_hover_status_row >= 0) {
			g_hover_status_row = -1;
			browser_restore_status();
			browser_draw_status(win);
		}
		InitCursor();
		return;
	}

	/* Suppress hover when keyboard nav is active — prevents
	 * hover redraws from visually interfering with the
	 * selection ring. Clear keyboard selection when mouse
	 * moves over content (hover resumes naturally). */
	if (g_selected_row >= 0) {
		content_clear_kbd_selection(win);
	}

	/* Compute hit row once for hover and status bar */
	hit_row = -1;
	if (g_page && g_page->page_type == PAGE_DIRECTORY &&
	    g_page->item_count > 0) {
		hit_row = g_scroll_pos +
		    (local_pt.v - r.top) / g_row_height;
		if (hit_row < 0 || hit_row >= g_page->item_count)
			hit_row = -1;
	}

	/* Check if hovering over a clickable item */
	if (hit_row >= 0) {
		GopherItem *item = &g_page->items[hit_row];

		if (item->type != GOPHER_INFO &&
		    (gopher_type_navigable(item->type) ||
		    item->type == GOPHER_HTML ||
		    item->type == GOPHER_TELNET ||
		    item->type == GOPHER_TN3270 ||
		    gopher_type_is_download(item->type)))
			new_hover = hit_row;
	}

	/* Update hover — redraw only affected rows */
	if (new_hover != g_hover_row) {
		short old_hover = g_hover_row;

		g_hover_row = new_hover;
		if (old_hover >= 0) {
			content_mark_dirty(old_hover);
			content_draw_row(win, old_hover, &r, th);
		}
		if (new_hover >= 0) {
			content_mark_dirty(new_hover);
			content_draw_row(win, new_hover, &r, th);
		}
	}

	/* Status bar hover hints — only update when row changes */
	{
		if (hit_row != g_hover_status_row) {
			g_hover_status_row = hit_row;
			if (hit_row >= 0) {
				GopherItem *item =
				    &g_page->items[hit_row];
				char hint[80];

				if (item->type == GOPHER_INFO) {
					browser_restore_status();
				} else if (
				    gopher_type_is_download(
				    item->type)) {
					const char *lbl =
					    gopher_type_label(
					    item->type);
					snprintf(hint,
					    sizeof(hint),
					    "%s file \xD0 "
					    "click to save "
					    "to disk", lbl);
					browser_set_hover_status(hint);
				} else if (item->type ==
				    GOPHER_HTML &&
				    strncmp(item->selector,
				    "URL:", 4) == 0) {
					snprintf(hint,
					    sizeof(hint),
					    "%.76s",
					    item->selector + 4);
					browser_set_hover_status(hint);
				} else if (item->type ==
				    GOPHER_TELNET ||
				    item->type ==
				    GOPHER_TN3270) {
					snprintf(hint,
					    sizeof(hint),
					    "Telnet: %s:%d",
					    item->host,
					    item->port);
					browser_set_hover_status(hint);
				} else {
					char uri[300];
#ifdef GEOMYS_GOPHER_PLUS
					extern GeomysPrefs g_prefs;
#endif

					gopher_build_uri(
					    uri,
					    sizeof(uri),
					    item->host,
					    item->port,
					    item->type,
					    item->selector);
#ifdef GEOMYS_GOPHER_PLUS
					/* Show abstract from
					 * cache if available,
					 * else show URI */
					if (g_prefs.gopher_plus
					    && g_page &&
					    g_page->gplus_cache) {
						const GopherPlusCacheEntry
						    *ce;
						ce =
						    gopherplus_cache_lookup(
						    (const GopherPlusCache *)
						    g_page->gplus_cache,
						    item->selector);
						if (ce &&
						    ce->has_abstract
						    && ce->abstract[0])
							snprintf(uri,
							    sizeof(uri),
							    "%.296s",
							    ce->abstract);
					}
#endif
					browser_set_hover_status(
					    uri);
				}
			} else {
				browser_restore_status();
			}
			browser_draw_status(win);
		}
	}

	/* Update cursor */
	if (new_hover >= 0) {
		if (g_hand_cursor)
			SetCursor(*g_hand_cursor);
#ifdef GEOMYS_CLIPBOARD
	} else if (g_page && (g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || g_page->page_type == PAGE_HTML
#endif
	    )) {
		/* I-beam over text pages */
		if (g_ibeam_cursor)
			SetCursor(*g_ibeam_cursor);
	} else if (g_page && g_page->page_type == PAGE_DIRECTORY) {
		/* I-beam over non-navigable items */
		if (hit_row >= 0 &&
		    !gopher_type_navigable(
		    g_page->items[hit_row].type) &&
		    g_page->items[hit_row].type != GOPHER_HTML &&
		    !gopher_type_is_download(
		    g_page->items[hit_row].type)) {
			if (g_ibeam_cursor)
				SetCursor(*g_ibeam_cursor);
		} else {
			InitCursor();
		}
#endif
	} else {
		InitCursor();
	}
}

#ifdef GEOMYS_CLIPBOARD
void
content_activate(WindowPtr win, Boolean active)
{
	g_win_active = active ? 1 : 0;

	/* Redraw to update selection highlight appearance */
	if (g_sel.active && win) {
		GrafPtr save = port_save_set(win);
		content_draw(win);
		SetPort(save);
	}
}

Boolean
content_has_selection(void)
{
	return g_sel.active;
}

void
content_clear_selection(WindowPtr win)
{
	short old_start, old_end;

	if (!g_sel.active)
		return;

	/* Remember range for redraw */
	if (g_sel.anchor_row <= g_sel.extent_row) {
		old_start = g_sel.anchor_row;
		old_end = g_sel.extent_row;
	} else {
		old_start = g_sel.extent_row;
		old_end = g_sel.anchor_row;
	}

	g_sel.active = 0;
	g_sel.selecting = 0;
	g_sel.anchor_row = 0;
	g_sel.anchor_col = 0;
	g_sel.extent_row = 0;
	g_sel.extent_col = 0;
	g_sel.word_mode = 0;

	/* Redraw affected rows */
	if (win && g_page) {
		short i;
		GrafPtr save;
		Rect cr;
		const void *ct = theme_current();

		content_get_rect(win, &cr);
		save = port_save_set(win);
		for (i = old_start; i <= old_end; i++) {
			content_mark_dirty(i);
			if (g_page->page_type == PAGE_DIRECTORY)
				content_draw_row(win, i, &cr, ct);
			else if (g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
			    || g_page->page_type == PAGE_HTML
#endif
			    )
				content_draw_text_row(win, i,
				    &cr, ct);
		}
		SetPort(save);
	}
}

Boolean
content_get_selection(short *start_row, short *start_col,
    short *end_row, short *end_col)
{
	if (!g_sel.active)
		return false;

	*start_row = g_sel.anchor_row;
	*start_col = g_sel.anchor_col;
	*end_row = g_sel.extent_row;
	*end_col = g_sel.extent_col;
	sel_normalize(start_row, start_col,
	    end_row, end_col);
	return true;
}

void
content_select_all(WindowPtr win)
{
	short total;
	char buf[256];

	total = count_rows();
	if (total == 0)
		return;

	g_sel.active = 1;
	g_sel.selecting = 0;
	g_sel.anchor_row = 0;
	g_sel.anchor_col = 0;
	g_sel.extent_row = total - 1;
	g_sel.extent_col = content_row_text(total - 1,
	    buf, sizeof(buf));
	g_sel.word_mode = 0;
	g_hover_row = -1;
	content_mark_all_dirty();

	if (win) {
		GrafPtr save = port_save_set(win);
		content_draw(win);
		SetPort(save);
	}
}

/*
 * Case-insensitive substring search.
 * Returns pointer into haystack on match, NULL otherwise.
 */
static const char *
ci_strstr(const char *haystack, const char *needle)
{
	short nlen, i;

	nlen = strlen(needle);
	if (nlen == 0)
		return haystack;

	for (; *haystack; haystack++) {
		for (i = 0; i < nlen; i++) {
			if (tolower((unsigned char)haystack[i]) !=
			    tolower((unsigned char)needle[i]))
				break;
		}
		if (i == nlen)
			return haystack;
	}
	return 0L;
}

/*
 * content_find - search for query in page content.
 * Case-insensitive substring search starting from
 * g_find_last_row + 1, wrapping around.
 * On match: scrolls to row, highlights match, returns true.
 * On no match: beeps, shows status message, returns false.
 */
Boolean
content_find(const char *query)
{
	short total, start, i, row;
	char buf[768];
	const char *match;
	short qlen, col, len0, blen, next, end_row, end_col;

	if (!query || !query[0])
		return false;

	total = count_rows();
	if (total == 0)
		return false;

	/* Save query for Find Again */
	strncpy(g_find_query, query, sizeof(g_find_query) - 1);
	g_find_query[sizeof(g_find_query) - 1] = '\0';
	g_find_active = 1;

	/* Start searching from last match + 1, or top */
	start = (g_find_last_row >= 0) ?
	    g_find_last_row + 1 : 0;
	if (start >= total)
		start = 0;

	qlen = strlen(query);

	/* Search with wrap-around */
	for (i = 0; i < total; i++) {
		row = (start + i) % total;

		/* Search this row plus as much of the rows its wrapped
		 * line continues onto as a match starting here could
		 * reach, so a phrase split by Wrap Long Lines is found.
		 * Unwrapped, a row is a whole line and nothing is added. */
		buf[0] = '\0';
		len0 = content_row_text(row, buf, 256);
		blen = len0;
		next = row;
		while (blen < len0 + qlen && content_row_continues(next) &&
		    blen + 256 <= (short)sizeof(buf)) {
			next++;
			blen += content_row_text(next, buf + blen, 256);
		}

		match = ci_strstr(buf, query);
		/* Only matches that start on this row; later ones are
		 * found when their own row comes up */
		if (match && match - buf >= len0)
			match = 0L;
		if (match) {
			/* Found — record position */
			g_find_last_row = row;

			/* Where the match ends: walk the rows it spans */
			end_row = row;
			end_col = (short)(match - buf) + qlen;
			{
				short rl = len0;
				char tmp[256];

				while (end_col > rl && end_row < next) {
					end_col -= rl;
					end_row++;
					rl = content_row_text(end_row, tmp,
					    sizeof(tmp));
				}
			}

			/* Scroll to make match visible, centered */
			{
				short vis = content_visible_rows();
				short target = row - vis / 2;
				if (target < 0)
					target = 0;
				content_set_scroll_pos(target);
			}

			/* Highlight match using selection */
			col = (short)(match - buf);
			g_sel.active = 1;
			g_sel.selecting = 0;
			g_sel.anchor_row = row;
			g_sel.anchor_col = col;
			g_sel.extent_row = end_row;
			g_sel.extent_col = end_col;
			g_sel.word_mode = 0;
			g_hover_row = -1;
			content_mark_all_dirty();

			/* Redraw */
			if (g_window) {
				GrafPtr save;
				GetPort(&save);
				SetPort(g_window);
				content_draw(g_window);
				SetPort(save);
			}

			browser_set_status("Found");
			return true;
		}
	}

	/* Not found */
	g_find_last_row = -1;
	SysBeep(5);
	browser_set_status("Not found");
	return false;
}

Boolean
content_find_again(void)
{
	if (!g_find_active || !g_find_query[0])
		return false;
	return content_find(g_find_query);
}

Boolean
content_find_active(void)
{
	return g_find_active != 0;
}

const char *
content_find_query(void)
{
	return g_find_query;
}
#endif /* GEOMYS_CLIPBOARD */

/*
 * content_measure_new_rows - Incrementally measure width of newly
 * arrived rows [g_measured_rows, total). Called from poll loop
 * during data arrival to amortize TextWidth cost.
 */
void
content_measure_new_rows(WindowPtr win, short total)
{
	short i, w, from;
	GrafPtr save;

	/* A wrapped page has no horizontal extent; index the new
	 * lines instead. */
	wrap_sync(win);
	if (wrap_active())
		return;

	from = g_measured_rows;
	if (!g_page || from >= total)
		return;

	save = port_save_set(win);
	TextFont(g_font_id);
	TextSize(g_font_size);

	if (g_page->page_type == PAGE_DIRECTORY) {
		char line[256];
		extern GeomysPrefs g_prefs;
		Boolean umn = (g_prefs.page_style == STYLE_UMN_CURSES);

		for (i = from; i < total; i++) {
			GopherItem *item = &g_page->items[i];
			short len;
			short rn = 0;

			if (umn && item->type != GOPHER_INFO)
				rn = i + 1;
			len = format_row_text(item,
			    g_prefs.page_style, line,
			    sizeof(line), 0L, 0L, rn);
			if (len > 255) len = 255;
			w = TextWidth(line, 0, len) + 5;
			if (w > g_content_max_width)
				g_content_max_width = w;
		}
	} else if ((g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || g_page->page_type == PAGE_HTML
#endif
	    ) && g_page->text_buf && g_page->text_lines) {
		for (i = from; i < total; i++) {
			const char *ls;
			short ll;

			ls = g_page->text_buf +
			    g_page->text_lines[i];
			if (i + 1 < total)
				ll = (short)(
				    g_page->text_lines[i + 1] -
				    g_page->text_lines[i] - 1);
			else if (i + 1 < g_page->text_line_count)
				ll = (short)(
				    g_page->text_lines[i + 1] -
				    g_page->text_lines[i] - 1);
			else {
				ll = (short)(g_page->text_len -
				    g_page->text_lines[i]);
				if (ll > 0 &&
				    ls[ll - 1] == '\r')
					ll--;
			}
			if (ll < 0) ll = 0;

#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
			{
				char xlated[256];
				short xlen = ll;

				if (xlen > 255) xlen = 255;
				xlen = text_transcode_if_needed(
				    xlated, sizeof(xlated), ls, xlen);
				if (xlen > 0)
					w = TextWidth(xlated, 0, xlen) + 5;
				else
					w = TextWidth((Ptr)ls, 0, ll) + 5;
			}
#else
			w = TextWidth((Ptr)ls, 0, ll) + 5;
#endif
			if (w > g_content_max_width)
				g_content_max_width = w;
		}
	}

	/* A text page's last row may be a partial line still arriving
	 * (a long line split across TCP reads). Leave it below the
	 * watermark so the next batch re-measures it at full length. */
	if (g_page->page_type != PAGE_DIRECTORY && total > 0)
		g_measured_rows = total - 1;
	else
		g_measured_rows = total;
	SetPort(save);
}

/*
 * content_calc_max_width - measure the widest line in the page.
 * Called after page load and font changes to set hscroll range.
 */
static void
content_calc_max_width(WindowPtr win)
{
	short i, total, w, from;
	GrafPtr save;

	if (!g_page)
		return;
	if (wrap_active()) {
		g_content_max_width = 0;
		return;
	}

	total = count_rows();

	/* Resume from the incremental watermark rather than re-measuring
	 * every row from 0 (PERF-1). content_measure_new_rows has already
	 * folded rows [0, g_measured_rows) into g_content_max_width during
	 * progressive load; a font/style change resets both so this still
	 * re-measures the whole page at the new metrics. */
	from = g_measured_rows;
	if (from < 0)
		from = 0;
	if (from > total)
		from = total;
	/* Text pages: the last measured line may have been partial
	 * mid-load, so step back one row and re-measure it. */
	if (g_page->page_type != PAGE_DIRECTORY && from > 0)
		from--;

	if (from >= total) {
		g_measured_rows = total;
		return;
	}

	save = port_save_set(win);
	TextFont(g_font_id);
	TextSize(g_font_size);

	if (g_page->page_type == PAGE_DIRECTORY) {
		char line[256];
		extern GeomysPrefs g_prefs;
		Boolean umn = (g_prefs.page_style == STYLE_UMN_CURSES);

		for (i = from; i < total; i++) {
			GopherItem *item = &g_page->items[i];
			short len;
			short rn = 0;

			if (umn && item->type != GOPHER_INFO)
				rn = i + 1;
			len = format_row_text(item,
			    g_prefs.page_style, line,
			    sizeof(line), 0L, 0L, rn);
			if (len > 255) len = 255;
			w = TextWidth(line, 0, len) + 5;
			if (w > g_content_max_width)
				g_content_max_width = w;
		}
	} else if ((g_page->page_type == PAGE_TEXT
#ifdef GEOMYS_HTML
	    || g_page->page_type == PAGE_HTML
#endif
	    ) && g_page->text_buf && g_page->text_lines) {
		for (i = from; i < total; i++) {
			const char *ls;
			short ll;

			ls = g_page->text_buf +
			    g_page->text_lines[i];
			if (i + 1 < total)
				ll = (short)(
				    g_page->text_lines[i + 1] -
				    g_page->text_lines[i] - 1);
			else {
				ll = (short)(g_page->text_len -
				    g_page->text_lines[i]);
				if (ll > 0 &&
				    ls[ll - 1] == '\r')
					ll--;
			}
			if (ll < 0) ll = 0;

#if defined(GEOMYS_UTF8) || defined(GEOMYS_CP437)
			{
				char xlated[256];
				short xlen = ll;

				if (xlen > 255) xlen = 255;
				xlen = text_transcode_if_needed(
				    xlated, sizeof(xlated), ls, xlen);
				if (xlen > 0)
					w = TextWidth(xlated, 0, xlen) + 5;
				else
					w = TextWidth((Ptr)ls, 0, ll) + 5;
			}
#else
			w = TextWidth((Ptr)ls, 0, ll) + 5;
#endif
			if (w > g_content_max_width)
				g_content_max_width = w;
		}
	}

	/* Advance the watermark so a repeat call is a no-op (PERF-1). */
	g_measured_rows = total;

	SetPort(save);
}

/*
 * content_update_hscroll - update horizontal scrollbar range
 * based on content width vs visible width.
 */
static void
content_update_hscroll(WindowPtr win)
{
	Rect r;
	short visible_w, max_val;

	if (!g_hscrollbar)
		return;

	content_get_rect(win, &r);
	visible_w = r.right - r.left;

	max_val = g_content_max_width - visible_w;
	if (max_val < 0 || wrap_active())
		max_val = 0;
	if (g_hscroll_pos > max_val)
		g_hscroll_pos = max_val;

	SetControlMaximum(g_hscrollbar, max_val);
	SetControlValue(g_hscrollbar, g_hscroll_pos);

	/* Dim if nothing to scroll */
	HiliteControl(g_hscrollbar,
	    max_val > 0 ? 0 : 255);
}

/*
 * Horizontal scroll bar action proc — pixel-based scrolling.
 */
static pascal void
hscroll_action(ControlHandle ctl, short part)
{
	short new_pos, max_val, char_w;
	WindowPtr win;
	GrafPtr save;
	Rect r;

	new_pos = g_hscroll_pos;
	max_val = GetControlMaximum(ctl);
	win = (*ctl)->contrlOwner;

	TextFont(g_font_id);
	TextSize(g_font_size);
	char_w = CharWidth('M');

	content_get_rect(win, &r);

	switch (part) {
	case inUpButton:
		new_pos -= char_w;
		break;
	case inDownButton:
		new_pos += char_w;
		break;
	case inPageUp:
		new_pos -= (r.right - r.left);
		break;
	case inPageDown:
		new_pos += (r.right - r.left);
		break;
	default:
		return;
	}

	if (new_pos < 0)
		new_pos = 0;
	if (new_pos > max_val)
		new_pos = max_val;

	if (new_pos == g_hscroll_pos)
		return;

	g_hscroll_pos = new_pos;
	SetControlValue(ctl, new_pos);
	content_mark_all_dirty();

	save = port_save_set(win);

	/* Full redraw for horizontal scroll — offscreen
	 * buffering prevents flicker, and ClipRect-based
	 * strip optimization conflicts with CopyBits */
	content_draw(win);

	SetPort(save);
}

/*
 * content_hscroll_step - return one character-width scroll step
 * in pixels, with the correct font set.
 */
short
content_hscroll_step(void)
{
	TextFont(g_font_id);
	TextSize(g_font_size);
	return CharWidth('M');
}

/*
 * content_hscroll_by - scroll horizontally by delta pixels.
 * Positive = right, negative = left. Clamps to [0, max].
 */
void
content_hscroll_by(short delta)
{
	short new_pos, max_val;
	WindowPtr win;
	GrafPtr save;

	if (!g_hscrollbar)
		return;

	max_val = GetControlMaximum(g_hscrollbar);
	new_pos = g_hscroll_pos + delta;

	if (new_pos < 0)
		new_pos = 0;
	if (new_pos > max_val)
		new_pos = max_val;

	if (new_pos == g_hscroll_pos)
		return;

	g_hscroll_pos = new_pos;
	SetControlValue(g_hscrollbar, new_pos);

	win = (*g_hscrollbar)->contrlOwner;
	save = port_save_set(win);
	content_draw(win);
	SetPort(save);
}

/*
 * content_hscroll_to - scroll to absolute horizontal pixel
 * position. Clamps to [0, max].
 */
void
content_hscroll_to(short pos)
{
	short max_val;
	WindowPtr win;
	GrafPtr save;

	if (!g_hscrollbar)
		return;

	max_val = GetControlMaximum(g_hscrollbar);

	if (pos < 0)
		pos = 0;
	if (pos > max_val)
		pos = max_val;

	if (pos == g_hscroll_pos)
		return;

	g_hscroll_pos = pos;
	SetControlValue(g_hscrollbar, pos);
	content_mark_all_dirty();

	win = (*g_hscrollbar)->contrlOwner;
	save = port_save_set(win);
	content_draw(win);
	SetPort(save);
}

/*
 * content_hscroll_click - handle a click on the horizontal
 * scrollbar. Called from main event loop.
 */
void
content_hscroll_click(WindowPtr win, Point local_pt, short part)
{
	if (!g_hscrollbar)
		return;

	if (part == inThumb) {
		GrafPtr save;

		TrackControl(g_hscrollbar, local_pt, 0L);
		g_hscroll_pos =
		    GetControlValue(g_hscrollbar);
		content_mark_all_dirty();

		/* Redraw after thumb release */
		save = port_save_set(win);
		content_draw(win);
		SetPort(save);
	} else {
		TrackControl(g_hscrollbar, local_pt,
		    g_hscroll_upp);
	}
}

/*
 * Keyboard link navigation — find next/prev navigable row.
 * Skips GOPHER_INFO items. Returns new selected row or -1.
 */
static short
find_navigable_row(short from, short dir)
{
	short total, i;

	if (!g_page || g_page->page_type != PAGE_DIRECTORY)
		return -1;

	total = g_page->item_count;
	i = from + dir;
	while (i >= 0 && i < total) {
		if (g_page->items[i].type != GOPHER_INFO)
			return i;
		i += dir;
	}
	return -1;
}

short
content_get_selected_row(void)
{
	return g_selected_row;
}

void
content_clear_kbd_selection(WindowPtr win)
{
	short old = g_selected_row;

	if (old < 0)
		return;
	g_selected_row = -1;
	content_mark_dirty(old);
	if (win) {
		GrafPtr save;
		Rect cr;

		content_get_rect(win, &cr);
		save = port_save_set(win);
		content_draw_row(win, old, &cr,
		    theme_current());
		SetPort(save);
	}
}

/*
 * content_select_step - Move keyboard selection by dir (+1=next, -1=prev).
 * Handles auto-scroll and incremental redraw.
 */
static short
content_select_step(WindowPtr win, short dir)
{
	short old = g_selected_row;
	short start, target;

	if (!g_page || g_page->page_type != PAGE_DIRECTORY)
		return -1;

	if (dir > 0)
		start = (old < 0) ? -1 : old;
	else
		start = (old < 0) ? g_page->item_count : old;

	target = find_navigable_row(start, dir);
	if (target < 0)
		return g_selected_row;

	g_selected_row = target;
	content_mark_dirty(target);
	if (old >= 0)
		content_mark_dirty(old);

	/* Auto-scroll to keep selection visible */
	if (target < g_scroll_pos) {
		content_set_scroll_pos(target);
		content_mark_all_dirty();
		if (win) {
			GrafPtr save = port_save_set(win);
			content_draw(win);
			SetPort(save);
		}
	} else if (target >= g_scroll_pos + visible_rows(win)) {
		content_set_scroll_pos(
		    target - visible_rows(win) + 1);
		content_mark_all_dirty();
		if (win) {
			GrafPtr save = port_save_set(win);
			content_draw(win);
			SetPort(save);
		}
	} else if (win) {
		GrafPtr save;
		Rect cr;
		const void *kt = theme_current();

		content_get_rect(win, &cr);
		save = port_save_set(win);
		if (old >= 0)
			content_draw_row(win, old, &cr, kt);
		content_draw_row(win, target, &cr, kt);
		SetPort(save);
	}
	return target;
}

short
content_select_next(WindowPtr win)
{
	return content_select_step(win, 1);
}

short
content_select_prev(WindowPtr win)
{
	return content_select_step(win, -1);
}

/*
 * Save/restore content area statics to/from session struct.
 * Used during session switching (GEOMYS_MAX_WINDOWS > 1).
 */
void
content_save_state(struct BrowserSession *s)
{
	s->scrollbar = g_scrollbar;
	s->hscrollbar = g_hscrollbar;
	s->scroll_pos = g_scroll_pos;
	s->hscroll_pos = g_hscroll_pos;
	s->content_max_width = g_content_max_width;
	s->measured_rows = g_measured_rows;
	s->hover_row = g_hover_row;
	s->selected_row = g_selected_row;
	s->row_height = g_row_height;
	s->font_id = g_font_id;
	s->font_size = g_font_size;
	s->cell_width = g_cell_width;
	s->cell_baseline = g_cell_baseline;
#ifdef GEOMYS_CLIPBOARD
	s->sel = g_sel;
	s->win_active = g_win_active;
#endif
}

void
content_load_state(struct BrowserSession *s)
{
	g_scrollbar = s->scrollbar;
	g_hscrollbar = s->hscrollbar;
	g_scroll_pos = s->scroll_pos;
	g_hscroll_pos = s->hscroll_pos;
	g_content_max_width = s->content_max_width;
	g_measured_rows = s->measured_rows;
	g_page = &s->gopher;
	g_hover_row = s->hover_row;
	g_hover_status_row = -1;  /* reset on session switch */
	g_selected_row = s->selected_row;
	g_row_height = s->row_height;
	g_font_id = s->font_id;
	g_font_size = s->font_size;
	g_cell_width = s->cell_width;
	g_cell_baseline = s->cell_baseline;
#ifdef GEOMYS_CLIPBOARD
	g_sel = s->sel;
	g_win_active = s->win_active;
#endif
}
