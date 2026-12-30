#include "menu.hpp"
#include "menu_draw.hpp"

#include <SDL.h>
#include <GLES3/gl31.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

std::uint64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string read_line(const std::string& path) {
    char line[64] = {};
    if (FILE* f = std::fopen(path.c_str(), "r")) {
        if (!std::fgets(line, sizeof line, f)) line[0] = 0;
        std::fclose(f);
    }
    line[std::strcspn(line, "\n")] = 0;
    return line;
}

// The processor's sensor, or the first one that answers; -1 without any.
int celsius_now() {
    static const std::string path = [] {
        std::string first;
        for (int n = 0; n < 16; ++n) {
            const std::string zone = "/sys/class/thermal/thermal_zone" + std::to_string(n);
            if (read_line(zone + "/temp").empty()) continue;
            const std::string type = read_line(zone + "/type");
            if (type.find("cpu") != std::string::npos || type.find("soc") != std::string::npos) return zone + "/temp";
            if (first.empty()) first = zone + "/temp";
        }
        return first;
    }();
    if (path.empty()) return -1;
    const int value = std::atoi(read_line(path).c_str());
    const int celsius = value > 1000 ? (value + 500) / 1000 : value;
    return celsius > 0 && celsius < 150 ? celsius : -1;
}

struct Rect {
    int left, bottom, width, height;
};

// GL objects of the thread that shows the frames.
class Painter {
public:
    // Texture size w x h, drawn over r; pixels is null when the texture still holds them.
    void draw(int slot, const std::uint32_t* pixels, int w, int h, Rect r, bool blend) {
        if (!program_ && !build()) return;
        glActiveTexture(GL_TEXTURE0);
        glBindSampler(0, 0);
        glBindTexture(GL_TEXTURE_2D, textures_[slot]);
        if (pixels) {
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            if (!sized_[slot]) {
                sized_[slot] = true;
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
                for (GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_LINEAR);
                for (GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
            }
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
        glViewport(r.left, r.bottom, r.width, r.height);
        if (blend) {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        }
        glUseProgram(program_);
        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (blend) glDisable(GL_BLEND);
    }

private:
    bool build() {
        if (failed_) return false;
        const char* vertex = "#version 310 es\nout highp vec2 uv;void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1);"
                             "uv=vec2(p.x,1.0-p.y);gl_Position=vec4(p*2.0-1.0,0.0,1.0);}";
        const char* fragment = "#version 310 es\nprecision mediump float;in highp vec2 uv;uniform sampler2D image;"
                               "layout(location=0)out vec4 color;void main(){color=texture(image,uv);}";
        const GLuint program = glCreateProgram();
        for (const auto& [kind, source] : {std::pair{GL_VERTEX_SHADER, vertex}, std::pair{GL_FRAGMENT_SHADER, fragment}}) {
            const GLuint shader = glCreateShader(kind);
            glShaderSource(shader, 1, &source, nullptr);
            glCompileShader(shader);
            glAttachShader(program, shader);
            glDeleteShader(shader);
        }
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char text[512] = {};
            glGetProgramInfoLog(program, sizeof text, nullptr, text);
            std::fprintf(stderr, "Menu: cannot draw (%s)\n", text);
            glDeleteProgram(program);
            failed_ = true;
            return false;
        }
        glGenTextures(2, textures_);
        glGenVertexArrays(1, &vao_);
        program_ = program;
        return true;
    }
    GLuint program_ = 0, vao_ = 0, textures_[2] = {};
    bool sized_[2] = {}, failed_ = false;
};

// Events come on the game's thread, frame() on the one that shows the frames.
class FnMenu final : public gcrt::GameMenu {
public:
    FnMenu() {
        char path[4096];
        const ssize_t size = readlink("/proc/self/exe", path, sizeof path);
        const std::string exe(path, size > 0 ? std::size_t(size) : 0);
        folder_ = exe.substr(0, exe.rfind('/') + 1) + "conf";
        if (FILE* f = std::fopen((folder_ + "/menu.ini").c_str(), "r")) {
            char line[64];
            int on = 0;
            while (std::fgets(line, sizeof line, f)) {
                if (std::sscanf(line, "fps=%d", &on) == 1) view_.fps = on;
                if (std::sscanf(line, "temperatura=%d", &on) == 1) view_.celsius = on;
            }
            std::fclose(f);
        }
        meters_ = view_.fps || view_.celsius;
    }

    void event(const SDL_Event& e) override {
        if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
            const auto b = SDL_GameControllerButton(e.cbutton.button);
            if (opens(b, e.cbutton.which)) {
                // A tap, so that the system's shortcuts with this button don't open it.
                if (e.type == SDL_CONTROLLERBUTTONDOWN) tap_ = now_ms();
                else if (tap_ && now_ms() - tap_ < 700) toggle();
                if (e.type == SDL_CONTROLLERBUTTONUP) tap_ = 0;
                return;
            }
            tap_ = 0;
            if (e.type == SDL_CONTROLLERBUTTONDOWN && open_) button(b);
        } else if (e.type == SDL_CONTROLLERAXISMOTION && e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            const int way = e.caxis.value > 20000 ? 1 : e.caxis.value < -20000 ? -1 : 0;
            if (way == stick_ || (!way && std::abs(e.caxis.value) > 10000)) return;
            stick_ = way;
            if (open_ && way) button(way > 0 ? SDL_CONTROLLER_BUTTON_DPAD_DOWN : SDL_CONTROLLER_BUTTON_DPAD_UP);
        } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
            switch (e.key.keysym.sym) {
            case SDLK_F1: toggle(); break;
            case SDLK_UP: if (open_) button(SDL_CONTROLLER_BUTTON_DPAD_UP); break;
            case SDLK_DOWN: if (open_) button(SDL_CONTROLLER_BUTTON_DPAD_DOWN); break;
            case SDLK_RETURN: if (open_) button(SDL_CONTROLLER_BUTTON_B); break;
            case SDLK_BACKSPACE: if (open_) button(SDL_CONTROLLER_BUTTON_A); break;
            default: break;
            }
        }
    }

    bool open() const override { return open_; }
    bool quit() const override { return quit_; }

    bool redraw() override {
        // With the game still (loading, or its own pause) the meters go on.
        if (!changed_.exchange(false) && !(meters_ && !open_ && now_ms() - shown_at_ > 1100)) return false;
        repeated_ = true;
        return true;
    }

    void frame(int width, int height) override {
        const std::uint64_t now = now_ms();
        shown_at_ = now;
        if (!repeated_.exchange(false)) ++frames_;
        const int w = std::min(width, height * 4 / 3), h = w * 3 / 4;
        const Rect game{(width - w) / 2, (height - h) / 2, w, h};
        MenuView view;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            view = view_;
        }
        if (open_) {
            const bool first = !had_menu_;
            if (first) take_backdrop(game);
            had_menu_ = true;
            page_.resize(backdrop_.size());
            menu_page(page_.data(), backdrop_.data(), view);
            painter_.draw(0, page_.data(), kMenuWidth, kMenuHeight, game, false);
            since_ = 0;
            return;
        }
        had_menu_ = false;
        if (!meters_) {
            since_ = 0;
            return;
        }
        if (!since_) { // the first second has no count yet
            since_ = now;
            frames_ = 0;
            fps_ = -1;
            celsius_ = view.celsius ? celsius_now() : -1;
            drawn_ = false;
        } else if (now - since_ >= 1000) {
            fps_ = view.fps ? int((frames_ * 1000 + (now - since_) / 2) / (now - since_)) : -1;
            celsius_ = view.celsius ? celsius_now() : -1;
            since_ = now;
            frames_ = 0;
            drawn_ = false;
        }
        if (!drawn_) {
            strip_.resize(std::size_t(kMeterWidth) * kMeterHeight);
            menu_meters(strip_.data(), fps_, celsius_);
        }
        const int mw = kMeterWidth * w / kMenuWidth, mh = kMeterHeight * h / kMenuHeight, gap = 8 * w / kMenuWidth;
        painter_.draw(1, drawn_ ? nullptr : strip_.data(), kMeterWidth, kMeterHeight,
                      {game.left + w - mw - gap, game.bottom + h - mh - gap, mw, mh}, true);
        drawn_ = true;
    }

private:
    static bool opens(SDL_GameControllerButton b, SDL_JoystickID which) {
        if (b == SDL_CONTROLLER_BUTTON_GUIDE) return true;
        // The game has no use for SELECT; on consoles without a Fn button it opens the menu.
        if (b != SDL_CONTROLLER_BUTTON_BACK) return false;
        SDL_GameController* pad = SDL_GameControllerFromInstanceID(which);
        return pad && SDL_GameControllerGetBindForButton(pad, SDL_CONTROLLER_BUTTON_GUIDE).bindType ==
                          SDL_CONTROLLER_BINDTYPE_NONE;
    }
    void toggle() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!open_) view_.row = kRowFps;
        view_.quitting = false;
        open_ = !open_;
        changed_ = true;
    }
    // By position: the right button is this console's A, the bottom one its B.
    void button(SDL_GameControllerButton b) {
        const bool yes = b == SDL_CONTROLLER_BUTTON_B, no = b == SDL_CONTROLLER_BUTTON_A;
        std::lock_guard<std::mutex> lock(mutex_);
        changed_ = true;
        if (view_.quitting) {
            if (yes) quit_ = true;
            if (no) view_.quitting = false;
            return;
        }
        const bool side = b == SDL_CONTROLLER_BUTTON_DPAD_LEFT || b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
        if (b == SDL_CONTROLLER_BUTTON_DPAD_UP) view_.row = (view_.row + kMenuRows - 1) % kMenuRows;
        else if (b == SDL_CONTROLLER_BUTTON_DPAD_DOWN) view_.row = (view_.row + 1) % kMenuRows;
        else if (no) open_ = false;
        else if (view_.row == kRowQuit) view_.quitting = yes;
        else if (yes || side) {
            bool& on = view_.row == kRowFps ? view_.fps : view_.celsius;
            on = !on;
            meters_ = view_.fps || view_.celsius;
            save();
        }
    }
    void save() const {
        mkdir(folder_.c_str(), 0755);
        const std::string path = folder_ + "/menu.ini", next = path + ".new";
        FILE* f = std::fopen(next.c_str(), "w");
        if (!f) return;
        const bool written = std::fprintf(f, "fps=%d\ntemperatura=%d\n", view_.fps, view_.celsius) > 0;
        if (std::fclose(f) == 0 && written) std::rename(next.c_str(), path.c_str());
    }
    // The frame the game just drew, before the menu covers it.
    void take_backdrop(Rect r) {
        std::vector<std::uint32_t> read(std::size_t(r.width) * r.height), game(std::size_t(kMenuWidth) * kMenuHeight);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(r.left, r.bottom, r.width, r.height, GL_RGBA, GL_UNSIGNED_BYTE, read.data());
        for (int y = 0; y < kMenuHeight; ++y)
            for (int x = 0; x < kMenuWidth; ++x)
                game[std::size_t(y) * kMenuWidth + x] =
                    read[std::size_t(r.height - 1 - y * r.height / kMenuHeight) * r.width + x * r.width / kMenuWidth];
        backdrop_.resize(game.size());
        menu_backdrop(game.data(), backdrop_.data());
    }

    std::mutex mutex_; // view_
    MenuView view_;
    std::atomic<bool> open_{false}, quit_{false}, changed_{false}, repeated_{false}, meters_{false};
    std::atomic<std::uint64_t> shown_at_{0};
    std::string folder_;
    std::uint64_t tap_ = 0;
    int stick_ = 0;
    // Only the thread that shows the frames:
    Painter painter_;
    std::vector<std::uint32_t> backdrop_, page_, strip_;
    bool had_menu_ = false, drawn_ = false;
    std::uint64_t since_ = 0;
    unsigned frames_ = 0;
    int fps_ = -1, celsius_ = -1;
};

} // namespace

gcrt::GameMenu* fn_menu() {
    static FnMenu* menu = new FnMenu; // the threads outlive main's statics
    return menu;
}
