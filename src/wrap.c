/*
 * wrap.c - Line wrap index for text pages (Options > Wrap Long Lines)
 *
 * A row's bytes are found by binary searching gs->wrap_first for its
 * source line and re-running the break rule from the line start. A
 * cursor remembers the last row looked up, so drawing rows top to
 * bottom walks each line once instead of once per row.
 *
 * Rows keep the spaces they break after, so the rows of one line
 * concatenate back into the line (Copy relies on this). A row is at
 * most 255 bytes, the size of the draw path's transcode buffer.
 */

#include <Quickdraw.h>
#include <Fonts.h>
#include <Memory.h>
#include <string.h>

#include "wrap.h"

#define WRAP_MAX_ROWS   30000   /* row numbers stay in a short */
#define WRAP_GROW       256     /* wrap_first growth step (entries) */
#define WRAP_MAX_SEG    255     /* bytes per screen row */

static unsigned char g_cw[256];   /* pixel width of each byte */
static unsigned char g_cw_hi = 1; /* widest glyph (high bytes) */
static short g_cw_font = -1;      /* font g_cw was measured for */
static short g_cw_size = -1;

static GopherState *g_wc_page = 0L;   /* row lookup cursor */
static short g_wc_row = -1;
static short g_wc_line;
static short g_wc_off;    /* byte offset of row g_wc_row in its line */

short
wrap_text_line(GopherState *gs, short line, const char **start)
{
	long off, len;
	const char *p;

	*start = "";
	if (!gs || !gs->text_buf || !gs->text_lines ||
	    line < 0 || line >= gs->text_line_count)
		return 0;

	off = gs->text_lines[line];
	p = gs->text_buf + off;
	if (line + 1 < gs->text_line_count) {
		/* Line ends at \r before next line start */
		len = gs->text_lines[line + 1] - off - 1;
	} else {
		/* Last line — ends at text_len; strip trailing \r */
		len = gs->text_len - off;
		if (len > 0 && p[len - 1] == '\r')
			len--;
	}
	if (len < 0)
		len = 0;
	if (len > 32000)
		len = 32000;
	*start = p;
	return (short)len;
}

void
wrap_load_widths(short font_id, short font_size)
{
	short c, w, hi, old_font, old_size;

	if (g_cw_font == font_id && g_cw_size == font_size)
		return;
	old_font = qd.thePort->txFont;
	old_size = qd.thePort->txSize;
	TextFont(font_id);
	TextSize(font_size);
	hi = 1;
	for (c = 0; c < 256; c++) {
		w = CharWidth(c);
		if (w < 0)
			w = 0;
		if (w > 255)
			w = 255;
		g_cw[c] = (unsigned char)w;
		if (w > hi)
			hi = w;
	}
	g_cw_hi = (unsigned char)hi;
	g_cw_font = font_id;
	g_cw_size = font_size;
	TextFont(old_font);
	TextSize(old_size);
}

short
wrap_widest(void)
{
	return g_cw_hi;
}

void
wrap_flush_widths(void)
{
	g_cw_font = -1;
	g_cw_size = -1;
}

/*
 * wrap_seg_len - bytes in the screen row starting at p, with len bytes
 * left in the line. Breaks after the last space that fits (trailing
 * spaces stay on the row and may hang past the edge), else hard-breaks
 * at the width, backing out of a UTF-8 sequence. Always >= 1 when
 * len > 0, so callers make progress. High bytes count as the widest
 * glyph since they may transcode to anything; on a UTF-8 page the
 * continuation bytes count zero.
 */
static short
wrap_seg_len(const unsigned char *p, short len, short avail,
    Boolean utf8)
{
	short i, w, cw, brk;
	unsigned char c;

	w = 0;
	brk = 0;
	for (i = 0; i < len; i++) {
		c = p[i];
		if (c < 0x80)
			cw = g_cw[c];
		else if (utf8 && (c & 0xC0) == 0x80)
			cw = 0;
		else
			cw = g_cw_hi;
		if (i > 0 && (w + cw > avail || i >= WRAP_MAX_SEG))
			break;
		w += cw;
		if (c == ' ')
			brk = i + 1;
	}
	if (i >= len)
		return len;

	/* p[i] does not fit. A space run hangs off this row. */
	if (p[i] == ' ') {
		while (i < len && i < WRAP_MAX_SEG && p[i] == ' ')
			i++;
		return i;
	}
	if (brk > 0)
		return brk;

	/* One word wider than the window: hard break */
	if (utf8)
		while (i > 1 && (p[i] & 0xC0) == 0x80)
			i--;
	return i;
}

short
wrap_row_len(const char *p, short len, short avail, Boolean utf8)
{
	if (len <= 0)
		return 0;
	return wrap_seg_len((const unsigned char *)p, len, avail, utf8);
}

/* Screen rows taken by source line `line` at the index's width */
static short
wrap_line_rows(GopherState *gs, short line)
{
	const char *p;
	short len, n, s, avail;
	Boolean utf8;

	len = wrap_text_line(gs, line, &p);
	avail = gs->wrap_width;
	/* Fast path: even all-widest glyphs fit */
	if (len <= WRAP_MAX_SEG && (long)len * g_cw_hi <= avail)
		return 1;

	utf8 = gs->wrap_utf8;
	n = 0;
	while (len > 0) {
		s = wrap_seg_len((const unsigned char *)p, len, avail,
		    utf8);
		p += s;
		len -= s;
		n++;
	}
	return n > 0 ? n : 1;
}

/* Make room for `need` wrap_first entries, keeping the heap reserve */
static Boolean
wrap_reserve(GopherState *gs, short need)
{
	short *n, cap;
	long bytes;

	if (gs->wrap_first && gs->wrap_cap >= need)
		return true;
	cap = need + WRAP_GROW;
	if (cap > GOPHER_MAX_TEXT_LINES + 1)
		cap = GOPHER_MAX_TEXT_LINES + 1;
	if (cap < need)
		return false;
	bytes = (long)cap * sizeof(short);
	if (FreeMem() - bytes < GOPHER_HEAP_RESERVE)
		return false;
	n = (short *)NewPtr(bytes);
	if (!n)
		return false;
	if (gs->wrap_first) {
		memcpy(n, gs->wrap_first,
		    (long)(gs->wrap_lines + 1) * sizeof(short));
		DisposePtr((Ptr)gs->wrap_first);
	} else {
		gs->wrap_lines = 0;
		gs->wrap_rows = 0;
		n[0] = 0;
	}
	gs->wrap_first = n;
	gs->wrap_cap = cap;
	return true;
}

void
wrap_extend(GopherState *gs)
{
	short from, total, line, row, n;

	g_wc_row = -1;
	total = gs->text_line_count;
	if (!wrap_reserve(gs, total + 1)) {
		gopher_free_wrap(gs);
		return;
	}

	from = gs->wrap_lines;
	if (from > 0)
		from--;
	if (from == 0)
		gs->wrap_first[0] = 0;
	row = gs->wrap_first[from];

	for (line = from; line < total; line++) {
		n = wrap_line_rows(gs, line);
		if ((long)row + n > WRAP_MAX_ROWS) {
			total = line;   /* rows past the cap stay hidden */
			break;
		}
		gs->wrap_first[line] = row;
		row += n;
	}
	gs->wrap_first[total] = row;
	gs->wrap_lines = total;
	gs->wrap_rows = row;
	gs->wrap_text_len = gs->text_len;
}

short
wrap_line_of_row(GopherState *gs, short row)
{
	short lo, hi, mid;

	lo = 0;
	hi = gs->wrap_lines - 1;
	while (lo < hi) {
		mid = (short)((lo + hi + 1) >> 1);
		if (gs->wrap_first[mid] <= row)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo < 0 ? 0 : lo;
}

short
wrap_row_span(GopherState *gs, short row, const char **start)
{
	const char *p;
	short line, k, off, len, avail;
	Boolean utf8;

	*start = "";
	if (!gs->wrap_first || row < 0 || row >= gs->wrap_rows)
		return 0;

	/* Resume from the cursor when the row is further down the
	 * same line, else find the line and start at its first row */
	if (g_wc_page == gs && g_wc_row >= 0 && row >= g_wc_row &&
	    g_wc_line < gs->wrap_lines &&
	    row < gs->wrap_first[g_wc_line + 1]) {
		line = g_wc_line;
		k = g_wc_row;
		off = g_wc_off;
	} else {
		line = wrap_line_of_row(gs, row);
		k = gs->wrap_first[line];
		off = 0;
	}

	len = wrap_text_line(gs, line, &p);
	avail = gs->wrap_width;
	utf8 = gs->wrap_utf8;
	while (k < row && off < len) {
		off += wrap_seg_len((const unsigned char *)p + off,
		    len - off, avail, utf8);
		k++;
	}

	g_wc_page = gs;
	g_wc_row = row;
	g_wc_line = line;
	g_wc_off = off;

	*start = p + off;
	if (off >= len)
		return 0;
	return wrap_seg_len((const unsigned char *)p + off, len - off,
	    avail, utf8);
}

void
wrap_forget_cursor(void)
{
	g_wc_row = -1;
}
