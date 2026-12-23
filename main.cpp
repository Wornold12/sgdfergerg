#include <Geode/Geode.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/DrawGridLayer.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <algorithm>
#include <map>
#include <vector>

using namespace geode::prelude;

// Natural cubic spline through (t, v): returns second derivatives.
static std::vector<float> solveSpline(std::vector<float> const& t, std::vector<float> const& v) {
    size_t n = v.size();
    std::vector<float> m(n, 0.f), c(n, 0.f), d(n, 0.f);
    for (size_t i = 1; i + 1 < n; i++) {
        float h0 = t[i] - t[i - 1];
        float h1 = t[i + 1] - t[i];
        float rhs = 6.f * ((v[i + 1] - v[i]) / h1 - (v[i] - v[i - 1]) / h0);
        float diag = 2.f * (h0 + h1) - h0 * c[i - 1];
        c[i] = h1 / diag;
        d[i] = (rhs - h0 * d[i - 1]) / diag;
    }
    for (size_t i = n; i-- > 1;) {
        if (i + 1 < n) m[i] = d[i] - c[i] * m[i + 1];
    }
    return m;
}

static float evalSpline(
    std::vector<float> const& t, std::vector<float> const& v,
    std::vector<float> const& m, size_t i, float u
) {
    float h = t[i + 1] - t[i];
    float a = 1.f - u;
    return a * v[i] + u * v[i + 1] +
        ((a * a * a - a) * m[i] + (u * u * u - u) * m[i + 1]) * h * h / 6.f;
}

class $modify(CurveEditorLayer, LevelEditorLayer) {
    struct Fields {
        CCDrawNode* m_curveNode = nullptr;
    };

    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;

        auto node = CCDrawNode::create();
        m_objectLayer->addChild(node, 10000);
        m_fields->m_curveNode = node;
        this->schedule(schedule_selector(CurveEditorLayer::redrawCurves), 0.1f);
        return true;
    }

    void redrawCurves(float) {
        auto node = m_fields->m_curveNode;
        if (!node) return;
        node->clear();
        if (m_playbackMode != PlaybackMode::Not) return;

        std::map<int, std::vector<KeyframeGameObject*>> groups;
        for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
            if (obj->m_objectID != 3032) continue;
            if (auto key = typeinfo_cast<KeyframeGameObject*>(obj)) {
                groups[key->m_keyframeGroup].push_back(key);
            }
        }

        for (auto& [id, keys] : groups) {
            if (keys.size() < 2) continue;
            bool anyCurve = std::any_of(keys.begin(), keys.end(), [](auto k) { return k->m_curve; });
            if (!anyCurve) continue;
            std::stable_sort(keys.begin(), keys.end(), [](auto a, auto b) {
                return a->m_keyframeIndex < b->m_keyframeIndex;
            });
            drawPath(node, keys);
        }
    }

    void drawPath(CCDrawNode* node, std::vector<KeyframeGameObject*> const& keys) {
        int n = static_cast<int>(keys.size());
        bool loop = n > 2 && std::any_of(keys.begin(), keys.end(), [](auto k) { return k->m_closeLoop; });
        // the game does not smooth the joint: a closed loop is a natural spline
        // that starts and ends at the first keyframe
        int last = loop ? n : n - 1;

        std::vector<float> t, x, y;
        std::vector<KeyframeGameObject*> src;
        float time = 0.f;
        for (int i = 0; i <= last; i++) {
            auto key = keys[i % n];
            auto pos = key->getPosition();
            t.push_back(time);
            x.push_back(pos.x);
            y.push_back(pos.y);
            src.push_back(key);
            time += std::max(key->m_duration, 0.01f);
        }

        auto mx = solveSpline(t, x);
        auto my = solveSpline(t, y);
        ccColor4F color = { 1.f, 0.15f, 0.15f, 1.f };
        constexpr int steps = 32;

        for (int s = 0; s < last; s++) {
            CCPoint prev = { x[s], y[s] };
            if (!src[s]->m_curve) {
                node->drawSegment(prev, { x[s + 1], y[s + 1] }, 0.8f, color);
                continue;
            }
            for (int k = 1; k <= steps; k++) {
                float u = static_cast<float>(k) / steps;
                CCPoint next = { evalSpline(t, x, mx, s, u), evalSpline(t, y, my, s, u) };
                node->drawSegment(prev, next, 0.8f, color);
                prev = next;
            }
        }
    }
};

// Hide the vanilla keyframe lines: the grid layer gets empty keyframe lists
// only while it is drawing, the real ones are restored right after.
class $modify(NoVanillaLinesGrid, DrawGridLayer) {
    void draw() {
        auto editor = m_editorLayer;
        if (!editor || !editor->m_keyframeObjects || !editor->m_keyframeGroups) {
            DrawGridLayer::draw();
            return;
        }

        auto objects = editor->m_keyframeObjects;
        auto groups = editor->m_keyframeGroups;
        editor->m_keyframeObjects = CCArray::create();
        editor->m_keyframeGroups = CCDictionary::create();

        DrawGridLayer::draw();

        editor->m_keyframeObjects = objects;
        editor->m_keyframeGroups = groups;
    }
};

// ---------- drawing tool ----------

class KeyframeDrawPanel : public CCLayer {
    LevelEditorLayer* m_editor = nullptr;
    CCNode* m_preview = nullptr;
    Slider* m_slider = nullptr;
    CCLabelBMFont* m_label = nullptr;
    std::vector<CCPoint> m_stroke;
    CCRect m_rect;
    bool m_drawing = false;
    bool m_loop = false;
    bool m_painting = false;
    int m_count = 12;

public:
    static KeyframeDrawPanel* create(LevelEditorLayer* editor) {
        auto ret = new KeyframeDrawPanel();
        if (ret->setup(editor)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool setup(LevelEditorLayer* editor) {
        if (!CCLayer::init()) return false;
        m_editor = editor;

        auto win = CCDirector::get()->getWinSize();
        CCPoint c = { win.width / 2, win.height - 90.f };
        m_rect = { c.x - 130.f, c.y - 50.f, 260.f, 100.f };

        auto bg = CCLayerColor::create({ 0, 0, 0, 180 }, 260.f, 100.f);
        bg->setPosition(m_rect.origin);
        this->addChild(bg);

        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        this->addChild(menu);

        this->addText("Draw", { c.x - 90.f, c.y + 32.f });
        auto draw = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(KeyframeDrawPanel::onDraw), 0.6f);
        draw->setPosition({ c.x - 55.f, c.y + 32.f });
        menu->addChild(draw);

        this->addText("Close Loop", { c.x + 30.f, c.y + 32.f });
        auto loop = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(KeyframeDrawPanel::onLoop), 0.6f);
        loop->setPosition({ c.x + 95.f, c.y + 32.f });
        menu->addChild(loop);

        m_label = CCLabelBMFont::create("Keyframes: 12", "bigFont.fnt");
        m_label->setScale(0.4f);
        m_label->setPosition({ c.x, c.y + 10.f });
        this->addChild(m_label);

        m_slider = Slider::create(this, menu_selector(KeyframeDrawPanel::onSlider), 0.8f);
        m_slider->setPosition({ c.x, c.y - 10.f });
        m_slider->setValue((m_count - 3) / 97.f);
        this->addChild(m_slider);

        auto place = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Place"), this, menu_selector(KeyframeDrawPanel::onPlace));
        place->setScale(0.6f);
        place->m_baseScale = 0.6f;
        place->setPosition({ c.x - 45.f, c.y - 33.f });
        menu->addChild(place);

        auto close = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Close"), this, menu_selector(KeyframeDrawPanel::onClose));
        close->setScale(0.6f);
        close->m_baseScale = 0.6f;
        close->setPosition({ c.x + 45.f, c.y - 33.f });
        menu->addChild(close);

        m_preview = CCNode::create();
        m_editor->m_objectLayer->addChild(m_preview, 10001);

        this->setTouchEnabled(true);
        return true;
    }

    void addText(char const* text, CCPoint pos) {
        auto label = CCLabelBMFont::create(text, "bigFont.fnt");
        label->setScale(0.35f);
        label->setPosition(pos);
        this->addChild(label);
    }

    // below menus (-128) so that buttons still work, above the editor itself
    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -127, true);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        m_painting = false;
        if (m_rect.containsPoint(touch->getLocation())) return true;
        if (!m_drawing || m_editor->m_playbackMode != PlaybackMode::Not) return false;
        m_painting = true;
        m_stroke = { m_editor->m_objectLayer->convertTouchToNodeSpace(touch) };
        this->refresh();
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_painting) return;
        auto p = m_editor->m_objectLayer->convertTouchToNodeSpace(touch);
        if (ccpDistance(p, m_stroke.back()) < 4.f) return;
        m_stroke.push_back(p);
        this->refresh();
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override { m_painting = false; }
    void ccTouchCancelled(CCTouch*, CCEvent*) override { m_painting = false; }

    // points spaced evenly along the drawn line
    std::vector<CCPoint> resample() {
        std::vector<CCPoint> out;
        if (m_stroke.size() < 2) return out;
        auto line = m_stroke;
        if (m_loop) line.push_back(line.front());

        float total = 0.f;
        for (size_t i = 1; i < line.size(); i++) total += ccpDistance(line[i - 1], line[i]);
        float step = total / (m_loop ? m_count : m_count - 1);

        size_t seg = 1;
        float passed = 0.f;
        for (int k = 0; k < m_count; k++) {
            float target = step * k;
            float len = ccpDistance(line[seg - 1], line[seg]);
            while (seg + 1 < line.size() && passed + len < target) {
                passed += len;
                seg++;
                len = ccpDistance(line[seg - 1], line[seg]);
            }
            float u = len > 0.f ? std::min((target - passed) / len, 1.f) : 0.f;
            out.push_back(ccpLerp(line[seg - 1], line[seg], u));
        }
        return out;
    }

    void refresh() {
        m_preview->removeAllChildren();
        auto node = CCDrawNode::create();
        m_preview->addChild(node);

        for (size_t i = 1; i < m_stroke.size(); i++) {
            node->drawSegment(m_stroke[i - 1], m_stroke[i], 0.6f, { 1.f, 1.f, 1.f, 0.5f });
        }

        auto pts = this->resample();
        if (pts.empty()) return;

        auto frame = ObjectToolbox::sharedState()->intKeyToFrame(3032);
        for (auto const& p : pts) {
            auto ghost = CCSprite::createWithSpriteFrameName(frame);
            if (!ghost) continue;
            ghost->setOpacity(110);
            ghost->setPosition(p);
            m_preview->addChild(ghost);
        }

        // the path the game will actually follow
        if (m_loop) pts.push_back(pts.front());
        std::vector<float> t, x, y;
        for (size_t i = 0; i < pts.size(); i++) {
            t.push_back(static_cast<float>(i));
            x.push_back(pts[i].x);
            y.push_back(pts[i].y);
        }
        auto mx = solveSpline(t, x);
        auto my = solveSpline(t, y);
        auto top = CCDrawNode::create();
        m_preview->addChild(top, 1);
        for (size_t s = 0; s + 1 < pts.size(); s++) {
            CCPoint prev = pts[s];
            for (int k = 1; k <= 24; k++) {
                float u = k / 24.f;
                CCPoint next = { evalSpline(t, x, mx, s, u), evalSpline(t, y, my, s, u) };
                top->drawSegment(prev, next, 0.8f, { 1.f, 0.15f, 0.15f, 1.f });
                prev = next;
            }
        }
    }

    void onDraw(CCObject* sender) {
        m_drawing = !static_cast<CCMenuItemToggler*>(sender)->isToggled();
    }

    void onLoop(CCObject* sender) {
        m_loop = !static_cast<CCMenuItemToggler*>(sender)->isToggled();
        this->refresh();
    }

    void onSlider(CCObject*) {
        m_count = 3 + static_cast<int>(m_slider->getThumb()->getValue() * 97.f + 0.5f);
        m_label->setString(fmt::format("Keyframes: {}", m_count).c_str());
        this->refresh();
    }

    void onPlace(CCObject*) {
        auto pts = this->resample();
        if (pts.empty()) return;

        int group = 1;
        for (auto obj : CCArrayExt<GameObject*>(m_editor->m_objects)) {
            if (obj->m_objectID != 3032) continue;
            if (auto key = typeinfo_cast<KeyframeGameObject*>(obj)) {
                group = std::max(group, key->m_keyframeGroup + 1);
            }
        }

        // the whole animation lasts 2 seconds, whatever the keyframe count
        float duration = 2.f / (m_loop ? m_count : m_count - 1);
        std::string data;
        for (int i = 0; i < m_count; i++) {
            data += fmt::format(
                "1,3032,2,{},3,{},373,{},374,{},378,1,376,{},10,{};",
                pts[i].x, pts[i].y - 90.f, group, i, m_loop ? 1 : 0, duration);
        }

        auto created = m_editor->createObjectsFromString(data, false, false);
        if (!created) return;
        int i = 0;
        for (auto obj : CCArrayExt<GameObject*>(created)) {
            if (i >= m_count) break;
            CCPoint delta = pts[i++] - obj->getPosition();
            if (m_editor->m_editorUI && ccpLength(delta) > 0.1f) {
                m_editor->m_editorUI->moveObject(obj, delta);
            }
        }
        m_editor->updateKeyframeOrder(group);

        m_stroke.clear();
        this->refresh();
    }

    void onClose(CCObject*) {
        m_preview->removeFromParent();
        this->removeFromParent();
    }
};

class $modify(KeyframeDrawUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;

        auto icon = CCSprite::createWithSpriteFrameName(
            ObjectToolbox::sharedState()->intKeyToFrame(3032));
        if (!icon) return true;

        auto button = CCMenuItemSpriteExtra::create(
            icon, this, menu_selector(KeyframeDrawUI::onKeyframeDraw));
        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        button->setPosition({ CCDirector::get()->getWinSize().width - 26.f, m_toolbarHeight - 5.f });
        menu->addChild(button);
        this->addChild(menu, 100);
        return true;
    }

    void onKeyframeDraw(CCObject*) {
        if (this->getChildByTag(30320)) return;
        if (auto panel = KeyframeDrawPanel::create(m_editorLayer)) {
            this->addChild(panel, 101, 30320);
        }
    }
};
