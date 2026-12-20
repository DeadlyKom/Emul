#pragma once

#include <Core/ViewerBase.h>

class SCanvas;
namespace UI { struct FZXColorView; }

class SPreview : public SViewerChildBase
{
	using Super = SViewerChildBase;

public:
	SPreview(EFont::Type _FontName);
	virtual ~SPreview() = default;

	virtual void Open() override;
	virtual void Render() override;
	virtual void Destroy() override;

private:
	void DrawSyncButton();

	bool bSyncWithCanvas = false;
	ImVec2 SyncPanOffset = ImVec2(0.0f, 0.0f);
	std::weak_ptr<SCanvas> CanvasSource;
	std::shared_ptr<UI::FZXColorView> View;
};
