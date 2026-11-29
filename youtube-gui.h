#ifndef YOUTUBE_GUI_H
#define YOUTUBE_GUI_H

#include <gtk/gtk.h>

/* ============================================================
 *  VIDEO
 * ============================================================ */
typedef struct {
    char *title;
    char *creator;
    char *url;
    char *thumbnail_url;
} YtVideo;

YtVideo *video_new(const char *title, const char *creator, const char *url);
void     video_free_list(YtVideo **list, int count);

/* ============================================================
 *  API
 * ============================================================ */
YtVideo **api_search(const char *query, int *count);

/* ============================================================
 *  PLAYER
 * ============================================================ */
void player_watch(const char *url);

#endif /* YOUTUBE_GUI_H */
