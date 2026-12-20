#include "Preview.h"
#include "Canvas.h"
#include <format>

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

void SPreview::DrawSyncButton()
{
	ImGuiWindow* Window = ImGui::GetCurrentWindow();
	const ImGuiStyle& Style = ImGui::GetStyle();
	const ImRect TitleBar = Window->TitleBarRect();
	const float ButtonSize = ImGui::GetFontSize();
	// Place the toggle one slot to the left of the native close button.
	const ImVec2 ButtonMin(TitleBar.Max.x - Style.FramePadding.x - ButtonSize * 2.0f - Style.ItemInnerSpacing.x,
		TitleBar.Min.y + Style.FramePadding.y);
	const ImRect Button(ButtonMin, ButtonMin + ImVec2(ButtonSize, ButtonSize));
	const ImGuiID ID = Window->GetID("##SyncWithCanvas");

	// The default content clip excludes the title bar.
	ImRect TitleClip = TitleBar;
	TitleClip.ClipWithFull(Window->OuterRectClipped);
	ImGui::PushClipRect(TitleClip.Min, TitleClip.Max, false);
	if (ImGui::ItemAdd(Button, ID, nullptr, ImGuiItemFlags_NoNav))
	{
		bool bHovered = false;
		bool bHeld = false;
		if (ImGui::ButtonBehavior(Button, ID, &bHovered, &bHeld))
		{
			bSyncWithCanvas = !bSyncWithCanvas;
		}
		if (bHovered || bSyncWithCanvas)
		{
			Window->DrawList->AddRectFilled(Button.Min, Button.Max,
				ImGui::GetColorU32(bHeld || bSyncWithCanvas ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered), Style.FrameRounding);
		}
		const ImVec2 Inset(ButtonSize * 0.25f, ButtonSize * 0.25f);
		Window->DrawList->AddRect(ImFloor(Button.Min + Inset), ImFloor(Button.Max - Inset), ImGui::GetColorU32(ImGuiCol_Text));
		ImGui::SetItemTooltip("%s", bSyncWithCanvas ? "Stop following canvas center" : "Follow canvas center");
	}
	ImGui::PopClipRect();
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
		DrawSyncButton();

		// Resolve the preview source after all canvas windows have updated.
		const std::shared_ptr<SCanvas> Canvas = SCanvas::GetActiveCanvas();
		const FImage* Image = Canvas ? Canvas->GetPreviewImage() : nullptr;
		if (Image && Image->Size.x > 0.0f && Image->Size.y > 0.0f)
		{
			// Give the preview its own view state and borrow the rendered image from the canvas.
			const bool bFirstView = !View;
			if (bFirstView)
			{
				View = std::make_shared<UI::FZXColorView>();
				View->Device = Data.Device;
				View->DeviceContext = Data.DeviceContext;
				View->Scale = ImVec2(1.0f, 1.0f);
				View->Options.bPixelGrid = false;
				View->Options.bAlphaTransparent = false;
				View->BackgroundColor = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
				UI::Draw_ZXColorView_Initialize(View, UI::ERenderType::Sprite);
				// Match canvas sampling at fractional zoom while keeping the preview background.
				View->bPixelCoverageSampling = true;
			}

			// Center the view on the newly selected canvas while preserving the preview zoom.
			if (CanvasSource.lock() != Canvas)
			{
				CanvasSource = Canvas;
				View->ImagePosition = ImVec2(0.5f, 0.5f);
				SyncPanOffset = ImVec2(0.0f, 0.0f);
			}
			View->Image = *Image;

			// Keep both image dimensions at least one screen pixel when zooming out.
			const float MinimumScale = ImMax(0.125f, 1.0f / ImMin(Image->Size.x, Image->Size.y));
			View->ScaleMin = ImVec2(MinimumScale, MinimumScale);
			View->Scale = ImMax(View->Scale, View->ScaleMin);

			// Keep the preview overlays clipped to the content area.
			const ImVec2 PreviewPosition = ImGui::GetCursorScreenPos();
			const ImVec2 PreviewArea = ImGui::GetContentRegionAvail();

			// Follow the visible canvas region and apply the user's preview offset in image coordinates.
			View->bClampImagePosition = !bSyncWithCanvas;
			if (bFirstView || bSyncWithCanvas)
			{
				const ImRect VisibleRect = Canvas->GetVisibleImageRect();
				if (VisibleRect.GetWidth() > 0.0f && VisibleRect.GetHeight() > 0.0f)
				{
					View->ImagePosition = VisibleRect.GetCenter() / Image->Size + SyncPanOffset;
					// Fit both dimensions only when the preview first opens, allowing for the panel border.
					const ImVec2 AvailableSize = PreviewArea - ImVec2(2.0f, 2.0f);
					if (bFirstView && AvailableSize.x > 0.0f && AvailableSize.y > 0.0f)
					{
						const ImVec2 FitScale = AvailableSize / VisibleRect.GetSize();
						const float InitialScale = ImClamp(ImMin(FitScale.x, FitScale.y), MinimumScale, View->ScaleMax.y);
						View->Scale = ImVec2(InitialScale, InitialScale);
					}
				}
			}

			UI::Draw_ZXColorView(View);

			ImDrawList* DrawList = ImGui::GetWindowDrawList();
			const ImVec2 PreviewEnd = PreviewPosition + PreviewArea;
			DrawList->PushClipRect(PreviewPosition, PreviewEnd, true);

			// Project the full canvas bounds into the preview, including its transparent margins.
			if (View->ViewSize.x > 0.0f && View->ViewSize.y > 0.0f &&
				View->ViewSizeUV.x > 0.0f && View->ViewSizeUV.y > 0.0f)
			{
				const ImVec2 CanvasSize = View->ViewSize / View->ViewSizeUV;
				const ImVec2 CanvasMin = View->ViewTopLeftPixel - View->UV.Min * CanvasSize;
				const ImVec2 OutlineGap(3.0f, 3.0f);
				DrawList->AddRect(ImFloor(CanvasMin - OutlineGap), ImFloor(CanvasMin + CanvasSize + OutlineGap),
					ImGui::GetColorU32(ImGuiCol_TextDisabled, 0.6f));
			}

			// Use the status bar's zoom format and anchor the text to the preview window.
			const std::string ScaleText = std::format("x{:.5g}", View->Scale.y);
			const ImVec2 ScalePosition = PreviewEnd - ImGui::CalcTextSize(ScaleText.c_str()) - ImVec2(6.0f, 5.0f);
			DrawList->AddText(ImFloor(ScalePosition), ImGui::GetColorU32(ImGuiCol_Text), ScaleText.c_str());
			DrawList->PopClipRect();

			// Capture middle-button drags that begin inside the preview area.
			ImGui::SetCursorScreenPos(PreviewPosition);
			ImGui::InvisibleButton("##PanPreview", PreviewArea, ImGuiButtonFlags_MouseButtonMiddle);
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) &&
				View->ViewSize.x > 0.0f && View->ViewSize.y > 0.0f)
			{
				const ImVec2 PreviousPosition = View->ImagePosition;
				UI::Add_ZXViewDeltaPosition(View, ImGui::GetIO().MouseDelta);
				if (bSyncWithCanvas)
				{
					// Carry the manual pan forward when the visible canvas center changes.
					SyncPanOffset += View->ImagePosition - PreviousPosition;
				}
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
