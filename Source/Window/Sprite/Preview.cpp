#include "Preview.h"
#include "Canvas.h"

namespace
{
	static const wchar_t* ThisWindowName = L"Preview";
}

SPreview::SPreview(EFont::Type _FontName)
	: Super(FWindowInitializer()
		.SetName(ThisWindowName)
		.SetFontName(_FontName)
		.SetOpen(false))
{}

void SPreview::Open()
{
	Super::Open();
	Focus();
}

void SPreview::Render()
{
	if (!IsOpen())
	{
		return;
	}

	// Focus the window when the toolbar opens it.
	if (NeedFocus())
	{
		ImGui::SetNextWindowFocus();
		ResetFocus();
	}

	const ImGuiViewport* Viewport = ImGui::GetMainViewport();

	// Keep the preview above its owner while the editor retains keyboard focus.
	ImGuiWindowClass PreviewWindowClass;
	PreviewWindowClass.ParentViewportId = Viewport->ID;
	PreviewWindowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoTaskBarIcon;
	ImGui::SetNextWindowClass(&PreviewWindowClass);

	// Place a new preview near the right edge of the editor's visible area.
	const ImVec2 PreviewSize(320.0f, 260.0f);
	const float InitialOffsetX = ImMax(0.0f, Viewport->WorkSize.x - PreviewSize.x - 64.0f);
	ImGui::SetNextWindowPos(Viewport->WorkPos + ImVec2(InitialOffsetX, 32.0f), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize(PreviewSize, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSizeConstraints(ImVec2(96.0f, 80.0f), ImVec2(FLT_MAX, FLT_MAX));

	const ImGuiWindowFlags PreviewFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	if (ImGui::Begin(GetWindowName().c_str(), &bOpen, PreviewFlags))
	{
		// Resolve the preview source after all canvas windows have updated.
		const std::shared_ptr<SCanvas> Canvas = SCanvas::GetActiveCanvas();
		const FImage* Image = Canvas ? Canvas->GetPreviewImage() : nullptr;
		if (Image && Image->Size.x > 0.0f && Image->Size.y > 0.0f)
		{
			// Give the preview its own view state and borrow the rendered image from the canvas.
			if (!View)
			{
				View = std::make_shared<UI::FZXColorView>();
				View->Device = Data.Device;
				View->DeviceContext = Data.DeviceContext;
				View->Scale = ImVec2(1.0f, 1.0f);
				View->Options.bPixelGrid = false;
				View->bOnlyNearestSampling = true;
				UI::Draw_ZXColorView_Initialize(View, UI::ERenderType::Sprite);
			}

			// Center the view on the newly selected canvas while preserving the preview zoom.
			if (CanvasSource.lock() != Canvas)
			{
				CanvasSource = Canvas;
				View->ImagePosition = ImVec2(0.5f, 0.5f);
			}
			View->Image = *Image;

			// Keep both image dimensions at least one screen pixel when zooming out.
			const float MinimumScale = ImMax(0.125f, 1.0f / ImMin(Image->Size.x, Image->Size.y));
			View->ScaleMin = ImVec2(MinimumScale, MinimumScale);
			View->Scale = ImMax(View->Scale, View->ScaleMin);

			// Capture middle-button drags that begin inside the preview area.
			const ImVec2 PreviewPosition = ImGui::GetCursorScreenPos();
			const ImVec2 PreviewArea = ImGui::GetContentRegionAvail();
			UI::Draw_ZXColorView(View);
			ImGui::SetCursorScreenPos(PreviewPosition);
			ImGui::InvisibleButton("##PanPreview", PreviewArea, ImGuiButtonFlags_MouseButtonMiddle);
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) &&
				View->ViewSize.x > 0.0f && View->ViewSize.y > 0.0f)
			{
				UI::Add_ZXViewDeltaPosition(View, ImGui::GetIO().MouseDelta);
			}

			// Apply the wheel to the preview only while its window is hovered.
			const float MouseWheel = ImGui::GetIO().MouseWheel;
			if (MouseWheel != 0.0f && ImGui::IsWindowHovered() && View->ViewSize.x > 0.0f && View->ViewSize.y > 0.0f)
			{
				UI::Set_ZXViewScale(View, MouseWheel);
			}
		}
		else
		{
			CanvasSource.reset();
			ImGui::TextUnformatted("No canvas image.");
		}
	}
	ImGui::End();
}

void SPreview::Destroy()
{
	if (View)
	{
		UI::Draw_ZXColorView_Shutdown(View);
		View.reset();
	}
}
