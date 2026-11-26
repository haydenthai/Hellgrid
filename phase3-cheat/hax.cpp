// External ESP + aimbot for HELLGRID (this repo's game), for anti-cheat research.
// Shares no code with the game: everything it knows is in the offset table below.
// Build: make phase3
// Run:   sudo build/hax            (while build/doom is running in another terminal)
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <libproc.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

namespace hax {

// ---------------------------------------------------------------- Offsets
// Recovered from the arm64 binary (see phase2-reversing/README.md). They are specific to a
// build: re-check them after changing the game or compiler.
namespace off {
constexpr uint64_t G = 0x14000;  // game state, from the image base
// within G
constexpr uint64_t PlayerX = 0x00, PlayerY = 0x04, PlayerDir = 0x08, PlayerHp = 0x14, PlayerAmmo = 0x1C;
constexpr uint64_t Entities = 0x28, Doors = 0x40, Map = 0x58, Mode = 0x70;
// Entity
constexpr uint64_t EntStride = 0x40, EntType = 0x04, EntX = 0x08, EntY = 0x0C, EntHp = 0x14, EntAlive = 0x24;
// Door
constexpr uint64_t DoorStride = 0x14, DoorX = 0x00, DoorY = 0x04, DoorOpen = 0x08;
// libc++ std::string (Apple arm64)
constexpr uint64_t StrStride = 0x18, StrFlag = 0x17;
}  // namespace off

constexpr float PI = 3.14159265f;
constexpr float FOV = 70.0f * PI / 180.0f;
constexpr int MODE_PLAYING = 1;

// ---------------------------------------------------------------- Memory
struct Process {
    mach_port_t task = MACH_PORT_NULL;

    bool read(uint64_t addr, void* out, size_t n) const {
        mach_vm_size_t got = 0;
        return mach_vm_read_overwrite(task, addr, n, (mach_vm_address_t)out, &got) == KERN_SUCCESS && got == n;
    }
    template <class T> T get(uint64_t addr) const {
        T v{};
        read(addr, &v, sizeof v);
        return v;
    }
    template <class T> bool write(uint64_t addr, const T& v) const {
        return mach_vm_write(task, addr, (vm_offset_t)&v, sizeof v) == KERN_SUCCESS;
    }
    // Copy a std::vector's elements as raw bytes. A vector is {begin, end, capacity}.
    std::vector<uint8_t> vec(uint64_t addr, size_t stride, size_t maxCount) const {
        uint64_t begin = get<uint64_t>(addr), end = get<uint64_t>(addr + 8);
        if (!begin || end < begin || (end - begin) % stride || (end - begin) / stride > maxCount) return {};
        std::vector<uint8_t> bytes(end - begin);
        if (!bytes.empty() && !read(begin, bytes.data(), bytes.size())) bytes.clear();
        return bytes;
    }
    // ASLR moves the executable on each launch, so walk the memory regions
    // until one starts with the header of a main executable.
    uint64_t imageBase() const {
        mach_vm_address_t addr = 0;
        mach_vm_size_t size = 0;
        for (;;) {
            vm_region_basic_info_data_64_t info;
            mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
            mach_port_t object = MACH_PORT_NULL;
            if (mach_vm_region(task, &addr, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count,
                               &object) != KERN_SUCCESS)
                return 0;
            mach_header_64 h{};
            if (read(addr, &h, sizeof h) && h.magic == MH_MAGIC_64 && h.filetype == MH_EXECUTE) return addr;
            addr += size;
        }
    }
};

template <class T> static T field(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// ---------------------------------------------------------------- Snapshot
struct Ent { int type; float x, y; int hp; bool alive; };
struct DoorState { int x, y; float open; };
struct Snapshot {
    float x = 0, y = 0, dir = 0;
    int hp = 0, ammo = 0, mode = 0;
    std::vector<Ent> ents;
    std::vector<DoorState> doors;
    std::vector<std::string> map;
};

static bool isEnemy(int type) { return type >= 0 && type <= 2; }
static const char* typeName(int t) { return t == 0 ? "GRUNT" : t == 1 ? "GHOUL" : "BRUTE"; }

static bool takeSnapshot(const Process& p, uint64_t g, Snapshot& s) {
    s = Snapshot();
    uint8_t head[0x78];
    if (!p.read(g, head, sizeof head)) return false;
    s.x = field<float>(head + off::PlayerX);
    s.y = field<float>(head + off::PlayerY);
    s.dir = field<float>(head + off::PlayerDir);
    s.hp = field<int>(head + off::PlayerHp);
    s.ammo = field<int>(head + off::PlayerAmmo);
    s.mode = field<int>(head + off::Mode);
    // Reject values that cannot be right: usually a sign of stale offsets.
    if (!(std::fabs(s.dir) <= PI + 0.01f) || s.hp < 0 || s.hp > 100 || s.mode < 0 || s.mode > 3) return false;

    auto raw = p.vec(g + off::Entities, off::EntStride, 512);
    for (size_t i = 0; i < raw.size(); i += off::EntStride) {
        const uint8_t* e = raw.data() + i;
        s.ents.push_back({field<int>(e + off::EntType), field<float>(e + off::EntX), field<float>(e + off::EntY),
                          field<int>(e + off::EntHp), e[off::EntAlive] != 0});
    }
    raw = p.vec(g + off::Doors, off::DoorStride, 128);
    for (size_t i = 0; i < raw.size(); i += off::DoorStride) {
        const uint8_t* d = raw.data() + i;
        s.doors.push_back({field<int>(d + off::DoorX), field<int>(d + off::DoorY), field<float>(d + off::DoorOpen)});
    }
    raw = p.vec(g + off::Map, off::StrStride, 256);
    for (size_t i = 0; i < raw.size(); i += off::StrStride) {
        const uint8_t* str = raw.data() + i;
        std::string row;
        if (str[off::StrFlag] & 0x80) {  // long form: {pointer, size, capacity}
            uint64_t data = field<uint64_t>(str), len = field<uint64_t>(str + 8);
            if (len <= 512) {
                row.resize(len);
                if (len && !p.read(data, &row[0], len)) row.clear();
            }
        } else {  // short form: characters stored inline
            row.assign((const char*)str, std::min<size_t>(str[off::StrFlag], 22));
        }
        s.map.push_back(row);
    }
    return true;
}

static bool visible(const Snapshot& s, float tx, float ty) {
    float dx = tx - s.x, dy = ty - s.y;
    int steps = (int)(std::hypot(dx, dy) / 0.05f) + 1;
    for (int i = 1; i < steps; i++) {
        int x = (int)(s.x + dx * i / steps), y = (int)(s.y + dy * i / steps);
        if (y < 0 || y >= (int)s.map.size() || x < 0 || x >= (int)s.map[y].size()) return false;
        char c = s.map[y][x];
        if (c == '#' || c == 'B' || c == 'M') return false;
        if (c == 'D')
            for (const auto& d : s.doors)
                if (d.x == x && d.y == y && d.open < 0.5f) return false;
    }
    return true;
}

// ---------------------------------------------------------------- Aimbot
enum class AimMode { Off, Snap, Smooth };

static float angleTo(const Snapshot& s, const Ent& e) {
    return std::remainder(std::atan2(e.y - s.y, e.x - s.x) - s.dir, 2 * PI);
}

// Visible living enemy closest to the crosshair within maxAngle, or -1.
static int pickTarget(const Snapshot& s, float maxAngle) {
    int best = -1;
    float bestAngle = maxAngle;
    for (size_t i = 0; i < s.ents.size(); i++) {
        const Ent& e = s.ents[i];
        if (!e.alive || !isEnemy(e.type)) continue;
        float a = std::fabs(angleTo(s, e));
        if (a <= bestAngle && visible(s, e.x, e.y)) { best = (int)i; bestAngle = a; }
    }
    return best;
}

// Snap sets the exact angle; smooth turns toward it at a fixed rate (rad/s).
static float aimAt(const Snapshot& s, const Ent& e, AimMode mode, float dt) {
    float delta = angleTo(s, e);
    if (mode == AimMode::Smooth) delta = std::max(-4.0f * dt, std::min(4.0f * dt, delta));
    return std::remainder(s.dir + delta, 2 * PI);
}

// ---------------------------------------------------------------- ESP view
struct Canvas {
    int w, h;
    std::vector<char> ch;
    std::vector<int> color;
    Canvas(int w_, int h_) : w(w_), h(h_), ch((size_t)w_ * h_, ' '), color((size_t)w_ * h_, 7) {}
    void put(int x, int y, char c, int col) {
        if (x >= 0 && y >= 0 && x < w && y < h) { ch[(size_t)y * w + x] = c; color[(size_t)y * w + x] = col; }
    }
    void text(int x, int y, const std::string& s, int col) {
        for (size_t i = 0; i < s.size(); i++) put(x + (int)i, y, s[i], col);
    }
    std::string encode() const {
        std::string out = "\x1b[H";
        int last = -1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                size_t i = (size_t)y * w + x;
                if (color[i] != last) { last = color[i]; out += "\x1b[38;5;" + std::to_string(last) + "m"; }
                out += ch[i];
            }
            if (y + 1 < h) out += "\r\n";
        }
        return out + "\x1b[0m";
    }
};

// World-to-screen: rotate into camera space, then divide by depth.
static void drawEsp(const Snapshot& s, Canvas& c, int target) {
    int viewH = c.h - 3, horizon = viewH / 2;
    float fx = (c.w / 2.0f) / std::tan(FOV / 2), fy = fx * 0.5f;
    float cs = std::cos(s.dir), sn = std::sin(s.dir);

    // Radar first so ESP boxes stay readable on top.
    int radarX = c.w - 41;
    for (int y = 0; y < (int)s.map.size() && y < viewH; y++)
        for (int x = 0; x < (int)s.map[y].size(); x++) {
            char t = s.map[y][x];
            c.put(radarX + x, y + 1, t == '.' ? ' ' : t, 238);
        }
    c.put(radarX + (int)s.x, (int)s.y + 1, '@', 51);

    for (size_t i = 0; i < s.ents.size(); i++) {
        const Ent& e = s.ents[i];
        if (!e.alive || !isEnemy(e.type)) continue;
        bool seen = visible(s, e.x, e.y);
        int col = (int)i == target ? 226 : seen ? 46 : 196;
        c.put(radarX + (int)e.x, (int)e.y + 1, typeName(e.type)[0], col);

        float rx = e.x - s.x, ry = e.y - s.y;
        float depth = rx * cs + ry * sn, lateral = -rx * sn + ry * cs;
        if (depth <= 0.2f) continue;  // behind the camera
        float worldH = e.type == 2 ? 0.95f : e.type == 1 ? 0.7f : 0.75f;
        int cx = (int)(c.w / 2 + fx * lateral / depth);
        if (cx < 0 || cx >= c.w) continue;
        int bottom = (int)(horizon + 0.5f * fy / depth), top = (int)(bottom - fy * worldH / depth);
        int half = std::max(1, (int)(fy * worldH / depth * 0.7f));
        int y0 = std::max(1, top), y1 = std::max(y0 + 1, std::min(viewH - 1, bottom));
        for (int x = cx - half; x <= cx + half; x++) { c.put(x, y0, '-', col); c.put(x, y1, '-', col); }
        for (int y = y0; y <= y1; y++) { c.put(cx - half, y, '|', col); c.put(cx + half, y, '|', col); }
        char label[64];
        std::snprintf(label, sizeof label, "%s %dhp %.1fm", typeName(e.type), e.hp, std::hypot(rx, ry));
        c.text(cx - half, y0 - 1, label, col);
    }
    c.put(c.w / 2, horizon, '+', 231);
}

}  // namespace hax

// ---------------------------------------------------------------- Main
#ifndef HAX_NO_MAIN
static volatile std::sig_atomic_t stopFlag = 0;
static void handleSignal(int) { stopFlag = 1; }

static pid_t findGame() {
    std::vector<pid_t> pids(8192);
    int n = proc_listallpids(pids.data(), (int)(pids.size() * sizeof(pid_t)));
    for (int i = 0; i < n; i++) {
        char name[256] = {};
        proc_name(pids[i], name, sizeof name);
        if (std::strcmp(name, "doom") == 0) return pids[i];
    }
    return 0;
}

int main(int argc, char** argv) {
    using namespace hax;
    pid_t pid = argc > 1 ? (pid_t)std::atoi(argv[1]) : findGame();
    if (pid <= 0) { std::fprintf(stderr, "Game not found. Start ./doom first, or pass its PID.\n"); return 1; }

    Process proc;
    kern_return_t kr = task_for_pid(mach_task_self(), pid, &proc.task);
    if (kr != KERN_SUCCESS) {
        std::fprintf(stderr, "task_for_pid(%d) failed: %s. Run with sudo.\n", pid, mach_error_string(kr));
        return 1;
    }
    uint64_t base = proc.imageBase();
    if (!base) { std::fprintf(stderr, "Could not locate the executable image.\n"); return 1; }
    uint64_t g = base + off::G;

    termios saved{};
    bool tty = tcgetattr(STDIN_FILENO, &saved) == 0;
    if (tty) {
        termios raw = saved;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    }
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    std::printf("\x1b[?1049h\x1b[?25l\x1b[?7l\x1b[2J");

    AimMode aim = AimMode::Off;
    float maxAngle = 25.0f * PI / 180.0f;
    const float dt = 1.0f / 120;
    int frame = 0;
    while (!stopFlag) {
        char key = 0;
        if (read(STDIN_FILENO, &key, 1) == 1) {
            if (key == 'q') break;
            if (key == 't') aim = (AimMode)(((int)aim + 1) % 3);
            if (key == '[') maxAngle = std::max(5 * PI / 180, maxAngle - 5 * PI / 180);
            if (key == ']') maxAngle = std::min(PI, maxAngle + 5 * PI / 180);
        }
        Snapshot s;
        bool ok = takeSnapshot(proc, g, s);
        int target = -1;
        if (ok && s.mode == MODE_PLAYING && aim != AimMode::Off) {
            target = pickTarget(s, maxAngle);
            if (target >= 0) proc.write<float>(g + off::PlayerDir, aimAt(s, s.ents[target], aim, dt));
        }
        if (frame++ % 4 == 0) {  // aim at ~120 Hz, draw at ~30 Hz
            winsize ws{};
            ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws);
            Canvas c(ws.ws_col ? ws.ws_col : 120, ws.ws_row ? ws.ws_row : 40);
            char line[256];
            if (ok) {
                drawEsp(s, c, target);
                std::snprintf(line, sizeof line, "pid %d  base 0x%llx  G 0x%llx  pos %.2f,%.2f  dir %.3f  hp %d  ammo %d",
                              pid, (unsigned long long)base, (unsigned long long)g, s.x, s.y, s.dir, s.hp, s.ammo);
                c.text(0, c.h - 2, line, 250);
            } else {
                c.text(0, 0, "Cannot read valid game state: game closed, or offsets are stale.", 196);
            }
            const char* names[] = {"OFF", "SNAP", "SMOOTH"};
            std::snprintf(line, sizeof line, "[t] aimbot: %s   [ ] aim FOV: +/-%.0f deg   [q] quit", names[(int)aim],
                          maxAngle * 180 / PI);
            c.text(0, c.h - 1, line, 226);
            std::string out = c.encode();
            std::fwrite(out.data(), 1, out.size(), stdout);
            std::fflush(stdout);
        }
        usleep((useconds_t)(dt * 1e6));
    }
    std::printf("\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l");
    if (tty) tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
    return 0;
}
#endif
