#include <Geode/Geode.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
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
        // for closed loops add extra points on both sides so the joint is smooth
        int pad = loop ? 3 : 0;
        int last = loop ? n : n - 1;

        std::vector<float> t, x, y;
        std::vector<KeyframeGameObject*> src;
        float time = 0.f;
        for (int i = -pad; i <= last + pad; i++) {
            auto key = keys[((i % n) + n) % n];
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

        for (int s = pad; s < pad + last; s++) {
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
