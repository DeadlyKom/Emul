#pragma once

#include <CoreMinimal.h>
#include "Event.h"
#include "Window.h"

struct FDockSlot
{
	FDockSlot(const std::string& _SlotName = "", float _SplitRatio = 0.0f, ImGuiDir _SplitDir = ImGuiDir::ImGuiDir_None, std::vector<FDockSlot> _ChildSlots = {}, float _FixedPanelSize = 0.0f)
		: SlotName(_SlotName)
		, SplitRatio(_SplitRatio)
		, SplitDir(_SplitDir)
		, FixedPanelSize(_FixedPanelSize)
		, ParentDockID(0)
		, ChildSlots(_ChildSlots)
	{
		ChildDockID[0] = ChildDockID[1] = 0;
	}

	// initialize variable
	std::string SlotName;
	float SplitRatio;
	ImGuiDir SplitDir;
	float FixedPanelSize;

	ImGuiID ParentDockID;
	ImGuiID ChildDockID[2];
	std::vector<FDockSlot> ChildSlots;
};

class SViewerBase : public SWindow
{
	using Super = SWindow;
	using ThisClass = SViewerBase;
	using MenuBarHandler = std::function<void(void)>;

public:
	SViewerBase(EFont::Type _FontName, uint32_t _Width, uint32_t _Height);
	virtual ~SViewerBase() = default;

	// begin SWindow overrides
	virtual void Initialize(const std::vector<std::any>& Args) override;
	virtual void Render() override;
	virtual void Tick(float DeltaTime) override;
	virtual void Destroy() override;
	// end SWindow overrides

	bool SetWindowVisibility(EName::Type WindowType, bool bVisibility = true, const std::wstring& WindowName = L"");
	std::shared_ptr<SWindow> GetWindow(EName::Type WindowType, const std::wstring& WindowName = L"") const;
	std::vector<std::shared_ptr<SWindow>> GetWindows(EName::Type WindowType) const;
	bool IsWindowVisibility(EName::Type WindowType) const;
	void AddWindow(EName::Type WindowType, std::shared_ptr<SWindow> _Window, const FNativeDataInitialize& _Data, const std::vector<std::any>& Args);
	void AppendWindows(const std::map<EName::Type, std::shared_ptr<SWindow>>& _Windows, const FNativeDataInitialize& _Data, const std::vector<std::any>& Args);
	void RemoveWindow(EName::Type WindowType, std::shared_ptr<SWindow> _Window);
	void SetMenuBar(MenuBarHandler Handler);
	void ReleaseUnnecessaryWindows();

	FEventSystem& GetEventSystem() { return EventSystem; }

private:
	bool IsExistsWindow(EName::Type WindowType, std::shared_ptr<SWindow> Window) const;
	void CreateDockLayout(ImGuiID ParentDockID, FDockSlot& Slot);
	ImGuiID GetDockID(const std::string& SlotName);

	bool bDockspaceInitialized;
	ImGuiID DockspaceID;
	FDockSlot Layout;
	FEventSystem EventSystem;
	MenuBarHandler Show_MenuBar;
	MenuBarHandler Input_HotKeys;
	std::unordered_map<EName::Type, std::vector<std::shared_ptr<SWindow>>> Windows;
};

class SViewerChildBase : public SWindow
{
	using Super = SWindow;
public:
	SViewerChildBase(FWindowInitializer& WindowInitializer)
		: SWindow(WindowInitializer)
	{}
	virtual ~SViewerChildBase()
	{
		UnsubscribeAll();
	}

	virtual EName::Type GetTag() const { return NAME_None; }

	std::shared_ptr<SViewerBase> GetParent() const
	{
		return std::dynamic_pointer_cast<SViewerBase>(Data.Parent.lock());
	}

	template <typename EventType>
	void SendEvent(const EventType& Event) const
	{
		if (std::shared_ptr<SViewerBase> Parent = GetParent())
		{
			Parent->GetEventSystem().Publish(Event);
		}
	}

	template <typename EventType>
	void SubscribeEvent(std::function<void(const EventType&)> Handler, std::string_view Tag = "")
	{
		if (std::shared_ptr<SViewerBase> Parent = GetParent())
		{
			Parent->GetEventSystem().Subscribe<EventType>(this, std::move(Handler), Tag);
		}
	}

	void UnsubscribeAll()
	{
		if (std::shared_ptr<SViewerBase> Parent = GetParent())
		{
			Parent->GetEventSystem().Unsubscribe(this);
		}
	}
};
