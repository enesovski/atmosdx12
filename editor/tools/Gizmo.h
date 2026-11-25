#pragma once

#include <DirectXMath.h>

namespace atmos::editor
{
    struct EditorContext;

    // Move/rotate/scale gizmo for the primary selection; a drag is one undo step.
    // Returns true while hovered or dragged, so clicks do not select through it.
    bool DrawTransformGizmo(EditorContext& context, DirectX::XMFLOAT2 rectMin, DirectX::XMFLOAT2 rectSize);
}
