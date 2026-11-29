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

    void note(std::string const& text, float seconds = 0.8f) {
        if (settingBool("debug-notifications", false)) {
            Notification::create(text, NotificationIcon::None, seconds)->show();
        }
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

// Durante la simulacion no se dibuja la estela del wave
class $modify(BufferHardStreak, HardStreak) {
    void addPoint(cocos2d::CCPoint point) {
        if (g_sim) return;
        HardStreak::addPoint(point);
    }
};

class $modify(BufferLayer, GJBaseGameLayer) {
    bool allowed() {
        if (!settingBool("enabled", true) || m_isEditor || m_isPlatformer) return false;
        if (settingBool("only-practice", false) && !m_isPracticeMode) return false;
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
        double budget = settingInt("max-ms", 8);
        bool direct = settingBool("sim-direct", true);

        bool wave = m_player1->m_isDart;
        int horizon = wave ? 16 : 30;
        auto cp = pl->createCheckpoint();

        // Entrada simulada: directo al jugador, para que el contador de CPS no la cuente
        auto input = [&](bool down, bool p2) {
            if (direct && !p2) {
                if (down) m_player1->pushButton(PlayerButton::Jump);
                else m_player1->releaseButton(PlayerButton::Jump);
            } else {
                GJBaseGameLayer::handleButton(down, 1, !p2);
            }
        };

        auto sim = [&](int delay) {
            auto pend = g_events;          // incluye las entradas que ya estaban retenidas
            long long simClock = g_clock;
            g_sim = true;
            g_died = false;
            for (int t = 0; t < delay + horizon && !g_died; t++) {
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
            return !g_died;
        };

        if (sim(base)) return done(base);

        int maxTicks = base + settingInt("buffer-frames", 6) * g_ticksPerFrame;
        int step = (wave || !push) ? 1 : std::max(1, g_ticksPerFrame / 2);
        for (int d = base + step; d <= maxTicks; d += step) {
            if (elapsed() > budget) return done(-1);
            if (sim(d)) {
                // margen de seguridad: si un paso despues tambien sobrevives, usar ese
                if (d + step <= maxTicks && elapsed() <= budget && sim(d + step)) d += step;
                return done(d);
            }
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

        // En wave y ship tambien importa cuando sueltas
        bool releaseMatters = m_player1->m_isDart || m_player1->m_isShip;

        for (size_t i = g_seen; i < m_queuedButtons.size();) {
            auto cmd = m_queuedButtons[i];
            bool push = cmd.m_isPush;
            bool p2 = cmd.m_isPlayer2;
            long long next = g_clock + 1;

            bool doProbe = !p2 && (push || (releaseMatters && i == 0 && g_events.empty()));
            if (doProbe) {
                int base = static_cast<int>(std::max<long long>(0, g_lastDue - next));
                int d = probe(pl, base, push);
                std::string what = push ? "click" : "release";
                std::string ms = " (" + std::to_string(static_cast<int>(g_lastMs)) + "ms)";
                if (d > base) {
                    g_curDelay = d;
                    note(what + " +" + std::to_string(d) + "t" + ms);
                } else if (d >= 0) {
                    g_curDelay = d;
                    note(what + " ok" + ms, 0.4f);
                } else {
                    g_curDelay = base;
                    note(std::string(d == -1 ? "sin tiempo" : "sin salida") + ms);
                }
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
            g_ticksPerFrame = std::clamp(static_cast<int>(std::lround(dt * 240.f)), 1, 12);
            if (allowed()) handleQueue();
        }
        GJBaseGameLayer::update(dt);
        g_seen = m_queuedButtons.size();
    }
};
