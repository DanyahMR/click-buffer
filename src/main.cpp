#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/ui/Notification.hpp>

using namespace geode::prelude;

namespace {
    struct BufferState {
        int framesLeft = 0;
        bool held = false;
        bool synthRelease = false;
    };

    bool g_sim = false;
    bool g_died = false;

    bool settingEnabled() { return Mod::get()->getSettingValue<bool>("enabled"); }
    int settingFrames() { return static_cast<int>(Mod::get()->getSettingValue<int64_t>("buffer-frames")); }
    bool settingOnlyPractice() { return Mod::get()->getSettingValue<bool>("only-practice"); }

    bool touchingOrb(PlayerObject* p) {
        return p->m_touchingRings && p->m_touchingRings->count() > 0;
    }
    bool isGroundMode(PlayerObject* p) {
        return !p->m_isShip && !p->m_isBird && !p->m_isDart && !p->m_isSwing;
    }
    bool clickWouldAct(PlayerObject* p) {
        if (touchingOrb(p)) return true;
        if (isGroundMode(p)) return p->m_isOnGround;
        return true;
    }
}

// Durante la simulacion la muerte solo se anota, no mata de verdad
class $modify(ProbePlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (g_sim) { g_died = true; return; }
        PlayLayer::destroyPlayer(player, object);
    }
};

// Durante la simulacion no se dibuja la estela del wave
class $modify(ProbeHardStreak, HardStreak) {
    void addPoint(cocos2d::CCPoint point) {
        if (g_sim) return;
        HardStreak::addPoint(point);
    }
};

class $modify(ClickBufferLayer, GJBaseGameLayer) {
    struct Fields {
        BufferState p1;
        BufferState p2;
        bool injecting = false;
    };

    bool bufferAllowed() {
        if (!settingEnabled() || m_isEditor) return false;
        if (settingOnlyPractice() && !m_isPracticeMode) return false;
        return true;
    }

    BufferState& stateFor(bool isP1) { return isP1 ? m_fields->p1 : m_fields->p2; }
    PlayerObject* playerFor(bool isP1) { return isP1 ? m_player1 : m_player2; }

    // true si, haciendo click tras `delay` ticks, sigues vivo `horizon` ticks despues
    bool survives(PlayLayer* pl, int delay, int horizon) {
        auto cp = pl->createCheckpoint();
        g_sim = true;
        g_died = false;
        m_fields->injecting = true;
        for (int t = 0; t < horizon && !g_died; t++) {
            if (t == delay) GJBaseGameLayer::handleButton(true, 1, true);
            this->processCommands(1.f / 240.f, false, true);
        }
        GJBaseGameLayer::handleButton(false, 1, true);
        m_fields->injecting = false;
        g_sim = false;
        pl->loadFromCheckpoint(cp);
        return !g_died;
    }

    bool queueHasPush() {
        for (auto& c : m_queuedButtons) {
            if (c.m_isPush) return true;
        }
        return false;
    }

    void probeClick() {
        auto pl = typeinfo_cast<PlayLayer*>(this);
        if (!pl || !m_isPracticeMode) return;

        // Si el click normal te salva, no hay nada mas que probar
        if (survives(pl, 0, 30)) {
            Notification::create("click ahora: ok", NotificationIcon::None, 0.6f)->show();
            return;
        }
        std::string r = "x";
        for (int d = 1; d <= 5; d++) r += survives(pl, d, 30) ? 'o' : 'x';
        Notification::create("ticks 0-5: " + r, NotificationIcon::None, 1.5f)->show();
    }

    // La cola real de toques no se toca mientras se simula
    void processQueuedButtons(float dt, bool clearQueue) {
        if (g_sim) return;
        GJBaseGameLayer::processQueuedButtons(dt, clearQueue);
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (m_fields->injecting || button != 1) {
            GJBaseGameLayer::handleButton(down, button, isPlayer1);
            return;
        }

        auto& s = stateFor(isPlayer1);
        auto player = playerFor(isPlayer1);
        bool early = down && bufferAllowed() && player && !player->m_isDead
            && !clickWouldAct(player);

        GJBaseGameLayer::handleButton(down, button, isPlayer1);

        s.held = down;
        if (down) s.framesLeft = early ? settingFrames() : 0;
    }

    void update(float dt) {
        // Hay un click en cola que el juego aun no procesa: probar ahora, fuera del bucle de fisica
        if (!g_sim && queueHasPush()) probeClick();

        GJBaseGameLayer::update(dt);
        tickBuffer(true);
        tickBuffer(false);
    }

    void tickBuffer(bool isP1) {
        auto& s = stateFor(isP1);
        auto player = playerFor(isP1);

        if (s.synthRelease) {
            s.synthRelease = false;
            if (!s.held) inject(false, isP1);
        }
        if (s.framesLeft <= 0 || !player) return;
        if (player->m_isDead || !bufferAllowed()) { s.framesLeft = 0; return; }

        bool orb = touchingOrb(player);
        bool ground = isGroundMode(player) && player->m_isOnGround;

        if (ground && s.held && !orb) {
            s.framesLeft = 0;
        } else if (orb || ground) {
            if (s.held) inject(false, isP1);
            inject(true, isP1);
            if (!s.held) s.synthRelease = true;
            s.framesLeft = 0;
        } else {
            s.framesLeft--;
        }
    }

    void inject(bool down, bool isP1) {
        m_fields->injecting = true;
        GJBaseGameLayer::handleButton(down, 1, isP1);
        m_fields->injecting = false;
    }
};
