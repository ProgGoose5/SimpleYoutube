#include "youtube-gui.h"

#include <curl/curl.h>
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

/* ============================================================
 *  VIDEO CLASS
 * ============================================================ */
YtVideo *video_new(const char *title, const char *creator, const char *url) {
    YtVideo *v = malloc(sizeof(YtVideo));
    v->title   = strdup(title   ? title   : "");
    v->creator = strdup(creator ? creator : "");
    v->url     = strdup(url     ? url     : "");

    /* Construir URL de miniatura a partir del ID */
    const char *id = strstr(v->url, "v=");
    if (id) {
        id += 2;
        /* Cortar en el primer & si lo hay (por si la URL tiene parámetros extra) */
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
 *  CONFIG
 * ============================================================ */
static char *g_api_key = NULL;
static char *g_source  = NULL;

static void trim(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    char *end = p + strlen(p);
    while (end > p && (end[-1] == '\n' || end[-1] == '\r' ||
                       end[-1] == ' '  || end[-1] == '\t')) end--;
    *end = 0;
    memmove(s, p, strlen(p) + 1);
}

void config_load(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/.youtube-tui.config", getenv("HOME"));
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "Aviso: no existe %s. La búsqueda usará InnerTube (sin API key).\n", path);
        return;
    }
    char line[1024], section[64] = "";
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (line[0] == '[') {
            strncpy(section, line + 1, sizeof(section) - 1);
            char *rb = strchr(section, ']');
            if (rb) *rb = 0;
        } else if (strchr(line, '=')) {
            char *eq = strchr(line, '=');
            *eq = 0;
            char *key = line, *val = eq + 1;
            trim(key); trim(val);
            if (!strcmp(section, "api") && !strcmp(key, "api-key")) {
                free(g_api_key); g_api_key = strdup(val);
            } else if (!strcmp(section, "data") && !strcmp(key, "source")) {
                free(g_source); g_source = strdup(val);
            }
        }
    }
    fclose(f);
}

char *config_get_api_key(void)      { return g_api_key; }
char *config_get_data_source(void)  { return g_source;  }

void config_free(void) {
    free(g_api_key); g_api_key = NULL;
    free(g_source);  g_source  = NULL;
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

/* Descarga binaria (para miniaturas) */
static unsigned char *http_get_binary(const char *url, size_t *out_len) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    struct MemBuf m = { malloc(1), 0 };
    m.data[0] = 0;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &m);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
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

YtVideo **api_search(const char *query, const char *api_key, int *count) {
    *count = 0;
    (void)api_key;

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
                    capacity = capacity ? capacity * 2 : 25;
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

YtVideo **api_main_page(const char *region, const char *api_key, int *count) {
    *count = 0;
    if (!api_key) return NULL;

    char url[1024];
    snprintf(url, sizeof(url),
        "https://www.googleapis.com/youtube/v3/videos"
        "?part=snippet,contentDetails,statistics"
        "&chart=mostPopular&regionCode=%s&maxResults=25&key=%s",
        region ? region : "US", api_key);

    char *body = http_post_json(url, "");
    if (!body) return NULL;
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) return NULL;

    cJSON *items = cJSON_GetObjectItem(root, "items");
    int n = items ? cJSON_GetArraySize(items) : 0;
    YtVideo **list = calloc(n ? n : 1, sizeof(YtVideo *));

    for (int i = 0; i < n; i++) {
        cJSON *item = cJSON_GetArrayItem(items, i);
        cJSON *id   = cJSON_GetObjectItem(item, "id");
        cJSON *sn   = cJSON_GetObjectItem(item, "snippet");
        char vurl[256];
        snprintf(vurl, sizeof(vurl),
                 "https://www.youtube.com/watch?v=%s", id->valuestring);
        list[*count] = video_new(
            cJSON_GetObjectItem(sn, "title")->valuestring,
            cJSON_GetObjectItem(sn, "channelTitle")->valuestring,
            vurl);
        (*count)++;
    }
    cJSON_Delete(root);
    return list;
}

/* ============================================================
 *  PLAYER  (480p por defecto)
 * ============================================================ */
void player_watch(const char *url) {
    /* Para mpv: limitar a 480p (o lo más cercano disponible) */
    const char *mpv_args[] = {
        "mpv", "--no-terminal",
        "--ytdl-format=bestvideo[height<=480]+bestaudio/best[height<=480]",
        url, NULL
    };
    const char *vlc_args[] = { "vlc", url, NULL };
    const char *xdg_args[] = { "xdg-open", url, NULL };
    const char *open_args[] = { "open", url, NULL };

    const char **cands[] = { mpv_args, vlc_args, xdg_args, open_args };

    for (int i = 0; i < 4; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            /* El primer elemento es el nombre del programa; execvp usa el resto */
            execvp(cands[i][0], (char * const *)cands[i]);
            _exit(127);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        if (WIFEXITED(st) && WEXITSTATUS(st) != 127) return;
    }
}

/* ============================================================
 *  GTK UI
 * ============================================================ */
typedef struct {
    GtkWidget *window;
    GtkWidget *search_entry;
    GtkWidget *list_box;
    GtkWidget *title_label;
} AppWidgets;

static AppWidgets      g_app;
static YtVideo       **g_videos = NULL;
static int             g_count  = 0;

static void clear_list(void) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(g_app.list_box));
    for (GList *l = children; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);
    if (g_videos) { video_free_list(g_videos, g_count); g_videos = NULL; g_count = 0; }
}

/* Descarga y escala una miniatura a 160x90. Devuelve NULL si falla. */
static GdkPixbuf *load_thumbnail(const char *url) {
    if (!url || !*url) return NULL;
    size_t len = 0;
    unsigned char *data = http_get_binary(url, &len);
    if (!data || len == 0) { free(data); return NULL; }

    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    gdk_pixbuf_loader_write(loader, data, len, NULL);
    gdk_pixbuf_loader_close(loader, NULL);
    GdkPixbuf *pix = gdk_pixbuf_loader_get_pixbuf(loader);
    GdkPixbuf *scaled = NULL;
    if (pix) {
        scaled = gdk_pixbuf_scale_simple(pix, 160, 90, GDK_INTERP_BILINEAR);
    }
    g_object_unref(loader);
    free(data);
    return scaled;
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

    for (int i = 0; i < n; i++) {
        /* Contenedor horizontal: imagen | texto */
        GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(row_box), 4);

        /* Miniatura */
        GtkWidget *img = NULL;
        GdkPixbuf *pix = load_thumbnail(vids[i]->thumbnail_url);
        if (pix) {
            img = gtk_image_new_from_pixbuf(pix);
            g_object_unref(pix);
        } else {
            /* Placeholder si no se pudo descargar */
            img = gtk_image_new_from_icon_name("video-x-generic",
                                               GTK_ICON_SIZE_DIALOG);
            gtk_widget_set_size_request(img, 160, 90);
        }
        gtk_box_pack_start(GTK_BOX(row_box), img, FALSE, FALSE, 0);

        /* Texto */
        char markup[2048];
        char t[1024], c[512];
        g_strlcpy(t, vids[i]->title,   sizeof(t));
        g_strlcpy(c, vids[i]->creator, sizeof(c));
        gchar *te = g_markup_escape_text(t, -1);
        gchar *ce = g_markup_escape_text(c, -1);
        snprintf(markup, sizeof(markup), "<b>%s</b>\n<i>%s</i>", te, ce);
        g_free(te); g_free(ce);

        GtkWidget *lbl = gtk_label_new(NULL);
        gtk_label_set_markup(GTK_LABEL(lbl), markup);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
        gtk_widget_set_tooltip_text(lbl, vids[i]->url);
        gtk_box_pack_start(GTK_BOX(row_box), lbl, TRUE, TRUE, 0);

        gtk_widget_show_all(row_box);
        gtk_list_box_insert(GTK_LIST_BOX(g_app.list_box), row_box, -1);
    }
}

static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer ud) {
    int i = gtk_list_box_row_get_index(row);
    if (i >= 0 && i < g_count) player_watch(g_videos[i]->url);
}

static void on_search(GtkWidget *w, gpointer ud) {
    const char *q = gtk_entry_get_text(GTK_ENTRY(g_app.search_entry));
    if (!q || !*q) return;
    char header[512];
    snprintf(header, sizeof(header), "Resultados para '%s'", q);
    int n = 0;
    YtVideo **vids = api_search(q, NULL, &n);
    populate_list(vids, n, header);
}

static void on_home(GtkWidget *w, gpointer ud) {
    const char *region = getenv("YT_REGION");
    if (!region) region = "US";
    int n = 0;
    YtVideo **vids = api_main_page(region, config_get_api_key(), &n);
    populate_list(vids, n, "Página principal (más populares)");
}

static void on_reload_config(GtkWidget *w, gpointer ud) {
    config_free();
    config_load();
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

    GtkWidget *home_btn = gtk_button_new_with_label("🏠 Home (API Key)");
    g_signal_connect(home_btn, "clicked", G_CALLBACK(on_home), app);
    gtk_box_pack_start(GTK_BOX(hbox), home_btn, FALSE, FALSE, 0);

    g_app.search_entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.search_entry),
                                   "Buscar en YouTube (sin API key)…");
    g_signal_connect(g_app.search_entry, "activate",
                     G_CALLBACK(on_search), app);
    gtk_box_pack_start(GTK_BOX(hbox), g_app.search_entry, TRUE, TRUE, 0);

    GtkWidget *search_btn = gtk_button_new_with_label("Buscar");
    g_signal_connect(search_btn, "clicked", G_CALLBACK(on_search), app);
    gtk_box_pack_start(GTK_BOX(hbox), search_btn, FALSE, FALSE, 0);

    GtkWidget *reload_btn = gtk_button_new_with_label("⟳ Config");
    g_signal_connect(reload_btn, "clicked", G_CALLBACK(on_reload_config), app);
    gtk_box_pack_start(GTK_BOX(hbox), reload_btn, FALSE, FALSE, 0);

    g_app.title_label = gtk_label_new("Bienvenido. Busca algo (no necesita API key).");
    gtk_label_set_xalign(GTK_LABEL(g_app.title_label), 0);
    gtk_box_pack_start(GTK_BOX(vbox), g_app.title_label, FALSE, FALSE, 0);

    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(vbox), scrolled, TRUE, TRUE, 0);

    g_app.list_box = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(g_app.list_box), FALSE);
    g_signal_connect(g_app.list_box, "row-activated",
                     G_CALLBACK(on_row_activated), app);
    gtk_container_add(GTK_CONTAINER(scrolled), g_app.list_box);

    gtk_widget_show_all(g_app.window);
}

int main(int argc, char **argv) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    config_load();

    if (!config_get_api_key())
        fprintf(stderr,
            "Aviso: no hay 'api-key' en ~/.youtube-tui.config. "
            "La búsqueda funcionará sin ella, pero el botón Home no.\n");

    GtkApplication *app = gtk_application_new("org.example.youtube-gui",
                                             G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);
    if (g_videos) video_free_list(g_videos, g_count);
    config_free();
    curl_global_cleanup();
    return status;
}
