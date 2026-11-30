#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <hyprland/src/render/Renderer.hpp>

Mat3x3 toTransform(CBox& box, float rotation, Vector2D hotspot, float stretchAngle, Vector2D stretch, double pressAngle, double pressDistance) {
    auto mat = Mat3x3::identity();
    mat.translate(box.pos());

    if (stretch != Vector2D{1, 1}) {
        // center to origin, rotate, shift up, scale, undo
        // we do the shifting up, so the stretch is "only to one side"

        mat.translate({box.w / 2, box.h / 2});
        mat.rotate(stretchAngle);
        mat.translate({0.f, box.h / 2});
        mat.scale(stretch);
        mat.translate({0.f, box.h / -2});
        mat.rotate(-stretchAngle);
        mat.translate({box.w / -2, box.h / -2});
    }

    if (rotation != 0) {
        mat.translate(hotspot);
        mat.rotate(rotation);
        mat.translate(-hotspot);
    }

    if (pressAngle > 0.0001) {
        // Same affine primitives as the stretch path, but tilted so the body
        // swings *towards* the camera: the near end grows across the screen
        // while its projected length foreshortens. Anchored at the hotspot so
        // the tip stays where the user clicked.
        const Vector2D center{box.w / 2.0, box.h / 2.0};
        Vector2D       dir = center - hotspot;
        if (dir.size() < 1.0)
            dir = {0, 1};
        const double beta = std::numbers::pi / 2.0 - std::atan2(dir.y, dir.x);

        // perspective magnification of the end nearest the camera
        const double near = 1.0 + std::sin(pressAngle) / std::max(1.0, pressDistance);
        // keep the near end visibly larger while only gently shortening the
        // projected length; a full cos() makes the cursor read as shrinking
        const double foreshort = 0.5 + 0.5 * std::cos(pressAngle);

        mat.translate(hotspot);
        mat.rotate(-beta);
        mat.scale(Vector2D{near, near * foreshort});
        mat.rotate(beta);
        mat.translate(-hotspot);
    }

    mat.translate(-box.pos());

    return mat;
}

void drawCursor(Render::CRenderContext& ctx, const Mat3x3& transform, SP<Render::ITexture> tex, CBox box, CRegion damage, bool nearest) {
    Mat3x3 proj = ctx.m_data.targetProjection.copy().multiply(transform);

    std::swap(ctx.m_data.targetProjection, proj);
    ctx.m_data.useNearestNeighbor = nearest;

    g_pHyprRenderer->draw(ctx, CTexPassElement::SRenderData{.tex = tex, .box = box}, damage);

    std::swap(ctx.m_data.targetProjection, proj);
    ctx.m_data.useNearestNeighbor = false;
}
