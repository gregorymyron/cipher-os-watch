#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"

namespace cipher::ui {

namespace {

lv_obj_t *s_hdr_lbl = nullptr;
lv_obj_t *s_list_box = nullptr;
lv_obj_t *s_preview_lbl = nullptr;
std::vector<std::string> s_files;

void scanDir(const std::string &dir_path)
{
    DIR *d = opendir(dir_path.c_str());
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string full = dir_path + "/" + ent->d_name;
        struct stat st = {};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            s_files.push_back(full);
        }
    }
    closedir(d);
}

void onFileItemClick(lv_event_t *e)
{
    size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx >= s_files.size() || !s_preview_lbl) return;
    BoardHal::instance().haptic(HapticPattern::Click);
    const std::string &path = s_files[idx];

    if (path.size() > 4 && path.substr(path.size() - 4) == ".wav") {
        lv_label_set_text_fmt(s_preview_lbl, "Playing audio:\n%s", path.c_str());
        if (AudioEngine::instance().playWavFileAsync(path, false) == ESP_OK) {
            UiManager::instance().showToast("Playing WAV...", COL_GREEN);
        } else {
            UiManager::instance().showToast("Audio busy", COL_AMBER);
        }
        return;
    }

    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        lv_label_set_text(s_preview_lbl, "Cannot open file.");
        return;
    }
    char buf[384];
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';

    if (path.size() > 5 && path.substr(path.size() - 5) == ".pcap") {
        std::string hex = "PCAP (download via Web Deck):\n";
        for (size_t i = 0; i < std::min<size_t>(n, 36); ++i) {
            char h[4];
            std::snprintf(h, sizeof(h), "%02X ", static_cast<uint8_t>(buf[i]));
            hex += h;
            if ((i + 1) % 9 == 0) hex += '\n';
        }
        lv_label_set_text(s_preview_lbl, hex.c_str());
    } else {
        lv_label_set_text(s_preview_lbl, buf);
    }
}

void populateVault()
{
    if (!s_list_box || !s_hdr_lbl) return;
    lv_obj_clean(s_list_box);
    s_files.clear();

    auto st = BoardHal::instance().getStorage();
    std::string root = BoardHal::instance().getDataRoot();
    if (st.sd_mounted) {
        lv_label_set_text_fmt(s_hdr_lbl, "SD: %llu MB free",
                              static_cast<unsigned long long>(st.sd_free_bytes / (1024 * 1024)));
        scanDir(root);
        scanDir(root + "/captures");
        scanDir(root + "/recordings");
    } else {
        lv_label_set_text(s_hdr_lbl, "Internal Flash (/spiffs)");
        scanDir("/spiffs");
    }

    if (s_files.empty()) {
        lv_obj_t *l = makeLabel(s_list_box, "No files yet. Record a WAV or scan Wi-Fi!", fontCaption(), COL_MUTED);
        lv_obj_set_width(l, CONTENT_W - 28);
        return;
    }

    for (size_t i = 0; i < s_files.size() && i < 20; ++i) {
        struct stat fst = {};
        stat(s_files[i].c_str(), &fst);
        size_t sl = s_files[i].rfind('/');
        std::string base = (sl == std::string::npos) ? s_files[i] : s_files[i].substr(sl + 1);
        char lbl[80];
        if (fst.st_size >= 1024) {
            std::snprintf(lbl, sizeof(lbl), "%.18s (%ld KB)", base.c_str(), static_cast<long>(fst.st_size / 1024));
        } else {
            std::snprintf(lbl, sizeof(lbl), "%.18s (%ld B)", base.c_str(), static_cast<long>(fst.st_size));
        }

        lv_obj_t *b = makeButton(s_list_box, lbl, CONTENT_W - 24, 52, COL_CYAN, COL_CARD_ALT, fontCaption());
        lv_obj_add_event_cb(b, onFileItemClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(i));
    }
}

void onMountSd(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    BoardHal::instance().mountSdCard();
    populateVault();
}

void onExitVault()
{
    s_hdr_lbl = s_list_box = s_preview_lbl = nullptr;
    s_files.clear();
}

} // namespace

AppScreen buildFileVaultApp(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root, SAFE_SIDE, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(root, 6, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    s_hdr_lbl = makeLabel(root, "Internal Flash", fontCaption(), COL_CYAN);
    lv_obj_set_pos(s_hdr_lbl, 2, 10);

    lv_obj_t *b_mnt = makeButton(root, "CHECK SD", 122, 40, COL_GREEN, COL_CARD_ALT, fontCaption());
    lv_obj_align(b_mnt, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(b_mnt, onMountSd, LV_EVENT_CLICKED, nullptr);

    s_list_box = lv_obj_create(root);
    lv_obj_set_size(s_list_box, CONTENT_W, 194);
    lv_obj_set_pos(s_list_box, 0, 48);
    lv_obj_set_style_bg_color(s_list_box, lv_color_hex(COL_CARD), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_list_box, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_list_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_list_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_list_box, 20, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_list_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list_box, 8, LV_PART_MAIN);

    lv_obj_t *pbox = lv_obj_create(root);
    lv_obj_set_size(pbox, CONTENT_W, 138);
    lv_obj_set_pos(pbox, 0, 250);
    lv_obj_set_style_bg_color(pbox, lv_color_hex(0x060A10), LV_PART_MAIN);
    lv_obj_set_style_border_color(pbox, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_radius(pbox, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(pbox, 10, LV_PART_MAIN);
    lv_obj_set_scroll_dir(pbox, LV_DIR_VER);

    s_preview_lbl = makeLabel(pbox, "Tap a file to view or play WAV.", fontCaption(), COL_GREEN);
    lv_obj_set_width(s_preview_lbl, CONTENT_W - 28);
    lv_label_set_long_mode(s_preview_lbl, LV_LABEL_LONG_WRAP);

    populateVault();
    return {root, nullptr, onExitVault};
}

} // namespace cipher::ui
