#ifndef YOUTUBE_GUI_H
#define YOUTUBE_GUI_H

#include <gtk/gtk.h>

/* ---------- video_class equivalente ---------- */
typedef struct {
    char *title;
    char *creator;
    char *url;
    char *thumbnail_url;
} YtVideo;

YtVideo *video_new(const char *title, const char *creator, const char *url);
void     video_free_list(YtVideo **list, int count);

/* ---------- api-backend equivalente ---------- */
YtVideo **api_search(const char *query, const char *api_key, int *count);
YtVideo **api_main_page(const char *region, const char *api_key, int *count);

/* ---------- load_config equivalente ---------- */
char *config_get_api_key(void);
char *config_get_data_source(void);
void  config_load(void);
void  config_free(void);

/* ---------- runners_file equivalente ---------- */
void player_watch(const char *url);

#endif