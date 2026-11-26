// HELLGRID: an ASCII raycasting shooter for the terminal.
// Build: g++ -std=c++17 -O2 -o doom main.cpp
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

constexpr float PI = 3.14159265f;
constexpr float FOV = 70.0f * PI / 180.0f;
constexpr float PLAYER_RADIUS = 0.22f;
constexpr int HUD_ROWS = 4;

// ============================================================ Level
// # stone  B brick  M metal  D door  X exit pad  ~ sludge  P start
// z grunt  g ghoul  b brute  h health  a ammo  S scattergun
static const char* LEVEL[] = {
    "########################################",
    "#........############..................#",
    "#........############..##........##..g.#",
    "#..P.....D.............................#",
    "#........#.....z.......................#",
    "#.....a..#####.#####....~~~~...........#",
    "#........###.....###...~~~~~~.....z....#",
    "############..h..###...~~~~~~..........#",
    "############...g.###....~~~~....##.....#",
    "######################..##......##..a..#",
    "####################.............z.....#",
    "##########################D########D####",
    "#BBBBBBBBBBBBBBBBBBBBBBBB..BBB###.....##",
    "#B.......BB.......BBBBBBB..BBB###.....##",
    "#B..S....BB..z.....BBBBBB..BBB###..b..##",
    "#B.......D................BBBB###.....##",
    "#B..a....BB.....h..BBBBBBBBBBB###h...a##",
    "#B.......BB..g.....BBBBBBBBBBB####...###",
    "#BBBBBBBBBBBBBBBBBBBBBBBBBBBBBMMMMMDMMMM",
    "##############################M.......MM",
    "##############################M..g....MM",
    "##############################M......XMM",
    "##############################MMMMMMMMMM",
};
constexpr int MAP_H = sizeof(LEVEL) / sizeof(LEVEL[0]);
constexpr int MAP_W = 40;

// ============================================================ Game state
enum class EType { Grunt, Ghoul, Brute, Health, Ammo, Scattergun, Fireball };
enum class AIState { Idle, Chase, Attack, Pain, Dead };
enum class Mode { Title, Playing, Dead, Complete };

struct Entity {
    int id = 0;
    EType type = EType::Grunt;
    float x = 0, y = 0, angle = 0;
    int hp = 0;
    AIState state = AIState::Idle;
    float stateTimer = 0, attackCd = 0;
    bool alive = true;             // false: dead enemy, taken pickup, spent fireball
    float vx = 0, vy = 0;          // fireball velocity
    float goalX = 0, goalY = 0;    // path waypoint
    float repathTimer = 0, animTime = 0;
};

struct Player {
    float x = 1.5f, y = 1.5f, dir = 0, planeX = 0, planeY = 0;
    int hp = 100, armor = 25, ammo = 40;
    int weapon = 1;                // 1 pistol, 2 scattergun
    bool hasScattergun = false;
};

struct Door { int x, y; float open = 0, timer = 0; bool opening = false; };

struct GameState {
    Player player;
    std::vector<Entity> entities;
    std::vector<Door> doors;
    std::vector<std::string> map;
    Mode mode = Mode::Title;
    std::string message;
    float messageTimer = 0, damageFlash = 0, muzzleFlash = 0, fireCd = 0;
    float time = 0, bob = 0, sludgeTimer = 0;
    int kills = 0, totalEnemies = 0, nextId = 1;
    bool showMap = true;
    std::mt19937 rng{1337};
};

static GameState G;

// ============================================================ Hooks
// Points where a later phase can observe the game. In the normal build they do
// nothing. phase4-detection/doom_ac.cpp defines WITH_ANTICHEAT and fills them in.
struct Screen;
#ifdef WITH_ANTICHEAT
static void hookStart();                             // interactive game starting
static void hookReset();                             // new run
static void hookShot(const GameState& g);            // a weapon is firing
static void hookBeforeAim(const GameState& g);       // before input changes aim
static void hookAfterAim(float computedDir);         // the aim the game computed
static void hookDraw(Screen& s);                     // after the HUD is drawn
#else
static inline void hookStart() {}
static inline void hookReset() {}
static inline void hookShot(const GameState&) {}
static inline void hookBeforeAim(const GameState&) {}
static inline void hookAfterAim(float) {}
static inline void hookDraw(Screen&) {}
#endif

struct PlayerInput {
    float forward = 0, strafe = 0, turn = 0;
    bool fire = false, use = false;
    int selectWeapon = 0;
};

static float frand() { return std::uniform_real_distribution<float>(0.f, 1.f)(G.rng); }

static bool isEnemy(EType t) { return t == EType::Grunt || t == EType::Ghoul || t == EType::Brute; }

static void say(const std::string& m) { G.message = m; G.messageTimer = 2.5f; }

static char tileAt(int x, int y) {
    if (x < 0 || y < 0 || x >= MAP_W || y >= MAP_H) return '#';
    return G.map[y][x];
}

static Door* doorAt(int x, int y) {
    for (auto& d : G.doors)
        if (d.x == x && d.y == y) return &d;
    return nullptr;
}

static bool isWallChar(char c) { return c == '#' || c == 'B' || c == 'M'; }

static bool solidTile(int x, int y) {
    char c = tileAt(x, y);
    if (c == 'D') { Door* d = doorAt(x, y); return !d || d->open < 0.85f; }
    return isWallChar(c);
}

static bool blockedByWall(float x, float y, float r) {
    for (int ty = (int)std::floor(y - r); ty <= (int)std::floor(y + r); ty++)
        for (int tx = (int)std::floor(x - r); tx <= (int)std::floor(x + r); tx++)
            if (solidTile(tx, ty)) return true;
    return false;
}

static float radiusOf(EType t) { return t == EType::Brute ? 0.38f : t == EType::Ghoul ? 0.28f : 0.26f; }

// True if moving from (ox,oy) to (x,y) pushes into a living body.
static bool blockedByBody(const Entity* self, float ox, float oy, float x, float y, float r) {
    auto pushes = [&](float bx, float by, float br) {
        float nd = std::hypot(x - bx, y - by);
        return nd < r + br && nd < std::hypot(ox - bx, oy - by);
    };
    for (const auto& e : G.entities)
        if (&e != self && e.alive && isEnemy(e.type) && pushes(e.x, e.y, radiusOf(e.type))) return true;
    return self && pushes(G.player.x, G.player.y, PLAYER_RADIUS);
}

// Move one axis at a time so bodies slide along walls.
static void tryMove(const Entity* self, float& x, float& y, float dx, float dy, float r) {
    if (!blockedByWall(x + dx, y, r) && !blockedByBody(self, x, y, x + dx, y, r)) x += dx;
    if (!blockedByWall(x, y + dy, r) && !blockedByBody(self, x, y, x, y + dy, r)) y += dy;
}

static bool lineOfSight(float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    int steps = (int)(len / 0.05f) + 1;
    for (int i = 1; i < steps; i++) {
        float t = (float)i / steps;
        int tx = (int)(x0 + dx * t), ty = (int)(y0 + dy * t);
        char c = tileAt(tx, ty);
        if (isWallChar(c)) return false;
        if (c == 'D') { Door* d = doorAt(tx, ty); if (!d || d->open < 0.5f) return false; }
    }
    return true;
}

// Breadth-first search from (sx,sy) to (gx,gy). Doors count as passable.
// Returns false if unreachable; nx,ny receive the first step.
static bool bfsStep(int sx, int sy, int gx, int gy, int& nx, int& ny) {
    std::vector<int> prev(MAP_W * MAP_H, -1), queue;
    int start = sy * MAP_W + sx, goal = gy * MAP_W + gx;
    prev[start] = start;
    queue.push_back(start);
    for (size_t head = 0; head < queue.size() && prev[goal] < 0; head++) {
        int cur = queue[head];
        const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (auto& d : dirs) {
            int x = cur % MAP_W + d[0], y = cur / MAP_W + d[1];
            if (isWallChar(tileAt(x, y))) continue;
            int n = y * MAP_W + x;
            if (prev[n] < 0) { prev[n] = cur; queue.push_back(n); }
        }
    }
    if (prev[goal] < 0) return false;
    int step = goal;
    while (step != start && prev[step] != start) step = prev[step];
    nx = step % MAP_W;
    ny = step / MAP_W;
    return true;
}

static void updateCamera() {
    Player& p = G.player;
    float half = std::tan(FOV / 2);
    p.planeX = -std::sin(p.dir) * half;
    p.planeY = std::cos(p.dir) * half;
}

static Entity makeEntity(EType t, float x, float y) {
    Entity e;
    e.id = G.nextId++;
    e.type = t;
    e.x = x;
    e.y = y;
    e.hp = t == EType::Grunt ? 30 : t == EType::Ghoul ? 60 : t == EType::Brute ? 150 : 1;
    return e;
}

static void resetGame() {
    bool showMap = G.showMap;
    G = GameState();
    G.showMap = showMap;
    hookReset();
    for (int y = 0; y < MAP_H; y++) {
        std::string row = LEVEL[y];
        row.resize(MAP_W, '#');
        for (int x = 0; x < MAP_W; x++) {
            char c = row[x];
            float cx = x + 0.5f, cy = y + 0.5f;
            const char* codes = "zgbhaS";
            const char* found = std::strchr(codes, c);
            if (c == 'P') { G.player.x = cx; G.player.y = cy; row[x] = '.'; }
            else if (c == 'D') G.doors.push_back({x, y});
            else if (c && found) {
                EType t = (EType)(found - codes);
                G.entities.push_back(makeEntity(t, cx, cy));
                if (isEnemy(t)) G.totalEnemies++;
                row[x] = '.';
            }
        }
        G.map.push_back(row);
    }
    updateCamera();
}

// ============================================================ Simulation
static void damagePlayer(int amount) {
    Player& p = G.player;
    int absorbed = std::min(p.armor, amount / 3);
    p.armor -= absorbed;
    p.hp -= amount - absorbed;
    G.damageFlash = 0.25f;
    if (p.hp <= 0) { p.hp = 0; G.mode = Mode::Dead; }
}

static void damageEnemy(Entity& e, int amount) {
    if (!e.alive) return;
    e.hp -= amount;
    if (e.hp <= 0) {
        e.hp = 0;
        e.alive = false;
        e.state = AIState::Dead;
        G.kills++;
    } else if (e.type != EType::Brute || frand() < 0.3f) {
        e.state = AIState::Pain;
        e.stateTimer = 0.2f;
    } else if (e.state == AIState::Idle) {
        e.state = AIState::Chase;
    }
}

static void openDoor(Door& d) { d.opening = true; d.timer = 4.0f; }

static void fireWeapon() {
    Player& p = G.player;
    int cost = p.weapon == 2 ? 2 : 1;
    if (G.fireCd > 0) return;
    if (p.ammo < cost) { say("OUT OF AMMO"); G.fireCd = 0.3f; return; }
    p.ammo -= cost;
    G.fireCd = p.weapon == 2 ? 0.9f : 0.35f;
    G.muzzleFlash = 0.12f;
    hookShot(G);
    int pellets = p.weapon == 2 ? 5 : 1;
    for (int i = 0; i < pellets; i++) {
        float spread = p.weapon == 2 ? (frand() - 0.5f) * 0.16f : (frand() - 0.5f) * 0.015f;
        float shot = p.dir + spread;
        Entity* best = nullptr;
        float bestDist = 1e9f;
        for (auto& e : G.entities) {
            if (!e.alive || !isEnemy(e.type)) continue;
            float dx = e.x - p.x, dy = e.y - p.y, dist = std::hypot(dx, dy);
            float off = std::remainder(std::atan2(dy, dx) - shot, 2 * PI);
            if (std::fabs(off) > std::atan2(radiusOf(e.type), dist)) continue;
            if (dist < bestDist && lineOfSight(p.x, p.y, e.x, e.y)) { best = &e; bestDist = dist; }
        }
        if (best) damageEnemy(*best, p.weapon == 2 ? 8 + (int)(frand() * 8) : 12 + (int)(frand() * 10));
    }
    // Gunfire wakes nearby enemies.
    for (auto& e : G.entities)
        if (e.alive && isEnemy(e.type) && e.state == AIState::Idle && std::hypot(e.x - p.x, e.y - p.y) < 8.0f)
            e.state = AIState::Chase;
}

// The only path by which player intent changes the game.
static void applyInput(const PlayerInput& in, float dt) {
    Player& p = G.player;
    hookBeforeAim(G);
    float turned = std::remainder(p.dir + in.turn * 2.4f * dt, 2 * PI);
    p.dir = turned;
    hookAfterAim(turned);
    updateCamera();
    float fx = std::cos(p.dir), fy = std::sin(p.dir);
    float mx = fx * in.forward - fy * in.strafe, my = fy * in.forward + fx * in.strafe;
    float len = std::hypot(mx, my);
    if (len > 0.01f) {
        float step = 3.4f * dt / std::max(1.0f, len);
        tryMove(nullptr, p.x, p.y, mx * step, my * step, PLAYER_RADIUS);
        G.bob += dt * 9.0f;
    }
    if (in.selectWeapon == 1) p.weapon = 1;
    if (in.selectWeapon == 2) {
        if (p.hasScattergun) p.weapon = 2;
        else say("NO SCATTERGUN YET");
    }
    if (in.use)
        for (auto& d : G.doors)
            if (std::hypot(d.x + 0.5f - p.x, d.y + 0.5f - p.y) < 2.0f) openDoor(d);
    if (in.fire) fireWeapon();
}

static void updateEnemy(Entity& e, float dt) {
    Player& p = G.player;
    float dx = p.x - e.x, dy = p.y - e.y, dist = std::hypot(dx, dy);
    bool sees = dist < 16.0f && lineOfSight(e.x, e.y, p.x, p.y);
    e.attackCd = std::max(0.0f, e.attackCd - dt);
    float range = e.type == EType::Ghoul ? 0.95f : e.type == EType::Grunt ? 7.0f : 9.0f;

    switch (e.state) {
    case AIState::Idle:
        if (sees && dist < 11.0f) {
            e.state = AIState::Chase;
            e.attackCd = 0.6f;  // reaction time
        }
        break;
    case AIState::Pain:
        if ((e.stateTimer -= dt) <= 0) e.state = AIState::Chase;
        break;
    case AIState::Attack:
        if ((e.stateTimer -= dt) > 0) break;
        if (e.type == EType::Ghoul) {
            if (dist < 1.2f) damagePlayer(8 + (int)(frand() * 8));
        } else if (e.type == EType::Grunt) {
            if (sees && frand() < std::max(0.2f, 0.85f - dist * 0.08f)) damagePlayer(4 + (int)(frand() * 7));
        }
        e.state = AIState::Chase;
        e.attackCd = e.type == EType::Ghoul ? 0.8f : e.type == EType::Grunt ? 1.4f : 2.0f;
        break;
    case AIState::Chase: {
        e.animTime += dt;
        if (sees && dist < range && e.attackCd <= 0) {
            e.state = AIState::Attack;
            e.stateTimer = 0.4f;
            break;
        }
        float tx = p.x, ty = p.y;
        bool direct = sees && dist < 5.0f;
        if (!direct) {
            if ((e.repathTimer -= dt) <= 0 || std::hypot(e.goalX - e.x, e.goalY - e.y) < 0.15f) {
                int nx, ny;
                if (bfsStep((int)e.x, (int)e.y, (int)p.x, (int)p.y, nx, ny)) {
                    e.goalX = nx + 0.5f;
                    e.goalY = ny + 0.5f;
                }
                e.repathTimer = 0.5f;
            }
            tx = e.goalX;
            ty = e.goalY;
        }
        e.angle = std::atan2(ty - e.y, tx - e.x);
        if (Door* d = doorAt((int)(e.x + std::cos(e.angle) * 0.7f), (int)(e.y + std::sin(e.angle) * 0.7f)))
            openDoor(*d);
        float speed = e.type == EType::Ghoul ? 2.1f : e.type == EType::Grunt ? 1.3f : 0.8f;
        if (!(sees && dist < 0.8f))
            tryMove(&e, e.x, e.y, std::cos(e.angle) * speed * dt, std::sin(e.angle) * speed * dt, radiusOf(e.type) * 0.8f);
        break;
    }
    case AIState::Dead:
        break;
    }
}

static void update(const PlayerInput& in, float dt) {
    if (G.mode != Mode::Playing) return;
    Player& p = G.player;
    G.time += dt;
    G.fireCd = std::max(0.0f, G.fireCd - dt);
    G.muzzleFlash = std::max(0.0f, G.muzzleFlash - dt);
    G.damageFlash = std::max(0.0f, G.damageFlash - dt);
    G.messageTimer = std::max(0.0f, G.messageTimer - dt);
    applyInput(in, dt);

    for (auto& d : G.doors) {
        bool occupied = std::hypot(d.x + 0.5f - p.x, d.y + 0.5f - p.y) < 1.4f;
        for (const auto& e : G.entities)
            if (e.alive && isEnemy(e.type) && std::hypot(d.x + 0.5f - e.x, d.y + 0.5f - e.y) < 1.0f) occupied = true;
        if (occupied) openDoor(d);
        if (d.opening) {
            d.open = std::min(1.0f, d.open + dt * 2.0f);
            if ((d.timer -= dt) <= 0) d.opening = false;
        } else {
            d.open = std::max(0.0f, d.open - dt * 1.5f);
        }
    }

    std::vector<Entity> spawned;
    for (auto& e : G.entities) {
        if (!e.alive) continue;
        if (isEnemy(e.type)) {
            bool launching = e.type == EType::Brute && e.state == AIState::Attack && e.stateTimer <= dt;
            updateEnemy(e, dt);
            if (launching) {
                float a = std::atan2(p.y - e.y, p.x - e.x);
                Entity f = makeEntity(EType::Fireball, e.x + std::cos(a) * 0.5f, e.y + std::sin(a) * 0.5f);
                f.vx = std::cos(a) * 4.5f;
                f.vy = std::sin(a) * 4.5f;
                spawned.push_back(f);
            }
        } else if (e.type == EType::Fireball) {
            e.x += e.vx * dt;
            e.y += e.vy * dt;
            if (std::hypot(e.x - p.x, e.y - p.y) < 0.4f) { damagePlayer(18 + (int)(frand() * 10)); e.alive = false; }
            else if (solidTile((int)e.x, (int)e.y)) e.alive = false;
        } else if (std::hypot(e.x - p.x, e.y - p.y) < 0.55f) {
            if (e.type == EType::Health && p.hp < 100) {
                p.hp = std::min(100, p.hp + 25); e.alive = false; say("PICKED UP A MEDKIT");
            } else if (e.type == EType::Ammo && p.ammo < 99) {
                p.ammo = std::min(99, p.ammo + 15); e.alive = false; say("PICKED UP AMMO");
            } else if (e.type == EType::Scattergun) {
                p.hasScattergun = true; p.weapon = 2; p.ammo = std::min(99, p.ammo + 10);
                e.alive = false; say("YOU GOT THE SCATTERGUN!");
            }
        }
    }
    G.entities.insert(G.entities.end(), spawned.begin(), spawned.end());
    G.entities.erase(std::remove_if(G.entities.begin(), G.entities.end(),
                                    [](const Entity& e) { return e.type == EType::Fireball && !e.alive; }),
                     G.entities.end());

    if (tileAt((int)p.x, (int)p.y) == '~') {
        if ((G.sludgeTimer -= dt) <= 0) { damagePlayer(4); G.sludgeTimer = 0.7f; say("THE SLUDGE BURNS!"); }
    }
    if (tileAt((int)p.x, (int)p.y) == 'X' && G.mode == Mode::Playing) G.mode = Mode::Complete;
}

// ============================================================ Art
using Art = std::vector<const char*>;

// Frames per enemy: walk A, walk B, attack, pain, dead.
static const Art GRUNT_ART[5] = {
    {"   _===_   ", "   (o_o)   ", "  /|###|\\  ", " / |###|=>>", "   |###|   ", "   /   \\   ", "  _|   |_  "},
    {"   _===_   ", "   (o_o)   ", "  /|###|\\  ", " / |###|=>>", "   |###|   ", "    | |    ", "   _| |_   "},
    {"   _===_   ", "   (>_<)   ", "  /|###|\\ *", " / |##=====*", "   |###|  *", "   /   \\   ", "  _|   |_  "},
    {"    _===_  ", "    (x_o)  ", "  \\\\|###|//", "    |#!#|  ", "    |###|  ", "    /  /   ", "   _| _|   "},
    {"           ", "           ", "           ", "           ", "           ", "  __,,___  ", " (x_###__)="},
};

static const Art GHOUL_ART[5] = {
    {"    ,^^^,    ", "   ( @ @ )   ", " __\\ vvv /__ ", "//  )MMM(  \\\\", "WW /  :  \\ WW", "   \\_/ \\_/   ", "  _//   \\\\_  "},
    {"    ,^^^,    ", "   ( @ @ )   ", " __\\ vvv /__ ", "//  )MMM(  \\\\", "WW /  :  \\ WW", "    \\| |/    ", "   _/| |\\_   "},
    {"WW  ,^^^,  WW", "\\\\ ( O O ) //", " \\\\\\ VVV /// ", "  \\ )   ( /  ", "    )^^^(    ", "   /  :  \\   ", "  _/     \\_  "},
    {"     ,^^^,   ", "    ( x @ )  ", "  __\\ ~~~ /  ", " //  )#!#(   ", " W  /  :  \\W ", "    \\_/ \\_/  ", "   _//   //  "},
    {"             ", "             ", "             ", "             ", "             ", "   ,..__,.   ", " ~(x_MMMM_)~ "},
};

static const Art BRUTE_ART[5] = {
    {" |\\    _____    /| ", " \\ \\__/ o o \\__/ / ", "  \\___ \\WWW/ ___/  ", "  /###\\_____/###\\  ", " /## |#######| ##\\ ", "(MM) |#######| (MM)", "     /##/ \\##\\     ", "   _/##/   \\##\\_   "},
    {" |\\    _____    /| ", " \\ \\__/ o o \\__/ / ", "  \\___ \\WWW/ ___/  ", "  /###\\_____/###\\  ", " /## |#######| ##\\ ", "(MM) |#######| (MM)", "      |##| |##|    ", "     _|##| |##|_   "},
    {" |\\    _____    /| ", " \\ \\__/ O O \\__/ / ", "  \\___ \\VVV/ ___/  ", "(MM)##\\_____/##(MM)", "  \\## |#(@@@)#| ##/", "      |##(@)##|    ", "     /##/ \\##\\     ", "   _/##/   \\##\\_   "},
    {"  |\\    _____    /|", "  \\ \\__/ x x \\__/ /", "   \\___ \\~~~/ ___/ ", "   /###\\_____/###\\ ", "  /## |##!!!##| ##\\", " (MM) |#######|(MM)", "      /##/ /##/    ", "    _/##/ _/##/    "},
    {"                   ", "                   ", "                   ", "                   ", "                   ", "                   ", "    __/|__,,___    ", " <(x_###########)> "},
};

static const Art HEALTH_ART = {" _____ ", "|  +  |", "| +++ |", "|__+__|"};
static const Art AMMO_ART = {" _____ ", "|AMMO |", "|iiiii|", "|_____|"};
static const Art SCATTER_ART = {"  ________  ", "=[________]#", "      \\\\  \\#"};
static const Art FIRE_ART = {" \\|/ ", "-(@)-", " /|\\ "};

static const Art PISTOL_ART = {"    _||_    ", "    |  |    ", "    |==|    ", "   _|__|_   ", "  /######\\  ", " |###/\\###| ", " |##|  |##| "};
static const Art SCATTERGUN_ART = {"     _||_||_     ", "     | || ||     ", "     |_||_||     ", "    /=======\\    ", "   [#########]   ", "  /###|###|###\\  ", " |####|###|####| "};
static const Art FLASH_ART = {"  \\ | /  ", " -- * -- ", "  / | \\  "};

// ============================================================ Renderer
struct Cell { char32_t ch = ' '; int fg = 7, bg = 0; };

struct Screen {
    int w = 0, h = 0;
    std::vector<Cell> cells;
    void resize(int nw, int nh) { w = nw; h = nh; cells.assign((size_t)w * h, Cell()); }
    void put(int x, int y, char32_t ch, int fg, int bg = 0) {
        if (x >= 0 && y >= 0 && x < w && y < h) cells[(size_t)y * w + x] = {ch, fg, bg};
    }
    void text(int x, int y, const std::string& s, int fg, int bg = 0) {
        for (size_t i = 0; i < s.size(); i++) put(x + (int)i, y, (unsigned char)s[i], fg, bg);
    }
    void center(int y, const std::string& s, int fg, int bg = 0) { text((w - (int)s.size()) / 2, y, s, fg, bg); }
    std::string encode() const {
        std::string out = "\x1b[H";
        out.reserve(cells.size() * 4);
        int fg = -1, bg = -1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                const Cell& c = cells[(size_t)y * w + x];
                if (c.fg != fg || c.bg != bg) {
                    fg = c.fg;
                    bg = c.bg;
                    out += "\x1b[38;5;" + std::to_string(fg) + ";48;5;" + std::to_string(bg) + "m";
                }
                char32_t u = c.ch;
                if (u < 0x80) out += (char)u;
                else if (u < 0x800) { out += (char)(0xC0 | (u >> 6)); out += (char)(0x80 | (u & 0x3F)); }
                else {
                    out += (char)(0xE0 | (u >> 12));
                    out += (char)(0x80 | ((u >> 6) & 0x3F));
                    out += (char)(0x80 | (u & 0x3F));
                }
            }
            if (y + 1 < h) out += "\r\n";
        }
        out += "\x1b[0m";
        return out;
    }
};

// Draw art with its top-left at (x0,y0). Outer spaces on each row are transparent.
static void blit(Screen& s, const Art& art, int x0, int y0, int fg, int maxY) {
    for (size_t r = 0; r < art.size(); r++) {
        std::string line = art[r];
        size_t a = line.find_first_not_of(' '), b = line.find_last_not_of(' ');
        if (a == std::string::npos || y0 + (int)r >= maxY) continue;
        for (size_t c = a; c <= b; c++) s.put(x0 + (int)c, y0 + (int)r, (unsigned char)line[c], fg);
    }
}

static void renderWorld(const GameState& g, Screen& s, int viewH, std::vector<float>& zbuf) {
    const Player& p = g.player;
    float dirX = std::cos(p.dir), dirY = std::sin(p.dir);
    float focalX = (s.w / 2.0f) / std::tan(FOV / 2);
    float focalY = focalX * 0.5f;  // terminal cells are about twice as tall as wide
    int horizon = viewH / 2;
    zbuf.assign(s.w, 1e9f);

    for (int x = 0; x < s.w; x++) {
        float camX = 2.0f * x / s.w - 1.0f;
        float rx = dirX + p.planeX * camX, ry = dirY + p.planeY * camX;

        int mx = (int)p.x, my = (int)p.y;
        float ddx = rx == 0 ? 1e9f : std::fabs(1 / rx), ddy = ry == 0 ? 1e9f : std::fabs(1 / ry);
        int stepX = rx < 0 ? -1 : 1, stepY = ry < 0 ? -1 : 1;
        float sideX = (rx < 0 ? p.x - mx : mx + 1 - p.x) * ddx;
        float sideY = (ry < 0 ? p.y - my : my + 1 - p.y) * ddy;
        int side = 0;
        char hit = '#';
        float dist = 30, wallX = 0;
        for (int i = 0; i < 80; i++) {
            if (sideX < sideY) { sideX += ddx; mx += stepX; side = 0; }
            else { sideY += ddy; my += stepY; side = 1; }
            char c = tileAt(mx, my);
            if (!isWallChar(c) && c != 'D') continue;
            dist = side == 0 ? sideX - ddx : sideY - ddy;
            wallX = side == 0 ? p.y + dist * ry : p.x + dist * rx;
            wallX -= std::floor(wallX);
            if (c == 'D') {
                float open = 0;
                for (const auto& d : g.doors)
                    if (d.x == mx && d.y == my) open = d.open;
                if (wallX < open) continue;  // see through the gap
            }
            hit = c;
            break;
        }
        dist = std::max(dist, 0.05f);
        zbuf[x] = dist;

        float lineH = focalY / dist;
        int top = (int)std::floor(horizon - lineH / 2), bottom = (int)std::ceil(horizon + lineH / 2);
        const char32_t shades[] = {U'█', U'▓', U'▒', U'░'};
        int level = std::min(3, (int)(dist / 3.0f) + side);
        bool far = dist > 12;
        int color = hit == 'B' ? (side ? 88 : 130) : hit == 'M' ? (side ? 24 : 67)
                    : hit == 'D' ? (side ? 136 : 178) : (side ? 242 : 249);
        if (far) color = 238;

        for (int y = 0; y < viewH; y++) {
            if (y >= top && y < bottom) {
                char32_t ch = shades[level];
                float v = (y - (horizon - lineH / 2)) / lineH;  // 0..1 down the wall
                bool edge = wallX < 0.03f || wallX > 0.97f;
                if (hit == 'B' && dist < 6 && (std::fmod(v * 4, 1.0f) < 0.12f ||
                    std::fabs(std::fmod(wallX * 2 + ((int)(v * 4) % 2) * 0.5f, 1.0f)) < 0.05f)) ch = U'-';
                else if (hit == 'M' && dist < 8 && std::fmod(wallX * 4, 1.0f) < 0.15f) ch = U'|';
                else if (hit == 'D') ch = (v > 0.45f && v < 0.55f) ? U'=' : std::fmod(wallX * 5, 1.0f) < 0.2f ? U'|' : ch;
                else if (edge && dist < 8) ch = U'│';
                s.put(x, y, ch, color);
            } else if (y < horizon) {
                float t = (float)(horizon - y) / std::max(1, horizon);
                s.put(x, y, t > 0.65f ? U'`' : U' ', 238);
            } else {
                float rowDist = 0.5f * focalY / (y - horizon + 0.5f);
                float wx = p.x + rx * rowDist, wy = p.y + ry * rowDist;
                char t = tileAt((int)wx, (int)wy);
                if (t == '~') s.put(x, y, U'~', rowDist < 5 ? 46 : 28);
                else if (t == 'X') s.put(x, y, U'X', 196);
                else {
                    char32_t ch = rowDist < 1.5f ? U'#' : rowDist < 2.5f ? U'=' : rowDist < 4 ? U'-' : rowDist < 7 ? U'.' : U' ';
                    s.put(x, y, ch, 94);
                }
            }
        }
    }
}

static void renderSprites(const GameState& g, Screen& s, int viewH, const std::vector<float>& zbuf) {
    const Player& p = g.player;
    float dirX = std::cos(p.dir), dirY = std::sin(p.dir);
    float focalX = (s.w / 2.0f) / std::tan(FOV / 2), focalY = focalX * 0.5f;
    int horizon = viewH / 2;

    struct Item { const Entity* e; float depth, lateral; };
    std::vector<Item> items;
    for (const auto& e : g.entities) {
        if (!e.alive && !isEnemy(e.type)) continue;
        float rx = e.x - p.x, ry = e.y - p.y;
        float depth = rx * dirX + ry * dirY, lateral = -rx * dirY + ry * dirX;
        if (depth > 0.2f) items.push_back({&e, depth, lateral});
    }
    // Far to near; corpses first at equal depth.
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.depth > b.depth; });

    for (const auto& it : items) {
        const Entity& e = *it.e;
        const Art* art = nullptr;
        float worldH = 0.4f;
        int color = 15;
        if (isEnemy(e.type)) {
            const Art* set = e.type == EType::Grunt ? GRUNT_ART : e.type == EType::Ghoul ? GHOUL_ART : BRUTE_ART;
            int frame = e.state == AIState::Dead ? 4 : e.state == AIState::Pain ? 3 : e.state == AIState::Attack ? 2
                        : ((int)(e.animTime * 4) % 2);
            art = &set[frame];
            worldH = e.type == EType::Brute ? 0.95f : e.type == EType::Ghoul ? 0.7f : 0.75f;
            color = e.type == EType::Grunt ? 114 : e.type == EType::Ghoul ? 209 : 170;
            if (e.state == AIState::Pain) color = 231;
            if (e.state == AIState::Dead) color = 124;
        } else if (e.type == EType::Health) { art = &HEALTH_ART; color = 196; worldH = 0.28f; }
        else if (e.type == EType::Ammo) { art = &AMMO_ART; color = 220; worldH = 0.28f; }
        else if (e.type == EType::Scattergun) { art = &SCATTER_ART; color = 51; worldH = 0.22f; }
        else { art = &FIRE_ART; color = 202; worldH = 0.3f; }

        int artH = (int)art->size();
        int artW = 0;
        for (const char* row : *art) artW = std::max(artW, (int)std::strlen(row));
        float screenH = focalY * worldH / it.depth;
        float screenW = focalX * worldH * (artW * 0.5f / artH) / it.depth;
        float cx = s.w / 2.0f + focalX * it.lateral / it.depth;
        float bottom = e.type == EType::Fireball ? horizon + screenH / 2 : horizon + 0.5f * focalY / it.depth;
        float top = bottom - screenH, left = cx - screenW / 2;

        for (int x = std::max(0, (int)left); x < std::min(s.w, (int)std::ceil(left + screenW)); x++) {
            if (it.depth >= zbuf[x]) continue;
            int u = (int)((x + 0.5f - left) / screenW * artW);
            if (u < 0 || u >= artW) continue;
            for (int y = std::max(0, (int)top); y < std::min(viewH, (int)std::ceil(bottom)); y++) {
                int v = (int)((y + 0.5f - top) / screenH * artH);
                if (v < 0 || v >= artH) continue;
                const char* row = (*art)[v];
                int len = (int)std::strlen(row), first = 0, last = len - 1;
                while (first < len && row[first] == ' ') first++;
                while (last >= 0 && row[last] == ' ') last--;
                if (u < first || u > last) continue;
                s.put(x, y, (unsigned char)row[u], color);
            }
        }
    }
}

static void renderWeapon(const GameState& g, Screen& s, int viewH) {
    const Art& gun = g.player.weapon == 2 ? SCATTERGUN_ART : PISTOL_ART;
    int bx = (int)std::lround(std::sin(g.bob) * 2), by = (int)std::lround(std::fabs(std::cos(g.bob)));
    int x = (s.w - (int)std::strlen(gun[0])) / 2 + bx;
    int y = viewH - (int)gun.size() + by + (g.muzzleFlash > 0 ? 1 : 0);
    if (g.muzzleFlash > 0) blit(s, FLASH_ART, (s.w - 9) / 2 + bx, y - 3, 226, viewH);
    blit(s, gun, x, y, g.player.weapon == 2 ? 180 : 252, viewH);
}

static void renderMinimap(const GameState& g, Screen& s) {
    const int mw = 25, mh = 11;
    int ox = s.w - mw - 2, oy = 1;
    s.text(ox - 1, oy - 1, "+" + std::string(mw, '-') + "+", 250);
    s.text(ox - 1, oy + mh, "+" + std::string(mw, '-') + "+", 250);
    int px = (int)g.player.x, py = (int)g.player.y;
    for (int j = 0; j < mh; j++) {
        s.put(ox - 1, oy + j, U'|', 250);
        s.put(ox + mw, oy + j, U'|', 250);
        for (int i = 0; i < mw; i++) {
            char c = tileAt(px - mw / 2 + i, py - mh / 2 + j);
            int color = isWallChar(c) ? 244 : c == 'D' ? 178 : c == '~' ? 34 : c == 'X' ? 196 : 238;
            s.put(ox + i, oy + j, isWallChar(c) ? U'#' : (unsigned char)c, color);
        }
    }
    auto mark = [&](float x, float y, char32_t ch, int color) {
        int i = (int)x - px + mw / 2, j = (int)y - py + mh / 2;
        if (i >= 0 && j >= 0 && i < mw && j < mh) s.put(ox + i, oy + j, ch, color);
    };
    for (const auto& e : g.entities)
        if (e.alive && isEnemy(e.type))
            mark(e.x, e.y, e.type == EType::Grunt ? U'z' : e.type == EType::Ghoul ? U'g' : U'B', 203);
    int octant = ((int)std::lround(g.player.dir / (PI / 4)) + 8) % 8;
    const char* arrows = ">\\v/<\\^/";
    mark(g.player.x, g.player.y, (unsigned char)arrows[octant], 51);
}

static void renderHud(const GameState& g, Screen& s) {
    const Player& p = g.player;
    int y = s.h - HUD_ROWS;
    for (int j = y; j < s.h; j++)
        for (int x = 0; x < s.w; x++) s.put(x, j, U' ', 15, 235);
    for (int x = 0; x < s.w; x++) s.put(x, y, U'═', 244, 235);
    int bars = (p.hp + 9) / 10;
    std::string bar = "[" + std::string(bars, '|') + std::string(10 - bars, ' ') + "]";
    const char* face = p.hp == 0 ? "(x_x)" : g.damageFlash > 0 ? "(>o<)" : p.hp > 60 ? "(o_o)" : p.hp > 30 ? "(o_-)" : "(;_;)";
    s.text(2, y + 1, "HEALTH " + std::to_string(p.hp) + "% " + bar, p.hp > 30 ? 46 : 196, 235);
    s.text(2, y + 2, "ARMOR  " + std::to_string(p.armor), 75, 235);
    s.center(y + 1, face, 223, 235);
    s.center(y + 2, g.messageTimer > 0 ? g.message : "", 226, 235);
    int rx = s.w - 26;
    s.text(rx, y + 1, "AMMO " + std::to_string(p.ammo) + "   KILLS " + std::to_string(g.kills) + "/" + std::to_string(g.totalEnemies), 220, 235);
    s.text(rx, y + 2, p.weapon == 2 ? "[2] SCATTERGUN" : "[1] PISTOL", 252, 235);
    s.text(2, y + 3, "W/S move  A/D strafe  arrows/J/L turn  SPACE fire  E door  1/2 gun  M map  Q quit", 242, 235);
}

// Reads game state only; never changes it.
static void render(const GameState& g, Screen& s) {
    for (auto& c : s.cells) c = Cell();
    if (s.w < 80 || s.h < 24) {
        s.center(s.h / 2, "Enlarge terminal to 80x24+", 226);
        return;
    }
    if (g.mode == Mode::Title) {
        static const Art LOGO = {
            "#  #  ####  #     #      ####  ####   ###  ###  ",
            "#  #  #     #     #     #      #   #   #   #  # ",
            "####  ###   #     #     #  ##  ####    #   #  # ",
            "#  #  #     #     #     #   #  #  #    #   #  # ",
            "#  #  ####  ####  ####   ###   #   #  ###  ###  ",
        };
        int top = s.h / 2 - 8;
        for (size_t i = 0; i < LOGO.size(); i++) s.center(top + (int)i, LOGO[i], 196 + (int)i * 6);
        s.center(top + 7, "Level 1: The Sunken Depot", 250);
        s.center(top + 9, "Fight your way to the exit pad (X).", 250);
        s.center(top + 11, "W/S move   A/D strafe   Left/Right turn   SPACE fire", 114);
        s.center(top + 12, "E open door   1/2 weapon   M minimap   Q quit", 114);
        s.center(top + 15, "[ Press ENTER to start ]", 226);
        return;
    }
    int viewH = s.h - HUD_ROWS;
    std::vector<float> zbuf;
    renderWorld(g, s, viewH, zbuf);
    renderSprites(g, s, viewH, zbuf);
    renderWeapon(g, s, viewH);
    s.put(s.w / 2, viewH / 2, U'+', 231);
    if (g.showMap) renderMinimap(g, s);
    if (g.damageFlash > 0)
        for (int y = 0; y < viewH; y++)
            for (int x = 0; x < s.w; x++)
                if (x < 4 || x >= s.w - 4 || y < 2 || y >= viewH - 2) s.cells[(size_t)y * s.w + x].bg = 88;
    renderHud(g, s);
    hookDraw(s);
    if (g.mode == Mode::Dead || g.mode == Mode::Complete) {
        bool dead = g.mode == Mode::Dead;
        int mid = viewH / 2, pct = g.totalEnemies ? g.kills * 100 / g.totalEnemies : 0;
        for (int j = -3; j <= 3; j++) s.center(mid + j, std::string(44, ' '), 15, 233);
        s.center(mid - 2, dead ? "Y O U   D I E D" : "L E V E L   C O M P L E T E", dead ? 196 : 46, 233);
        s.center(mid, "Kills " + std::to_string(pct) + "%   Time " + std::to_string((int)g.time) + "s", 250, 233);
        s.center(mid + 2, "R to restart, Q to quit", 226, 233);
    }
}

// ============================================================ Terminal
static termios origTermios;
static bool rawActive = false;
static volatile std::sig_atomic_t quitFlag = 0;

static void writeAll(const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = write(STDOUT_FILENO, s.data() + off, s.size() - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static void restoreTerminal() {
    if (!rawActive) return;
    rawActive = false;
    writeAll("\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l");
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &origTermios);
}

static void onSignal(int) { quitFlag = 1; }

static bool initTerminal() {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || tcgetattr(STDIN_FILENO, &origTermios) != 0) return false;
    termios raw = origTermios;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(IXON | ICRNL);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    rawActive = true;
    std::atexit(restoreTerminal);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGHUP, onSignal);
    writeAll("\x1b[?1049h\x1b[?25l\x1b[?7l\x1b[2J");
    return true;
}

static void terminalSize(int& w, int& h) {
    winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) { w = ws.ws_col; h = ws.ws_row; }
    else { w = 120; h = 40; }
    w = std::min(w, 220);
    h = std::min(h, 70);
}

// ============================================================ Input
// Terminals send no key-release events, so a press counts as "held" briefly and
// key repeat keeps it alive.
enum Key { KFwd, KBack, KLeft, KRight, KTurnL, KTurnR, KFire, KCount };

struct Input {
    double until[KCount] = {};
    double last[KCount] = {};
    bool use = false, quit = false, enter = false, restart = false, toggleMap = false;
    int weapon = 0;

    void press(Key k, double now) {
        bool repeating = now - last[k] < 0.6;
        // A longer first hold bridges the OS delay before key repeat begins.
        double first = (k == KTurnL || k == KTurnR) ? 0.10 : 0.25;
        until[k] = now + (repeating ? 0.13 : first);
        last[k] = now;
    }
    void poll(double now) {
        use = quit = enter = restart = toggleMap = false;
        weapon = 0;
        char buf[256];
        ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\x1b' && i + 2 < n && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
                char c = buf[i + 2];
                if (c == 'A') press(KFwd, now);
                if (c == 'B') press(KBack, now);
                if (c == 'C') press(KTurnR, now);
                if (c == 'D') press(KTurnL, now);
                i += 2;
                continue;
            }
            switch (std::tolower((unsigned char)buf[i])) {
            case 'w': press(KFwd, now); break;
            case 's': press(KBack, now); break;
            case 'a': press(KLeft, now); break;
            case 'd': press(KRight, now); break;
            case 'j': press(KTurnL, now); break;
            case 'l': press(KTurnR, now); break;
            case ' ': case 'f': press(KFire, now); break;
            case 'e': use = true; break;
            case 'm': toggleMap = true; break;
            case 'r': restart = true; break;
            case '1': weapon = 1; break;
            case '2': weapon = 2; break;
            case '\r': case '\n': enter = true; break;
            case 'q': case 3: quit = true; break;
            }
        }
    }
    PlayerInput toPlayerInput(double now) const {
        auto held = [&](Key k) { return until[k] > now; };
        PlayerInput in;
        in.forward = (float)held(KFwd) - (float)held(KBack);
        in.strafe = (float)held(KRight) - (float)held(KLeft);
        in.turn = (float)held(KTurnR) - (float)held(KTurnL);
        in.fire = held(KFire);
        in.use = use;
        in.selectWeapon = weapon;
        return in;
    }
};

static double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ============================================================ Debug modes
static int selfTest() {
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        std::printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
        if (!ok) failures++;
    };
    const float dt = 1.0f / 30;

    bool widths = true;
    for (int y = 0; y < MAP_H; y++) widths = widths && std::strlen(LEVEL[y]) == MAP_W;
    check(widths, "all map rows are the same width");

    resetGame();
    int sx = (int)G.player.x, sy = (int)G.player.y, nx, ny, ex = -1, ey = -1;
    for (int y = 0; y < MAP_H; y++)
        for (int x = 0; x < MAP_W; x++)
            if (G.map[y][x] == 'X') { ex = x; ey = y; }
    check(ex >= 0 && bfsStep(sx, sy, ex, ey, nx, ny), "exit is reachable");
    bool allReachable = true;
    for (const auto& e : G.entities)
        if (!bfsStep(sx, sy, (int)e.x, (int)e.y, nx, ny)) {
            std::printf("      unreachable entity at %d,%d\n", (int)e.x, (int)e.y);
            allReachable = false;
        }
    check(allReachable, "every enemy and pickup is reachable");

    resetGame();
    G.mode = Mode::Playing;
    G.entities.clear();
    PlayerInput walk;
    walk.forward = 1;
    bool inside = false;
    for (float a : {0.0f, 1.1f, 2.3f, 3.6f, 5.0f}) {
        G.player.dir = a;
        for (int i = 0; i < 150; i++) {
            update(walk, dt);
            inside = inside || blockedByWall(G.player.x, G.player.y, PLAYER_RADIUS - 0.01f);
        }
    }
    check(!inside, "player never ends up inside a wall");

    resetGame();
    G.mode = Mode::Playing;
    G.entities = {makeEntity(EType::Brute, 6.5f, 3.5f)};
    PlayerInput shoot;
    shoot.fire = true;
    int ammo = G.player.ammo;
    update(shoot, dt);
    check(G.entities[0].hp < 150 && G.player.ammo == ammo - 1, "shot damages the target and uses ammo");

    resetGame();
    G.mode = Mode::Playing;
    G.entities = {makeEntity(EType::Grunt, 13.5f, 3.5f)};
    update(shoot, dt);
    check(G.entities[0].hp == 30, "closed door blocks shots");

    resetGame();
    G.mode = Mode::Playing;
    G.entities = {makeEntity(EType::Ghoul, 7.5f, 3.5f)};
    for (int i = 0; i < 150; i++) update(PlayerInput(), dt);
    check(G.player.hp < 100, "enemy chases and attacks the player");

    resetGame();
    G.mode = Mode::Playing;
    G.player.x = 6.5f;
    G.entities = {makeEntity(EType::Brute, 2.5f, 3.5f)};
    G.player.dir = 0;
    for (int i = 0; i < 90; i++) update(PlayerInput(), dt);
    check(G.player.hp < 100, "brute fireball reaches the player");

    resetGame();
    G.mode = Mode::Playing;
    G.player.x = ex + 0.5f;
    G.player.y = ey + 0.5f;
    update(PlayerInput(), dt);
    check(G.mode == Mode::Complete, "exit pad completes the level");

    std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}

static std::string stripAnsi(const std::string& in) {
    std::string out;
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '\x1b') {
            while (i + 1 < in.size() && !std::isalpha((unsigned char)in[i])) i++;
        } else if (in[i] != '\r') out += in[i];
    }
    return out;
}

// Print one plain-text frame with an enemy of each type in view.
static int debugFrame(int w, int h) {
    resetGame();
    G.mode = Mode::Playing;
    G.player.x = 2.5f;
    G.player.y = 3.5f;
    G.entities = {makeEntity(EType::Grunt, 5.5f, 2.4f), makeEntity(EType::Ghoul, 4.5f, 3.9f),
                  makeEntity(EType::Brute, 7.0f, 4.8f), makeEntity(EType::Health, 4.5f, 2.9f)};
    Screen s;
    s.resize(w, h);
    render(G, s);
    std::puts(stripAnsi(s.encode()).c_str());
    return 0;
}

// ============================================================ Main loop
int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--selftest") return selfTest();
    if (argc > 1 && std::string(argv[1]) == "--frame")
        return debugFrame(argc > 3 ? std::atoi(argv[2]) : 120, argc > 3 ? std::atoi(argv[3]) : 40);

    resetGame();
    if (!initTerminal()) {
        std::fprintf(stderr, "Run this in an interactive terminal.\n");
        return 1;
    }
    hookStart();
    Screen screen;
    Input input;
    double prev = nowSeconds();
    while (!quitFlag) {
        double now = nowSeconds();
        float dt = (float)std::min(0.05, now - prev);
        prev = now;

        input.poll(now);
        if (input.quit) break;
        if (input.toggleMap) G.showMap = !G.showMap;
        if (G.mode == Mode::Title && input.enter) G.mode = Mode::Playing;
        if ((G.mode == Mode::Dead || G.mode == Mode::Complete) && input.restart) {
            resetGame();
            G.mode = Mode::Playing;
            input = Input();
        }
        update(input.toPlayerInput(now), dt);

        int w, h;
        terminalSize(w, h);
        if (w != screen.w || h != screen.h) {
            screen.resize(w, h);
            writeAll("\x1b[0m\x1b[2J");
        }
        render(G, screen);
        writeAll(screen.encode());

        double spent = nowSeconds() - now;
        if (spent < 1.0 / 30) usleep((useconds_t)((1.0 / 30 - spent) * 1e6));
    }
    restoreTerminal();
    return 0;
}
