#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Notification.hpp>

using namespace geode::prelude;

namespace {
    bool g_sim = false;
    bool g_died = false;
}

// Durante la simulacion, la muerte solo se anota (no mata de verdad)
class $modify(ProbePlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (g_sim) { g_died = true; return; }
        PlayLayer::destroyPlayer(player, object);
    }
};

class $modify(ProbeLayer, GJBaseGameLayer) {
    // true si, haciendo click tras `delay` ticks, sigues vivo `horizon` ticks despues
    bool survives(PlayLayer* pl, int delay, int horizon) {
        auto cp = pl->createCheckpoint();
        g_sim = true;
        g_died = false;
        for (int t = 0; t < horizon && !g_died; t++) {
            if (t == delay) GJBaseGameLayer::pushButton(1, true);
            this->processCommands(1.f / 240.f, false, true);
        }
        GJBaseGameLayer::releaseButton(1, true);
        g_sim = false;
        pl->loadFromCheckpoint(cp);
        return !g_died;
    }

    // pushButton lo llama el toque, fuera del bucle de fisica (mas seguro que handleButton)
    void pushButton(int button, bool isPlayer1) {
        auto pl = typeinfo_cast<PlayLayer*>(this);
        if (!g_sim && pl && isPlayer1 && button == 1 && m_isPracticeMode) {
            std::string r;
            for (int d = 0; d <= 5; d++) r += survives(pl, d, 60) ? 'o' : 'x';
            Notification::create("ticks 0-5: " + r, NotificationIcon::None, 1.5f)->show();
        }
        GJBaseGameLayer::pushButton(button, isPlayer1);
    }
};
