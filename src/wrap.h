/*
 * wrap.h - Line wrap index for text pages (Options > Wrap Long Lines)
 *
 * A text page wraps into screen rows without copying any text. The
 * page keeps one short per source line, gs->wrap_first[L] = the screen
 * row line L starts on (see GopherState in gopher.h). content.c decides
 * when to wrap and at what width; this module holds the break rule,
 * the index and the row lookup.
 */

#ifndef WRAP_H
#define WRAP_H

#include "gopher.h"

/* Source line `line` of a text page: sets *start, returns its length
 * without the line terminator (0 and "" if out of range). */
short wrap_text_line(GopherState *gs, short line, const char **start);

/* Measure byte widths for a font in the current port (cached; the
 * port's own font is restored). */
void wrap_load_widths(short font_id, short font_size);

/* Widest glyph of the measured font, in pixels */
short wrap_widest(void);

/* Forget the measured widths (after measuring in another port, such
 * as the printer's), so the next wrap_load_widths measures again. */
void wrap_flush_widths(void);

/* Bytes in the wrapped row starting at p (len bytes left in the
 * line) at avail pixels, using the measured widths. >= 1 if len > 0. */
short wrap_row_len(const char *p, short len, short avail, Boolean utf8);

/* Index lines [gs->wrap_lines - 1, text_line_count) at gs->wrap_width.
 * The previously last line is re-wrapped (mid-load it may have been
 * partial). Out of memory frees the index (the page shows unwrapped). */
void wrap_extend(GopherState *gs);

/* Source line holding screen row `row` */
short wrap_line_of_row(GopherState *gs, short row);

/* Screen row `row` of a wrapped page: sets *start, returns its length
 * in bytes (at most 255). Rows keep the spaces they break after, so
 * the rows of one line concatenate back into the line. */
short wrap_row_span(GopherState *gs, short row, const char **start);

/* Drop the row lookup cursor (after the index changes) */
void wrap_forget_cursor(void);

#endif /* WRAP_H */
