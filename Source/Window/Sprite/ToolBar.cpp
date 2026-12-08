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

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, PanelPadding);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, FramePadding);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ItemSpacing);
		ImGui::BeginChild("##Tools", ImVec2(0.0f, PanelHeight), ImGuiChildFlags_AlwaysUseWindowPadding, PanelFlags);

		// Include the editor padding to the right of the docked panel.
		const ImGuiViewport* Viewport = ImGui::GetWindowViewport();
		const float VisibleWidth = Viewport->Pos.x + Viewport->Size.x - ImGui::GetWindowPos().x;
		const float PanelWidth = ImGui::GetWindowWidth();
		auto ButtonLambda = [VisibleWidth, PanelWidth](const char* ID, FImageHandle ImageHandle, bool bSelectedCondition) -> bool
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
			return ImGui::ImageButton(ID, Image.ShaderResourceView, Image.Size, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), BackgroundColor, bSelectedCondition ? SelectedColor : TintColor);
		};

		if (ButtonLambda("Tools##RectangleMarquee", ImageRectangleMarquee, IsEqualToolMode(EToolMode::RectangleMarquee)))
		{
			SetToolMode(EToolMode::RectangleMarquee, true);
		}
		if (ButtonLambda("Tools##Pencil", ImagePencil, IsEqualToolMode(EToolMode::Pencil)))
		{
			SetToolMode(EToolMode::Pencil, true);
		}
		if (ButtonLambda("Tools##Eraser", ImageEraser, IsEqualToolMode(EToolMode::Eraser)))
		{
			SetToolMode(EToolMode::Eraser, true);
		}
		if (ButtonLambda("Tools##Eyedropper", ImageEyedropper, IsEqualToolMode(EToolMode::Eyedropper)))
		{
			SetToolMode(EToolMode::Eyedropper, true);
		}
		if (ButtonLambda("Tools##PaintBucket", ImagePaintBucket, IsEqualToolMode(EToolMode::PaintBucket)))
		{
			SetToolMode(EToolMode::PaintBucket, true);
		}

		bool bInvertEnabled = false;
		if (const std::shared_ptr<SViewerBase> Parent = GetParent())
		{
			for (const std::shared_ptr<SWindow>& Window : Parent->GetWindows(NAME_Canvas))
			{
				const std::shared_ptr<SCanvas> Canvas = std::dynamic_pointer_cast<SCanvas>(Window);
				if (Canvas && Canvas->IsOpen() && Canvas->IsActiveCanvas())
				{
					bInvertEnabled = Canvas->IsIPMMode();
					break;
				}
			}
		}
		ImGui::BeginDisabled(!bInvertEnabled);
		if (ButtonLambda("Tools##Invert", ImageInvert, IsEqualToolMode(EToolMode::Invert)))
		{
			SetToolMode(EToolMode::Invert, true);
		}
		ImGui::EndDisabled();

		if (IsEqualToolMode(EToolMode::Invert) && ImGui::Shortcut(ImGuiKey_Escape, ImGuiInputFlags_RouteFocused))
		{
			SetToolMode(EToolMode::None, true);
		}

		//ImGui::Text("%i, %i", ToolMode[0], ToolMode[1]);

		ImGui::EndChild();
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
