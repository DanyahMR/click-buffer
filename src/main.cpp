#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>

using namespace geode::prelude;

namespace {
    struct DelayedEvent { long long due; bool down; bool p2; };

    struct Cfg {
        bool enabled = true;
        bool onlyPractice = false;
        bool probeRelease = true;
        bool direct = true;
        bool debug = false;
        int frames = 6;
        int maxMs = 6;
        int horizon = 30;
    };

    Cfg g_cfg;
    int g_cfgAge = 0;

    bool g_sim = false;           // simulando: no tocar el estado real
    bool g_restoring = false;     // restaurando el checkpoint tras simular
    bool g_died = false;          // la simulacion detecto una muerte
    long long g_clock = 0;        // ticks reales transcurridos
    long long g_lastDue = 0;      // cuando vence el ultimo evento retenido
    int g_curDelay = 0;           // retraso vigente (las soltadas sin probar lo heredan)
    size_t g_seen = 0;            // toques de la cola que ya revise
    int g_ticksPerFrame = 4;      // se ajusta con los FPS reales
    double g_lastMs = 0.0;
    std::deque<DelayedEvent> g_events;

    void resetState() {
        g_sim = false;
        g_restoring = false;
        g_died = false;
        g_lastDue = 0;
        g_curDelay = 0;
        g_seen = 0;
        g_events.clear();
    }

    bool settingBool(char const* key, bool def) {
        auto m = Mod::get();
        return m->hasSetting(key) ? m->getSettingValue<bool>(key) : def;
    }
    int settingInt(char const* key, int def) {
        auto m = Mod::get();
        return m->hasSetting(key) ? static_cast<int>(m->getSettingValue<int64_t>(key)) : def;
    }

    // Los ajustes se leen cada 30 frames, no en cada click
    void loadCfg() {
        g_cfg.enabled = settingBool("enabled", true);
        g_cfg.onlyPractice = settingBool("only-practice", false);
        g_cfg.probeRelease = settingBool("probe-release", true);
        g_cfg.direct = settingBool("sim-direct", true);
        g_cfg.debug = settingBool("debug-notifications", false);
        g_cfg.frames = std::clamp(settingInt("buffer-frames", 6), 1, 30);
        g_cfg.maxMs = std::clamp(settingInt("max-ms", 6), 1, 50);
        g_cfg.horizon = std::clamp(settingInt("horizon", 30), 6, 80);
    }

    void note(std::string const& text, float seconds = 0.8f) {
        if (g_cfg.debug) {
            Notification::create(text, NotificationIcon::None, seconds)->show();
        }
    }

    bool touchingOrb(PlayerObject* p) {
        return p->m_touchingRings && p->m_touchingRings->count() > 0;
    }
    bool isGroundMode(PlayerObject* p) {
        return !p->m_isShip && !p->m_isBird && !p->m_isDart && !p->m_isSwing;
    }
    // ¿Un click en este instante tendria algun efecto?
    bool clickWouldAct(PlayerObject* p) {
        if (touchingOrb(p)) return true;
        if (isGroundMode(p)) return p->m_isOnGround;
        return true;
    }
}

class $modify(BufferPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (g_sim) { g_died = true; return; }   // en simulacion solo se anota
        g_events.clear();
        g_curDelay = 0;
        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        resetState();
        loadCfg();
        PlayLayer::resetLevel();
    }
};

// Al restaurar el checkpoint no se reinicia la estela
class $modify(BufferPlayerObject, PlayerObject) {
    void resetStreak() {
        if (g_restoring) return;
        PlayerObject::resetStreak();
    }
};

// Durante la simulacion la estela del wave no se toca
class $modify(BufferHardStreak, HardStreak) {
    void addPoint(cocos2d::CCPoint point) {
        if (g_sim) return;
        HardStreak::addPoint(point);
    }
    void updateStroke(float dt) {
        if (g_sim) return;
        HardStreak::updateStroke(dt);
    }
};

class $modify(BufferLayer, GJBaseGameLayer) {
    bool allowed() {
        if (!g_cfg.enabled || m_isEditor || m_isPlatformer) return false;
        if (g_cfg.onlyPractice && !m_isPracticeMode) return false;
        return typeinfo_cast<PlayLayer*>(this) != nullptr;
    }

    // Devuelve el retraso (ticks, >= base) con el que sobrevives,
    // -1 si se acabo el tiempo, -2 si ningun retraso de la ventana te salva.
    // push = true prueba un click, push = false prueba una soltada.
    int probe(PlayLayer* pl, int base, bool push) {
        auto start = std::chrono::steady_clock::now();
        auto elapsed = [&]() {
            return std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
        };
        auto done = [&](int r) { g_lastMs = elapsed(); return r; };
        double budget = g_cfg.maxMs;
        bool direct = g_cfg.direct;

        bool wave = m_player1->m_isDart;
        int horizon = wave ? std::min(g_cfg.horizon, 16) : g_cfg.horizon;
        auto cp = pl->createCheckpoint();

        // Entrada simulada: directo al jugador
        auto input = [&](bool down, bool p2) {
            if (direct && !p2) {
                if (down) m_player1->pushButton(PlayerButton::Jump);
                else m_player1->releaseButton(PlayerButton::Jump);
            } else {
                GJBaseGameLayer::handleButton(down, 1, !p2);
            }
        };

        // 1 = sobrevives, 0 = mueres, -1 = se acabo el tiempo
        auto sim = [&](int delay) -> int {
            auto pend = g_events;          // incluye las entradas que ya estaban retenidas
            long long simClock = g_clock;
            bool aborted = false;
            g_sim = true;
            g_died = false;
            for (int t = 0; t < delay + horizon && !g_died; t++) {
                if ((t & 3) == 3 && elapsed() > budget) { aborted = true; break; }
                simClock++;
                while (!pend.empty() && pend.front().due <= simClock) {
                    auto e = pend.front();
                    pend.pop_front();
                    input(e.down, e.p2);
                }
                if (t == delay) input(push, false);
                GJBaseGameLayer::processCommands(1.f / 240.f, false, true);
            }
            input(!push, false);           // dejar el boton como estaba antes de simular
            g_sim = false;
            g_restoring = true;
            pl->loadFromCheckpoint(cp);
            g_restoring = false;
            if (aborted) return -1;
            return g_died ? 0 : 1;
        };

        int first = sim(base);
        if (first == 1) return done(base);
        if (first == -1) return done(-1);

        int maxTicks = base + g_cfg.frames * g_ticksPerFrame;
        int step = wave ? 1 : 2;           // busqueda gruesa; luego se afina
        for (int d = base + step; d <= maxTicks; d += step) {
            if (elapsed() > budget) return done(-1);
            int r = sim(d);
            if (r == -1) return done(-1);
            if (r == 0) continue;

            // El primer tick seguro puede ser el anterior
            int e = d;
            if (step > 1 && d - 1 > base && elapsed() <= budget && sim(d - 1) == 1) e = d - 1;

            // Margen de un tick: si el siguiente tambien sobrevive, usarlo
            int m = e + 1;
            bool ok = (m == d) ? true
                : (m <= maxTicks && elapsed() <= budget && sim(m) == 1);
            return done(ok ? m : e);
        }
        return done(-2);
    }

    void handleQueue() {
        auto pl = typeinfo_cast<PlayLayer*>(this);
        if (!pl || !m_player1 || m_player1->m_isDead) {
            g_events.clear();
            g_curDelay = 0;
            return;
        }
        if (m_queuedButtons.size() < g_seen) g_seen = m_queuedButtons.size();

        // Las soltadas solo se simulan en wave
        bool releaseMatters = g_cfg.probeRelease && m_player1->m_isDart;

        for (size_t i = g_seen; i < m_queuedButtons.size();) {
            auto cmd = m_queuedButtons[i];
            bool push = cmd.m_isPush;
            bool p2 = cmd.m_isPlayer2;
            long long next = g_clock + 1;
            int base = static_cast<int>(std::max<long long>(0, g_lastDue - next));

            bool doProbe = !p2 && (push || (releaseMatters && i == 0 && g_events.empty()));
            // Un click que no hace nada ahora mismo no se simula
            if (doProbe && push && !clickWouldAct(m_player1)) doProbe = false;

            if (doProbe) {
                int d = probe(pl, base, push);
                if (g_cfg.debug) {
                    std::string what = push ? "click" : "release";
                    std::string ms = " (" + std::to_string(static_cast<int>(g_lastMs)) + "ms)";
                    if (d > base) note(what + " +" + std::to_string(d) + "t" + ms);
                    else if (d >= 0) note(what + " ok" + ms, 0.4f);
                    else note(std::string(d == -1 ? "sin tiempo" : "sin salida") + ms);
                }
                g_curDelay = d >= 0 ? d : base;
            } else if (!p2 && push) {
                g_curDelay = base;   // click sin simular: no hereda retrasos viejos
            }

            long long due = std::max(g_clock + 1 + static_cast<long long>(g_curDelay), g_lastDue);
            if (due <= next && g_events.empty()) {
                i++;                                   // pasa tal cual
            } else {
                g_events.push_back({due, push, p2});   // retenido
                g_lastDue = due;
                m_queuedButtons.erase(m_queuedButtons.begin() + i);
            }
        }
    }

    // La cola real de toques no se toca mientras se simula
    void processQueuedButtons(float dt, bool clearQueue) {
        if (g_sim) return;
        GJBaseGameLayer::processQueuedButtons(dt, clearQueue);
    }

    // Aqui se sueltan, tick a tick, las entradas retenidas
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!g_sim && !isHalfTick) {
            g_clock++;
            while (!g_events.empty() && g_events.front().due <= g_clock) {
                auto e = g_events.front();
                g_events.pop_front();
                GJBaseGameLayer::handleButton(e.down, 1, !e.p2);
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }

    void update(float dt) {
        if (!g_sim) {
            if (g_cfgAge-- <= 0) { loadCfg(); g_cfgAge = 30; }
            g_ticksPerFrame = std::clamp(static_cast<int>(std::lround(dt * 240.f)), 1, 12);
            if (allowed()) handleQueue();
        }
        GJBaseGameLayer::update(dt);
        g_seen = m_queuedButtons.size();
    }
};
