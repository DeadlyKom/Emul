#include "ToolBar.h"
#include "Canvas.h"
#include <Window/Sprite/Events.h>
#include "resource.h"

namespace
{
	static const wchar_t* ThisWindowName = L"Tool Bar";
}

SToolBar::SToolBar(EFont::Type _FontName, std::string _DockSlot /*= ""*/)
	: Super(FWindowInitializer()
		.SetName(ThisWindowName)
		.SetFontName(_FontName)
		.SetDockSlot(_DockSlot))
{
	ToolMode[0] = EToolMode::None;
	ToolMode[1] = EToolMode::None;
}

void SToolBar::NativeInitialize(const FNativeDataInitialize& Data)
{
	Super::NativeInitialize(Data);

	SubscribeEvent<FEvent_Canvas>(
		[this](const FEvent_Canvas& Event)
		{
			if (Event.Tag == FEventTag::ChangeToolModeTag)
			{
				SetToolMode(Event.ChangeToolMode.ToolMode, true, true);
			}
		});

	SubscribeEvent<FEvent_ToolBar>(
		[this](const FEvent_ToolBar& Event)
		{
			if (Event.Tag == FEventTag::RequestToolModeTag)
			{
				FEvent_ToolBar Event;
				Event.Tag = FEventTag::ChangeToolModeTag;
				Event.ChangeToolMode.ToolMode = ToolMode[0];
				SendEvent(Event);
			}
		});
}

void SToolBar::Initialize(const std::vector<std::any>& Args)
{
	ImageRectangleMarquee = FImageBase::LoadImageFromResource(IDB_RECTANGLE_MARQUEE, TEXT("PNG")).Handle;
	ImagePencil = FImageBase::LoadImageFromResource(IDB_PENCIL, TEXT("PNG")).Handle;
	ImageEraser = FImageBase::LoadImageFromResource(IDB_ERASER, TEXT("PNG")).Handle;
	ImageEyedropper = FImageBase::LoadImageFromResource(IDB_EYEDROPPER, TEXT("PNG")).Handle;
	ImagePaintBucket = FImageBase::LoadImageFromResource(IDB_PAINTBUCKET, TEXT("PNG")).Handle;
	ImageInvert = FImageBase::LoadImageFromResource(IDB_INVERT, TEXT("PNG")).Handle;
	ImagePreview = FImageBase::LoadImageFromResource(IDB_PREVIEW, TEXT("PNG")).Handle;
}

void SToolBar::Render()
{
	if (!IsOpen())
	{
		Close();
		return;
	}

	const ImGuiWindowFlags PanelFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	const bool bVisible = ImGui::Begin(GetWindowName().c_str(), nullptr, PanelFlags);
	ImGui::PopStyleVar();
	if (bVisible)
	{
		const ImVec2 PanelPadding(0.0f, 8.0f);
		const ImVec2 FramePadding(1.0f, 1.0f);
		const ImVec2 ItemSpacing(1.0f, 1.0f);
		const float ButtonHeight = 32.0f + FramePadding.y * 2.0f;
		const float PanelHeight = PanelPadding.y * 2.0f + ButtonHeight * 6.0f + ItemSpacing.y * 5.0f;

		// Reserve the bottom row for Preview so it cannot overlap the drawing tools.
		const float PreviewY = ImMax(0.0f, ImGui::GetWindowHeight() - PanelPadding.y - ButtonHeight);
		const float ToolsHeight = ImClamp(PreviewY - ItemSpacing.y, 4.0f, PanelHeight);

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, PanelPadding);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, FramePadding);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ItemSpacing);

		// Include the editor padding to the right of the docked panel.
		const ImGuiViewport* Viewport = ImGui::GetWindowViewport();
		const float VisibleWidth = Viewport->Pos.x + Viewport->Size.x - ImGui::GetWindowPos().x;
		const float PanelWidth = ImGui::GetWindowWidth();
		auto ButtonLambda = [VisibleWidth, PanelWidth](const char* ID, const char* Tooltip, FImageHandle ImageHandle, bool bSelectedCondition) -> bool
		{
			FImageBase& Images = FImageBase::Get();
			FImage& Image = Images.GetImage(ImageHandle);
			if (!Image.IsValid())
			{
				return false;
			}

			const ImVec4 BackgroundColor = ImVec4(0.0f, 0.0f, 0.0f, 1.0f);
			const ImVec4 TintColor = ImVec4(1.0f, 1.0f, 1.0f, 0.5f);
			const ImVec4 SelectedColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

			// Center the button in the visible strip and keep it inside the panel.
			const float ButtonWidth = Image.Size.x + ImGui::GetStyle().FramePadding.x * 2.0f;
			const float ButtonOffsetX = ImClamp((VisibleWidth - ButtonWidth) * 0.5f, 0.0f, ImMax(0.0f, PanelWidth - ButtonWidth));
			ImGui::SetCursorPosX(ButtonOffsetX);
			const bool bPressed = ImGui::ImageButton(ID, Image.ShaderResourceView, Image.Size, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), BackgroundColor, bSelectedCondition ? SelectedColor : TintColor);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
			ImGui::SetItemTooltip("%s", Tooltip);
			ImGui::PopStyleVar();
			return bPressed;
		};

		ImGui::BeginChild("##Tools", ImVec2(0.0f, ToolsHeight), ImGuiChildFlags_AlwaysUseWindowPadding, PanelFlags);

		if (ButtonLambda("Tools##RectangleMarquee", "Rectangle Marquee\nM", ImageRectangleMarquee, IsEqualToolMode(EToolMode::RectangleMarquee)))
		{
			SetToolMode(EToolMode::RectangleMarquee, true);
		}
		if (ButtonLambda("Tools##Pencil", "Pencil\nB", ImagePencil, IsEqualToolMode(EToolMode::Pencil)))
		{
			SetToolMode(EToolMode::Pencil, true);
		}
		if (ButtonLambda("Tools##Eraser", "Eraser\nE", ImageEraser, IsEqualToolMode(EToolMode::Eraser)))
		{
			SetToolMode(EToolMode::Eraser, true);
		}
		if (ButtonLambda("Tools##Eyedropper", "Eyedropper\nI", ImageEyedropper, IsEqualToolMode(EToolMode::Eyedropper)))
		{
			SetToolMode(EToolMode::Eyedropper, true);
		}
		if (ButtonLambda("Tools##PaintBucket", "Paint Bucket\nG", ImagePaintBucket, IsEqualToolMode(EToolMode::PaintBucket)))
		{
			SetToolMode(EToolMode::PaintBucket, true);
		}

		// Check whether the active canvas supports Invert.
		const std::shared_ptr<SCanvas> Canvas = SCanvas::GetActiveCanvas();
		ImGui::BeginDisabled(!Canvas || !Canvas->IsIPMMode());
		if (ButtonLambda("Tools##Invert", "Invert\nV", ImageInvert, IsEqualToolMode(EToolMode::Invert)))
		{
			SetToolMode(EToolMode::Invert, true);
		}
		ImGui::EndDisabled();

		//ImGui::Text("%i, %i", ToolMode[0], ToolMode[1]);

		ImGui::EndChild();

		const std::shared_ptr<SViewerBase> Parent = GetParent();
		const std::shared_ptr<SWindow> Preview = Parent ? Parent->GetWindow(NAME_SpritePreview) : nullptr;
		const bool bPreviewOpen = Preview && Preview->IsOpen();
		const bool bCanTogglePreview = Preview && (bPreviewOpen || Canvas);

		// Draw the Preview button once its icon has loaded.
		bool bPreviewPressed = false;
		if (ImagePreview.IsValid())
		{
			ImGui::SetCursorPosY(PreviewY);
			ImGui::BeginDisabled(!bCanTogglePreview);
			bPreviewPressed = ButtonLambda("Tools##Preview", "Preview\nF7", ImagePreview, bPreviewOpen);
			ImGui::EndDisabled();
		}

		// Toggle Preview from the keyboard or the toolbar button.
		if (bCanTogglePreview && (ImGui::Shortcut(ImGuiKey_F7, ImGuiInputFlags_RouteGlobal) || bPreviewPressed))
		{
			if (bPreviewOpen)
			{
				Preview->Close();
			}
			else
			{
				Preview->Open();
			}
		}

		ImGui::PopStyleVar(3);
	}
	ImGui::End();
}

void SToolBar::Destroy()
{
	UnsubscribeAll();
}

void SToolBar::SetToolMode(EToolMode::Type NewToolMode, bool bForce /*= true*/, bool bEvent /*= false*/)
{
	if (ToolMode[0] != NewToolMode)
	{
		ToolMode[1] = bForce ? EToolMode::None : ToolMode[0];
		ToolMode[0] = NewToolMode;
	}
	else if (ToolMode[1] != EToolMode::None)
	{
		if (ToolMode[1] != NewToolMode)
		{
			ToolMode[0] = ToolMode[1];
		}
		else
		{
			ToolMode[0] = EToolMode::None;
		}
		ToolMode[1] = EToolMode::None;
	}

	if (!bEvent)
	{
		FEvent_ToolBar Event;
		Event.Tag = FEventTag::ChangeToolModeTag;
		Event.ChangeToolMode.ToolMode = NewToolMode;
		SendEvent(Event);
	}
}
