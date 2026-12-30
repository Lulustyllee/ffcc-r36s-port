#include "menu_draw.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

constexpr std::uint32_t kText = UI_RGB(240, 243, 250), kSoft = UI_RGB(172, 181, 204), kCard = UI_RGBA(255, 255, 255, 16),
                        kOn = UI_RGB(62, 174, 92);
constexpr int kRowX = 24, kRowWidth = 592, kRowY = 148, kRowHeight = 58;

struct RowText {
    const char *label, *hint;
};
constexpr RowText kRows[kMenuRows] = {
    {"Mostrar FPS", "Quadros por segundo, no canto da tela. O jogo original roda a 30."},
    {"Mostrar temperatura", "Temperatura do processador, no canto da tela."},
    {"Sair do jogo", "Fecha o jogo e volta ao menu do aparelho."},
};

void row(UiCv* cv, int n, bool selected, bool on) {
    const int y = kRowY + n * kRowHeight, mid = y + kRowHeight / 2, right = kRowX + kRowWidth - 18;
    std::uint32_t ink = selected ? UI_INK : kText;
    if (selected) {
        ui_glow(cv, kRowX, y + 3, kRowWidth, kRowHeight - 2, 15, 7, UI_RGBA(0, 0, 0, 80));
        ui_box(cv, kRowX, y + 1, kRowWidth, kRowHeight - 2, 15, UI_WHITE, UI_RGB(238, 241, 246));
    }
    if (n == kRowQuit) {
        ink = selected ? UI_RGB(206, 44, 44) : UI_RGB(255, 142, 134);
        ui_icon(cv, UI_I_POWER, kRowX + 31, mid, 26, ink);
        ui_text(cv, kRowX + 54, mid, kRows[n].label, 21, -1, ink);
        return;
    }
    ui_text(cv, kRowX + 20, mid, kRows[n].label, 21, -1, ink);
    const std::uint32_t track = on ? kOn : selected ? UI_RGB(176, 183, 197) : UI_RGBA(255, 255, 255, 58);
    ui_box(cv, right - 58, mid - 15, 58, 30, 15, track, track);
    ui_disc(cv, on ? right - 15 : right - 43, mid, 12, UI_WHITE);
    ui_text(cv, right - 70, mid, on ? "Ligado" : "Desligado", 17, 1, selected ? UI_RGB(96, 103, 120) : kSoft);
}

int legend(UiCv* cv, int x, const char* key, std::uint32_t colour, const char* what) {
    x += ui_badge(cv, x, 460, key, 22, colour, UI_WHITE) + 6;
    return x + ui_text(cv, x, 460, what, 15, -1, kSoft) + 18;
}

void quit_box(UiCv* cv) {
    constexpr int w = 440, h = 214, x = (kMenuWidth - w) / 2, y = (kMenuHeight - h) / 2, centre = kMenuWidth / 2;
    ui_fill(cv, 0, 0, kMenuWidth, kMenuHeight, UI_RGBA(8, 10, 18, 178));
    ui_glow(cv, x, y + 6, w, h, 24, 26, UI_RGBA(0, 0, 0, 170));
    ui_box(cv, x, y, w, h, 24, UI_RGB(54, 61, 84), UI_RGB(36, 41, 58));
    ui_line_box(cv, x, y, w, h, 24, 2, UI_RGBA(255, 255, 255, 40));
    ui_disc(cv, centre, y + 42, 22, UI_RED);
    ui_icon(cv, UI_I_POWER, centre, y + 42, 26, UI_WHITE);
    ui_text(cv, centre, y + 88, "Sair do jogo?", 24, 0, UI_WHITE);
    ui_text(cv, centre, y + 118, "O que você não salvou será perdido.", 17, 0, kSoft);
    const auto button = [&](int left, const char* key, const char* what, std::uint32_t top, std::uint32_t bottom,
                            std::uint32_t ink) {
        ui_box(cv, left, y + 148, 190, 44, 14, top, bottom);
        const int start = left + (190 - (28 + 9 + ui_text_w(what, 19))) / 2;
        ui_badge(cv, start, y + 170, key, 28, UI_WHITE, ink);
        ui_text(cv, start + 37, y + 170, what, 19, -1, UI_WHITE);
    };
    button(x + 24, "A", "Sair", UI_RGB(240, 90, 84), UI_RED, UI_RED);
    button(x + 226, "B", "Continuar", UI_RGBA(255, 255, 255, 46), UI_RGBA(255, 255, 255, 46), UI_BLUE);
}

} // namespace

void menu_backdrop(const std::uint32_t* game, std::uint32_t* out) {
    constexpr int k = 8, bw = kMenuWidth / k, bh = kMenuHeight / k;
    static std::uint16_t a[bh][bw][3], b[bh][bw][3];
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            std::uint32_t sum[3] = {};
            for (int j = 0; j < k; j += 2)
                for (int i = 0; i < k; i += 2)
                    for (int c = 0; c < 3; ++c) sum[c] += game[(y * k + j) * kMenuWidth + x * k + i] >> (8 * c) & 255;
            for (int c = 0; c < 3; ++c) a[y][x][c] = std::uint16_t(sum[c] * 16 / (k * k / 4));
        }
    for (int pass = 0; pass < 2; ++pass) { // a 5x5 box, twice
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
                for (int c = 0; c < 3; ++c) {
                    std::uint32_t sum = 0;
                    for (int j = -2; j <= 2; ++j)
                        for (int i = -2; i <= 2; ++i)
                            sum += a[std::clamp(y + j, 0, bh - 1)][std::clamp(x + i, 0, bw - 1)][c];
                    b[y][x][c] = std::uint16_t(sum / 25);
                }
        std::memcpy(a, b, sizeof a);
    }
    constexpr int dark[3] = {20, 24, 38};
    for (int y = 0; y < kMenuHeight; ++y) {
        const int fy = std::max(0, y * 2 + 1 - k), y0 = fy / (2 * k), y1 = std::min(y0 + 1, bh - 1), ty = fy % (2 * k);
        for (int x = 0; x < kMenuWidth; ++x) {
            const int fx = std::max(0, x * 2 + 1 - k), x0 = fx / (2 * k), x1 = std::min(x0 + 1, bw - 1), tx = fx % (2 * k);
            std::uint32_t pixel = 0xFF000000u;
            for (int c = 0; c < 3; ++c) {
                const int top = a[y0][x0][c] * (2 * k - tx) + a[y0][x1][c] * tx,
                          bottom = a[y1][x0][c] * (2 * k - tx) + a[y1][x1][c] * tx;
                const int v = (top * (2 * k - ty) + bottom * ty) / (4 * k * k * 16);
                pixel |= std::uint32_t((v * 30 + dark[c] * 70) / 100) << (8 * c);
            }
            out[y * kMenuWidth + x] = pixel;
        }
    }
}

void menu_page(std::uint32_t* out, const std::uint32_t* backdrop, const MenuView& view) {
    std::memcpy(out, backdrop, std::size_t(kMenuWidth) * kMenuHeight * 4);
    UiCv canvas{out, kMenuWidth, kMenuHeight}, *cv = &canvas;
    ui_box(cv, 12, 10, kMenuWidth - 24, 66, 22, UI_RGBA(10, 12, 22, 130), UI_RGBA(10, 12, 22, 130));
    ui_box(cv, 18, 16, 54, 54, 17, UI_RGB(255, 214, 92), UI_RGB(250, 190, 48));
    ui_icon(cv, UI_I_GAME, 45, 43, 32, UI_INK);
    ui_text(cv, 88, 34, "Crystal Chronicles", 24, -1, UI_WHITE);
    ui_text(cv, 88, 58, "Jogo pausado", 15, -1, kSoft);

    ui_box(cv, kRowX - 6, kRowY - 6, kRowWidth + 12, kMenuRows * kRowHeight + 12, 20, kCard, kCard);
    const bool on[kMenuRows] = {view.fps, view.celsius, false};
    for (int n = 0; n < kMenuRows; ++n) {
        if (n && n != view.row && n - 1 != view.row)
            ui_fill(cv, kRowX + 18, kRowY + n * kRowHeight, kRowWidth - 36, 1, UI_RGBA(255, 255, 255, 20));
        if (n != view.row) row(cv, n, false, on[n]);
    }
    row(cv, view.row, true, on[view.row]);
    ui_text(cv, 30, 411, kRows[view.row].hint, ui_fit(kRows[view.row].hint, 17, 580), -1, kText);
    ui_fill(cv, 24, 438, kMenuWidth - 48, 1, UI_RGBA(255, 255, 255, 36));
    const int x = legend(cv, 26, "A", UI_RED, view.row == kRowQuit ? "Sair" : "Mudar");
    legend(cv, x, "B", UI_BLUE, "Voltar ao jogo");
    if (view.quitting) quit_box(cv);
}

void menu_meters(std::uint32_t* out, int fps, int celsius) {
    std::memset(out, 0, std::size_t(kMeterWidth) * kMeterHeight * 4);
    UiCv canvas{out, kMeterWidth, kMeterHeight}, *cv = &canvas;
    constexpr std::uint32_t good = UI_RGB(126, 226, 140), fair = UI_GOLD, bad = UI_RGB(255, 128, 118);
    int right = kMeterWidth;
    const auto pill = [&](const char* text, const char* unit, std::uint32_t colour) {
        const int value = ui_text_w(text, 19), w = value + 5 + ui_text_w(unit, 15) + 20;
        ui_box(cv, right - w, 1, w, 28, 10, UI_RGBA(10, 12, 22, 170), UI_RGBA(10, 12, 22, 170));
        ui_text(cv, right - w + 10, 15, text, 19, -1, colour);
        ui_text(cv, right - w + 10 + value + 5, 16, unit, 15, -1, kSoft);
        right -= w + 6;
    };
    char text[16];
    if (celsius >= 0) {
        std::snprintf(text, sizeof text, "%d", celsius);
        pill(text, "°C", celsius >= 82 ? bad : celsius >= 75 ? fair : good);
    }
    if (fps >= 0) {
        std::snprintf(text, sizeof text, "%d", fps);
        pill(text, "FPS", fps >= 28 ? good : fps >= 20 ? fair : bad);
    }
}
