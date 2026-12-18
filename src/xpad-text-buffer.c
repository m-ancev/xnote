/*

Copyright (c) 2001-2007 Michael Terry
Copyright (c) 2013-2024 Arthur Borsboom
Copyright (c) 2019 Siergiej Riaguzow

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA

*/

#include "../config.h"

#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>

#include "xpad-text-buffer.h"
#include "xpad-pad.h"

struct XpadTextBufferPrivate
{
	XpadPad *pad;
	GQueue undo, redo;
	gboolean rich, frozen, in_action, recorded;
};

G_DEFINE_TYPE_WITH_PRIVATE (XpadTextBuffer, xpad_text_buffer, GTK_SOURCE_TYPE_BUFFER)

/* Unicode chars in the Private Use Area used by the serialization format.
 *
 * TAG_CHAR (U+E000) is the field delimiter: the parser splits on it with
 * g_strsplit, so TAG_CHAR must NEVER appear in an encoded text segment.
 *
 * ESC_CHAR (U+E001) is the escape introducer; ESC_PLACEHOLDER (U+E002)
 * stands for the escaped TAG_CHAR.  Escape rules:
 *
 *   encode TAG_CHAR → ESC_CHAR ESC_PLACEHOLDER   (U+E001 U+E002)
 *   encode ESC_CHAR → ESC_CHAR ESC_CHAR           (U+E001 U+E001)
 *
 * Decode is the reverse:
 *   ESC_CHAR ESC_PLACEHOLDER → TAG_CHAR
 *   ESC_CHAR ESC_CHAR        → ESC_CHAR
 *
 * The encoded form never contains a bare TAG_CHAR (U+E000), so g_strsplit
 * on TAG_CHAR continues to work correctly.
 *
 * Backward compatibility: existing notes contain neither ESC_CHAR nor
 * ESC_PLACEHOLDER (both are newly assigned here), so unescaping them is a
 * no-op — the parser is unchanged for all pre-existing files.
 */
static gunichar TAG_CHAR         = 0xe000;
static gunichar ESC_CHAR         = 0xe001;
static gunichar ESC_PLACEHOLDER  = 0xe002;  /* stands for escaped TAG_CHAR */

/* Encode a plain-text segment (not a tag name) for on-disk storage.
 * TAG_CHAR and ESC_CHAR in user text are escaped so the format is unambiguous
 * and g_strsplit on TAG_CHAR still yields correct token boundaries.
 *
 * Non-static so the test suite can call it directly without linking the full app. */
gchar *
xpad_text_buffer_escape_segment (const gchar *text)
{
	GString *out = g_string_sized_new (strlen (text) + 8);
	const gchar *p = text;
	gchar esc_utf8[7]  = {0};
	gchar ph_utf8[7]   = {0};
	gchar esc2_utf8[14]  = {0};   /* ESC+ESC */
	gchar esc_ph_utf8[14] = {0};  /* ESC+PLACEHOLDER */

	g_unichar_to_utf8 (ESC_CHAR,        esc_utf8);
	g_unichar_to_utf8 (ESC_PLACEHOLDER, ph_utf8);

	/* Build the two two-char escape sequences. */
	memcpy (esc2_utf8,    esc_utf8, strlen (esc_utf8));
	memcpy (esc2_utf8   + strlen (esc_utf8), esc_utf8, strlen (esc_utf8));

	memcpy (esc_ph_utf8,  esc_utf8, strlen (esc_utf8));
	memcpy (esc_ph_utf8  + strlen (esc_utf8), ph_utf8, strlen (ph_utf8));

	while (*p)
	{
		gunichar ch = g_utf8_get_char (p);
		if (ch == ESC_CHAR)
			g_string_append (out, esc2_utf8);
		else if (ch == TAG_CHAR)
			g_string_append (out, esc_ph_utf8);
		else
		{
			const gchar *next = g_utf8_next_char (p);
			g_string_append_len (out, p, next - p);
		}
		p = g_utf8_next_char (p);
	}
	return g_string_free (out, FALSE);
}

/* Decode a plain-text segment read from disk, reversing xpad_text_buffer_escape_segment.
 * Non-static so the test suite can call it directly without linking the full app. */
gchar *
xpad_text_buffer_unescape_segment (const gchar *text)
{
	GString *out = g_string_sized_new (strlen (text));
	const gchar *p = text;

	while (*p)
	{
		gunichar ch = g_utf8_get_char (p);
		if (ch == ESC_CHAR)
		{
			const gchar *next = g_utf8_next_char (p);
			if (*next)
			{
				gunichar ch2 = g_utf8_get_char (next);
				gchar buf[7] = {0};
				/* Only ESC+ESC and ESC+PLACEHOLDER are real escapes; consume both. */
				if (ch2 == ESC_CHAR || ch2 == ESC_PLACEHOLDER)
				{
					g_unichar_to_utf8 (ch2 == ESC_CHAR ? ESC_CHAR : TAG_CHAR, buf);
					g_string_append (out, buf);
					p = g_utf8_next_char (next);   /* consume ESC + second char */
					continue;
				}
				/* Unknown/legacy sequence (e.g. a pre-existing literal ESC_CHAR):
				   keep the literal ESC_CHAR and reprocess the following char, so
				   nothing is dropped. Advance only past the ESC_CHAR. */
				g_unichar_to_utf8 (ESC_CHAR, buf);
				g_string_append (out, buf);
				p = next;
				continue;
			}
			/* Trailing lone ESC_CHAR — pass through as-is (defensive). */
		}
		{
			const gchar *next = g_utf8_next_char (p);
			g_string_append_len (out, p, next - p);
			p = next;
		}
	}
	return g_string_free (out, FALSE);
}

static GtkTextTagTable *create_tag_table (void);

enum
{
	PROP_0,
	PROP_PAD,
	LAST_PROP
};

static void xpad_text_buffer_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec);
static void xpad_text_buffer_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec);
static void xpad_text_buffer_dispose (GObject *object);
static void xpad_text_buffer_finalize (GObject *object);

XpadTextBuffer *
xpad_text_buffer_new (XpadPad *pad)
{
	return g_object_new (XPAD_TYPE_TEXT_BUFFER, "tag_table", create_tag_table(), "pad", pad, NULL);
}

static void
xpad_text_buffer_class_init (XpadTextBufferClass *klass)
{
	GObjectClass *gobject_class = G_OBJECT_CLASS (klass);

	gobject_class->dispose = xpad_text_buffer_dispose;
	gobject_class->finalize = xpad_text_buffer_finalize;
	gobject_class->set_property = xpad_text_buffer_set_property;
	gobject_class->get_property = xpad_text_buffer_get_property;

	g_object_class_install_property (gobject_class,
					 PROP_PAD,
					 g_param_spec_pointer ("pad",
							       "Pad",
							       "Pad connected to this buffer",
							       G_PARAM_READWRITE));
}

/* GTK undo stores U+FFFC instead of a paintable. Keep rich ranges for
 * image notes. Copies share immutable paintables and the tag table. */
static GtkTextBuffer *
snapshot (GtkTextBuffer *src)
{
	GtkTextBuffer *dst = gtk_text_buffer_new (gtk_text_buffer_get_tag_table (src));
	gtk_text_buffer_set_enable_undo (dst, FALSE);
	GtkTextIter a, b, pos;
	gtk_text_buffer_get_bounds (src, &a, &b);
	gtk_text_buffer_get_start_iter (dst, &pos);
	gtk_text_buffer_insert_range (dst, &pos, &a, &b);
	gtk_text_buffer_get_iter_at_mark (src, &pos, gtk_text_buffer_get_insert (src));
	gtk_text_buffer_get_iter_at_offset (dst, &a, gtk_text_iter_get_offset (&pos));
	gtk_text_buffer_place_cursor (dst, &a);
	return dst;
}

static void
checkpoint (XpadTextBuffer *buffer)
{
	XpadTextBufferPrivate *p = buffer->priv;
	if (!p->rich || p->frozen || p->recorded)
		return;
	g_queue_clear_full (&p->redo, g_object_unref);
	g_queue_push_head (&p->undo, snapshot (GTK_TEXT_BUFFER (buffer)));
	if (p->undo.length > 32)
		g_object_unref (g_queue_pop_tail (&p->undo));
	p->recorded = p->in_action;
}

static void begin_edit (XpadTextBuffer *b) { b->priv->in_action = TRUE; }
static void end_edit (XpadTextBuffer *b) { b->priv->in_action = b->priv->recorded = FALSE; }
static void before_image (XpadTextBuffer *b)
{
	b->priv->rich = TRUE;
	checkpoint (b);
}

static void
replay (XpadTextBuffer *buffer, gboolean undo)
{
	XpadTextBufferPrivate *p = buffer->priv;
	GtkTextBuffer *b = GTK_TEXT_BUFFER (buffer);
	GtkTextBuffer *saved = g_queue_pop_head (undo ? &p->undo : &p->redo);
	if (!saved)
		return;
	g_queue_push_head (undo ? &p->redo : &p->undo, snapshot (b));
	p->frozen = TRUE;
	GtkTextIter a, z, pos;
	gtk_text_buffer_get_bounds (b, &a, &z);
	gtk_text_buffer_delete (b, &a, &z);
	gtk_text_buffer_get_start_iter (b, &pos);
	gtk_text_buffer_get_bounds (saved, &a, &z);
	gtk_text_buffer_insert_range (b, &pos, &a, &z);
	gtk_text_buffer_get_iter_at_mark (saved, &a, gtk_text_buffer_get_insert (saved));
	gtk_text_buffer_get_iter_at_offset (b, &pos, gtk_text_iter_get_offset (&a));
	gtk_text_buffer_place_cursor (b, &pos);
	p->frozen = FALSE;
	g_object_unref (saved);
}

static void
xpad_text_buffer_init (XpadTextBuffer *buffer)
{
	buffer->priv = xpad_text_buffer_get_instance_private (buffer);
	g_signal_connect (buffer, "begin-user-action", G_CALLBACK (begin_edit), NULL);
	g_signal_connect (buffer, "end-user-action", G_CALLBACK (end_edit), NULL);
	g_signal_connect (buffer, "insert-paintable", G_CALLBACK (before_image), NULL);
	g_signal_connect (buffer, "insert-text", G_CALLBACK (checkpoint), NULL);
	g_signal_connect (buffer, "delete-range", G_CALLBACK (checkpoint), NULL);
}

static void
xpad_text_buffer_dispose (GObject *object)
{
	XpadTextBuffer *buffer = XPAD_TEXT_BUFFER (object);

	buffer->priv->frozen = TRUE;
	g_queue_clear_full (&buffer->priv->undo, g_object_unref);
	g_queue_clear_full (&buffer->priv->redo, g_object_unref);
	buffer->priv->pad = NULL;  /* non-owning back-reference; nothing to unref */

	G_OBJECT_CLASS (xpad_text_buffer_parent_class)->dispose (object);
}

static void
xpad_text_buffer_finalize (GObject *object)
{
	G_OBJECT_CLASS (xpad_text_buffer_parent_class)->finalize (object);
}

static void
xpad_text_buffer_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
	XpadTextBuffer *buffer = XPAD_TEXT_BUFFER (object);

	switch (prop_id)
	{
	case PROP_PAD:
		/* Non-owning: this buffer lives inside the pad's text view, which the pad
		   owns and outlives. The old ref here was a finalize-blocking cycle and
		   was never even released (dispose did not clear it). */
		buffer->priv->pad = g_value_get_pointer (value);
		break;

	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
		break;
	}
}

static void
xpad_text_buffer_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
	XpadTextBuffer *buffer = XPAD_TEXT_BUFFER (object);

	switch (prop_id)
	{
	case PROP_PAD:
		g_value_set_pointer (value, buffer->priv->pad);
		break;

	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
		break;
	}
}

/* One PNG per inline object, embedded in the existing tag stream. */
#define IMAGE_PREFIX "xnote-png:"
typedef struct { GObject parent; GdkTexture *texture; gchar *png; int width; } NoteImage;
typedef GObjectClass NoteImageClass;
static void image_iface (GdkPaintableInterface *iface);
G_DEFINE_TYPE_WITH_CODE (NoteImage, note_image, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE (GDK_TYPE_PAINTABLE, image_iface))
static void image_free (GObject *object)
{
	NoteImage *im = (NoteImage *) object;
	g_clear_object (&im->texture);
	g_free (im->png);
	G_OBJECT_CLASS (note_image_parent_class)->finalize (object);
}
static void note_image_class_init (NoteImageClass *klass) { klass->finalize = image_free; }
static void note_image_init (NoteImage *im) { im->width = 180; }
static int image_width (GdkPaintable *p) { return ((NoteImage *) p)->width; }
static int image_height (GdkPaintable *p)
{
	NoteImage *im = (NoteImage *) p;
	if (!im->texture) return 24;
	return MAX (1, (int) ((double) im->width * gdk_texture_get_height (im->texture)
		/ gdk_texture_get_width (im->texture) + 0.5));
}
static void image_snapshot (GdkPaintable *p, GdkSnapshot *s, double w, double h)
{
	if (!((NoteImage *) p)->texture) {
		GdkRGBA red = {0.8, 0.15, 0.1, 1};
		gtk_snapshot_append_color (GTK_SNAPSHOT (s), &red, &GRAPHENE_RECT_INIT (0, 0, w, h));
		return;
	}
	gdk_paintable_snapshot (GDK_PAINTABLE (((NoteImage *) p)->texture), s, w, h);
}
static void image_iface (GdkPaintableInterface *iface)
{
	iface->snapshot = image_snapshot;
	iface->get_intrinsic_width = image_width;
	iface->get_intrinsic_height = image_height;
}
static void image_resize (GtkWindow *window, GParamSpec *spec, NoteImage *im)
{
	int w, h;
	(void) spec;
	gtk_window_get_default_size (window, &w, &h);
	int width = MIN (gdk_texture_get_width (im->texture), MAX (32, w - 42));
	if (width != im->width) {
		im->width = width;
		gdk_paintable_invalidate_size (GDK_PAINTABLE (im));
	}
}
static void insert_image (XpadTextBuffer *buffer, GtkTextIter *iter, GdkTexture *texture, const gchar *png)
{
	NoteImage *im = g_object_new (note_image_get_type (), NULL);
	im->texture = g_object_ref (texture);
	im->png = g_strdup (png);
	if (buffer->priv->pad) {
		GtkWindow *window = GTK_WINDOW (buffer->priv->pad);
		image_resize (window, NULL, im);
		g_signal_connect_object (window, "notify::default-width", G_CALLBACK (image_resize), im, 0);
	}
	gtk_text_buffer_insert_paintable (GTK_TEXT_BUFFER (buffer), iter, GDK_PAINTABLE (im));
	g_object_unref (im);
}
/* For ordinary screenshots a lossless RGB PNG can be smaller than RGBA.
 * Keep the original encoder for transparency, HDR and very large images. */
static GBytes *
encode_picture (GdkTexture *texture)
{
	GBytes *bytes = gdk_texture_save_to_png_bytes (texture);
	int w = gdk_texture_get_width (texture), h = gdk_texture_get_height (texture);
	if ((gint64) w * h > 4000000 || gdk_texture_get_format (texture) > GDK_MEMORY_B8G8R8)
		return bytes;
#if GTK_CHECK_VERSION(4,16,0)
	if (!gdk_color_state_equal (gdk_texture_get_color_state (texture), gdk_color_state_get_srgb ()))
		return bytes;
#endif
	GdkPixbuf *pix = gdk_pixbuf_get_from_texture (texture);
	if (!pix) return bytes;
	GdkPixbuf *rgb = gdk_pixbuf_new (GDK_COLORSPACE_RGB, FALSE, 8, w, h);
	gboolean opaque = TRUE;
	for (int y = 0; y < h && opaque; y++) {
		const guchar *src = gdk_pixbuf_read_pixels (pix) + y * gdk_pixbuf_get_rowstride (pix);
		guchar *dst = gdk_pixbuf_get_pixels (rgb) + y * gdk_pixbuf_get_rowstride (rgb);
		for (int x = 0; x < w; x++, src += gdk_pixbuf_get_n_channels (pix)) {
			if (gdk_pixbuf_get_has_alpha (pix) && src[3] != 255) { opaque = FALSE; break; }
			memcpy (dst + x * 3, src, 3);
		}
	}
	gchar *data = NULL;
	gsize size = 0;
	if (opaque && gdk_pixbuf_save_to_buffer (rgb, &data, &size, "png", NULL, "compression", "7", NULL)
	    && size < g_bytes_get_size (bytes)) {
		g_bytes_unref (bytes);
		bytes = g_bytes_new_take (data, size);
	} else g_free (data);
	g_object_unref (rgb);
	g_object_unref (pix);
	return bytes;
}

static void
put_picture (GtkTextView *view, GdkTexture *texture, GtkTextIter *drop)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer (view);
	GBytes *bytes = encode_picture (texture);
	gchar *png = g_base64_encode (g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes));
	GtkTextIter iter;
	XPAD_TEXT_BUFFER (b)->priv->rich = TRUE;
	gtk_text_buffer_begin_user_action (b);
	if (drop)
		gtk_text_buffer_place_cursor (b, drop);
	else
		gtk_text_buffer_delete_selection (b, TRUE, TRUE);
	gtk_text_buffer_get_iter_at_mark (b, &iter, gtk_text_buffer_get_insert (b));
	insert_image (XPAD_TEXT_BUFFER (b), &iter, texture, png);
	gtk_text_buffer_end_user_action (b);
	gtk_text_view_scroll_mark_onscreen (view, gtk_text_buffer_get_insert (b));
	g_free (png);
	g_bytes_unref (bytes);
}

static void pasted_image (GObject *source, GAsyncResult *res, gpointer data)
{
	GtkTextView *view = data;
	GdkTexture *texture = gdk_clipboard_read_texture_finish (GDK_CLIPBOARD (source), res, NULL);
	if (texture && gtk_widget_get_root (GTK_WIDGET (view)) && gtk_text_view_get_editable (view))
		put_picture (view, texture, NULL);
	g_clear_object (&texture);
	g_object_unref (view);
}

static void
at_point (GtkTextView *view, double x, double y, GtkTextIter *iter)
{
	int bx, by;
	gtk_text_view_window_to_buffer_coords (view, GTK_TEXT_WINDOW_WIDGET, x, y, &bx, &by);
	gtk_text_view_get_iter_at_position (view, iter, NULL, bx, by);
}

gboolean
xpad_image_drop (GtkDropTarget *target, const GValue *value, double x, double y, GtkTextView *view)
{
	(void) target;
	if (!gtk_text_view_get_editable (view)) return FALSE;
	GFile *file = g_value_get_object (value);
	if (!file || !g_file_is_native (file)) return FALSE;
	GdkTexture *texture = gdk_texture_new_from_file (file, NULL);
	if (!texture) return FALSE;
	GtkTextIter iter;
	at_point (view, x, y, &iter);
	put_picture (view, texture, &iter);
	g_object_unref (texture);
	return TRUE;
}

static gboolean
preview_key (GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, GtkWindow *win)
{
	(void) keys; (void) code; (void) state;
	if (key != GDK_KEY_Escape) return FALSE;
	gtk_window_destroy (win);
	return TRUE;
}

static void
preview_image (GtkGestureClick *click, int count, double x, double y, GtkTextView *view)
{
	if (count != 2) return;
	GtkTextIter iter;
	at_point (view, x, y, &iter);
	GdkPaintable *p = gtk_text_iter_get_paintable (&iter);
	if (!p || !G_TYPE_CHECK_INSTANCE_TYPE (p, note_image_get_type ())) return;
	GdkTexture *tex = ((NoteImage *) p)->texture;
	if (!tex) return;
	gtk_gesture_set_state (GTK_GESTURE (click), GTK_EVENT_SEQUENCE_CLAIMED);
	GtkWindow *win = GTK_WINDOW (gtk_window_new ());
	gtk_window_set_transient_for (win, GTK_WINDOW (gtk_widget_get_root (GTK_WIDGET (view))));
	gtk_window_set_destroy_with_parent (win, TRUE);
	gtk_window_set_title (win, "Image");
	gtk_window_set_default_size (win, MIN (960, gdk_texture_get_width (tex)), MIN (720, gdk_texture_get_height (tex)));
	GtkWidget *scroll = gtk_scrolled_window_new ();
	GtkWidget *pic = gtk_picture_new_for_paintable (GDK_PAINTABLE (tex));
	gtk_picture_set_can_shrink (GTK_PICTURE (pic), FALSE);
	gtk_widget_set_halign (pic, GTK_ALIGN_CENTER);
	gtk_widget_set_valign (pic, GTK_ALIGN_CENTER);
	gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), pic);
	gtk_window_set_child (win, scroll);
	GtkEventController *keys = gtk_event_controller_key_new ();
	g_signal_connect (keys, "key-pressed", G_CALLBACK (preview_key), win);
	gtk_widget_add_controller (GTK_WIDGET (win), keys);
	gtk_window_present (win);
}

static void
plain_ready (GObject *clip, GAsyncResult *result, gpointer data)
{
	GtkTextView *view = data;
	gchar *text = gdk_clipboard_read_text_finish (GDK_CLIPBOARD (clip), result, NULL);
	if (text && *text && g_utf8_validate (text, -1, NULL) && gtk_widget_get_root (GTK_WIDGET (view)) && gtk_text_view_get_editable (view)) {
		GtkTextBuffer *b = gtk_text_view_get_buffer (view);
		gtk_text_buffer_begin_user_action (b);
		gtk_text_buffer_delete_selection (b, TRUE, TRUE);
		gtk_text_buffer_insert_at_cursor (b, text, -1);
		gtk_text_buffer_end_user_action (b);
	}
	g_free (text);
	g_object_unref (view);
}

static gboolean
editor_key (GtkEventControllerKey *keys, guint key, guint code, GdkModifierType state, GtkTextView *view)
{
	(void) keys; (void) code;
	state &= gtk_accelerator_get_default_mod_mask ();
	key = gdk_keyval_to_lower (key);
	XpadTextBuffer *b = XPAD_TEXT_BUFFER (gtk_text_view_get_buffer (view));
	if (!gtk_text_view_get_editable (view)) return FALSE;
	if (state == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_v) {
		GdkClipboard *clip = gtk_widget_get_clipboard (GTK_WIDGET (view));
		GdkContentFormats *formats = gdk_clipboard_get_formats (clip);
		if (gdk_content_formats_contain_mime_type (formats, "image/png") ||
		    gdk_content_formats_contain_gtype (formats, GDK_TYPE_TEXTURE))
			return TRUE;
		gdk_clipboard_read_text_async (clip, NULL,
		                               plain_ready, g_object_ref (view));
		return TRUE;
	}
	if (!b->priv->rich) return FALSE;
	if (state == GDK_CONTROL_MASK && key == GDK_KEY_z)
		xpad_text_buffer_undo (b);
	else if ((state == GDK_CONTROL_MASK && key == GDK_KEY_y) ||
	         (state == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_z))
		xpad_text_buffer_redo (b);
	else return FALSE;
	return TRUE;
}

void
xpad_install_editor_actions (GtkWidget *view)
{
	GtkDropTarget *target = gtk_drop_target_new (G_TYPE_FILE, GDK_ACTION_COPY);
	gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (target), GTK_PHASE_CAPTURE);
	g_signal_connect (target, "drop", G_CALLBACK (xpad_image_drop), view);
	gtk_widget_add_controller (view, GTK_EVENT_CONTROLLER (target));
	GtkGesture *click = gtk_gesture_click_new ();
	gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), GDK_BUTTON_PRIMARY);
	gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (click), GTK_PHASE_CAPTURE);
	g_signal_connect (click, "pressed", G_CALLBACK (preview_image), view);
	gtk_widget_add_controller (view, GTK_EVENT_CONTROLLER (click));
	GtkEventController *keys = gtk_event_controller_key_new ();
	gtk_event_controller_set_propagation_phase (keys, GTK_PHASE_CAPTURE);
	g_signal_connect (keys, "key-pressed", G_CALLBACK (editor_key), view);
	gtk_widget_add_controller (view, keys);
}
void xpad_image_paste (GtkTextView *view, gpointer unused)
{
	(void) unused;
	GdkClipboard *clip = gtk_widget_get_clipboard (GTK_WIDGET (view));
	GdkContentFormats *formats = gdk_clipboard_get_formats (clip);
	if (!gdk_content_formats_contain_gtype (formats, GDK_TYPE_TEXTURE) &&
	    !gdk_content_formats_contain_mime_type (formats, "image/png")) return;
	g_signal_stop_emission_by_name (view, "paste-clipboard");
	if (gtk_text_view_get_editable (view))
		gdk_clipboard_read_texture_async (clip, NULL, pasted_image, g_object_ref (view));
}

void
xpad_text_buffer_set_text_with_tags (XpadTextBuffer *buffer, const gchar *text)
{
	GtkTextIter start, end;
	GList *tags = NULL;
	gchar **tokens;
	gint count;
	gchar tag_char_utf8[7] = {0};

	if (!text)
		return;

	GtkSourceBuffer *buffer_tb = GTK_SOURCE_BUFFER (buffer);

	gtk_text_buffer_begin_user_action (GTK_TEXT_BUFFER (buffer_tb));

	gtk_text_buffer_get_bounds (GTK_TEXT_BUFFER (buffer_tb), &start, &end);
	gtk_text_buffer_delete (GTK_TEXT_BUFFER (buffer_tb), &start, &end);
	gtk_text_buffer_get_bounds (GTK_TEXT_BUFFER (buffer_tb), &start, &end);

	g_unichar_to_utf8 (TAG_CHAR, tag_char_utf8);

	tokens = g_strsplit (text, tag_char_utf8, 0);

	for (count = 0; tokens[count]; count++)
	{
		if (count % 2 == 0)
		{
			gint offset;
			GList *j;
			gchar *segment;

			offset = gtk_text_iter_get_offset (&end);
			/* Unescape: ESC+TAG → TAG, ESC+ESC → ESC in user text. */
			segment = xpad_text_buffer_unescape_segment (tokens[count]);
			gtk_text_buffer_insert (GTK_TEXT_BUFFER (buffer_tb), &end, segment, -1);
			g_free (segment);
			gtk_text_buffer_get_iter_at_offset (GTK_TEXT_BUFFER (buffer_tb), &start, offset);

			for (j = tags; j; j = j->next)
			{
				gtk_text_buffer_apply_tag_by_name (GTK_TEXT_BUFFER (buffer_tb), j->data, &start, &end);
			}
		}
		else
		{
			if (g_str_has_prefix (tokens[count], IMAGE_PREFIX)) {
				const gchar *png = tokens[count] + strlen (IMAGE_PREFIX);
				gsize len;
				guchar *raw = g_base64_decode (png, &len);
				GBytes *bytes = g_bytes_new_take (raw, len);
				GdkTexture *texture = gdk_texture_new_from_bytes (bytes, NULL);
				if (texture) {
					insert_image (buffer, &end, texture, png);
					g_object_unref (texture);
				} else {
					/* Keep the original payload attached to the error tile. */
					NoteImage *im = g_object_new (note_image_get_type (), NULL);
					im->png = g_strdup (png);
					im->width = 24;
					gtk_text_buffer_insert_paintable (GTK_TEXT_BUFFER (buffer), &end, GDK_PAINTABLE (im));
					g_object_unref (im);
				}
				g_bytes_unref (bytes);
			}
			else if (tokens[count][0] != '/')
			{
				tags = g_list_prepend (tags, tokens[count]);
			}
			else
			{
				GList *element = g_list_find_custom (tags, &(tokens[count][1]), (GCompareFunc) g_ascii_strcasecmp);

				if (element)
				{
					tags = g_list_delete_link (tags, element);
				}
			}
		}
	}

	gtk_text_buffer_end_user_action (GTK_TEXT_BUFFER (buffer_tb));

	g_strfreev (tokens);
}


gchar *
xpad_text_buffer_get_text_with_tags (XpadTextBuffer *buffer)
{
	GtkTextIter start, prev;
	GSList *tags = NULL, *i;
	gchar tag_char_utf8[7] = {0};
	GString *text = g_string_new (NULL);
	gchar *tmp;
	gboolean done = FALSE;
	GtkSourceBuffer *buffer_tb = GTK_SOURCE_BUFFER (buffer);

	gtk_text_buffer_get_start_iter (GTK_TEXT_BUFFER (buffer_tb), &start);

	g_unichar_to_utf8 (TAG_CHAR, tag_char_utf8);

	prev = start;

	while (!done)
	{
		tmp = gtk_text_buffer_get_text (GTK_TEXT_BUFFER (buffer_tb), &prev, &start, TRUE);

		{
			/* Escape TAG_CHAR and ESC_CHAR in user text so they survive
			 * the tag-delimited format without corrupting the structure. */
			gchar *escaped = xpad_text_buffer_escape_segment (tmp);
			g_string_append (text, escaped);
			g_free (escaped);
		}

		g_free (tmp);

		tags = gtk_text_iter_get_toggled_tags (&start, TRUE);
		for (i = tags; i; i = i->next)
		{
			gchar *name;
			g_object_get (G_OBJECT (i->data), "name", &name, NULL);

			if (name) {

				g_string_append_printf (text, "%s%s%s", tag_char_utf8, name, tag_char_utf8);

			}

			g_free (name);
		}
		g_slist_free (tags);

		tags = gtk_text_iter_get_toggled_tags (&start, FALSE);
		for (i = tags; i; i = i->next)
		{
			gchar *name;
			g_object_get (G_OBJECT (i->data), "name", &name, NULL);

			if (name) {

				g_string_append_printf (text, "%s/%s%s", tag_char_utf8, name, tag_char_utf8);

			}

			g_free (name);
		}
		g_slist_free (tags);

		if (gtk_text_iter_is_end (&start))
			done = TRUE;
		prev = start;
		if (!done && gtk_text_iter_get_paintable (&start)) {
			GdkPaintable *obj = gtk_text_iter_get_paintable (&start);
			if (G_TYPE_CHECK_INSTANCE_TYPE (obj, note_image_get_type ())) {

				g_string_append (text, tag_char_utf8);
				g_string_append (text, IMAGE_PREFIX);
				g_string_append (text, ((NoteImage *) obj)->png);
				g_string_append (text, tag_char_utf8);

			}
			gtk_text_iter_forward_char (&start);
			prev = start;
		} else if (!done) {
			GtkTextIter limit = start;
			gtk_text_iter_forward_to_tag_toggle (&limit, NULL);
			while (gtk_text_iter_compare (&start, &limit) < 0 &&
			       !gtk_text_iter_get_paintable (&start))
				gtk_text_iter_forward_char (&start);
		}
	}

	return g_string_free (text, FALSE);
}

void
xpad_text_buffer_insert_text (XpadTextBuffer *buffer, gint pos, const gchar *text, gint len)
{
	GtkSourceBuffer *parent = (GtkSourceBuffer*) buffer;
	GtkTextIter iter;
	gtk_text_buffer_get_iter_at_offset (GTK_TEXT_BUFFER (parent), &iter, pos);
	gtk_text_buffer_insert (GTK_TEXT_BUFFER (parent), &iter, text, len);
	gtk_text_buffer_place_cursor (GTK_TEXT_BUFFER (parent), &iter);
}

void
xpad_text_buffer_delete_range (XpadTextBuffer *buffer, gint start, gint end)
{
	GtkSourceBuffer *parent = (GtkSourceBuffer*) buffer;

	GtkTextIter start_iter;
	GtkTextIter end_iter;

	gtk_text_buffer_get_iter_at_offset (GTK_TEXT_BUFFER (parent), &start_iter, start);

	if (end < 0)
		gtk_text_buffer_get_end_iter (GTK_TEXT_BUFFER (parent), &end_iter);
	else
		gtk_text_buffer_get_iter_at_offset (GTK_TEXT_BUFFER (parent), &end_iter, end);

	gtk_text_buffer_place_cursor (GTK_TEXT_BUFFER (parent), &start_iter);
	gtk_text_buffer_delete (GTK_TEXT_BUFFER (parent), &start_iter, &end_iter);
}

void
xpad_text_buffer_toggle_tag (XpadTextBuffer *buffer, const gchar *name)
{
	GtkTextTagTable *table;
	GtkTextTag *tag;
	GtkTextIter start, end, i;
	gboolean all_tagged;
	GtkSourceBuffer *buffer_tb = GTK_SOURCE_BUFFER (buffer);

	table = gtk_text_buffer_get_tag_table (GTK_TEXT_BUFFER (buffer_tb));
	tag = gtk_text_tag_table_lookup (table, name);
	gtk_text_buffer_get_selection_bounds (GTK_TEXT_BUFFER (buffer_tb), &start, &end);

	if (!tag)
	{
		g_printerr ("Tag not found in table %p\n", (void *) table);
		return;
	}

	for (all_tagged = TRUE, i = start; !gtk_text_iter_equal (&i, &end); gtk_text_iter_forward_char (&i))
	{
		if (!gtk_text_iter_has_tag (&i, tag))
		{
			all_tagged = FALSE;
			break;
		}
	}

	if (all_tagged)
	{
		gtk_text_buffer_remove_tag (GTK_TEXT_BUFFER (buffer_tb), tag, &start, &end);
	}
	else
	{
		gtk_text_buffer_apply_tag (GTK_TEXT_BUFFER (buffer_tb), tag, &start, &end);
	}
}

static GtkTextTagTable *
create_tag_table (void)
{
	GtkTextTagTable *table;
	GtkTextTag *tag;

	table = gtk_text_tag_table_new ();

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "bold", "weight", PANGO_WEIGHT_BOLD, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "italic", "style", PANGO_STYLE_ITALIC, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "strikethrough", "strikethrough", TRUE, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "underline", "underline", PANGO_UNDERLINE_SINGLE, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "small-xx", "scale", PANGO_SCALE_XX_SMALL, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "small-x", "scale", PANGO_SCALE_X_SMALL, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "small", "scale", PANGO_SCALE_SMALL, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "medium", "scale", PANGO_SCALE_MEDIUM, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "large", "scale", PANGO_SCALE_LARGE, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "large-x", "scale", PANGO_SCALE_X_LARGE, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	tag = GTK_TEXT_TAG (g_object_new (GTK_TYPE_TEXT_TAG, "name", "large-xx", "scale", PANGO_SCALE_XX_LARGE, NULL));
	gtk_text_tag_table_add (table, tag);
	g_clear_object (&tag);

	return table;
}

/* GtkSourceView 5 dropped its own undo manager; undo/redo is now provided by
   GtkTextBuffer's built-in undo stack (GTK 4). */

gboolean
xpad_text_buffer_undo_available (XpadTextBuffer *buffer)
{
	if (buffer->priv->rich) return buffer->priv->undo.length > 0;
	return gtk_text_buffer_get_can_undo (GTK_TEXT_BUFFER (buffer));
}

gboolean
xpad_text_buffer_redo_available (XpadTextBuffer *buffer)
{
	if (buffer->priv->rich) return buffer->priv->redo.length > 0;
	return gtk_text_buffer_get_can_redo (GTK_TEXT_BUFFER (buffer));
}

void
xpad_text_buffer_undo (XpadTextBuffer *buffer)
{
	GtkTextBuffer *parent = GTK_TEXT_BUFFER (buffer);
	if (buffer->priv->rich) { replay (buffer, TRUE); return; }
	if (gtk_text_buffer_get_can_undo (parent))
	{
		gtk_text_buffer_undo (parent);
	}
}

void
xpad_text_buffer_redo (XpadTextBuffer *buffer)
{
	GtkTextBuffer *parent = GTK_TEXT_BUFFER (buffer);
	if (buffer->priv->rich) { replay (buffer, FALSE); return; }
	if (gtk_text_buffer_get_can_redo (parent))
	{
		gtk_text_buffer_redo (parent);
	}
}

void
xpad_text_buffer_freeze_undo (XpadTextBuffer *buffer)
{
	buffer->priv->frozen = TRUE;
	g_queue_clear_full (&buffer->priv->undo, g_object_unref);
	g_queue_clear_full (&buffer->priv->redo, g_object_unref);
	gtk_text_buffer_begin_irreversible_action (GTK_TEXT_BUFFER (buffer));
}

void
xpad_text_buffer_thaw_undo (XpadTextBuffer *buffer)
{
	gtk_text_buffer_end_irreversible_action (GTK_TEXT_BUFFER (buffer));
	buffer->priv->frozen = FALSE;
}

XpadPad *
xpad_text_buffer_get_pad (XpadTextBuffer *buffer)
{
	if (buffer == NULL)
		return NULL;

	XpadPad *pad = NULL;
	g_object_get (G_OBJECT (buffer), "pad", &pad, NULL);
	return pad;
}

void
xpad_text_buffer_set_pad (XpadTextBuffer *buffer, XpadPad *pad)
{
	g_return_if_fail (buffer);

	g_object_set (G_OBJECT (buffer), "pad", pad, NULL);
}
