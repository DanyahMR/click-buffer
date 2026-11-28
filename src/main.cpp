#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>

using namespace geode::prelude;

namespace {
    struct BufferState {
        int framesLeft = 0;
        bool held = false;
        bool synthRelease = false;
    };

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
