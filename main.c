/*
 * PS4 KBM Auto-Switcher Payload (.bin) for PS4 11.02 / GoldHEN (ps4-payload-sdk)
 * Launched once via Payload Guest (/data/payloads/) or GoldHEN BinLoader (port 9090).
 *
 * Features:
 * 1. First launch of any game (<TITLE_ID>): creates /data/kbm/profiles/<TITLE_ID>.ini
 *    from /data/kbm/aaa/config.ini (without overwriting active /data/kbm/config.ini).
 * 2. Press F10 (both when KBM-PS4 is ON via UDP 47831 and when OFF via libSceKeyboard)
 *    to open the game-profiles menu showing real game names.
 * 3. Selecting a game saves any edits from /data/kbm/config.ini back to the previous
 *    game's .ini before loading the newly chosen game's .ini.
 * 4. Opening the PS4 Home Screen saves the active game profile and loads
 *    /data/kbm/aaa/config.ini; returning to that game restores its profile.
 */

#include "ps4.h"

#define TARGET_CONFIG_PATH    "/data/kbm/config.ini"
#define BACKUP_CONFIG_PATH    "/data/kbm/config.ini.bak"
#define PROFILES_DIR          "/data/kbm/profiles"
#define NAMES_CACHE_PATH      "/data/kbm/profiles/_names.ini"
#define HOME_CONFIG_PATH      "/data/kbm/aaa/config.ini"
#define HOME_CONFIG_ALT_PATH  "/data/kbm/aaa/config"
#define KBM_STATUS_PATH       "/data/kbm/status"
#define KBM_COMMAND_PATH      "/data/kbm/command"
#define KBM_APP_TITLE_ID      "KBMP00001"

#define KBM_TESTER_PORT       47831
#define KBM_TESTER_MAGIC      0x544d424bu

#define POLL_TICK_MS          40
#define APP_CHECK_INTERVAL_MS (2000)
#define MENU_PAGE_SIZE        5
#define MAX_MENU_ITEMS        64
#define MENU_TIMEOUT_MS       12000
#define MENU_NAV_COOLDOWN_MS  450
#define ENABLE_BACKUP         (1)
#define ENABLE_NOTIFICATIONS  (1)

/* USB HID usage codes (shared by KBM-PS4 UDP tester and SceKeyboardData) */
#define HID_KEY_ENTER         0x28
#define HID_KEY_ESC           0x29
#define HID_KEY_1             0x1e
#define HID_KEY_F10           0x43
#define HID_KEY_RIGHT         0x4f
#define HID_KEY_LEFT          0x50
#define HID_KEY_DOWN          0x51
#define HID_KEY_UP            0x52
#define HID_KEY_KP_ENTER      0x58
#define HID_KEY_KP_1          0x59

#define KBM_NET_SOL_SOCKET    0xffff
#define KBM_NET_SO_REUSEADDR  0x0004
#define KBM_NET_SO_REUSEPORT  0x0200
#define KBM_NET_SO_NBIO       0x1200
#define KBM_NET_MSG_DONTWAIT  0x80

typedef struct {
    uint32_t timestamp;
    uint8_t  padding[12];
    int32_t  unk1;
    int32_t  nkeys;
    uint32_t locks;
    uint32_t mods;
    uint16_t keycodes[32];
} KbmKeyboardData;

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint8_t  keys[32];
    uint32_t mouse;
    uint8_t  wheelUp, wheelDown, capturing, touch;
    uint32_t buttons;
    uint8_t  lx, ly, rx, ry, l2, r2, reserved[2];
    int32_t  mx, my;
} KbmTesterPacket;

typedef struct {
    uint8_t  sin_len;
    uint8_t  sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    char     sin_zero[8];
} KbmSockAddrIn;

typedef struct {
    uint32_t d_fileno;
    uint16_t d_reclen;
    uint8_t  d_type;
    uint8_t  d_namlen;
    char     d_name[256];
} KbmKernelDirent;

typedef struct {
    char id[16];
    char name[64];
    int  is_home;
} MenuProfileItem;

typedef enum {
    LOADED_NONE = 0,
    LOADED_HOME = 1,
    LOADED_PROFILE = 2
} LoadedMode;

typedef int     (*kbm_get_big_app_t)(void);
typedef int     (*kbm_get_title_id_t)(int app_id, char *title_id);
typedef int     (*kbm_is_shell_fg_t)(void);
typedef int32_t (*kbm_user_init_t)(void *param);
typedef int32_t (*kbm_user_get_t)(int32_t *user_id);
typedef int32_t (*kbm_kb_init_t)(void);
typedef int32_t (*kbm_kb_open_t)(int32_t user_id, int32_t type, int32_t index, void *param);
typedef int32_t (*kbm_kb_read_t)(int32_t handle, KbmKeyboardData *data);
typedef int32_t (*kbm_kb_close_t)(int32_t handle);
typedef int32_t (*kbm_net_init_t)(void);
typedef int32_t (*kbm_net_socket_t)(const char *name, int32_t family, int32_t type, int proto);
typedef int32_t (*kbm_net_setsockopt_t)(int32_t s, int32_t level, int32_t optname, const void *optval, socklen_t optlen);
typedef int32_t (*kbm_net_bind_t)(int32_t s, const struct sockaddr *addr, socklen_t addrlen);
typedef int32_t (*kbm_net_recvfrom_t)(int32_t s, void *buf, size_t len, int32_t flags, struct sockaddr *from, socklen_t *fromlen);
typedef int32_t (*kbm_net_close_t)(int32_t s);

/* Dynamic system symbols */
static kbm_get_big_app_t    g_get_big_app = NULL;
static kbm_get_title_id_t   g_get_app_title_id = NULL;
static kbm_is_shell_fg_t    g_is_shell_fg = NULL;
static kbm_user_init_t      g_user_init = NULL;
static kbm_user_get_t       g_user_get_fg = NULL;
static kbm_user_get_t       g_user_get_init = NULL;
static int                  g_user_inited = 0;
static kbm_kb_init_t        g_kb_init = NULL;
static kbm_kb_open_t        g_kb_open = NULL;
static kbm_kb_read_t        g_kb_read = NULL;
static kbm_kb_close_t       g_kb_close = NULL;
static kbm_net_init_t       g_net_init = NULL;
static kbm_net_socket_t     g_net_socket = NULL;
static kbm_net_setsockopt_t g_net_setsockopt = NULL;
static kbm_net_bind_t       g_net_bind = NULL;
static kbm_net_recvfrom_t   g_net_recvfrom = NULL;
static kbm_net_close_t      g_net_close = NULL;

/* Input handles */
static int32_t g_kb_handle = -1;
static int     g_kb_inited = 0;
static int32_t g_udp_sock = -1;
static uint8_t g_keys_now[256];
static uint8_t g_keys_prev[256];

/* Active profile & Home/Resume state */
static LoadedMode g_loaded_mode = LOADED_NONE;
static char       g_active_profile[16] = {0};
static int        g_resume_app_id = 0;
static char       g_resume_profile[16] = {0};
static int        g_was_home = -1;
static int        g_last_game_app_id = 0;
static char       g_last_created_tid[16] = {0};

/* F10 menu state */
static MenuProfileItem g_menu_items[MAX_MENU_ITEMS];
static int  g_menu_count = 0;
static int  g_menu_open = 0;
static int  g_menu_cursor = 0;
static int  g_menu_dirty = 0;
static int  g_menu_idle_ms = 0;
static int  g_menu_cooldown_ms = 0;

static uint16_t kbm_htons(uint16_t v) {
    return (uint16_t)((v >> 8) | ((v & 0xffu) << 8));
}

static uint32_t kbm_htonl(uint32_t v) {
    return ((v & 0x000000ffu) << 24) |
           ((v & 0x0000ff00u) << 8)  |
           ((v & 0x00ff0000u) >> 8)  |
           ((v & 0xff000000u) >> 24);
}

static void send_raw_popup(const char *message) {
    if (sceKernelSendNotificationRequest == NULL) return;
    SceNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.unk3 = 0;
    req.use_icon_image_uri = 1;
    req.target_id = -1;
    snprintf(req.uri, sizeof(req.uri), "cxml://psnotification/tex_icon_system");
    snprintf(req.message, sizeof(req.message), "%s", message);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static void send_ps4_notify(const char *message) {
#if ENABLE_NOTIFICATIONS
    send_raw_popup(message);
#else
    (void)message;
#endif
}

static int kbm_file_exists(const char *path) {
    int fd = open(path, O_RDONLY, 0);
    if (fd >= 0) {
        close(fd);
        return 1;
    }
    return 0;
}

static int kbm_copy_file(const char *src, const char *dst) {
    int in_fd = open(src, O_RDONLY, 0);
    if (in_fd < 0) return -1;

    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out_fd < 0) {
        close(in_fd);
        return -2;
    }

    char buf[4096];
    ssize_t n;
    int err = 0;
    while ((n = read(in_fd, buf, sizeof(buf))) > 0) {
        ssize_t written = 0;
        while (written < n) {
            ssize_t w = write(out_fd, buf + written, (size_t)(n - written));
            if (w <= 0) {
                err = -3;
                break;
            }
            written += w;
        }
        if (err != 0) break;
    }

    if (n < 0) err = -4;
    close(in_fd);
    close(out_fd);
    return err;
}

static const char *resolve_home_source_path(void) {
    if (kbm_file_exists(HOME_CONFIG_PATH)) return HOME_CONFIG_PATH;
    if (kbm_file_exists(HOME_CONFIG_ALT_PATH)) return HOME_CONFIG_ALT_PATH;
    return NULL;
}

static void maybe_backup_original(void) {
#if ENABLE_BACKUP
    if (kbm_file_exists(TARGET_CONFIG_PATH) && !kbm_file_exists(BACKUP_CONFIG_PATH)) {
        kbm_copy_file(TARGET_CONFIG_PATH, BACKUP_CONFIG_PATH);
    }
#endif
}

static void save_active_profile_if_needed(void) {
    if (g_loaded_mode == LOADED_PROFILE && g_active_profile[0] != '\0' && kbm_file_exists(TARGET_CONFIG_PATH)) {
        char dst[256];
        snprintf(dst, sizeof(dst), "%s/%s.ini", PROFILES_DIR, g_active_profile);
        kbm_copy_file(TARGET_CONFIG_PATH, dst);
    }
}

static int is_valid_game_title_id(const char *tid) {
    if (!tid || strlen(tid) < 9) return 0;
    for (int i = 0; i < 4; i++) {
        if (tid[i] < 'A' || tid[i] > 'Z') return 0;
    }
    for (int i = 4; i < 9; i++) {
        if (tid[i] < '0' || tid[i] > '9') return 0;
    }
    return 1;
}

static void sanitize_title_text(char *s) {
    size_t len = strlen(s);
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == '=') {
            s[i] = ' ';
        } else if (ch < 0x20) {
            s[i] = ' ';
        }
    }
    while (len > 0 && s[len - 1] == ' ') {
        s[--len] = '\0';
    }
}

static int read_title_from_sfo_path(const char *sfo_path, char *out, size_t out_sz) {
    int fd = open(sfo_path, O_RDONLY, 0);
    if (fd < 0) return 0;

    uint8_t buf[8192];
    size_t n = 0;
    while (n < sizeof(buf)) {
        ssize_t r = read(fd, buf + n, sizeof(buf) - n);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);

    if (n < 20) return 0;

    uint32_t magic = 0, key_tbl = 0, data_tbl = 0, count = 0;
    memcpy(&magic, buf + 0, 4);
    memcpy(&key_tbl, buf + 8, 4);
    memcpy(&data_tbl, buf + 12, 4);
    memcpy(&count, buf + 16, 4);

    if (magic != 0x46535000u || key_tbl >= n || data_tbl > n || count == 0 || count > 256) {
        return 0;
    }
    if ((size_t)20 + (size_t)count * 16 > n) {
        return 0;
    }

    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *ent = buf + 20 + i * 16;
        uint16_t k_off = 0;
        uint32_t d_len = 0, d_off = 0;
        memcpy(&k_off, ent + 0, 2);
        memcpy(&d_len, ent + 4, 4);
        memcpy(&d_off, ent + 12, 4);

        size_t k_pos = (size_t)key_tbl + k_off;
        if (k_pos >= n) continue;

        size_t k_max = n - k_pos;
        const char *key = (const char *)(buf + k_pos);
        if (k_max >= 6 && strncmp(key, "TITLE", 5) == 0 && key[5] == '\0') {
            size_t d_pos = (size_t)data_tbl + d_off;
            if (d_pos >= n || d_len == 0) return 0;

            size_t copy_len = d_len;
            if (copy_len > n - d_pos) copy_len = n - d_pos;
            if (copy_len >= out_sz) copy_len = out_sz - 1;

            memcpy(out, buf + d_pos, copy_len);
            out[copy_len] = '\0';
            sanitize_title_text(out);
            return out[0] != '\0';
        }
    }
    return 0;
}

static int read_game_title_from_sfo(const char *tid, char *out, size_t out_sz) {
    char p[256];
    snprintf(p, sizeof(p), "/user/appmeta/%s/param.sfo", tid);
    if (read_title_from_sfo_path(p, out, out_sz)) return 1;

    snprintf(p, sizeof(p), "/system_data/priv/appmeta/%s/param.sfo", tid);
    if (read_title_from_sfo_path(p, out, out_sz)) return 1;

    return 0;
}

static int load_name_from_cache(const char *tid, char *out, size_t out_sz) {
    int fd = open(NAMES_CACHE_PATH, O_RDONLY, 0);
    if (fd < 0) return 0;

    char buf[8192];
    ssize_t total = 0;
    while (total < (ssize_t)(sizeof(buf) - 1)) {
        ssize_t r = read(fd, buf + total, sizeof(buf) - 1 - (size_t)total);
        if (r <= 0) break;
        total += r;
    }
    close(fd);
    if (total <= 0) return 0;
    buf[total] = '\0';

    size_t tid_len = strlen(tid);
    char *p = buf;
    while (*p != '\0') {
        char *eol = p;
        while (*eol != '\0' && *eol != '\n' && *eol != '\r') {
            eol++;
        }
        size_t line_len = (size_t)(eol - p);
        if (line_len > tid_len + 1 && strncmp(p, tid, tid_len) == 0 && p[tid_len] == '=') {
            size_t val_len = line_len - (tid_len + 1);
            if (val_len >= out_sz) val_len = out_sz - 1;
            memcpy(out, p + tid_len + 1, val_len);
            out[val_len] = '\0';
            sanitize_title_text(out);
            if (out[0] != '\0') {
                return 1;
            }
        }
        p = eol;
        while (*p == '\n' || *p == '\r') p++;
    }
    return 0;
}

static void cache_game_name(const char *tid, const char *name) {
    if (!name || name[0] == '\0' || strcmp(name, tid) == 0) return;

    char existing[64];
    if (load_name_from_cache(tid, existing, sizeof(existing))) return;

    int fd = open(NAMES_CACHE_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;

    char line[160];
    int len = snprintf(line, sizeof(line), "%s=%s\n", tid, name);
    if (len > 0) {
        if ((size_t)len >= sizeof(line)) len = (int)sizeof(line) - 1;
        write(fd, line, (size_t)len);
    }
    close(fd);
}

static void resolve_game_name(const char *tid, char *out, size_t out_sz) {
    if (load_name_from_cache(tid, out, out_sz)) return;
    if (read_game_title_from_sfo(tid, out, out_sz)) {
        cache_game_name(tid, out);
        return;
    }
    snprintf(out, out_sz, "%s", tid);
}

static int ci_strcmp(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return (int)ca - (int)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void scan_menu_profiles(void) {
    g_menu_count = 0;

    int fd = open(PROFILES_DIR, O_RDONLY, 0);
    if (fd >= 0) {
        char buf[4096];
        int nread;
        while ((nread = getdents(fd, buf, (int)sizeof(buf))) > 0 && g_menu_count < MAX_MENU_ITEMS - 1) {
            int pos = 0;
            while (pos + 8 <= nread) {
                KbmKernelDirent *d = (KbmKernelDirent *)(buf + pos);
                if (d->d_reclen < 8 || pos + (int)d->d_reclen > nread) break;

                const char *fn = d->d_name;
                size_t len = strlen(fn);
                if (d->d_fileno != 0 && fn[0] != '.' && fn[0] != '_' && len > 4 && strcmp(fn + len - 4, ".ini") == 0) {
                    size_t stem_len = len - 4;
                    if (stem_len < sizeof(g_menu_items[0].id)) {
                        MenuProfileItem *it = &g_menu_items[g_menu_count];
                        memset(it, 0, sizeof(*it));
                        memcpy(it->id, fn, stem_len);
                        it->id[stem_len] = '\0';
                        it->is_home = 0;
                        resolve_game_name(it->id, it->name, sizeof(it->name));
                        g_menu_count++;
                        if (g_menu_count >= MAX_MENU_ITEMS - 1) break;
                    }
                }
                pos += (int)d->d_reclen;
            }
        }
        close(fd);
    }

    for (int i = 0; i < g_menu_count - 1; i++) {
        for (int j = i + 1; j < g_menu_count; j++) {
            if (ci_strcmp(g_menu_items[i].name, g_menu_items[j].name) > 0) {
                MenuProfileItem tmp = g_menu_items[i];
                g_menu_items[i] = g_menu_items[j];
                g_menu_items[j] = tmp;
            }
        }
    }

    if (g_menu_count < MAX_MENU_ITEMS) {
        MenuProfileItem *home = &g_menu_items[g_menu_count++];
        memset(home, 0, sizeof(*home));
        snprintf(home->id, sizeof(home->id), "HOME");
        snprintf(home->name, sizeof(home->name), "PS4 Home (aaa)");
        home->is_home = 1;
    }
}

static void render_menu_popup(void) {
    if (g_menu_count <= 0) {
        send_raw_popup("KBM Profiles (F10)\nNo profiles found in " PROFILES_DIR);
        return;
    }

    if (g_menu_cursor < 0) g_menu_cursor = 0;
    if (g_menu_cursor >= g_menu_count) g_menu_cursor = g_menu_count - 1;

    int total_pages = (g_menu_count + MENU_PAGE_SIZE - 1) / MENU_PAGE_SIZE;
    int page = g_menu_cursor / MENU_PAGE_SIZE;
    int start = page * MENU_PAGE_SIZE;
    int end = start + MENU_PAGE_SIZE;
    if (end > g_menu_count) end = g_menu_count;

    char msg[1000];
    int pos = snprintf(msg, sizeof(msg), "KBM Profiles [%d/%d]\n", page + 1, total_pages);

    for (int i = start; i < end && pos < (int)sizeof(msg) - 120; i++) {
        int slot = (i - start) + 1;
        int is_cur = (i == g_menu_cursor);
        int is_active = 0;
        if (g_menu_items[i].is_home && g_loaded_mode == LOADED_HOME) {
            is_active = 1;
        } else if (!g_menu_items[i].is_home && g_loaded_mode == LOADED_PROFILE &&
                   strcmp(g_menu_items[i].id, g_active_profile) == 0) {
            is_active = 1;
        }

        if (g_menu_items[i].is_home) {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%d] %s %s\n",
                            is_cur ? "> " : "  ", slot, is_active ? "*" : " ",
                            g_menu_items[i].name);
        } else if (strcmp(g_menu_items[i].name, g_menu_items[i].id) == 0) {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%d] %s %s\n",
                            is_cur ? "> " : "  ", slot, is_active ? "*" : " ",
                            g_menu_items[i].id);
        } else {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%d] %s %.26s (%s)\n",
                            is_cur ? "> " : "  ", slot, is_active ? "*" : " ",
                            g_menu_items[i].name, g_menu_items[i].id);
        }
    }

    snprintf(msg + pos, sizeof(msg) - (size_t)pos, "1-%d: Pick | F10: Page | Esc: Close", end - start);
    send_raw_popup(msg);
}

static void apply_menu_selection(int idx, int in_game_now, int current_app_id) {
    if (idx < 0 || idx >= g_menu_count) return;
    const MenuProfileItem *item = &g_menu_items[idx];

    if (item->is_home) {
        const char *home_src = resolve_home_source_path();
        if (!home_src) {
            send_raw_popup("Missing Home config in " HOME_CONFIG_PATH);
            return;
        }
        save_active_profile_if_needed();
        maybe_backup_original();
        if (kbm_copy_file(home_src, TARGET_CONFIG_PATH) == 0) {
            g_loaded_mode = LOADED_HOME;
            g_active_profile[0] = '\0';
            if (in_game_now) {
                g_resume_profile[0] = '\0';
            }
            send_raw_popup("KBM Selected: PS4 Home (aaa)");
        }
        return;
    }

    char src_path[256];
    snprintf(src_path, sizeof(src_path), "%s/%s.ini", PROFILES_DIR, item->id);
    if (!kbm_file_exists(src_path)) {
        send_raw_popup("Profile file missing");
        return;
    }

    if (g_loaded_mode != LOADED_PROFILE || strcmp(g_active_profile, item->id) != 0) {
        save_active_profile_if_needed();
    }

    maybe_backup_original();
    if (kbm_copy_file(src_path, TARGET_CONFIG_PATH) == 0) {
        g_loaded_mode = LOADED_PROFILE;
        snprintf(g_active_profile, sizeof(g_active_profile), "%s", item->id);
        if (in_game_now && current_app_id > 0) {
            g_resume_app_id = current_app_id;
            snprintf(g_resume_profile, sizeof(g_resume_profile), "%s", item->id);
        }

        char msg[160];
        if (strcmp(item->name, item->id) == 0) {
            snprintf(msg, sizeof(msg), "KBM Selected: %s", item->id);
        } else {
            snprintf(msg, sizeof(msg), "KBM Selected: %.40s (%s)", item->name, item->id);
        }
        send_raw_popup(msg);
    }
}

static void *kbm_sym(int mod, const char *name) {
    void *sym = NULL;
    if (mod <= 0) return NULL;
    if (getFunctionAddressByName(mod, (char *)name, &sym) == 0) {
        return sym;
    }
    return NULL;
}

static int kbm_load_module(const char *full_path, const char *short_name) {
    int mod = sceKernelLoadStartModule(full_path, 0, NULL, 0, 0, 0);
    if (mod <= 0 && short_name != NULL) {
        mod = sceKernelLoadStartModule(short_name, 0, NULL, 0, 0, 0);
    }
    return mod;
}

static void resolve_system_symbols(void) {
    if (g_get_big_app == NULL || g_get_app_title_id == NULL) {
        int sys_mod = kbm_load_module("/system/common/lib/libSceSystemService.sprx", "libSceSystemService.sprx");
        if (sys_mod > 0) {
            if (!g_get_big_app)      g_get_big_app      = (kbm_get_big_app_t)kbm_sym(sys_mod, "sceSystemServiceGetAppIdOfBigApp");
            if (!g_get_app_title_id) g_get_app_title_id = (kbm_get_title_id_t)kbm_sym(sys_mod, "sceLncUtilGetAppTitleId");
            if (!g_is_shell_fg)      g_is_shell_fg      = (kbm_is_shell_fg_t)kbm_sym(sys_mod, "sceSystemServiceIsShellUiFgAndGameBgCpuMode");
        }
    }

    if (g_user_get_init == NULL) {
        int usr_mod = kbm_load_module("/system/common/lib/libSceUserService.sprx", "libSceUserService.sprx");
        if (usr_mod > 0) {
            g_user_init     = (kbm_user_init_t)kbm_sym(usr_mod, "sceUserServiceInitialize");
            g_user_get_fg   = (kbm_user_get_t)kbm_sym(usr_mod, "sceUserServiceGetForegroundUser");
            g_user_get_init = (kbm_user_get_t)kbm_sym(usr_mod, "sceUserServiceGetInitialUser");
            if (!g_user_inited && g_user_init != NULL) {
                g_user_init(NULL);
                g_user_inited = 1;
            }
        }
    }

    if (g_kb_read == NULL) {
        int kb_mod = kbm_load_module("/system/common/lib/libSceKeyboard.sprx", "libSceKeyboard.sprx");
        if (kb_mod > 0) {
            g_kb_init  = (kbm_kb_init_t)kbm_sym(kb_mod, "sceKeyboardInit");
            g_kb_open  = (kbm_kb_open_t)kbm_sym(kb_mod, "sceKeyboardOpen");
            g_kb_read  = (kbm_kb_read_t)kbm_sym(kb_mod, "sceKeyboardReadState");
            g_kb_close = (kbm_kb_close_t)kbm_sym(kb_mod, "sceKeyboardClose");
        }
    }

    if (g_net_recvfrom == NULL) {
        int net_mod = kbm_load_module("/system/common/lib/libSceNet.sprx", "libSceNet.sprx");
        if (net_mod > 0) {
            g_net_init       = (kbm_net_init_t)kbm_sym(net_mod, "sceNetInit");
            g_net_socket     = (kbm_net_socket_t)kbm_sym(net_mod, "sceNetSocket");
            g_net_setsockopt = (kbm_net_setsockopt_t)kbm_sym(net_mod, "sceNetSetsockopt");
            g_net_bind       = (kbm_net_bind_t)kbm_sym(net_mod, "sceNetBind");
            g_net_recvfrom   = (kbm_net_recvfrom_t)kbm_sym(net_mod, "sceNetRecvfrom");
            g_net_close      = (kbm_net_close_t)kbm_sym(net_mod, "sceNetSocketClose");
        }
    }
}

static void close_udp_listener(void) {
    if (g_udp_sock >= 0 && g_net_close != NULL) {
        g_net_close(g_udp_sock);
    }
    g_udp_sock = -1;
}

static void close_keyboard_handle(void) {
    if (g_kb_handle >= 0 && g_kb_close != NULL) {
        g_kb_close(g_kb_handle);
    }
    g_kb_handle = -1;
}

static void ensure_udp_listener(void) {
    if (g_udp_sock >= 0) return;
    if (!g_net_socket || !g_net_bind || !g_net_recvfrom) return;
    if (g_net_init) g_net_init();

    int32_t s = g_net_socket("kbm_menu_udp", AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;

    int32_t one = 1;
    if (g_net_setsockopt) {
        g_net_setsockopt(s, KBM_NET_SOL_SOCKET, KBM_NET_SO_REUSEADDR, &one, sizeof(one));
        g_net_setsockopt(s, KBM_NET_SOL_SOCKET, KBM_NET_SO_REUSEPORT, &one, sizeof(one));
        g_net_setsockopt(s, KBM_NET_SOL_SOCKET, KBM_NET_SO_NBIO, &one, sizeof(one));
    }

    KbmSockAddrIn addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = (uint8_t)sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = kbm_htons(KBM_TESTER_PORT);
    addr.sin_addr = kbm_htonl(0x7f000001u);

    if (g_net_bind(s, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
        if (g_net_close) g_net_close(s);
        return;
    }

    g_udp_sock = s;
}

static void send_kbm_tester_heartbeat(void) {
    if (kbm_file_exists(KBM_COMMAND_PATH)) return;
    int fd = open(KBM_COMMAND_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        write(fd, "tester\n", 7);
        close(fd);
    }
}

static void ensure_keyboard_open(void) {
    if (g_kb_handle >= 0) return;
    if (!g_kb_open || !g_kb_read) return;

    if (!g_kb_inited && g_kb_init) {
        g_kb_init();
        g_kb_inited = 1;
    }

    int32_t uid = 0xff;
    if (g_user_get_fg && g_user_get_fg(&uid) != 0) {
        uid = 0xff;
    }
    if (uid == 0xff && g_user_get_init) {
        g_user_get_init(&uid);
    }

    int32_t h = g_kb_open(uid, 0, 0, NULL);
    if (h < 0 && uid != 0xff) {
        h = g_kb_open(0xff, 0, 0, NULL);
    }
    if (h >= 0) {
        g_kb_handle = h;
    }
}

static int poll_input_state(int kbm_app_fg, int *heartbeat_ms, int *kb_retry_ms) {
    memset(g_keys_now, 0, sizeof(g_keys_now));

    if (kbm_file_exists(KBM_STATUS_PATH)) {
        close_keyboard_handle();
        if (kbm_app_fg) {
            close_udp_listener();
            return 0;
        }

        ensure_udp_listener();
        *heartbeat_ms += POLL_TICK_MS;
        if (*heartbeat_ms >= 2000) {
            *heartbeat_ms = 0;
            send_kbm_tester_heartbeat();
        }

        if (g_udp_sock >= 0 && g_net_recvfrom != NULL) {
            KbmTesterPacket pkt;
            int got_pkt = 0;
            struct sockaddr from;
            socklen_t flen = sizeof(from);

            while (g_net_recvfrom(g_udp_sock, &pkt, sizeof(pkt), KBM_NET_MSG_DONTWAIT, &from, &flen) == (int32_t)sizeof(pkt)) {
                if (pkt.magic == KBM_TESTER_MAGIC) {
                    got_pkt = 1;
                    for (int c = 4; c < 256; c++) {
                        if ((pkt.keys[c >> 3] >> (c & 7)) & 1u) {
                            g_keys_now[c] = 1;
                        }
                    }
                }
                flen = sizeof(from);
            }

            if (got_pkt) {
                return 1;
            }
        }
        return 0;
    }

    close_udp_listener();
    *kb_retry_ms += POLL_TICK_MS;
    if (g_kb_handle < 0 && *kb_retry_ms >= 2000) {
        *kb_retry_ms = 0;
        ensure_keyboard_open();
    }

    if (g_kb_handle >= 0 && g_kb_read != NULL) {
        KbmKeyboardData kb;
        memset(&kb, 0, sizeof(kb));
        if (g_kb_read(g_kb_handle, &kb) == 0) {
            int count = kb.nkeys;
            if (count > 32) count = 32;
            for (int i = 0; i < count; i++) {
                uint16_t kc = kb.keycodes[i];
                if (kc > 0 && kc < 256) {
                    g_keys_now[kc] = 1;
                }
            }
            return 1;
        } else {
            close_keyboard_handle();
        }
    }
    return 0;
}

static int just_pressed(int hid_code) {
    if (hid_code < 0 || hid_code >= 256) return 0;
    return g_keys_now[hid_code] && !g_keys_prev[hid_code];
}

static void handle_first_launch_profile(const char *tid) {
    if (!is_valid_game_title_id(tid) || strcmp(tid, KBM_APP_TITLE_ID) == 0) return;

    char game_name[64];
    resolve_game_name(tid, game_name, sizeof(game_name));

    char profile_path[256];
    snprintf(profile_path, sizeof(profile_path), "%s/%s.ini", PROFILES_DIR, tid);

    if (!kbm_file_exists(profile_path)) {
        const char *home_src = resolve_home_source_path();
        if (home_src != NULL && kbm_copy_file(home_src, profile_path) == 0) {
            if (strcmp(g_last_created_tid, tid) != 0) {
                snprintf(g_last_created_tid, sizeof(g_last_created_tid), "%s", tid);
                char msg[160];
                if (strcmp(game_name, tid) == 0) {
                    snprintf(msg, sizeof(msg), "New KBM Profile: %s.ini", tid);
                } else {
                    snprintf(msg, sizeof(msg), "New KBM Profile: %.36s (%s)", game_name, tid);
                }
                send_ps4_notify(msg);
            }
        }
    }
}

static void enter_home_screen(int big_app_id) {
    if (g_loaded_mode == LOADED_PROFILE && g_active_profile[0] != '\0') {
        save_active_profile_if_needed();
        if (big_app_id > 0) {
            g_resume_app_id = big_app_id;
            snprintf(g_resume_profile, sizeof(g_resume_profile), "%s", g_active_profile);
        }
    }

    const char *home_src = resolve_home_source_path();
    if (home_src != NULL) {
        maybe_backup_original();
        if (kbm_copy_file(home_src, TARGET_CONFIG_PATH) == 0) {
            if (g_was_home != -1) {
                send_ps4_notify("KBM Switched: PS4 Home (aaa)");
            }
            g_loaded_mode = LOADED_HOME;
            g_active_profile[0] = '\0';
        }
    }
}

static void enter_game_screen(int big_app_id, const char *tid) {
    if (strcmp(tid, KBM_APP_TITLE_ID) == 0) return;

    handle_first_launch_profile(tid);

    if (big_app_id > 0 && big_app_id == g_resume_app_id && g_resume_profile[0] != '\0') {
        char resume_path[256];
        snprintf(resume_path, sizeof(resume_path), "%s/%s.ini", PROFILES_DIR, g_resume_profile);
        if (kbm_file_exists(resume_path)) {
            maybe_backup_original();
            if (kbm_copy_file(resume_path, TARGET_CONFIG_PATH) == 0) {
                g_loaded_mode = LOADED_PROFILE;
                snprintf(g_active_profile, sizeof(g_active_profile), "%s", g_resume_profile);

                char name[64];
                resolve_game_name(g_resume_profile, name, sizeof(name));
                char msg[160];
                if (strcmp(name, g_resume_profile) == 0) {
                    snprintf(msg, sizeof(msg), "KBM Restored: %s", g_resume_profile);
                } else {
                    snprintf(msg, sizeof(msg), "KBM Restored: %.36s (%s)", name, g_resume_profile);
                }
                send_ps4_notify(msg);
            }
        }
    } else {
        g_resume_app_id = 0;
        g_resume_profile[0] = '\0';
    }
}

static void watcher_loop(void) {
    mkdir(PROFILES_DIR, 0777);
    resolve_system_symbols();

    int app_timer_ms = APP_CHECK_INTERVAL_MS;
    int heartbeat_ms = 2000;
    int kb_retry_ms = 2000;
    int current_app_id = 0;
    char current_tid[16] = {0};
    int is_home = 1;
    int kbm_app_fg = 0;

    for (;;) {
        app_timer_ms += POLL_TICK_MS;
        if (app_timer_ms >= APP_CHECK_INTERVAL_MS) {
            app_timer_ms = 0;
            resolve_system_symbols();

            current_app_id = (g_get_big_app != NULL) ? g_get_big_app() : 0;
            memset(current_tid, 0, sizeof(current_tid));
            if (current_app_id > 0 && g_get_app_title_id != NULL) {
                if (g_get_app_title_id(current_app_id, current_tid) == 0) {
                    current_tid[9] = '\0';
                } else {
                    current_tid[0] = '\0';
                }
            }

            int shell_fg = (g_is_shell_fg != NULL && g_is_shell_fg() > 0) ? 1 : 0;
            is_home = (current_app_id <= 0 || shell_fg) ? 1 : 0;
            kbm_app_fg = (!is_home && strcmp(current_tid, KBM_APP_TITLE_ID) == 0) ? 1 : 0;

            if (current_app_id <= 0) {
                g_resume_app_id = 0;
                g_resume_profile[0] = '\0';
                g_last_game_app_id = 0;
            }

            if (is_home) {
                if (g_was_home != 1) {
                    enter_home_screen(g_last_game_app_id > 0 ? g_last_game_app_id : current_app_id);
                }
                g_was_home = 1;
            } else {
                if (current_app_id > 0 && strcmp(current_tid, KBM_APP_TITLE_ID) != 0) {
                    g_last_game_app_id = current_app_id;
                }
                if (g_was_home != 0) {
                    enter_game_screen(current_app_id, current_tid);
                } else if (is_valid_game_title_id(current_tid)) {
                    handle_first_launch_profile(current_tid);
                }
                g_was_home = 0;
            }
        }

        if (poll_input_state(kbm_app_fg, &heartbeat_ms, &kb_retry_ms)) {
            if (just_pressed(HID_KEY_F10)) {
                if (!g_menu_open) {
                    scan_menu_profiles();
                    g_menu_open = 1;
                    g_menu_cursor = 0;
                    for (int i = 0; i < g_menu_count; i++) {
                        if (g_loaded_mode == LOADED_PROFILE && !g_menu_items[i].is_home &&
                            strcmp(g_menu_items[i].id, g_active_profile) == 0) {
                            g_menu_cursor = i;
                            break;
                        }
                    }
                    g_menu_idle_ms = 0;
                    g_menu_cooldown_ms = 0;
                    g_menu_dirty = 0;
                    render_menu_popup();
                } else {
                    int total_pages = (g_menu_count + MENU_PAGE_SIZE - 1) / MENU_PAGE_SIZE;
                    if (total_pages > 1) {
                        int page = (g_menu_cursor / MENU_PAGE_SIZE + 1) % total_pages;
                        g_menu_cursor = page * MENU_PAGE_SIZE;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 0;
                        render_menu_popup();
                    } else {
                        g_menu_open = 0;
                        send_raw_popup("KBM Menu Closed");
                    }
                }
            } else if (g_menu_open) {
                if (just_pressed(HID_KEY_ESC)) {
                    g_menu_open = 0;
                    g_menu_dirty = 0;
                    send_raw_popup("KBM Menu Closed");
                } else if (just_pressed(HID_KEY_ENTER) || just_pressed(HID_KEY_KP_ENTER)) {
                    int sel = g_menu_cursor;
                    g_menu_open = 0;
                    g_menu_dirty = 0;
                    apply_menu_selection(sel, !is_home, current_app_id);
                } else if (just_pressed(HID_KEY_DOWN)) {
                    if (g_menu_count > 0) {
                        g_menu_cursor = (g_menu_cursor + 1) % g_menu_count;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 1;
                    }
                } else if (just_pressed(HID_KEY_UP)) {
                    if (g_menu_count > 0) {
                        g_menu_cursor = (g_menu_cursor - 1 + g_menu_count) % g_menu_count;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 1;
                    }
                } else if (just_pressed(HID_KEY_RIGHT) || just_pressed(HID_KEY_LEFT)) {
                    int total_pages = (g_menu_count + MENU_PAGE_SIZE - 1) / MENU_PAGE_SIZE;
                    if (total_pages > 1) {
                        int page = g_menu_cursor / MENU_PAGE_SIZE;
                        page = just_pressed(HID_KEY_RIGHT)
                            ? (page + 1) % total_pages
                            : (page - 1 + total_pages) % total_pages;
                        g_menu_cursor = page * MENU_PAGE_SIZE;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 1;
                    }
                } else {
                    int picked_slot = -1;
                    for (int k = 0; k < MENU_PAGE_SIZE; k++) {
                        if (just_pressed(HID_KEY_1 + k) || just_pressed(HID_KEY_KP_1 + k)) {
                            picked_slot = k;
                            break;
                        }
                    }
                    if (picked_slot >= 0) {
                        int page = g_menu_cursor / MENU_PAGE_SIZE;
                        int idx = page * MENU_PAGE_SIZE + picked_slot;
                        if (idx < g_menu_count) {
                            g_menu_open = 0;
                            g_menu_dirty = 0;
                            apply_menu_selection(idx, !is_home, current_app_id);
                        }
                    }
                }
            }

            memcpy(g_keys_prev, g_keys_now, sizeof(g_keys_prev));
        }

        if (g_menu_open) {
            if (g_menu_cooldown_ms > 0) {
                g_menu_cooldown_ms -= POLL_TICK_MS;
                if (g_menu_cooldown_ms < 0) g_menu_cooldown_ms = 0;
            }
            if (g_menu_dirty && g_menu_cooldown_ms == 0) {
                g_menu_dirty = 0;
                g_menu_cooldown_ms = MENU_NAV_COOLDOWN_MS;
                render_menu_popup();
            }
            g_menu_idle_ms += POLL_TICK_MS;
            if (g_menu_idle_ms >= MENU_TIMEOUT_MS) {
                g_menu_open = 0;
                g_menu_dirty = 0;
            }
        }

        sceKernelUsleep(POLL_TICK_MS * 1000);
    }
}

struct thread;

int _main(struct thread *td) {
    (void)td;
    initKernel();
    initLibc();
    send_ps4_notify("KBM Auto-Switcher Active (Press F10)");
    watcher_loop();
    return 0;
}
