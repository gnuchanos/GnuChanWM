/*
 * gnuchan_lang.c — shared language implementation for all Gnuchan programs.
 *
 * Reads ~/.config/GnuChanSettings/system.conf (flat "Key = value" lines,
 * capital True/False booleans) and returns translated UI strings. English is
 * the fallback when a key has no Turkish entry or the setting names English.
 */
#include "gnuchan_lang.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Where GnuChanSettings writes system.conf. */
#define LANG_CONFIG_FILE "~/.config/GnuChanSettings/system.conf"

static char g_lang_name[32] = "English";   /* default */
static int  g_lang_turkish = 0;

/* --- read the ApplicationLanguage setting from system.conf --------------- */

static char *read_whole_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    if (out_len) {
        *out_len = rd;
    }
    return buf;
}

/* Trim leading/trailing whitespace and surrounding quotes in place. */
static void trim_and_unquote(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
                       end[-1] == '\r' || end[-1] == '\n')) {
        end--;
    }
    *end = '\0';
    if (s[0] == '"' && end > s + 1 && s[strlen(s) - 1] == '"') {
        memmove(s, s + 1, strlen(s));          /* drop leading quote */
        end = s + strlen(s);
        end[-1] = '\0';                         /* drop trailing quote */
    }
}

/* Parse flat "Key = value" lines from text, return value for `key` or NULL. */
static const char *find_flat_value(const char *text, const char *key,
                                   char *out, unsigned int out_size) {
    const char *p = text;
    size_t klen = strlen(key);
    while (*p) {
        /* Skip to start of line. */
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') {
            if (*p) {
                p++;
            }
            continue;
        }
        /* Does this line start with the key? */
        if (strncmp(p, key, klen) == 0 && p[klen] == ' ') {
            const char *eq = p + klen + 1;
            /* Skip spaces around '='. */
            while (*eq == ' ') {
                eq++;
            }
            if (*eq != '=') {
                /* Not a Key = value line; skip to EOL. */
                while (*p && *p != '\n') {
                    p++;
                }
                continue;
            }
            eq++;
            while (*eq == ' ') {
                eq++;
            }
            /* Copy value up to EOL. */
            unsigned int i = 0;
            while (*eq && *eq != '\n' && *eq != '\r' &&
                   i < out_size - 1) {
                out[i++] = *eq++;
            }
            out[i] = '\0';
            trim_and_unquote(out);
            return out;
        }
        /* Skip to end of line. */
        while (*p && *p != '\n') {
            p++;
        }
        if (*p) {
            p++;
        }
    }
    return NULL;
}

void gnuchan_lang_init(void) {
    char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        snprintf(path, sizeof(path), "%s/GnuChanSettings/system.conf", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(path, sizeof(path), "%s/.config/GnuChanSettings/system.conf",
                     home);
        } else {
            snprintf(path, sizeof(path), "%s", LANG_CONFIG_FILE);
        }
    }

    size_t len = 0;
    char *text = read_whole_file(path, &len);
    if (!text) {
        return;                                    /* keep English default */
    }

    char value[128];
    const char *found = find_flat_value(text, "ApplicationLanguage",
                                        value, sizeof(value));
    if (found) {
        if (strcmp(found, "Turkish") == 0) {
            snprintf(g_lang_name, sizeof(g_lang_name), "Turkish");
            g_lang_turkish = 1;
        } else {
            snprintf(g_lang_name, sizeof(g_lang_name), "English");
            g_lang_turkish = 0;
        }
    }

    free(text);
}

const char *gnuchan_lang_name(void) {
    return g_lang_name;
}

int gnuchan_lang_is_turkish(void) {
    return g_lang_turkish;
}

/* --- translation tables -------------------------------------------------- */

struct tr_entry {
    const char *key;
    const char *en;
    const char *tr;
};

#define TR(k, e, t) { k, e, t }

static const struct tr_entry tr_table[] = {
    /* --- GnuChanSettings panel --- */
    TR("settings_title", "GnuChan Settings", "GnuChan Ayarları"),
    TR("settings_subtitle", "Settings", "Ayarlar"),
    TR("settings_help",
       "The desktop's control panel: change the settings of the Gnuchan\n"
       "programs by clicking, not by editing their files. A change is\n"
       "kept on screen until Save writes it, so nothing on disk changes\n"
       "until the button is pressed.",
       "Masaüstün denetim paneli: Gnuchan programlarının ayarlarını dosyaları\n"
       "düzenlemek yerine tıklayarak değiştirebilirsiniz. Bir değişiklik,\n"
       "Kaydet'ye basılana kadar ekranda kalır ve diskte bir şey değişmez.\n"),
    TR("settings_usage_open", "open the panel", "paneli aç"),
    TR("settings_usage_help", "this note", "bu notu göster"),
    TR("settings_usage_version", "the version", "sürümü göster"),
    TR("settings_help_note",
       "Each program's settings live under ~/.config, in the file the\n"
       "program itself reads; this panel is a window over those files.",
       "Her programın ayarları ~/.config altında, programın kendi okuduğu\n"
       "dosyada bulunur; bu panel bu dosyaların üzerindeki bir penceredir.\n"),
    TR("settings_usb_devices", "USB devices", "USB aygıtları"),
    TR("settings_usb_refresh", "Refresh", "Yenile"),
    TR("settings_usb_none", "No USB devices found.", "USB aygıtı bulunamadı."),
    TR("settings_usb_sleep_disabled", "disabled", "devre dışı"),
    TR("settings_usb_sleep_enabled", "enabled", "etkin"),
    TR("settings_list_edit_hint",
       "Select a command; use Home/End and arrows to inspect long text.",
       "Bir komut seçin; uzun metni görmek için Home/End ve ok tuşlarını kullanın."),
    TR("settings_list_new_item", "New item — type command here",
       "Yeni öğe — komutu buraya yazın"),
    TR("settings_list_done", "Done", "Bitti"),
    TR("switch_on", "On", "Açık"),
    TR("switch_off", "Off", "Kapalı"),
    TR("list_add", "+", "+"),
    TR("list_remove", "-", "-"),
    TR("dropdown_up", "^", "^"),
    TR("dropdown_down", "v", "v"),
    TR("button_revert", "Revert", "Geri al"),
    TR("button_save", "Save", "Kaydet"),
    TR("status_loaded", "%s settings loaded.", "%s ayarları yüklendi."),
    TR("status_no_file",
       "%s has no settings file; defaults are shown and the file will be "
       "created on save.",
       "%s için ayar dosyası yok; varsayılanlar gösteriliyor ve kaydedince "
       "oluşturulacak."),
    TR("status_saved", "%s saved.", "%s kaydedildi."),
    TR("status_save_failed", "Save failed: %.200s", "Kaydedilemedi: %.200s"),
    TR("status_list_limit",
       "At most %d items can be added.", "En fazla %d öğe eklenebilir."),
    TR("status_list_full", "No more room in the list field.",
       "Liste alanında daha fazla yer yok."),
    TR("error_unknown_argument",
       "%s: unknown argument '%s'", "%s: bilinmeyen bağımsız değişken '%s'"),
    TR("error_cannot_open_display",
       "cannot open the display; DISPLAY is '%s'",
       "ekranı açılamadı; DISPLAY='%s'"),
    TR("error_cannot_install_signals",
       "cannot install signal handlers", "sinyal işleyicileri yüklenemedi"),
    TR("error_cannot_create_window",
       "cannot create the %s window", "%s penceresi oluşturulamadı"),
    TR("error_cannot_start_session",
       "could not start the session", "oturum başlatılamadı"),
    TR("error_wrong_password",
       "wrong user name or password", "kullanıcı adı veya şifre hatalı"),
    TR("error_must_run_as_root",
       "must run as root", "root olarak çalıştırılmalıdır"),

    /* --- GnuChanDM (display manager / login screen) --- */
    TR("dm_version", "GnuChanDM %s", "GnuChanDM %s"),
    TR("dm_usage",
       "Usage:\n  %s              open the login screen\n",
       "Kullanım:\n  %s              giriş ekranını açar\n"),
    TR("dm_cannot_start", "cannot start: no usable X display",
       "başlatılamadı: kullanılabilir X ekranı yok"),
    TR("dm_started",
       "gnuchandm: started (pid %ld, DISPLAY=%s)",
       "gnuchandm: başlatıldı (pid %ld, DISPLAY=%s)"),
    TR("dm_must_run_as_root",
       "gnuchandm: must run as root",
       "gnuchandm: root olarak çalıştırılmalıdır"),
    TR("dm_cannot_install_signals",
       "gnuchandm: cannot install signal handlers",
       "gnuchandm: sinyal işleyicileri yüklenemedi"),
    TR("dm_no_display",
       "gnuchandm: cannot start: no usable X display",
       "gnuchandm: başlatılamadı: kullanılabilir bir X ekranı yok"),
    TR("dm_cannot_start_session",
       "could not start the session", "oturum başlatılamadı"),
    TR("dm_wrong_password",
       "wrong user name or password", "kullanıcı adı veya şifre hatalı"),

    /* --- GnuChanSL (lock screen) --- */
    TR("sl_version", "GnuChanSL %s", "GnuChanSL %s"),
    TR("sl_usage",
       "Usage:\n  %s              lock the screen\n",
       "Kullanım:\n  %s              ekranı kilitler\n"),
    TR("sl_cannot_open_font",
       "cannot open a font; install a monospace font.",
       "bir yazı tipi açılamadı; monospace bir yazı tipi yükleyin."),
    TR("sl_already_locked",
       "the screen is already locked (keyboard %d, pointer %d)",
       "ekran zaten kilitli (klavye %d, fare %d)"),
    TR("sl_cannot_work_out_user",
       "could not work out whose password to ask for; there is no LOGNAME, "
       "USER or account.",
       "hangi hesabın şifresi isteneceği çözülemedi; LOGNAME, USER veya "
       "hesap yok."),
    TR("sl_cannot_open_display",
       "cannot open the display; DISPLAY is '%s'",
       "ekranı açılamadı; DISPLAY='%s'"),

    /* --- GnuChanDock --- */
    TR("dock_help_text",
       "A strip of icons along the bottom of the screen: the settings\n"
       "icon and the terminal always, then the programs that are open.",
       "Ekranın altındaki simge şeridi: ayarlar simgesi ve terminal her zaman,\n"
       "sonra açık programlar."),
    TR("dock_usage_show", "show the dock", "dock'u göster"),
    TR("dock_usage_help", "this note", "bu notu göster"),
    TR("dock_usage_version", "the version", "sürümü göster"),

    /* --- GnuChanRunner --- */
    TR("runner_prompt", "Run:", "Çalıştır:"),
    TR("runner_placeholder", "Type to search programs", "Programları aramak için yazın"),
    TR("runner_empty_message", "Nothing matches", "Hiçbir sonuç yok"),
    TR("runner_help_text",
       "Opens the program launcher: type a few letters of a program's\n"
       "name, press Enter, and it starts. Escape closes it.",
       "Program başlatıcısını açar: bir programın isminin birkaç harfini yazın,\n"
       "Enter'a basın ve başlar. Escape ile kapatılır."),
    TR("runner_config_desc",
       "read the settings at FILE instead of the one under ~/.config/GnuChanRunner/",
       "ayarları ~/.config/GnuChanRunner/ altındaki dosya yerine FILE'dan oku"),
    TR("runner_list_desc", "print the programs the scan found and exit",
       "taranın bulunduğu programları yazdır ve çık"),
    TR("runner_version_desc", "print the version and exit", "sürümü yazdır ve çık"),
    TR("runner_config_needs_file",
       "--config needs a file name", "--config bir dosya adı istiyor"),
    TR("runner_using_defaults", "using the defaults", "varsayılanlar kullanılıyor"),

    /* --- GnuChanTerm --- */
    TR("term_name", "gcl-256color", "gcl-256color"),
    TR("term_cannot_start_shell", "cannot start a shell", "kabuk başlatılamadı"),
    TR("term_too_many_modules", "too many modules", "fazla modül"),
    TR("term_cannot_open_display",
       "cannot open a display", "bir ekran açılamadı"),
    TR("term_fallback_shell", "/bin/bash", "/bin/bash"),

    /* --- GnuChanTop --- */
    TR("top_column_cpu", "CPU", "CPU"),
    TR("top_column_mem", "MEM", "BELLEK"),
    TR("top_column_pid", "PID", "PID"),
    TR("top_column_name", "NAME", "AD"),
    TR("top_column_user", "USER", "KULLANICI"),
    TR("top_column_state", "STATE", "DURUM"),
    TR("top_header_processes", "Processes", "İşlemler"),
    TR("top_help_text",
       "A system monitor: CPU and GPU usage across the top, the process\n"
       "list below — the shape btop has.",
       "Sistem izleyici: CPU ve GPU kullanımı üstte, işlem listesi altta —\n"
       "btop şeklinde."),
    TR("top_usage_run", "run the monitor", "izleyiciyi çalıştır"),
    TR("top_usage_help", "this note", "bu notu göster"),
    TR("top_usage_version", "the version", "sürümü göster"),

    /* --- GnuChanWifi --- */
    TR("wifi_title", "Wi-Fi", "Wi-Fi"),
    TR("wifi_connected", "Connected", "Bağlı"),
    TR("wifi_disconnected", "Disconnected", "Bağlı Değil"),
    TR("wifi_secured", "Secured", "Güvenli"),
    TR("wifi_scan", "Scan", "Tara"),

    /* --- GnuChanNetworkManager --- */
    TR("network_title", "Network", "Ağ"),
    TR("network_interface", "Interface", "Arayüz"),
    TR("network_dns", "DNS", "DNS"),

    /* --- GnuChanNotification --- */
    TR("notif_title", "Notification", "Bildirim"),
    TR("notif_body", "You have a new notification", "Yeni bir bildiriniz var"),

    /* --- GnuChanSS --- */
    TR("ss_version", "GnuChanSS %s", "GnuChanSS %s"),
    TR("ss_usage",
       "Usage:\n  %s              start the screen saver\n",
       "Kullanım:\n  %s              ekran koruyucuyu başlatır\n"),
    TR("ss_config_error", "gnuchanss: %s", "gnuchanss: %s"),
    TR("ss_cannot_open_display",
       "cannot open the display; DISPLAY is '%s'",
       "ekranı açılamadı; DISPLAY='%s'"),
    TR("ss_cannot_install_signals",
       "cannot install signal handlers", "sinyal işleyicileri yüklenemedi"),
    TR("ss_cannot_create_window",
       "cannot create the %s window", "%s penceresi oluşturulamadı"),

    /* --- GnuChanFetch --- */
    TR("fetch_os", "OS", "İŞLETİM SİSTEMİ"),
    TR("fetch_kernel", "Kernel", "ÇEKÇEK"),
    TR("fetch_uptime", "Uptime", "ÇALIŞMA SÜRESİ"),
    TR("fetch_packages", "Packages", "PAKETLER"),
    TR("fetch_shell", "Shell", "KABUK"),
    TR("fetch_resolution", "Resolution", "ÇÖZÜNÜRLÜK"),
    TR("fetch_de", "Desktop", "MASAÜSTÜ"),
    TR("fetch_wm", "WM", "WM"),
    TR("fetch_terminal", "Terminal", "TERMINAL"),

    /* --- GnuChanWM --- */
    TR("wm_active_border", "Active border", "Etkin kenar"),
    TR("wm_inactive_border", "Inactive border", "Etkisiz kenar"),
    TR("wm_desktop_colour", "Desktop colour", "Masaüstü rengi"),
    TR("wm_wallpaper", "Wallpaper", "Duvar kağıdı"),
    TR("wm_switcher_background", "Switcher background", "Değiştirici arka planı"),
    TR("wm_startup_failed",
       "gnuchanwm: start-up failed; opening a terminal with the log.",
       "gnuchanwm: başlatma başarısız oldu; günlüğü gösteren bir terminal açılıyor."),
    TR("wm_see_log", "gnuchanwm: see %s for what went wrong.",
       "gnuchanwm: neyin yanlış gittiği için %s'e bakın."),
    TR("wm_started",
       "gnuchanwm: started (pid %ld, DISPLAY=%s)",
       "gnuchanwm: başlatıldı (pid %ld, DISPLAY=%s)"),
    TR("wm_no_display",
       "gnuchanwm: cannot start: no usable X display.",
       "gnuchanwm: başlatılamadı: kullanılabilir bir X ekranı yok."),

    /* --- GnuChanBrowser (Qt) --- */
    TR("browser_new_tab", "New tab", "Yeni sekme"),
    TR("browser_search_placeholder", "Search DuckDuckGo or type an address",
       "DuckDuckGo'da ara veya bir adres yazın"),
    TR("browser_bookmark", "Bookmark this page", "Bu sayfaya yer imi ekle"),
    TR("browser_loading", "Loading %1%", "Yükleniyor %1%"),
    TR("browser_load_failed", "Load failed", "Yükleme başarısız"),

    /* --- GnuChanFetch --- */
    TR("fetch_os", "OS", "İŞLETİM SİSTEMİ"),
    TR("fetch_kernel", "Kernel", "ÇEKÇEK"),
    TR("fetch_uptime", "Uptime", "ÇALIŞMA SÜRESİ"),
    TR("fetch_packages", "Packages", "PAKETLER"),
    TR("fetch_shell", "Shell", "KABUK"),
    TR("fetch_resolution", "Resolution", "ÇÖZÜNÜRLÜK"),
    TR("fetch_de", "Desktop", "MASAÜSTÜ"),
    TR("fetch_wm", "WM", "WM"),
    TR("fetch_terminal", "Terminal", "TERMINAL"),

    /* --- GnuChanNetworkManager --- */
    TR("net_title", "Network", "Ağ"),
    TR("net_btn_up_down", "Up/Down", "Aç/Kapat"),
    TR("net_btn_open_wifi", "Open Wi-Fi", "Wi-Fi Aç"),
    TR("net_btn_dpi_settings", "DPI Settings", "DPI Ayarları"),
    TR("net_btn_refresh", "Refresh", "Yenile"),
    TR("net_btn_back", "Back", "Geri"),
    TR("net_btn_install_zapret", "Install Zapret", "Zapret Kur"),
    TR("net_btn_remove_zapret", "Remove Zapret", "Zapret Kaldır"),
    TR("net_btn_enable_dpi", "Enable DPI", "DPI Aç"),
    TR("net_btn_disable_dpi", "Disable DPI", "DPI Kapat"),
    TR("net_dpi_pro_title", "DPI / Zapret  —  Pro Mode", "DPI / Zapret  —  Pro Mod"),
    TR("net_zapret", "Zapret", "Zapret"),
    TR("net_bypass", "Bypass", "Bypass"),
    TR("net_installed", "Installed", "Kurulu"),
    TR("net_not_installed", "Not installed", "Kurulu değil"),
    TR("net_on", "On", "Açık"),
    TR("net_off", "Off", "Kapalı"),
    TR("net_operation", "Operation", "İşlem"),
    TR("net_running", "Running", "Çalışıyor"),
    TR("net_idle", "Idle", "Beklemede"),
    TR("net_auto_refreshing", "(auto-refreshing)", "(otomatik yenileniyor)"),
    TR("net_live_output", "Live Output", "Canlı Çıktı"),
    TR("net_log_not_created", "Log not created yet.", "Log henüz oluşmadı."),
    TR("net_waiting_output", "(waiting for output...)", "(çıktı bekleniyor...)"),
    TR("net_no_interfaces", "No interfaces were found (nmcli and ip both gave nothing)",
       "Arayüz bulunamadı (nmcli ve ip sonuç vermedi)"),
    TR("net_no_interfaces_read", "no interfaces were read", "hiç arayüz okunamadı"),
    TR("net_interfaces_none_connected", "%d interface(s), none connected",
       "%d arayüz, hiçbiri bağlı değil"),
    TR("net_interfaces_connected", "%d interface(s), %d connected",
       "%d arayüz, %d bağlı"),
    TR("net_state_connected", "connected", "bağlı"),
    TR("net_state_disconnected", "disconnected", "bağlı değil"),
    TR("net_state_up", "up", "açık"),
    TR("net_help_devices",
       "Up/Down move   Enter up/down   w wifi   p DPI settings   r refresh   Escape close",
       "Yukarı/Aşağı hareket   Enter aç/kapat   w wifi   p DPI ayarları   r yenile   Esc kapat"),
    TR("net_help_dpi",
       "Enter enable/disable   i install   u remove   r refresh   Escape back",
       "Enter aç/kapat   i kur   u kaldır   r yenile   Esc geri"),
    TR("net_status_bringing", "Bringing %s %s…", "%s %s yapılıyor…"),
    TR("net_status_is_now", "%s is now %s", "%s artık %s"),
    TR("net_word_up", "up", "açık"),
    TR("net_word_down", "down", "kapalı"),
    TR("net_status_no_wifi_adapter",
       "No wireless adapter was found, so there is nothing for the wifi manager to open",
       "Kablosuz bağdaştırıcı bulunamadı, Wi-Fi yöneticisi açılamaz"),
    TR("net_status_wifi_opened", "Opened the wifi manager for %s", "%s için Wi-Fi yöneticisi açıldı"),
    TR("net_status_dpi_not_installed",
       "No DPI bypass is installed; install zapret to switch one on",
       "DPI bypass kurulu değil; açmak için Zapret kurun"),
    TR("net_status_dpi_starting", "Starting the DPI bypass…", "DPI bypass başlatılıyor…"),
    TR("net_status_dpi_stopping", "Stopping the DPI bypass…", "DPI bypass durduruluyor…"),
    TR("net_status_dpi_on", "The DPI bypass is on — blocked sites now open everywhere",
       "DPI bypass açık — engelli siteler artık açılabilir"),
    TR("net_status_dpi_off", "The DPI bypass is off", "DPI bypass kapalı"),
    TR("net_status_op_running", "Another zapret operation is already running. Please wait.",
       "Başka bir Zapret işlemi çalışıyor. Lütfen bekleyin."),
    TR("net_status_zapret_already", "Zapret is already installed.", "Zapret zaten kurulu."),
    TR("net_status_install_started",
       "Installing zapret in background... status will refresh automatically.",
       "Zapret arka planda kuruluyor... durum otomatik yenilenecek."),
    TR("net_status_install_failed",
       "Could not start installer. Run as root and ensure helper is installed.",
       "Kurulum başlatılamadı. Root olarak çalıştırın ve yardımcının kurulu olduğundan emin olun."),
    TR("net_status_zapret_not_installed", "Zapret is not installed.", "Zapret kurulu değil."),
    TR("net_status_remove_started",
       "Removing zapret in background... status will refresh automatically.",
       "Zapret arka planda kaldırılıyor... durum otomatik yenilenecek."),
    TR("net_status_remove_failed",
       "Could not start removal. Run as root and ensure helper is installed.",
       "Kaldırma başlatılamadı. Root olarak çalıştırın ve yardımcının kurulu olduğundan emin olun."),
    TR("net_status_dpi_refreshed", "DPI status refreshed.", "DPI durumu yenilendi."),
    TR("net_status_op_progress", "Zapret operation in progress. Status updates automatically.",
       "Zapret işlemi sürüyor. Durum otomatik güncelleniyor."),


    /* Bar editor: every label the user can see follows ApplicationLanguage. */
    TR("wm_editor_title", "Bar Editor", "Çubuk Düzenleyici"),
    TR("wm_editor_hint", "Select a bar, then a widget. Add widgets with the tiles below. Edit properties on the right. Save writes the config.", "Bir çubuk, ardından bir widget seçin. Widget'ları aşağıdaki kutulardan ekleyin. Özellikleri sağda düzenleyin. Kaydet config'i yazar."),
    TR("wm_editor_bars", "Bars", "Çubuklar"),
    TR("wm_editor_widgets_panel", "Widgets in selected bar", "Seçili çubuktaki widget'lar"),
    TR("wm_editor_properties", "Properties", "Özellikler"),
    TR("wm_editor_no_bars", "No bars yet. Use + Bar below.", "Henüz çubuk yok. Aşağıdaki + Çubuk'u kullanın."),
    TR("wm_editor_select_bar", "Select a bar on the left first.", "Önce soldan bir çubuk seçin."),
    TR("wm_editor_text", "Text", "Metin"),
    TR("wm_editor_clock", "Clock", "Saat"),
    TR("wm_editor_separator", "Separator", "Ayraç"),
    TR("wm_editor_space_expand", "Space (expand)", "Boşluk (genişleyen)"),
    TR("wm_editor_space_fixed", "Space (fixed)", "Boşluk (sabit)"),
    TR("wm_editor_layout_symbol", "Layout (symbol)", "Düzen (sembol)"),
    TR("wm_editor_layout_numbers", "Layout (numbers)", "Düzen (sayılar)"),
    TR("wm_editor_tray", "Tray", "Tepsi"),
    TR("wm_editor_sysmon", "SysMon", "Sistem İzleyici"),
    TR("wm_editor_add_widget", "ADD WIDGET", "WIDGET EKLE"),
    TR("wm_editor_widget", "Widget", "Widget"),
    TR("wm_editor_field_hint", "Click a field to edit. Enter/Esc finishes.", "Düzenlemek için alana tıklayın. Enter/Esc bitirir."),
    TR("wm_editor_space", "Space", "Boşluk"),
    TR("wm_editor_space_hint", "Expanding off + Symbol = separator.", "Genişleme kapalı + Sembol = ayraç."),
    TR("wm_editor_current_layout", "CurrentLayout", "MevcutDüzen"),
    TR("wm_editor_layout_hint", "Symbol replaces the workspace numbers.", "Sembol, çalışma alanı sayılarının yerine geçer."),
    TR("wm_editor_sysmon_hint", "Live CPU / GPU / temperature readout.", "Canlı CPU / GPU / sıcaklık okuması."),
    TR("wm_editor_preview", "PREVIEW", "ÖNİZLEME"),
    TR("wm_editor_colors_note", "Colors come from GnuChanSettings ThemeColor.", "Renkler GnuChanSettings ThemeColor'dan gelir."),
    TR("wm_editor_select_widget", "Select a widget in the middle panel to edit properties.", "Özellikleri düzenlemek için ortadaki panelden bir widget seçin."),
    TR("wm_editor_tip", "Tip: drag a bar to move it; Alt+Up/Down reorders, Ctrl+D duplicates a widget; Save records everything.", "İpucu: çubuğu sürükleyerek taşıyın; Alt+Yukarı/Aşağı sıralar, Ctrl+D widget'ı çoğaltır; Kaydet her şeyi yazar."),
    TR("wm_editor_add_bar", "+ Bar", "+ Çubuk"),
    TR("wm_editor_new_bar", "new bar", "yeni çubuk"),
    TR("wm_editor_rem_bar", "- Bar", "- Çubuk"),
    TR("wm_editor_remove", "remove", "kaldır"),
    TR("wm_editor_bar_settings", "Bar settings", "Çubuk ayarları"),
    TR("wm_editor_bar_settings_sub", "pose / size / X,Y", "yön / boyut / X,Y"),
    TR("wm_editor_widget_up", "Widget up", "Widget yukarı"),
    TR("wm_editor_widget_down", "Widget down", "Widget aşağı"),
    TR("wm_editor_reorder", "reorder", "sırala"),
    TR("wm_editor_duplicate", "Duplicate", "Çoğalt"),
    TR("wm_editor_selected_widget", "selected widget", "seçili widget"),
    TR("wm_editor_fixed_label", "fixed label", "sabit etiket"),
    TR("wm_editor_strftime", "strftime", "strftime"),
    TR("wm_editor_as_separator", "/ separator", "/ ayraç"),
    TR("wm_editor_workspaces", "workspaces", "çalışma alanları"),
    TR("wm_editor_app_icons", "app icons", "uygulama simgeleri"),
    TR("wm_editor_cpu_gpu_temp", "CPU/GPU/temp", "CPU/GPU/sıcaklık"),
    TR("wm_editor_one_click_bar", "one-click bar", "tek tıkla çubuk"),
    TR("wm_editor_save", "Save", "Kaydet"),
    TR("wm_editor_write_config", "write config", "config'i yaz"),
    TR("wm_editor_close", "Close", "Kapat"),
    TR("wm_editor_discard_view", "discard view", "görünümü at"),
    TR("wm_editor_format", "Format", "Biçim"),
    TR("wm_editor_symbol", "Symbol", "Sembol"),
    TR("wm_editor_start", "Start", "Başlangıç"),
    TR("wm_editor_end", "End", "Bitiş"),
    TR("wm_editor_gap", "Gap", "Boşluk"),
    TR("wm_editor_expanding", "Expanding", "Genişleme"),
    TR("wm_editor_horizontal", "Horizontal", "Yatay"),
    TR("wm_editor_symbol_sep", "Symbol / separator", "Sembol / ayraç"),
    TR("wm_editor_pose", "Pose  (horizontal / vertical)", "Yön  (yatay / dikey)"),
    TR("wm_editor_position", "Position  (top / bottom / left / right)", "Konum  (üst / alt / sol / sağ)"),
    TR("wm_editor_size", "Size  (thickness in pixels)", "Boyut  (piksel kalınlığı)"),
    TR("wm_editor_x", "X  (-1 = follow Position)", "X  (-1 = Konumu izle)"),
    TR("wm_editor_y", "Y  (-1 = follow Position)", "Y  (-1 = Konumu izle)"),
    TR("wm_editor_vsync", "Vsync  (off-screen draw, click to toggle)", "Vsync  (ekran dışı çizim, değiştirmek için tıkla)"),
    TR("wm_editor_true_hint", "True  (click to turn off)", "Açık  (kapatmak için tıkla)"),
    TR("wm_editor_false_hint", "False  (click to turn on)", "Kapalı  (açmak için tıkla)"),
    TR("wm_editor_saved", "Bar config saved", "Çubuk config'i kaydedildi"),
    TR("wm_editor_save_failed", "Bar config save failed", "Çubuk config'i kaydedilemedi"),
    TR("wm_editor_no_bar_selected", "No bar selected.", "Çubuk seçilmedi."),
    TR("wm_editor_select_widget_or_bar", "Select a widget, or press Bar settings to edit the bar itself.", "Bir widget seçin veya çubuğun kendisini düzenlemek için Çubuk ayarları'na basın."),
    TR("wm_editor_bar_hint", "X/Y = -1 follows Position. Drag the bar to place it.", "X/Y = -1 Konumu izler. Yerleştirmek için çubuğu sürükleyin."),
    TR("wm_editor_max_widgets", "Maximum widgets reached", "Maksimum widget sayısına ulaşıldı"),
    TR("wm_editor_no_bar_remove", "No bar to remove", "Kaldırılacak çubuk yok"),
    TR("wm_editor_max_bars", "Maximum %d bars reached", "Maksimum %d çubuğa ulaşıldı"),
    TR("wm_edit_mode_on", "Bar edit mode: ON", "Çubuk düzenleme: AÇIK"),
    TR("wm_edit_mode_off", "Bar edit mode: OFF", "Çubuk düzenleme: KAPALI"),
    TR("wm_editor_layout_short", "Layout", "Düzen"),
    TR("wm_editor_monitor_short", "Monitor", "İzleyici"),
    /* The one-click monitor bar is a BAR action. It lives with the other bar
       controls, never in the ADD WIDGET palette, so its label says so. */
    TR("wm_editor_monitor_bar", "Monitor bar", "İzleyici çubuğu"),
    TR("wm_editor_remove_button", "Remove", "Kaldır"),
    TR("wm_editor_selected", "selected", "seçili"),
    TR("wm_editor_empty_text", "(empty text)", "(boş metin)"),
    TR("wm_editor_flexible_space", "<-- flexible space -->", "<-- esnek boşluk -->"),
    TR("wm_editor_scroll_status", "%d-%d of %d (wheel to scroll)", "%d-%d / %d (tekerlekle kaydır)"),
    TR("wm_editor_on", "on", "açık"),
    TR("wm_editor_off", "off", "kapalı"),
    TR("wm_editor_window_title", "GnuChan Bar Editor", "GnuChan Çubuk Düzenleyici"),
    /* Readable words in the bar list, instead of the raw pose/position tokens
       a config file uses. */
    TR("wm_pose_horizontal", "horizontal", "yatay"),
    TR("wm_pose_vertical", "vertical", "dikey"),
    TR("wm_pos_top", "top", "üst"),
    TR("wm_pos_bottom", "bottom", "alt"),
    TR("wm_pos_left", "left", "sol"),
    TR("wm_pos_right", "right", "sağ"),
    TR("wm_editor_widgets_unit", "widgets", "widget"),
    TR("wm_editor_insets", "Insets", "Kenar payları"),
    TR("wm_editor_insets_sub", "left / right / up / down", "sol / sağ / üst / alt"),
    TR("wm_editor_insets_hint", "Room left inside the bar at each end. Match the bar pose: Left/Right for horizontal, Up/Down for vertical.", "Çubuğun iki ucunda bırakılan boşluk. Yöne uygun olanı kullanın: yatayda Sol/Sağ, dikeyde Üst/Alt."),
    TR("wm_editor_left", "Left  (horizontal bar)", "Sol  (yatay çubuk)"),
    TR("wm_editor_right", "Right  (horizontal bar)", "Sağ  (yatay çubuk)"),
    TR("wm_editor_up", "Up  (vertical bar)", "Üst  (dikey çubuk)"),
    TR("wm_editor_down", "Down  (vertical bar)", "Alt  (dikey çubuk)"),
    TR("wm_system_logout", "logout", "çıkış yap"),
    TR("wm_system_lock", "lock screen", "ekranı kilitle"),
    TR("wm_system_suspend", "suspend", "uyku"),
    TR("wm_system_shutdown", "shutdown", "kapat"),
    TR("wm_system_reboot", "reboot", "yeniden başlat"),
    TR("wm_system_edit_mode", "edit mode", "düzenleme modu"),
    /* Power requests report through the same status line as the bar editor.
       Those messages were the last English strings there, so a Turkish session
       still showed English the moment someone used the system menu. */
    TR("wm_power_already_running", "A power request is already running", "Bir güç isteği zaten çalışıyor"),
    TR("wm_power_start_failed", "Could not start the power request", "Güç isteği başlatılamadı"),
    TR("wm_power_sending", "Sending power request...", "Güç isteği gönderiliyor..."),
    TR("wm_power_failed_permissions", "Power request failed; check system permissions", "Güç isteği başarısız; sistem izinlerini kontrol edin"),
    TR("wm_power_sent", "Power request sent", "Güç isteği gönderildi"),
    TR("wm_power_failed_polkit", "Request failed; check logind and polkit", "İstek başarısız; logind ve polkit'i kontrol edin"),
    { NULL, NULL, NULL }
};

const char *gnuchan_lang_t(const char *key) {
    if (!key) {
        return "";
    }
    for (unsigned int i = 0; tr_table[i].key; i++) {
        if (strcmp(tr_table[i].key, key) == 0) {
            return g_lang_turkish ? tr_table[i].tr : tr_table[i].en;
        }
    }
    return key; /* return the key itself as English fallback */
}
