#pragma once

#include "panels/Panel.h"

namespace atmos::editor
{
    // The scene's render settings: a quality preset, then one category per feature. Saved with the
    // scene and undoable.
    class RenderSettingsPanel final : public Panel
    {
    public:
        RenderSettingsPanel();

    protected:
        void DrawContent(EditorContext& context) override;
    };
}
