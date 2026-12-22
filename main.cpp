#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/Keyboard.hpp>

using namespace geode::prelude;

// ---------- camera ----------

// Moves the zoomed level, never far enough to show past the screen edges
static void setView(PlayLayer* pl, CCPoint pos) {
    auto half = CCDirector::get()->getWinSize() / 2;
    float extra = pl->getScale() - 1.f;
    pl->setPosition({
        std::clamp(pos.x, -half.width * extra, half.width * extra),
        std::clamp(pos.y, -half.height * extra, half.height * extra)
    });
}

static void pan(CCPoint delta) {
    if (auto pl = PlayLayer::get()) setView(pl, pl->getPosition() + delta);
}

// Zooms while keeping the point under `focus` in place
static void zoomAt(float factor, CCPoint focus) {
    auto pl = PlayLayer::get();
    if (!pl) return;
    auto size = CCDirector::get()->getWinSize();
    CCPoint rel = focus - CCPoint { size.width / 2, size.height / 2 };
    float max = static_cast<float>(Mod::get()->getSettingValue<double>("max-zoom"));
    float before = pl->getScale();
    float after = std::clamp(before * factor, 1.f, max);
    CCPoint pos = rel - (rel - pl->getPosition()) * (after / before);
    pl->setScale(after);
    setView(pl, pos);
}

static CCNode* findOverlay() {
    auto scene = CCDirector::get()->getRunningScene();
    return scene ? scene->getChildByIDRecursive("overlay"_spr) : nullptr;
}

// Called whenever gameplay is about to continue or end
static void cleanup() {
    if (auto overlay = findOverlay()) overlay->removeFromParent();
    if (auto pl = PlayLayer::get()) {
        pl->setScale(1.f);
        pl->setPosition({ 0.f, 0.f });
    }
}

// ---------- touch mode (pinch / drag) ----------

class TouchOverlay : public CCLayer {
    Ref<PauseLayer> m_pause;
    std::map<CCTouch*, CCPoint> m_points;

    bool init(PauseLayer* pause) {
        if (!CCLayer::init()) return false;
        m_pause = pause;
        this->setID("overlay"_spr);
        this->setTouchMode(kCCTouchesOneByOne);
        this->setTouchPriority(-1000);
        this->setTouchEnabled(true);

        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        menu->setTouchPriority(-1001);
        auto back = CCMenuItemExt::createSpriteExtra(
            CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png"),
            [this](auto) { this->close(); }
        );
        back->setPosition({ 25.f, CCDirector::get()->getWinSize().height - 25.f });
        menu->addChild(back);
        this->addChild(menu);
        return true;
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (m_points.size() >= 2) return false;
        m_points[touch] = touch->getLocation();
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        auto it = m_points.find(touch);
        if (it == m_points.end()) return;
        CCPoint before = it->second;
        CCPoint now = touch->getLocation();
        it->second = now;

        if (m_points.size() == 1) return pan(now - before);

        CCPoint other;
        for (auto& [key, point] : m_points) {
            if (key != touch) other = point;
        }
        float oldDist = ccpDistance(before, other);
        CCPoint oldMid = (before + other) / 2;
        CCPoint newMid = (now + other) / 2;
        pan(newMid - oldMid);
        if (oldDist > 1.f) zoomAt(ccpDistance(now, other) / oldDist, newMid);
    }

    void ccTouchEnded(CCTouch* touch, CCEvent*) override { m_points.erase(touch); }
    void ccTouchCancelled(CCTouch* touch, CCEvent*) override { m_points.erase(touch); }

public:
    static void open(PauseLayer* pause) {
        if (findOverlay() || !pause->getParent()) return;
        auto ret = new TouchOverlay();
        if (!ret->init(pause)) {
            delete ret;
            return;
        }
        ret->autorelease();
        pause->setVisible(false);
        pause->getParent()->addChild(ret, 1000);
    }

    void close() {
        m_pause->setVisible(true);
        this->removeFromParent();
    }
};

// ---------- desktop input, lives as long as the pause menu ----------

class LensController : public CCNode {
    PauseLayer* m_pause = nullptr;
    bool m_dragging = false;
    CCPoint m_lastMouse;

    // Don't steal scrolling from popups opened on top of the pause menu
    bool popupOpen() {
        auto scene = m_pause->getParent();
        if (!scene) return false;
        for (auto child : CCArrayExt<CCNode*>(scene->getChildren())) {
            if (typeinfo_cast<FLAlertLayer*>(child) || typeinfo_cast<GJDropDownLayer*>(child)) {
                return true;
            }
        }
        return false;
    }

    bool init(PauseLayer* pause) {
        if (!CCNode::init()) return false;
        m_pause = pause;

        this->addEventListener(ScrollWheelEvent(), [this](double, double y) -> bool {
            if (y == 0 || this->popupOpen()) return ListenerResult::Propagate;
            float step = static_cast<float>(Mod::get()->getSettingValue<double>("scroll-step"));
            float amount = static_cast<float>(std::clamp(y, -1.0, 1.0));
            zoomAt(std::pow(1.f + step, amount), getMousePos());
            return ListenerResult::Stop;
        });

        this->addEventListener(MouseInputEvent(), [this](MouseInputData& data) -> bool {
            if (data.button == MouseInputData::Button::Middle) {
                m_dragging = data.action == MouseInputData::Action::Press && !this->popupOpen();
                m_lastMouse = getMousePos();
            }
            return ListenerResult::Propagate;
        });

        this->addEventListener(
            KeybindSettingPressedEventV3(Mod::get(), "toggle-menu"),
            [this](Keybind const&, bool down, bool repeat, double) -> bool {
                if (!down || repeat || this->popupOpen()) return ListenerResult::Propagate;
                if (auto overlay = findOverlay()) static_cast<TouchOverlay*>(overlay)->close();
                else m_pause->setVisible(!m_pause->isVisible());
                return ListenerResult::Stop;
            }
        );

        this->scheduleUpdate();
        return true;
    }

    void update(float) override {
        if (!m_dragging) return;
        auto mouse = getMousePos();
        pan(mouse - m_lastMouse);
        m_lastMouse = mouse;
    }

public:
    static LensController* create(PauseLayer* pause) {
        auto ret = new LensController();
        if (ret->init(pause)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ---------- hooks ----------

class $modify(LensPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        if (!PlayLayer::get()) return;

        this->addChild(LensController::create(this));

        if (!Mod::get()->getSettingValue<bool>("show-button")) return;
        auto menu = CCMenu::create();
        menu->setID("button-menu"_spr);
        menu->setPosition({ 0.f, 0.f });
        auto sprite = ButtonSprite::create("Zoom");
        sprite->setScale(.5f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [this](auto) {
            TouchOverlay::open(this);
        });
        button->setPosition({ 35.f, CCDirector::get()->getWinSize().height - 22.f });
        menu->addChild(button);
        this->addChild(menu, 10);
    }

    // Android back button / Escape leaves zoom mode first
    void keyBackClicked() {
        if (auto overlay = findOverlay()) {
            return static_cast<TouchOverlay*>(overlay)->close();
        }
        PauseLayer::keyBackClicked();
    }
};

class $modify(LensPlayLayer, PlayLayer) {
    void resume() {
        cleanup();
        PlayLayer::resume();
    }
    void resumeAndRestart(bool fromStart) {
        cleanup();
        PlayLayer::resumeAndRestart(fromStart);
    }
    void resetLevel() {
        cleanup();
        PlayLayer::resetLevel();
    }
    void onQuit() {
        cleanup();
        PlayLayer::onQuit();
    }
};
