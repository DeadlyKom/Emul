#pragma once

#include <CoreMinimal.h>
#include <Core/ViewerBase.h>
#include <Core/Image.h>
#include <Utils/UndoQueue.h>
#include <Utils/Aseprite/Format.h>
#include <Utils/6912/CodeGenerator.h>
#include <Utils/UI/Draw_ZXColorVideo.h>
#include "Palette.h"
#include "ToolBar.h"
#include "Definition.h"
#include "UndoAction.h"

namespace EFrameMode { enum Type; }
enum class EImageFormat;
struct FSprite;
struct FKeyframes;
struct FInvertStrokeAction;
struct FFloatingPaste;
struct FSourceZXApplyAction;
struct FSourceCanvasEditAction;
struct FPaintBucketFill;

namespace FCanvasOptionsFlags
{
	enum Type
	{
		None		= 0,
		Source		= 1 << 0,
		Ink			= 1 << 1,
		Attribute	= 1 << 2,
		Mask		= 1 << 3,
	};
}

class SCanvas : public SViewerChildBase
{
	using Super = SViewerChildBase;
	using ThisClass = SCanvas;

public:
	SCanvas(EFont::Type _FontName, const std::wstring& Name = L"", const std::filesystem::path& SourcePathFile = {});
	virtual ~SCanvas() = default;

	virtual void NativeInitialize(const FNativeDataInitialize& Data) override;
	virtual void Initialize(const std::vector<std::any>& Args) override;
	virtual void SetupHotKeys() override;
	virtual void Tick(float DeltaTime) override;
	virtual void Render() override;
	virtual void Destroy() override;

	const std::filesystem::path& GetSourcePathFile() const { return SourcePathFile; }
	bool CanReloadFromSource() const;
	bool HasUnsavedChanges() const { return bSourceDirty || bAsepriteSourceDirty || bIPMDirty; }
	bool ReloadFromSource();
	static bool ReadSCR(const std::filesystem::path& FilePath, std::vector<uint8_t>& ScreenData);
	bool CanExportSCR() const;
	void Imput_Save();
	bool SaveAs(const std::filesystem::path& FilePath);
	void SetAsepriteLayerAssignments(
		const std::string& InkLayer,
		const std::string& AttributeLayer,
		const std::string& MaskLayer);
	EImageFormat GetImageFormat() const { return ImageFormat; }
	bool HasTimeline() const;
	bool IsActiveCanvas() const;
	static std::shared_ptr<SCanvas> GetActiveCanvas();
	const FImage* GetPreviewImage() const;
	ImRect GetVisibleImageRect() const;
	bool IsIPMMode() const { return !(OptionsFlags[0] & FCanvasOptionsFlags::Source); }
	EToolMode::Type GetToolMode() const { return ToolMode[0]; }
	int32_t GetSelectedFrameIndex() const { return SelectedSpritesFrame; }
	CodeGenerator::FResult BuildCodeGenerationResult(const CodeGenerator::FOptions& Options, const std::string& LabelName, const CodeGenerator::FProgressInfo* Progress = nullptr);

private:
	void Draw_PopupMenu();
	void Draw_PopupMenu_CreateSprite();
	void Draw_FrameInversionPopup();
	void Draw_SourceZXDiffPopup();
	bool CanPreviewSourceZXDiff() const;
	void UpdateSourceZXDiffPreview();
	void ApplySourceZXDiff();

	void Input_HotKeys();
	void Input_Mouse();

	// set mode
	void SetToolMode(EToolMode::Type NewToolMode, bool bForce = true, bool bEvent = false);
	bool IsEqualToolMode(EToolMode::Type Equal, uint8_t Index = 0) const { return ToolMode[Index] == Equal; }

	void Imput_SetToolMode_None()				{ SetToolMode(EToolMode::None, true);				}
	void Imput_SetToolMode_RectangleMarquee()	{ SetToolMode(EToolMode::RectangleMarquee, true);	}
	void Imput_SetToolMode_Pencil()				{ SetToolMode(EToolMode::Pencil, true);				}
	void Imput_SetToolMode_Eraser()				{ SetToolMode(EToolMode::Eraser, true);				}
	void Imput_SetToolMode_Eyedropper()			{ SetToolMode(EToolMode::Eyedropper, true);			}
	void Imput_SetToolMode_PaintBucket()		{ SetToolMode(EToolMode::PaintBucket, true);		}
	void Imput_SetToolMode_Invert();
	void ApplyToolMode();

	void Imput_SelectAll();
	void Imput_Copy() { CopySelectionToClipboard(false); }
	void Imput_Paste();
	void HandleFloatingPaste();
	void UpdateFloatingPastePreview();
	void DrawZXCanvasImage(const std::vector<uint8_t>& InkData, const std::vector<uint8_t>& AttributeData, const std::vector<uint8_t>& MaskData);
	void FinishFloatingPaste(bool bApply, bool bKeepMarquee = false);
	void Imput_Cut() { CopySelectionToClipboard(true); }
	void CopySelectionToClipboard(bool bCut);
	void CommitZXCanvasEdit(const std::shared_ptr<FSourceZXApplyAction>& Action);
	void CommitSourceCanvasEdit(const std::shared_ptr<FSourceCanvasEditAction>& Action);
	void Imput_Fill();
	void Imput_Delete();
	void Imput_Undo();
	void Imput_Redo();
	bool PrepareToChangeFrame();

	// timeline
	void Imput_PreviousFrame();
	void Imput_Play();
	void Imput_NextFrame();

	void Reset_RectangleMarquee();
	void Handler_RectangleMarquee(bool bHovered);
	void Handler_Pencil();
	void Handler_Eraser();
	void Draw_EraserOutline();
	ImRect GetEraserRect(const ImVec2& Pixel) const;
	bool IsEraserPixel(const ImVec2& BrushPixel, const ImVec2& Pixel) const;
	void ResetEraserStroke();
	void Handler_PaintBucket();
	void ApplyPaintBucketFill(const FPaintBucketFill& Fill, const ImVec2& Offset, const ImRect& Bounds,
		FSourceCanvasEditAction* SourceEdit, FSourceZXApplyAction* ZXEdit) const;
	void Handler_Invert();
	void InvertStrokeCell(int32_t CellX, int32_t CellY);
	void ResetInvertStroke();
	void Handler_Eyedropper();

	bool SaveSource(const std::filesystem::path& SavePath, const std::filesystem::path& SaveName);
	bool SaveIPM(const std::filesystem::path& SavePath, const std::filesystem::path& SaveName);
	bool ExportPNG(const std::filesystem::path& FilePath, bool bSource) const;
	bool ExportSCR(const std::filesystem::path& FilePath) const;
	void ApplySCR(const std::vector<uint8_t>& ScreenData);
	std::filesystem::path GetSpriteSourcePath() const;
	bool Load(const std::filesystem::path& LoadPath, const std::filesystem::path& LoadName, bool bLoadImage = true);
	std::filesystem::path GetAsepriteFrameOverridePath(int32_t Frame, const char* Extension) const;
	bool LoadAsepriteFrameOverride(
		int32_t Frame,
		std::vector<uint8_t>& InkData,
		std::vector<uint8_t>& AttributeData,
		std::vector<uint8_t>& MaskData) const;
	bool ApplyAsepriteLayerOverrides(
		int32_t Frame,
		std::vector<uint8_t>& InkData,
		std::vector<uint8_t>& AttributeData,
		std::vector<uint8_t>& MaskData) const;
	bool SaveAsepriteFrameOverride(
		int32_t Frame,
		const std::vector<uint8_t>& InkData,
		const std::vector<uint8_t>& AttributeData,
		const std::vector<uint8_t>& MaskData) const;
	bool BuildAsepriteFrameZXData(
		int32_t Frame,
		std::vector<uint8_t>& InkData,
		std::vector<uint8_t>& AttributeData,
		std::vector<uint8_t>& MaskData,
		bool bLoadFrameOverride = true) const;
	bool BuildPNGSourceZXData(
		int32_t& SourceWidth,
		int32_t& SourceHeight,
		std::vector<uint8_t>& IndexedData,
		std::vector<uint8_t>& InkData,
		std::vector<uint8_t>& AttributeData,
		std::vector<uint8_t>& MaskData) const;
	bool BuildSourceZXDiff(int32_t Frame, struct FSourceZXDiff& Output) const;
	void InvertZXDataInRect(
		std::vector<uint8_t>& InkData,
		std::vector<uint8_t>& AttributeData,
		const ImRect& Rect,
		bool bInvertPixels,
		bool bInvertAttributes) const;
	bool ApplyFrameInversion();
	void ConversionToZX(const UI::FConversationSettings& Settings);
	void ConversionToCanvas(const UI::FConversationSettings& Settings);
	bool UpdateAsepriteFrameFromSource();
	void NotifySpritesUpdated(
		int32_t Frame,
		const std::vector<uint8_t>& IndexedData,
		const std::vector<uint8_t>& InkData,
		const std::vector<uint8_t>& AttributeData,
		const std::vector<uint8_t>& MaskData);
	void Set_PixelToCanvas(const ImVec2& Position, uint8_t ButtonIndex);
	FPixelToCanvas GetBrushOperation(uint8_t ButtonIndex) const;

	void UpdateCursorColor();

	void ChangeFrameMode(EFrameMode::Type NewFrameMode);

	// update canvas
	void RebuildCanvasFromAseprite(int32_t Frame = 0);
	bool FrameDifferenceZXColor(int32_t Frame, std::vector<uint8_t>& OutputDifference_InkData, std::vector<uint8_t>& OutputDifference_AttributeData, std::vector<uint8_t>& OutputDifference_MaskData, bool bReverse = false);

	// undo/redo
	void UndoSwapPixel(FPixelToCanvas& Param);
	void SwapZXPixels(FPixelToCanvas& Param, std::vector<uint8_t>& InkData,
		std::vector<uint8_t>& AttributeData, std::vector<uint8_t>& MaskData) const;

	struct FSpriteNameOption
	{
		std::string Base;
		int32_t Count = 0;
		int32_t MaxNumber = -1;
	};
	bool SplitSpriteName(const std::string& Name, std::string& Base, int32_t& Number) const;
	std::vector<FSpriteNameOption> GetSpriteNameOptions() const;
	std::string GetNextSpriteName(const std::vector<FSpriteNameOption>& Options, const std::string& Base = "");

	// 6912
	CodeGenerator::FResult CodeGeneration(
		const std::vector<uint8_t>& InkData,
		const std::vector<uint8_t>& AttributeData,
		const std::vector<uint8_t>& MaskData,
		const CodeGenerator::FOptions& Options,
		const std::string& LabelName,
		const CodeGenerator::FProgressInfo* Progress = nullptr);

	bool bPlay;
	bool bSourceDirty;
	bool bAsepriteSourceDirty;
	bool bIPMDirty;
	bool bDragging;
	bool bRefreshCanvas;
	bool bTransparentMask;
	bool bAttributeClash;
	bool bLastAttributeClashPhase;
	bool bRectangleMarqueeActive;
	bool bMovingRectangleMarquee = false;
	ImVec2 RectangleMarqueeDragOffset;
	int32_t EraserSize = 1;
	bool bRoundEraser = false;
	ImVec2 LastEraserPixel = ImVec2(-1.0f, -1.0f);
	bool bErasingMask = false;
	bool bEraserStrokeRecorded = false;
	bool bNeedConvertCanvasToZX;
	bool bNeedConvertZXToCanvas;
	bool bOpenPopupMenu;
	bool bMouseInsideMarquee;
	bool bFroceRebuiltSpriteFrame;
	bool bInvertInk;
	bool bInvertPaper;
	bool bOpenFrameInversionPopup;
	bool bInvertFramePixels;
	bool bInvertFrameAttributes;
	bool bInvertAllFrames;
	ImRect FrameInversionRect;
	std::string FrameInversionError;
	bool bCheckSourceZXDiff;
	uint64_t ZXDataGeneration;
	bool bSourceZXPreviewActive;
	std::shared_ptr<struct FSourceZXDiff> SourceZXDiff;
	std::shared_ptr<FFloatingPaste> FloatingPaste;

	// popup menu 'New Sprite'
	bool bRoundingToMultipleEight;
	bool bRectangularSprite;

	// popup menu 'Add Meta'
	std::shared_ptr<FSprite> SelectedSprite;

	ImGuiID CanvasID;

	// draw pixels
	UI::EZXSpectrumColor::Type ButtonColor[2];
	uint8_t ButtonSubcolor[2][ESubcolor::Bright + 1];
	EPixelOperation::Type ButtonPixelOperation[2] = { EPixelOperation::Set, EPixelOperation::Res };
	EPixelOperation::Type MaskOperation = EPixelOperation::Set;
	EPixelOperation::Type ButtonAttributeOperation[2] = { EPixelOperation::Set, EPixelOperation::Set };
	UI::EZXSpectrumColor::Type Subcolor[ESubcolor::MAX];
	uint8_t LastSetButtonIndex;
	uint8_t LastSetPixelColorIndex;
	ImVec2 LastSetPixelPosition;

	float PlayDuration;
	int32_t Width;
	int32_t Height;
	ImColor TransparentColor;
	uint32_t OptionsFlags[2];
	uint32_t LastOptionsFlags;
	int32_t SelectedSpritesFrame;
	int32_t LastRebuiltSpriteFrame;
	int32_t MaxFramesInSprites;

	std::shared_ptr<AsepriteFormat::FSprite> AsepriteSprite;
	std::shared_ptr<FKeyframes> Keyframes;

	ImVec2 CreateSpriteSize;
	ImVec2 Log2SpriteSize;
	static int32_t SpriteCounter;
	static std::string LastSelectedSpriteNameBase;
	std::string SelectedSpriteNameBase;
	char CreateSpriteNameBuffer[BUFFER_SIZE_INPUT];
	char CreateSpriteWidthBuffer[BUFFER_SIZE_INPUT];
	char CreateSpriteHeightBuffer[BUFFER_SIZE_INPUT];
	std::map<int32_t, std::string> SpriteNames;

	// clipboard
	FRGBAImage ClipboardImage;

	std::shared_ptr<UI::FZXColorView> ZXColorView;
	UI::FConversationSettings ConversationSettings;
	EToolMode::Type ToolMode[2];
	EFrameMode::Type FrameMode;
	EImageFormat ImageFormat;
	int32_t ImageFrameIndex;
	std::filesystem::path SourcePathFile;

	// Undo/Redo
	Undo::FQueue UndoQueue;
	size_t PixelStrokeBegin;
	std::shared_ptr<FInvertStrokeAction> InvertStrokeAction;
	ImVec2 LastInvertPosition = ImVec2(-1.0f, -1.0f);
	bool bInvertStrokeInsideCanvas = false;
};
