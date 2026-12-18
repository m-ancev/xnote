/* Run with a private display. Generate a local file, exercise the actual
 * drop callback, then verify the serialized picture against its source. */
#include "../src/xpad-text-buffer.h"
#include <glib/gstdio.h>

int main (void)
{
	gtk_init ();
	const int width = 1024, height = 768;
	GdkPixbuf *pix = gdk_pixbuf_new (GDK_COLORSPACE_RGB, TRUE, 8, width, height);
	gdk_pixbuf_fill (pix, 0x1166ccff);
	g_autofree gchar *dir = g_dir_make_tmp ("image-test-XXXXXX", NULL);
	g_autofree gchar *path = g_build_filename (dir, "sample.png", NULL);
	g_assert_true (gdk_pixbuf_save (pix, path, "png", NULL, NULL));
	g_autoptr (GFile) file = g_file_new_for_path (path);
	GValue value = G_VALUE_INIT;
	g_value_init (&value, G_TYPE_FILE);
	g_value_set_object (&value, file);
	XpadTextBuffer *buffer = xpad_text_buffer_new (NULL);
	GtkWidget *view = gtk_text_view_new_with_buffer (GTK_TEXT_BUFFER (buffer));
	g_object_ref_sink (view);
	g_assert_true (xpad_image_drop (NULL, &value, 0, 0, GTK_TEXT_VIEW (view)));
	g_autofree gchar *saved = xpad_text_buffer_get_text_with_tags (buffer);
	gchar *start = strstr (saved, "xnote-png:");
	g_assert_nonnull (start);
	gsize length;
	g_autofree guchar *png = g_base64_decode (start + strlen ("xnote-png:"), &length);
	g_autoptr (GBytes) bytes = g_bytes_new (png, length);
	g_autoptr (GdkTexture) tex = gdk_texture_new_from_bytes (bytes, NULL);
	g_assert_nonnull (tex);
	g_autoptr (GdkTexture) original = gdk_texture_new_from_file (file, NULL);
	g_autoptr (GBytes) source = gdk_texture_save_to_png_bytes (original);
	g_print ("PNG bytes: %zu -> %zu\n", g_bytes_get_size (source), length);
	g_assert_cmpuint (length, <=, g_bytes_get_size (source));
	g_assert_cmpint (gdk_texture_get_width (tex), ==, width);
	g_assert_cmpint (gdk_texture_get_height (tex), ==, height);
	g_autofree guchar *a = g_malloc (width * height * 4);
	g_autofree guchar *b = g_malloc (width * height * 4);
	gdk_texture_download (tex, a, width * 4);
	gdk_texture_download (original, b, width * 4);
	g_assert_cmpmem (a, width * height * 4, b, width * height * 4);
	g_remove (path);
	g_rmdir (dir);
	XpadTextBuffer *fresh = xpad_text_buffer_new (NULL);
	xpad_text_buffer_set_text_with_tags (fresh, saved);
	g_autofree gchar *roundtrip = xpad_text_buffer_get_text_with_tags (fresh);
	g_assert_cmpstr (roundtrip, ==, saved);
	g_object_unref (fresh);
	g_object_unref (view);
	g_object_unref (pix);
	g_object_unref (buffer);
	g_value_unset (&value);
	return 0;
}
