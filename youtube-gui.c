#include "youtube-gui.h"

#include <curl/curl.h>
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

/* Ritmo de carga: filas y miniaturas por tick, y ms entre ticks. */
#define ROWS_PER_TICK     2
#define ROWS_TICK_MS      40
#define THUMBS_TICK_MS    120

/* ============================================================
 *  VIDEO CLASS
 * ============================================================ */
YtVideo *video_new(const char *title, const char *creator, const char *url) {
    YtVideo *v = malloc(sizeof(YtVideo));
    v->title   = strdup(title   ? title   : "");
    v->creator = strdup(creator ? creator : "");
    v->url     = strdup(url     ? url     : "");

    const char *id = strstr(v->url, "v=");
    if (id) {
        id += 2;
        char idbuf[32];
        size_t k = 0;
        while (id[k] && id[k] != '&' && k < sizeof(idbuf) - 1) {
            idbuf[k] = id[k];
            k++;
        }
        idbuf[k] = 0;
        char thumb[256];
        snprintf(thumb, sizeof(thumb),
                 "https://img.youtube.com/vi/%s/hqdefault.jpg", idbuf);
        v->thumbnail_url = strdup(thumb);
    } else {
        v->thumbnail_url = strdup("");
    }
    return v;
}

void video_free_list(YtVideo **list, int count) {
    if (!list) return;
    for (int i = 0; i < count; i++) {
        if (list[i]) {
            free(list[i]->title);
            free(list[i]->creator);
            free(list[i]->url);
            free(list[i]->thumbnail_url);
            free(list[i]);
        }
    }
    free(list);
}

/* ============================================================
 *  API
 * ============================================================ */
struct MemBuf { char *data; size_t len; };

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    size_t total = size * nmemb;
    struct MemBuf *m = ud;
    m->data = realloc(m->data, m->len + total + 1);
    memcpy(m->data + m->len, ptr, total);
    m->len += total;
    m->data[m->len] = 0;
    return total;
}

static char *http_post_json(const char *url, const char *json_body) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    struct MemBuf m = { malloc(1), 0 };
    m.data[0] = 0;

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &m);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);

    if (res != CURLE_OK) {
        fprintf(stderr, "curl (InnerTube): %s\n", curl_easy_strerror(res));
        free(m.data);
        return NULL;
    }
    return m.data;
}

static unsigned char *http_get_binary(const char *url, size_t *out_len) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    struct MemBuf m = { malloc(1), 0 };
    m.data[0] = 0;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &m);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0");

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        free(m.data);
        return NULL;
    }
    *out_len = m.len;
    return (unsigned char *)m.data;
}

/* Sin tope: se traen todos los resultados que devuelva la API */
YtVideo **api_search(const char *query, int *count) {
    *count = 0;

    const char *innertube_key = "AIzaSyAO_FJ2SlqU8Q4STEHLGCilw_Y9_11qcW8";
    char url[512];
    snprintf(url, sizeof(url), "https://www.youtube.com/youtubei/v1/search?key=%s", innertube_key);

    cJSON *root = cJSON_CreateObject();
    cJSON *context = cJSON_CreateObject();
    cJSON *client = cJSON_CreateObject();
    cJSON_AddStringToObject(client, "clientName", "WEB");
    cJSON_AddStringToObject(client, "clientVersion", "2.20240520.01.00");
    cJSON_AddStringToObject(client, "hl", "es");
    cJSON_AddStringToObject(client, "gl", "ES");
    cJSON_AddItemToObject(context, "client", client);
    cJSON_AddItemToObject(root, "context", context);
    cJSON_AddStringToObject(root, "query", query);

    char *json_body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    char *body = http_post_json(url, json_body);
    free(json_body);
    if (!body) return NULL;

    cJSON *resp = cJSON_Parse(body);
    free(body);
    if (!resp) {
        fprintf(stderr, "Error al parsear JSON de InnerTube.\n");
        return NULL;
    }

    YtVideo **list = NULL;
    int capacity = 0;

    cJSON *contents = cJSON_GetObjectItem(resp, "contents");
    if (!contents) goto cleanup;

    cJSON *twoCol = cJSON_GetObjectItem(contents, "twoColumnSearchResultsRenderer");
    if (!twoCol) goto cleanup;

    cJSON *primary = cJSON_GetObjectItem(twoCol, "primaryContents");
    if (!primary) goto cleanup;

    cJSON *sectionList = cJSON_GetObjectItem(primary, "sectionListRenderer");
    if (!sectionList) goto cleanup;

    cJSON *sections = cJSON_GetObjectItem(sectionList, "contents");
    if (!sections || !cJSON_IsArray(sections)) goto cleanup;

    int num_sections = cJSON_GetArraySize(sections);
    for (int s = 0; s < num_sections; s++) {
        cJSON *section = cJSON_GetArrayItem(sections, s);
        cJSON *itemSection = cJSON_GetObjectItem(section, "itemSectionRenderer");
        if (!itemSection) continue;

        cJSON *items = cJSON_GetObjectItem(itemSection, "contents");
        if (!items || !cJSON_IsArray(items)) continue;

        int num_items = cJSON_GetArraySize(items);
        for (int i = 0; i < num_items; i++) {
            cJSON *item = cJSON_GetArrayItem(items, i);
            cJSON *video = cJSON_GetObjectItem(item, "videoRenderer");
            if (!video) continue;

            cJSON *videoId = cJSON_GetObjectItem(video, "videoId");
            if (!videoId || !cJSON_IsString(videoId)) continue;

            cJSON *titleObj = cJSON_GetObjectItem(video, "title");
            cJSON *runs = cJSON_GetObjectItem(titleObj, "runs");
            cJSON *firstRun = cJSON_GetArrayItem(runs, 0);
            cJSON *titleText = cJSON_GetObjectItem(firstRun, "text");

            cJSON *ownerTextObj = cJSON_GetObjectItem(video, "ownerText");
            cJSON *ownerRuns = cJSON_GetObjectItem(ownerTextObj, "runs");
            cJSON *ownerFirstRun = cJSON_GetArrayItem(ownerRuns, 0);
            cJSON *ownerText = cJSON_GetObjectItem(ownerFirstRun, "text");

            if (titleText && ownerText && cJSON_IsString(titleText) && cJSON_IsString(ownerText)) {
                if (*count >= capacity) {
                    capacity = capacity ? capacity * 2 : 16;
                    list = realloc(list, capacity * sizeof(YtVideo *));
                }
                char vurl[256];
                snprintf(vurl, sizeof(vurl), "https://www.youtube.com/watch?v=%s", videoId->valuestring);
                list[*count] = video_new(titleText->valuestring, ownerText->valuestring, vurl);
                (*count)++;
            }
        }
    }

cleanup:
    cJSON_Delete(resp);
    if (*count == 0) {
        free(list);
        return NULL;
    }
    return list;
}

/* ============================================================
 *  GTK UI  (movido arriba para que player_watch vea g_app)
 * ============================================================ */
typedef struct {
    GtkWidget *window;
    GtkWidget *search_entry;
    GtkWidget *list_box;
    GtkWidget *title_label;
    GtkWidget *search_btn;
} AppWidgets;

static AppWidgets      g_app;
static YtVideo       **g_videos = NULL;
static int             g_count  = 0;
static volatile int    g_generation = 0;

/* ============================================================
 *  PLAYER  (480p por defecto)
 *  Oculta la GUI mientras mpv/vlc está activo y la vuelve a
 *  mostrar al terminar, sin bloquear el hilo principal de GTK.
 * ============================================================ */
typedef struct {
    GtkWidget *window;   /* ventana a mostrar al terminar */
} PlayerWatchData;

static void on_player_child_exit(GPid pid, gint status, gpointer user_data) {
    PlayerWatchData *pwd = user_data;
    g_spawn_close_pid(pid);

    if (pwd->window) {
        gtk_widget_show(pwd->window);
        gtk_window_present(GTK_WINDOW(pwd->window));
    }
    g_free(pwd);
    (void)status;
}

void player_watch(const char *url) {
    /* Comandos candidatos, en orden de preferencia */
    const char *mpv_args[]  = {
        "mpv", "--no-terminal",
        "--ytdl-format=bestvideo[height<=480]+bestaudio/best[height<=480]",
        url, NULL
    };
    const char *vlc_args[]  = { "vlc", url, NULL };
    const char *xdg_args[]  = { "xdg-open", url, NULL };
    const char *open_args[] = { "open", url, NULL };

    const char **cands[] = { mpv_args, vlc_args, xdg_args, open_args };

    /* Buscar el primer programa que exista en el PATH */
    int chosen = -1;
    for (int i = 0; i < 4; i++) {
        gchar *path = g_find_program_in_path(cands[i][0]);
        if (path) { g_free(path); chosen = i; break; }
    }
    if (chosen < 0) {
        fprintf(stderr, "player_watch: no se encontró mpv, vlc, xdg-open ni open\n");
        return;
    }

    /* Ocultar la GUI mientras se reproduce (solo si es mpv o vlc) */
    if (g_app.window && chosen <= 1)
        gtk_widget_hide(g_app.window);

    /* Lanzar el reproductor en segundo plano y vigilar su PID */
    GError *err = NULL;
    GPid pid = 0;
    gboolean ok = g_spawn_async(NULL,                /* cwd */
                                (gchar **)cands[chosen],
                                NULL,                 /* env */
                                G_SPAWN_DO_NOT_REAP_CHILD |
                                G_SPAWN_SEARCH_PATH,
                                NULL, NULL,           /* child_setup */
                                &pid, &err);
    if (!ok) {
        fprintf(stderr, "player_watch: g_spawn_async falló: %s\n",
                err ? err->message : "?");
        if (err) g_error_free(err);
        if (g_app.window)
            gtk_widget_show(g_app.window);
        return;
    }

    /* Vigilar cuándo termina el reproductor */
    PlayerWatchData *pwd = g_new0(PlayerWatchData, 1);
    pwd->window = g_app.window;
    g_child_watch_add(pid, on_player_child_exit, pwd);
}

/* ============================================================
 *  RESTO DE LA UI
 * ============================================================ */
static int             g_insert_idx    = 0;
static guint           g_rows_timer    = 0;
static guint           g_thumbs_timer  = 0;
static GtkWidget     **g_pending_imgs  = NULL;
static int             g_thumb_idx     = 0;

static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer ud);

static void cancel_incremental(void) {
    if (g_rows_timer)   { g_source_remove(g_rows_timer);   g_rows_timer   = 0; }
    if (g_thumbs_timer) { g_source_remove(g_thumbs_timer); g_thumbs_timer = 0; }
    if (g_pending_imgs) { g_free(g_pending_imgs); g_pending_imgs = NULL; }
    g_insert_idx = 0;
    g_thumb_idx  = 0;
}

static void clear_list(void) {
    cancel_incremental();

    g_signal_handlers_disconnect_by_func(g_app.list_box,
        G_CALLBACK(on_row_activated), NULL);

    GList *children = gtk_container_get_children(GTK_CONTAINER(g_app.list_box));
    for (GList *l = children; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    while (gtk_events_pending()) gtk_main_iteration();

    if (g_videos) { video_free_list(g_videos, g_count); g_videos = NULL; }
    g_count = 0;

    g_signal_connect(g_app.list_box, "row-activated",
                     G_CALLBACK(on_row_activated), NULL);
}

static GdkPixbuf *load_thumbnail(const char *url) {
    if (!url || !*url) return NULL;
    size_t len = 0;
    unsigned char *data = http_get_binary(url, &len);
    if (!data || len == 0) { free(data); return NULL; }

    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    GError *err = NULL;
    gboolean ok = gdk_pixbuf_loader_write(loader, data, len, &err);
    if (err) { g_error_free(err); err = NULL; }
    if (ok) gdk_pixbuf_loader_close(loader, &err);
    if (err) { g_error_free(err); err = NULL; }

    GdkPixbuf *pix = gdk_pixbuf_loader_get_pixbuf(loader);
    GdkPixbuf *scaled = NULL;
    if (pix) {
        scaled = gdk_pixbuf_scale_simple(pix, 160, 90, GDK_INTERP_BILINEAR);
    }
    g_object_unref(loader);
    free(data);
    return scaled;
}

static GtkWidget *build_row(int i, GtkWidget **out_img) {
    YtVideo *v = g_videos[i];

    GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(row_box), 4);

    GtkWidget *img = gtk_image_new_from_icon_name("video-x-generic",
                                                  GTK_ICON_SIZE_DIALOG);
    gtk_widget_set_size_request(img, 160, 90);
    gtk_box_pack_start(GTK_BOX(row_box), img, FALSE, FALSE, 0);

    char markup[2048];
    char t[1024], c[512];
    g_strlcpy(t, v->title,   sizeof(t));
    g_strlcpy(c, v->creator, sizeof(c));
    gchar *te = g_markup_escape_text(t, -1);
    gchar *ce = g_markup_escape_text(c, -1);
    snprintf(markup, sizeof(markup), "<b>%s</b>\n<i>%s</i>", te, ce);
    g_free(te); g_free(ce);

    GtkWidget *lbl = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(lbl), markup);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
    gtk_widget_set_tooltip_text(lbl, v->url);
    gtk_box_pack_start(GTK_BOX(row_box), lbl, TRUE, TRUE, 0);

    gtk_widget_show_all(row_box);

    if (out_img) *out_img = img;
    return row_box;
}

static gboolean rows_tick(gpointer data) {
    int end = g_insert_idx + ROWS_PER_TICK;
    if (end > g_count) end = g_count;

    for (; g_insert_idx < end; g_insert_idx++) {
        GtkWidget *img = NULL;
        GtkWidget *row = build_row(g_insert_idx, &img);
        gtk_list_box_insert(GTK_LIST_BOX(g_app.list_box), row, -1);
        if (g_pending_imgs) g_pending_imgs[g_insert_idx] = img;
    }

    if (g_insert_idx >= g_count) {
        g_rows_timer = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static gboolean thumbs_tick(gpointer data) {
    if (!g_pending_imgs) { g_thumbs_timer = 0; return G_SOURCE_REMOVE; }

    while (g_thumb_idx < g_count &&
           (!g_pending_imgs[g_thumb_idx] ||
            !g_videos[g_thumb_idx]->thumbnail_url[0]))
        g_thumb_idx++;

    if (g_thumb_idx >= g_count) {
        g_thumbs_timer = 0;
        g_free(g_pending_imgs);
        g_pending_imgs = NULL;
        return G_SOURCE_REMOVE;
    }

    GtkWidget *img = g_pending_imgs[g_thumb_idx];
    GdkPixbuf *pix = load_thumbnail(g_videos[g_thumb_idx]->thumbnail_url);
    if (pix) {
        gtk_image_set_from_pixbuf(GTK_IMAGE(img), pix);
        g_object_unref(pix);
    }
    g_pending_imgs[g_thumb_idx] = NULL;
    g_thumb_idx++;

    return G_SOURCE_CONTINUE;
}

static void populate_list(YtVideo **vids, int n, const char *header) {
    clear_list();
    g_videos = vids;
    g_count  = n;
    gtk_label_set_text(GTK_LABEL(g_app.title_label), header);

    if (!vids || n == 0) {
        GtkWidget *lbl = gtk_label_new("Sin resultados.");
        gtk_widget_show(lbl);
        gtk_list_box_insert(GTK_LIST_BOX(g_app.list_box), lbl, -1);
        return;
    }

    g_insert_idx  = 0;
    g_thumb_idx   = 0;
    g_pending_imgs = g_new0(GtkWidget *, n);

    g_rows_timer = g_timeout_add(ROWS_TICK_MS, rows_tick, NULL);
    g_thumbs_timer = g_timeout_add(ROWS_TICK_MS * 4 + THUMBS_TICK_MS,
                                   thumbs_tick, NULL);
}

static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer ud) {
    if (!g_videos) return;
    int i = gtk_list_box_row_get_index(row);
    if (i >= 0 && i < g_count && g_videos[i] &&
        g_videos[i]->url && *g_videos[i]->url)
        player_watch(g_videos[i]->url);
}

/* ============================================================
 *  BÚSQUEDA ASÍNCRONA (la red no bloquea la UI)
 * ============================================================ */
typedef struct {
    char *query;
    int   generation;
} FetchJob;

typedef struct {
    YtVideo **vids;
    int       n;
    char     *header;
    int       generation;
} FetchResult;

static gboolean apply_results_idle(gpointer data) {
    FetchResult *r = data;

    if (r->generation != g_generation) {
        if (r->vids) video_free_list(r->vids, r->n);
        g_free(r->header);
        g_free(r);
        return G_SOURCE_REMOVE;
    }

    populate_list(r->vids, r->n, r->header ? r->header : "");

    gtk_widget_set_sensitive(g_app.search_entry, TRUE);
    gtk_widget_set_sensitive(g_app.search_btn,   TRUE);

    g_free(r->header);
    g_free(r);
    return G_SOURCE_REMOVE;
}

static gpointer fetch_thread(gpointer data) {
    FetchJob *job = data;
    int n = 0;
    YtVideo **vids = api_search(job->query, &n);

    FetchResult *r = g_new0(FetchResult, 1);
    r->vids       = vids;
    r->n          = n;
    r->generation = job->generation;
    r->header     = g_strdup_printf("Resultados para '%s'", job->query);

    g_idle_add(apply_results_idle, r);

    g_free(job->query);
    g_free(job);
    return NULL;
}

static void start_fetch(const char *query) {
    g_generation++;

    gtk_widget_set_sensitive(g_app.search_entry, FALSE);
    gtk_widget_set_sensitive(g_app.search_btn,   FALSE);

    FetchJob *job = g_new0(FetchJob, 1);
    job->query      = g_strdup(query);
    job->generation = g_generation;

    GThread *t = g_thread_new("fetch", fetch_thread, job);
    g_thread_unref(t);
}

static void on_search(GtkWidget *w, gpointer ud) {
    const char *q = gtk_entry_get_text(GTK_ENTRY(g_app.search_entry));
    if (!q || !*q) return;
    start_fetch(q);
}

static void activate(GtkApplication *app, gpointer ud) {
    g_app.window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_app.window), "YouTube GUI (C) - InnerTube");
    gtk_window_set_default_size(GTK_WINDOW(g_app.window), 900, 650);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 8);
    gtk_container_add(GTK_CONTAINER(g_app.window), vbox);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(vbox), hbox, FALSE, FALSE, 0);

    g_app.search_entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.search_entry),
                                   "Buscar en YouTube…");
    g_signal_connect(g_app.search_entry, "activate",
                     G_CALLBACK(on_search), app);
    gtk_box_pack_start(GTK_BOX(hbox), g_app.search_entry, TRUE, TRUE, 0);

    g_app.search_btn = gtk_button_new_with_label("Buscar");
    g_signal_connect(g_app.search_btn, "clicked", G_CALLBACK(on_search), app);
    gtk_box_pack_start(GTK_BOX(hbox), g_app.search_btn, FALSE, FALSE, 0);

    g_app.title_label = gtk_label_new("Bienvenido. Busca algo.");
    gtk_label_set_xalign(GTK_LABEL(g_app.title_label), 0);
    gtk_box_pack_start(GTK_BOX(vbox), g_app.title_label, FALSE, FALSE, 0);

    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(vbox), scrolled, TRUE, TRUE, 0);

    g_app.list_box = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(g_app.list_box), FALSE);
    g_signal_connect(g_app.list_box, "row-activated",
                     G_CALLBACK(on_row_activated), NULL);
    gtk_container_add(GTK_CONTAINER(scrolled), g_app.list_box);

    gtk_widget_show_all(g_app.window);
}

int main(int argc, char **argv) {
    curl_global_init(CURL_GLOBAL_DEFAULT);

    GtkApplication *app = gtk_application_new("org.example.youtube-gui",
                                             G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);
    cancel_incremental();
    if (g_videos) video_free_list(g_videos, g_count);
    curl_global_cleanup();
    return status;
}
