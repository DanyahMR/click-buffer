#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>

using namespace geode::prelude;

namespace {
    struct DelayedEvent { int ticks; bool down; bool p2; };

    bool g_sim = false;       // simulando: no tocar el estado real
    bool g_died = false;      // la simulacion detecto una muerte
    int g_delay = 0;          // retraso activo en ticks (0 = ninguno)
    bool g_userDown = false;  // el jugador mantiene el boton
    size_t g_seen = 0;        // toques de la cola que ya revise
    int g_ticksPerFrame = 4;  // se ajusta con los FPS reales
    std::deque<DelayedEvent> g_events;

    void resetState() {
        g_sim = false;
        g_died = false;
        g_delay = 0;
        g_userDown = false;
        g_seen = 0;
        g_events.clear();
    }

    bool settingEnabled() { return Mod::get()->getSettingValue<bool>("enabled"); }
    int settingFrames() { return static_cast<int>(Mod::get()->getSettingValue<int64_t>("buffer-frames")); }
    bool settingOnlyPractice() { return Mod::get()->getSettingValue<bool>("only-practice"); }
    bool settingDebug() { return Mod::get()->getSettingValue<bool>("debug-notifications"); }

    void note(std::string const& text, float seconds = 0.8f) {
        if (settingDebug()) Notification::create(text, NotificationIcon::None, seconds)->show();
    }
}

class $modify(BufferPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (g_sim) { g_died = true; return; }   // en simulacion solo se anota
        g_events.clear();
        g_delay = 0;
        g_userDown = false;
        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        resetState();
        PlayLayer::resetLevel();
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
        if (!settingEnabled() || m_isEditor || m_isPlatformer) return false;
        if (settingOnlyPractice() && !m_isPracticeMode) return false;
        return typeinfo_cast<PlayLayer*>(this) != nullptr;
    }

    // Devuelve: >0 = retrasar ese numero de ticks, 0 = el click normal te salva,
    // -1 = se acabo el tiempo, -2 = ningun retraso te salva
    int probe(PlayLayer* pl) {
        auto start = std::chrono::steady_clock::now();
        auto overBudget = [&]() {
            return std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count() > 8.0;
        };

        int horizon = m_player1->m_isDart ? 12 : 30;
        auto cp = pl->createCheckpoint();

        auto sim = [&](int delay) {
            g_sim = true;
            g_died = false;
            for (int t = 0; t < delay + horizon && !g_died; t++) {
                if (t == delay) GJBaseGameLayer::handleButton(true, 1, true);
                GJBaseGameLayer::processCommands(1.f / 240.f, false, true);
            }
            GJBaseGameLayer::handleButton(false, 1, true);
            g_sim = false;
            pl->loadFromCheckpoint(cp);
            return !g_died;
        };

        if (sim(0)) return 0;

        int maxTicks = settingFrames() * g_ticksPerFrame;
        int step = std::max(1, g_ticksPerFrame / 2);
        for (int d = step; d <= maxTicks; d += step) {
            if (overBudget()) return -1;
            if (sim(d)) return d;
        }
        return -2;
    }

    void handleQueue() {
        auto pl = typeinfo_cast<PlayLayer*>(this);
        if (!pl || !m_player1 || m_player1->m_isDead) {
            g_delay = 0;
            g_events.clear();
            g_seen = m_queuedButtons.size();
            return;
        }
        if (m_queuedButtons.size() < g_seen) g_seen = m_queuedButtons.size();

        for (size_t i = g_seen; i < m_queuedButtons.size();) {
            auto cmd = m_queuedButtons[i];
            bool push = cmd.m_isPush;
            bool p2 = cmd.m_isPlayer2;

            if (!p2) {
                if (push && g_delay == 0 && g_events.empty()) {
                    int d = probe(pl);
                    if (d > 0) {
                        g_delay = d;
                        note("corregido +" + std::to_string(d) + " ticks");
                    } else if (d == 0) {
                        note("click ok", 0.4f);
                    } else if (d == -1) {
                        note("sin tiempo");
                    } else {
                        note("sin salida");
                    }
                }
                g_userDown = push;
            }

            if (g_delay > 0) {
                g_events.push_back({g_delay, push, p2});
                m_queuedButtons.erase(m_queuedButtons.begin() + i);
            } else {
                i++;
            }
        }

        if (g_delay > 0 && g_events.empty() && !g_userDown) g_delay = 0;
    }

    // La cola real de toques no se toca mientras se simula
    void processQueuedButtons(float dt, bool clearQueue) {
        if (g_sim) return;
        GJBaseGameLayer::processQueuedButtons(dt, clearQueue);
    }

    // Aqui se sueltan, tick a tick, los clicks retenidos
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!g_sim && !isHalfTick && !g_events.empty()) {
            for (auto& e : g_events) e.ticks--;
            while (!g_events.empty() && g_events.front().ticks <= 0) {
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
