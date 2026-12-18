#include "uploader.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gunixinputstream.h>
#include <unistd.h>

static GdkPixbuf *thumbnail(int fd) {
    const int side = 160;
    if (lseek(fd, 0, SEEK_SET) < 0)
        return NULL;
    GInputStream *stream = g_unix_input_stream_new(fd, FALSE);
    GdkPixbuf *image = gdk_pixbuf_new_from_stream_at_scale(stream, side, side, TRUE, NULL, NULL);
    g_object_unref(stream);
    if (!image)
        return NULL;

    // GNOME stretches inline notification images to a square icon slot.
    // Center the scaled screenshot on transparent pixels to preserve its shape.
    GdkPixbuf *icon = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, side, side);
    if (icon) {
        int width = gdk_pixbuf_get_width(image);
        int height = gdk_pixbuf_get_height(image);
        gdk_pixbuf_fill(icon, 0);
        gdk_pixbuf_copy_area(image, 0, 0, width, height, icon,
                             (side - width) / 2, (side - height) / 2);
    }
    g_object_unref(image);
    return icon;
}

void notify_success(int fd) {
    GError *error = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
    if (bus) {
        GVariantBuilder hints;
        g_variant_builder_init(&hints, G_VARIANT_TYPE_VARDICT);
        GdkPixbuf *image = thumbnail(fd);
        if (image) {
            // Send pixels inline so the desktop never needs the screenshot path.
            GVariant *pixels = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE,
                gdk_pixbuf_get_pixels(image), gdk_pixbuf_get_byte_length(image), 1);
            g_variant_builder_add(&hints, "{sv}", "image-data",
                g_variant_new("(iiibii@ay)", gdk_pixbuf_get_width(image),
                    gdk_pixbuf_get_height(image), gdk_pixbuf_get_rowstride(image),
                    gdk_pixbuf_get_has_alpha(image), gdk_pixbuf_get_bits_per_sample(image),
                    gdk_pixbuf_get_n_channels(image), pixels));
            g_object_unref(image);
        }
        GVariant *reply = g_dbus_connection_call_sync(bus, "org.freedesktop.Notifications",
            "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify",
            g_variant_new("(susssasa{sv}i)", "Spectacle AutoImgur", 0u, "camera-photo",
                "Screenshot uploaded to Imgur", "Link copied to clipboard.", NULL, &hints, -1),
            G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &error);
        if (reply)
            g_variant_unref(reply);
        g_object_unref(bus);
    }
    if (error) {
        g_printerr("Could not send desktop notification: %s\n", error->message);
        g_error_free(error);
    }
}
