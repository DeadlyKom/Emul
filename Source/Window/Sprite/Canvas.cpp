#include "Canvas.h"
#include "Timeline.h"
#include "Keyframes.h"
#include "SpriteList.h"
#include <AppSprite.h>
#include <Utils/UI/Draw.h>
#include <Window/Sprite/Events.h>
#include <Utils/IO.h>
#include <Utils/Aseprite/Format.h>
#include <Utils/6912/CodeGenerator.h>

#include "stb/stb_image_write.h"

struct FZXDataDiff
{
	enum class EState
	{
		Equal,
		Different,
		Missing,
		SizeMismatch,
		ReadError,
	};
	EState State = EState::Missing;
	std::vector<uint8_t> SavedData;
	std::vector<uint8_t> SourceData;
	size_t DifferentBytes = 0;
	std::error_code Error;
};

struct FSourceZXDiff
{
	enum class EOperation
	{
		And,
		Or,
		Xor,
	};
	int32_t Width = 0;
	int32_t Height = 0;
	int32_t Frame = INDEX_NONE;
	FZXDataDiff Ink;
	FZXDataDiff Attribute;
	FZXDataDiff Mask;
	// Default operations for the three rows of the source comparison dialog.
	EOperation InkOperation = EOperation::And;
	EOperation AttributeOperation = EOperation::Or;
	EOperation MaskOperation = EOperation::Or;
	bool bPreview = true;
	bool bPreviewDirty = true;
	std::vector<uint8_t> PreviewInk;
	std::vector<uint8_t> PreviewAttribute;
	std::vector<uint8_t> PreviewMask;
	std::vector<uint8_t> EquivalentCells;

	void FindEquivalentCells()
	{
		// Check that both versions contain complete ZX pixel, attribute and mask planes.
		if (Width <= 0 || Height <= 0 || Width % 8 != 0 || Height % 8 != 0)
		{
			return;
		}
		const size_t Stride = static_cast<size_t>(Width >> 3);
		const size_t PixelSize = Stride * Height;
		const size_t CellCount = Stride * (Height >> 3);
		auto HasData = [](const FZXDataDiff& Diff, size_t Size)
		{
			return Diff.SourceData.size() == Size && Diff.SavedData.size() == Size;
		};
		if (!HasData(Ink, PixelSize) || !HasData(Attribute, CellCount) || !HasData(Mask, PixelSize))
		{
			return;
		}

		// Compare actual ZX colors, including both phases of FLASH and opaque black.
		auto VisibleColor = [](uint8_t Attr, bool bInk, bool bFlashPhase) -> uint8_t
		{
			const bool bSwapColors = bFlashPhase && (Attr & 0x80) != 0;
			const uint8_t Color = (bInk != bSwapColors ? Attr : Attr >> 3) & 0x07;
			return Color == 0 ? EZXColor::Black_ : Color | ((Attr & 0x40) >> 3);
		};
		auto IsEquivalentRow = [&](size_t Index, uint8_t SavedAttr, uint8_t SourceAttr)
		{
			// Different opacity is visible regardless of the pixel and attribute encoding.
			const uint8_t Opacity = Mask.SavedData[Index];
			if (Opacity != Mask.SourceData[Index])
			{
				return false;
			}
			const uint8_t SavedInk = Ink.SavedData[Index];
			const uint8_t SourceInk = Ink.SourceData[Index];
			if (Opacity == 0 || (SavedAttr == SourceAttr && ((SavedInk ^ SourceInk) & Opacity) == 0))
			{
				return true;
			}
			// Check only opaque pixels when the raw encodings differ.
			for (uint16_t Bit = 1; Bit <= 0x80; Bit <<= 1)
			{
				const bool bSavedInk = (SavedInk & Bit) != 0;
				const bool bSourceInk = (SourceInk & Bit) != 0;
				if ((Opacity & Bit) != 0 &&
					(VisibleColor(SavedAttr, bSavedInk, false) != VisibleColor(SourceAttr, bSourceInk, false) ||
					 VisibleColor(SavedAttr, bSavedInk, true) != VisibleColor(SourceAttr, bSourceInk, true)))
				{
					return false;
				}
			}
			return true;
		};

		// Record cells whose saved representation can be kept for any merge operation.
		EquivalentCells.assign(CellCount, true);
		for (size_t Cell = 0; Cell < CellCount; ++Cell)
		{
			const uint8_t SavedAttr = Attribute.SavedData[Cell];
			const uint8_t SourceAttr = Attribute.SourceData[Cell];
			const size_t FirstRow = (Cell / Stride) * 8 * Stride + Cell % Stride;
			for (size_t Row = 0; Row < 8; ++Row)
			{
				if (!IsEquivalentRow(FirstRow + Row * Stride, SavedAttr, SourceAttr))
				{
					EquivalentCells[Cell] = false;
					break;
				}
			}
		}
	}

	bool IsEquivalentByte(size_t Index, bool bAttribute) const
	{
		// Map a pixel or mask byte to its cell if visual comparison was possible.
		if (EquivalentCells.empty())
		{
			return false;
		}
		const size_t Stride = static_cast<size_t>(Width >> 3);
		const size_t Cell = bAttribute ? Index : (Index / Stride / 8) * Stride + Index % Stride;
		return EquivalentCells[Cell] != 0;
	}

	void UpdatePreviewData()
	{
		// Check whether the selected operations require a new temporary result.
		if (!bPreviewDirty)
		{
			return;
		}
		auto MergeData = [this](const FZXDataDiff& Diff, EOperation Operation, std::vector<uint8_t>& Output, bool bAttribute) -> void
		{
			// Create a result for the same byte positions as the two original versions.
			Output.resize(Diff.SourceData.size());
			// Calculate each result byte without accumulating previous previews.
			for (size_t Index = 0; Index < Output.size(); ++Index)
			{
				// Preserve the saved encoding when both versions draw the same cell.
				if (IsEquivalentByte(Index, bAttribute))
				{
					Output[Index] = Diff.SavedData[Index];
					continue;
				}
				switch (Operation)
				{
				case EOperation::And:
					Output[Index] = Diff.SavedData[Index] & Diff.SourceData[Index];
					break;
				case EOperation::Or:
					Output[Index] = Diff.SavedData[Index] | Diff.SourceData[Index];
					break;
				case EOperation::Xor:
					Output[Index] = Diff.SavedData[Index] ^ Diff.SourceData[Index];
					break;
				}
			}
		};
		// Build the three components for both Preview and Apply.
		MergeData(Ink, InkOperation, PreviewInk, false);
		MergeData(Attribute, AttributeOperation, PreviewAttribute, true);
		MergeData(Mask, MaskOperation, PreviewMask, false);
		bPreviewDirty = false;
	}
};

struct FSourceZXApplyAction : Undo::FContinuousMarkerAction
{
	std::vector<uint8_t> InkData;
	std::vector<uint8_t> AttributeData;
	std::vector<uint8_t> MaskData;
	bool bNeedConvertZXToCanvas = true;
	std::function<void(FSourceZXApplyAction&)> Swap;

	void Execute() override
	{
		Swap(*this);
	}
};

struct FSourceCanvasEditAction : Undo::FContinuousMarkerAction
{
	std::vector<uint8_t> IndexedData;
	std::function<void(std::vector<uint8_t>&)> Swap;

	void Execute() override
	{
		Swap(IndexedData);
	}
};

struct FPaintBucketFill
{
	FPixelToCanvas Brush;
	uint8_t Color;
	std::vector<uint8_t> AttributeColorShifts;
};

static constexpr int32_t MaxEraserSize = 32;

static float SnapDraggedAxis(float Value, float Min, float Max, float Step, float Offset)
{
	// Find the nearest grid node within the allowed movement range.
	const float First = ceilf((Min - Offset) / Step);
	const float Last = floorf((Max - Offset) / Step);
	if (First > Last)
	{
		return Value;
	}
	const float Nearest = floorf((Value - Offset) / Step + 0.5f);
	return ImClamp(Nearest, First, Last) * Step + Offset;
}

struct FFloatingPaste
{
	std::vector<uint8_t> IndexedData;
	std::vector<FClipboardZXPixel> NativePixels;
	POINT SourceOrigin;
	uint32_t ZXPlanes;
	bool bSource;
	int32_t Width;
	int32_t Height;
	int32_t CanvasWidth;
	int32_t CanvasHeight;
	int32_t Frame;
	uint64_t Generation;
	ImVec2 Position;
	ImVec2 DragOffset;
	bool bDragging = false;
	std::shared_ptr<FSourceZXApplyAction> Preview;
	std::shared_ptr<FSourceCanvasEditAction> SourcePreview;
	std::vector<FPaintBucketFill> Fills;

	ImVec2 GetEditableSize() const
	{
		return ImVec2(static_cast<float>(bSource ? CanvasWidth : (CanvasWidth & ~7)),
			static_cast<float>(bSource ? CanvasHeight : (CanvasHeight & ~7)));
	}

	ImRect GetRect() const
	{
		return ImRect(Position, Position + ImVec2(static_cast<float>(Width), static_cast<float>(Height)));
	}

	ImRect GetClippedRect() const
	{
		ImRect Rect = GetRect();
		Rect.ClipWith(ImRect(ImVec2(), GetEditableSize()));
		return Rect;
	}

	void ResetPreview()
	{
		Preview.reset();
		SourcePreview.reset();
	}

	ImVec2 ClampPosition(const ImVec2& NewPosition) const
	{
		const ImVec2 Limit = GetEditableSize() - ImVec2(static_cast<float>(Width), static_cast<float>(Height));
		return ImClamp(NewPosition, ImMin(ImVec2(), Limit), ImMax(ImVec2(), Limit));
	}

	ImVec2 ClampDraggedPosition(const ImVec2& NewPosition, const UI::FZXViewOptions* Grid) const
	{
		// Allow overhang while keeping at least one pixel on each axis inside the canvas.
		const ImVec2 Pixel(1.0f, 1.0f);
		const ImVec2 FragmentSize(static_cast<float>(Width), static_cast<float>(Height));
		const ImVec2 MinPosition = Pixel - FragmentSize;
		const ImVec2 MaxPosition = GetEditableSize() - Pixel;
		const ImVec2 Position = ImClamp(NewPosition, MinPosition, MaxPosition);

		// Check for a usable grid before snapping the fragment to its nearest valid node.
		if (!Grid || Grid->GridSettingSize.x <= 0.0f || Grid->GridSettingSize.y <= 0.0f)
		{
			return Position;
		}

		return ImVec2(
			SnapDraggedAxis(Position.x, MinPosition.x, MaxPosition.x, Grid->GridSettingSize.x, Grid->GridSettingOffset.x),
			SnapDraggedAxis(Position.y, MinPosition.y, MaxPosition.y, Grid->GridSettingSize.y, Grid->GridSettingOffset.y));
	}
};

static void ApplyNativeZXClipboardBlock(const FFloatingPaste& Paste, const ImRect& Rect, FSourceZXApplyAction& Preview)
{
	// Calculate the clipped destination and the source offset for pixel-exact writes.
	const int32_t Left = static_cast<int32_t>(Paste.Position.x);
	const int32_t Top = static_cast<int32_t>(Paste.Position.y);
	const int32_t MinX = static_cast<int32_t>(Rect.Min.x);
	const int32_t MinY = static_cast<int32_t>(Rect.Min.y);
	const int32_t MaxX = static_cast<int32_t>(Rect.Max.x);
	const int32_t MaxY = static_cast<int32_t>(Rect.Max.y);
	const int32_t RowBytes = Paste.CanvasWidth >> 3;
	const bool bWriteInk = (Paste.ZXPlanes & FCanvasOptionsFlags::Ink) != 0;
	const bool bWriteMask = (Paste.ZXPlanes & FCanvasOptionsFlags::Mask) != 0;
	const auto& Pixels = Paste.NativePixels;

	// Overlay the copied planes through the source mask.
	if (bWriteInk || bWriteMask)
	{
		for (int32_t Y = MinY; Y < MaxY; ++Y)
		{
			const size_t SourceRow = static_cast<size_t>(Y - Top) * Paste.Width;
			const size_t DestinationRow = static_cast<size_t>(Y) * RowBytes;
			for (int32_t X = MinX; X < MaxX; ++X)
			{
				const FClipboardZXPixel& Pixel = Pixels[SourceRow + (X - Left)];
				// Leave the destination pixel and mask unchanged under transparent source pixels.
				if (bWriteMask && !Pixel.Mask)
				{
					continue;
				}

				const size_t Offset = DestinationRow + (X >> 3);
				const uint8_t Bit = static_cast<uint8_t>(1 << (7 - (X & 7)));
				if (bWriteInk)
				{
					Preview.InkData[Offset] = (Preview.InkData[Offset] & ~Bit) | (Pixel.Ink ? Bit : 0);
				}
				if (bWriteMask)
				{
					Preview.MaskData[Offset] |= Bit;
				}
			}
		}
	}

	// Update the destination attributes only when P was selected during copy.
	if ((Paste.ZXPlanes & FCanvasOptionsFlags::Attribute) == 0)
	{
		return;
	}

	// Preserve the source 8x8 grid phase even when the selection began mid-cell.
	const int32_t SourcePhaseX = static_cast<int32_t>(Paste.SourceOrigin.x & 7);
	const int32_t SourcePhaseY = static_cast<int32_t>(Paste.SourceOrigin.y & 7);
	for (int32_t CellY = MinY & ~7; CellY < MaxY; CellY += 8)
	{
		const int32_t CellBottom = ImMin(CellY + 8, MaxY);
		for (int32_t CellX = MinX & ~7; CellX < MaxX; CellX += 8)
		{
			const int32_t CellRight = ImMin(CellX + 8, MaxX);
			const size_t Offset = static_cast<size_t>(CellY >> 3) * RowBytes + (CellX >> 3);
			int32_t LargestOverlap = 0;

			// Compare opaque overlaps in top-to-bottom, left-to-right order to settle ties.
			for (int32_t Y = ImMax(CellY, MinY); Y < CellBottom;)
			{
				const int32_t SourceY = Y - Top;
				const int32_t NextY = ImMin(CellBottom, Y + 8 - ((SourceY + SourcePhaseY) & 7));
				for (int32_t X = ImMax(CellX, MinX); X < CellRight;)
				{
					const int32_t SourceX = X - Left;
					const int32_t NextX = ImMin(CellRight, X + 8 - ((SourceX + SourcePhaseX) & 7));
					int32_t Overlap = (NextX - X) * (NextY - Y);
					if (bWriteMask)
					{
						// Count only source pixels that actually cover the destination.
						Overlap = 0;
						for (int32_t PixelY = Y; PixelY < NextY; ++PixelY)
						{
							const size_t SourceRow = static_cast<size_t>(PixelY - Top) * Paste.Width;
							for (int32_t PixelX = X; PixelX < NextX; ++PixelX)
							{
								Overlap += Pixels[SourceRow + (PixelX - Left)].Mask != 0;
							}
						}
					}
					if (Overlap > LargestOverlap)
					{
						LargestOverlap = Overlap;
						Preview.AttributeData[Offset] = Pixels[static_cast<size_t>(SourceY) * Paste.Width + SourceX].Attribute;
					}
					X = NextX;
				}
				Y = NextY;
			}
		}
	}
}

struct FInvertStrokeAction : Undo::FContinuousMarkerAction
{
	struct FCell
	{
		ImRect Rect;
		bool bInvertPixels;
		bool bInvertAttributes;
	};

	std::vector<FCell> Cells;
	std::function<void(const FCell&)> Invert;

	void Execute() override
	{
		// Each cell inversion is self-inverse, including repeated visits in the same stroke.
		for (const FCell& Cell : Cells)
		{
			Invert(Cell);
		}
	}
};

namespace
{
	static const wchar_t* ThisWindowName = L"Canvas";
	static const char* PopupMenuName = TEXT("##PopupMenuSprite");
	static const char* CreateSpriteName = "##CreateSprite";
	std::weak_ptr<SCanvas> ActiveCanvas;

	int32_t TextEditNumberCallback(ImGuiInputTextCallbackData* Data)
	{
		switch (Data->EventFlag)
		{
		case ImGuiInputTextFlags_CallbackCharFilter:
			if (Data->EventChar < '0' || Data->EventChar > '9')
			{
				return 1;
			}
			break;
		case ImGuiInputTextFlags_CallbackEdit:
			float Value = 0;
			if (strlen(Data->Buf) > 1)
			{
				Value = float(std::stoi(Data->Buf));
			}
			*(float*)Data->UserData = Value;
			break;
		}
		return 0;
	}

	int32_t GetZXScreenPixelOffset(int32_t LinearPixelByteOffset)
	{
		const int32_t ByteY = LinearPixelByteOffset / 32;
		const int32_t ByteX = LinearPixelByteOffset % 32;
		return ((ByteY & 0xC0) << 5) | ((ByteY & 0x07) << 8) | ((ByteY & 0x38) << 2) | ByteX;
	}

	void ConvertZXDataToIndexed(
		int32_t Width,
		int32_t Height,
		const std::vector<uint8_t>& InkData,
		const std::vector<uint8_t>& AttributeData,
		const std::vector<uint8_t>& MaskData,
		std::vector<uint8_t>& OutputIndexedData)
	{
		const int32_t BoundaryX = Width >> 3;
		OutputIndexedData.resize(static_cast<size_t>(Width) * Height);
		for (int32_t Y = 0; Y < Height; ++Y)
		{
			for (int32_t X = 0; X < Width; ++X)
			{
				const int32_t ByteX = X >> 3;
				const uint8_t PixelBit = static_cast<uint8_t>(1 << (7 - (X & 7)));
				const int32_t PixelIndex = Y * BoundaryX + ByteX;
				const int32_t AttributeIndex = (Y >> 3) * BoundaryX + ByteX;
				const int32_t OutputIndex = Y * Width + X;
				if (PixelIndex < 0 ||
					PixelIndex >= static_cast<int32_t>(InkData.size()) ||
					PixelIndex >= static_cast<int32_t>(MaskData.size()) ||
					AttributeIndex < 0 ||
					AttributeIndex >= static_cast<int32_t>(AttributeData.size()) ||
					(MaskData[PixelIndex] & PixelBit) == 0)
				{
					OutputIndexedData[OutputIndex] = EZXColor::Transparent;
					continue;
				}

				const uint8_t Attribute = AttributeData[AttributeIndex];
				const uint8_t Bright = (Attribute >> 6) & 0x01;
				const uint8_t Ink = (Attribute & 0x07) | (Bright << 3);
				const uint8_t Paper = ((Attribute >> 3) & 0x07) | (Bright << 3);
				OutputIndexedData[OutputIndex] = (InkData[PixelIndex] & PixelBit) != 0 ? Ink : Paper;
			}
		}
	}

	ImRect AlignLimitAreaToAttributeCells(const ImRect& Rect, int32_t Width, int32_t Height)
	{
		ImRect Result;
		Result.Min.x = floorf(Rect.Min.x / 8.0f) * 8.0f;
		Result.Min.y = floorf(Rect.Min.y / 8.0f) * 8.0f;
		Result.Max.x = ceilf(Rect.Max.x / 8.0f) * 8.0f;
		Result.Max.y = ceilf(Rect.Max.y / 8.0f) * 8.0f;
		Result.Min = ImClamp(Result.Min, ImVec2(0.0f, 0.0f), ImVec2((float)Width, (float)Height));
		Result.Max = ImClamp(Result.Max, ImVec2(0.0f, 0.0f), ImVec2((float)Width, (float)Height));
		return Result;
	}

	void ApplyLimitAreaToCodeGenerationMask(
		const ImRect& Rect,
		int32_t Width,
		int32_t Height,
		std::vector<uint8_t>& PixelAllowedMask,
		std::vector<uint8_t>& AttributeAllowedMask)
	{
		const ImRect Area = AlignLimitAreaToAttributeCells(Rect, Width, Height);
		if (Area.GetWidth() <= 0.0f || Area.GetHeight() <= 0.0f)
		{
			return;
		}

		const int32_t Boundary_X = Width >> 3;
		const int32_t MinByteX = (int32_t)Area.Min.x >> 3;
		const int32_t MaxByteX = (int32_t)Area.Max.x >> 3;
		const int32_t MinY = (int32_t)Area.Min.y;
		const int32_t MaxY = (int32_t)Area.Max.y;

		for (int32_t y = MinY; y < MaxY; ++y)
		{
			for (int32_t ByteX = MinByteX; ByteX < MaxByteX; ++ByteX)
			{
				const int32_t PixelIndex = y * Boundary_X + ByteX;
				if (PixelIndex >= 0 && PixelIndex < (int32_t)PixelAllowedMask.size())
				{
					PixelAllowedMask[PixelIndex] = 1;
				}
			}
		}

		const int32_t MinAttrY = MinY >> 3;
		const int32_t MaxAttrY = MaxY >> 3;
		for (int32_t AttrY = MinAttrY; AttrY < MaxAttrY; ++AttrY)
		{
			for (int32_t ByteX = MinByteX; ByteX < MaxByteX; ++ByteX)
			{
				const int32_t AttrIndex = AttrY * Boundary_X + ByteX;
				if (AttrIndex >= 0 && AttrIndex < (int32_t)AttributeAllowedMask.size())
				{
					AttributeAllowedMask[AttrIndex] = 1;
				}
			}
		}
	}

	void ApplyActiveAreaToCodeGenerationMask(
		const ImRect& Rect,
		int32_t Width,
		int32_t Height,
		const FTilemapCellData_ByteValues& IgnoredPixels,
		const std::vector<uint8_t>& InkData,
		const std::vector<uint8_t>& AttributeData,
		const std::vector<uint8_t>& MaskData,
		std::vector<uint8_t>& PixelAllowedMask,
		std::vector<uint8_t>& AttributeAllowedMask)
	{
		const ImRect Area = AlignLimitAreaToAttributeCells(Rect, Width, Height);
		if (Area.GetWidth() <= 0.0f || Area.GetHeight() <= 0.0f)
		{
			return;
		}

		const int32_t Boundary_X = Width >> 3;
		const int32_t MinByteX = (int32_t)Area.Min.x >> 3;
		const int32_t MaxByteX = (int32_t)Area.Max.x >> 3;
		const int32_t MinY = (int32_t)Area.Min.y;
		const int32_t MaxY = (int32_t)Area.Max.y;

		for (int32_t y = MinY; y < MaxY; ++y)
		{
			for (int32_t ByteX = MinByteX; ByteX < MaxByteX; ++ByteX)
			{
				const int32_t PixelIndex = y * Boundary_X + ByteX;
				if (PixelIndex < 0 || PixelIndex >= (int32_t)PixelAllowedMask.size() || PixelIndex >= (int32_t)InkData.size() || PixelIndex >= (int32_t)MaskData.size())
				{
					continue;
				}

				const uint8_t Mask = MaskData[PixelIndex];
				const uint8_t Pixels = InkData[PixelIndex];
				if (Mask == 0x00 || IgnoredPixels.Contains(Pixels))
				{
					continue;
				}

				PixelAllowedMask[PixelIndex] = 1;

				const int32_t AttrIndex = (y >> 3) * Boundary_X + ByteX;
				if (AttrIndex >= 0 && AttrIndex < (int32_t)AttributeAllowedMask.size() && AttrIndex < (int32_t)AttributeData.size())
				{
					AttributeAllowedMask[AttrIndex] = 1;
				}
			}
		}
	}
}

int32_t SCanvas::SpriteCounter = 0;
std::string SCanvas::LastSelectedSpriteNameBase;

SCanvas::SCanvas(EFont::Type _FontName, const std::wstring& Name, const std::filesystem::path& _SourcePathFile)
	: Super(FWindowInitializer()
		.SetName(std::format(L"{}##{}", Name.c_str(), ThisWindowName))
		.SetFontName(_FontName)
		.SetDockSlot("##Layout_Canvas")
		.SetIncludeInWindows(true))
	, bPlay(false)
	, bSourceDirty(false)
	, bAsepriteSourceDirty(false)
	, bIPMDirty(false)
	, bDragging(false)
	, bRefreshCanvas(false)
	, bTransparentMask(false)
	, bAttributeClash(false)
	, bLastAttributeClashPhase(false)
	, bRectangleMarqueeActive(false)
	, bNeedConvertCanvasToZX(false)
	, bNeedConvertZXToCanvas(false)
	, bOpenPopupMenu(false)
	, bMouseInsideMarquee(false)
	, bFroceRebuiltSpriteFrame(false)
	, bInvertInk(true)
	, bInvertPaper(true)
	, bOpenFrameInversionPopup(false)
	, bInvertFramePixels(true)
	, bInvertFrameAttributes(true)
	, bInvertAllFrames(false)
	, bCheckSourceZXDiff(false)
	, ZXDataGeneration(0)
	, bSourceZXPreviewActive(false)
	, LastOptionsFlags(FCanvasOptionsFlags::None)
	, LastSetPixelColorIndex(EZXColor::None)
	, LastSetPixelPosition(-1.0f, -1.0f)
	, PlayDuration(0.0f)
	, Width(0)
	, Height(0)
	, SelectedSpritesFrame(0)
	, LastRebuiltSpriteFrame(INDEX_NONE)
	, MaxFramesInSprites(0)
	, FrameMode(EFrameMode::None)
	, ImageFormat(EImageFormat::None)
	, ImageFrameIndex(INDEX_NONE)
	, SourcePathFile(_SourcePathFile)
	, CreateSpriteNameBuffer{}
	, CreateSpriteWidthBuffer{}
	, CreateSpriteHeightBuffer{}
{
	ButtonColor[0] = EZXColor::Black_;
	ButtonColor[1] = EZXColor::Black;

	Subcolor[ESubcolor::Ink] = EZXColor::Black_;
	Subcolor[ESubcolor::Paper] = EZXColor::White_;
	Subcolor[ESubcolor::Bright] = EZXColor::False;
	Subcolor[ESubcolor::Flash] = EZXColor::False;

	// Initialize independent Ink, Paper and brightness for both mouse buttons.
	for (uint8_t ButtonIndex = 0; ButtonIndex < 2; ++ButtonIndex)
	{
		ButtonSubcolor[ButtonIndex][ESubcolor::Ink] = Subcolor[ESubcolor::Ink];
		ButtonSubcolor[ButtonIndex][ESubcolor::Paper] = Subcolor[ESubcolor::Paper];
		ButtonSubcolor[ButtonIndex][ESubcolor::Bright] = Subcolor[ESubcolor::Bright];
	}

	OptionsFlags[0] = FCanvasOptionsFlags::Source;
	OptionsFlags[1] = FCanvasOptionsFlags::Source;

	ToolMode[0] = EToolMode::None;
	ToolMode[1] = EToolMode::None;

	ConversationSettings = 
	{
		.InkAlways = EZXColor::Black_,
		.TransparentIndex = EZXColor::Transparent,
		.ReplaceTransparent = EZXColor::Black,
	};
}

void SCanvas::NativeInitialize(const FNativeDataInitialize& Data)
{
	Super::NativeInitialize(Data);

	SubscribeEvent<FEvent_Canvas>(
		[this](const FEvent_Canvas& Event)
		{
			if (!Event.CanvasName.empty() && GetWindowWName() == Event.CanvasName)
			{
				return;
			}

			if (Event.Tag == FEventTag::CanvasOptionsFlagsTag)
			{
				OptionsFlags[0] = Event.OptionsFlags;
				OptionsFlags[1] = Event.OptionsFlags;
				// Allow drawing at the same position after the enabled planes change.
				LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
			}
			else if (Event.Tag == FEventTag::CanvasViewFlagsTag)
			{
				const bool bAttributeClashChanged = bAttributeClash != Event.ViewFlags.bAttributeClash;
				bTransparentMask = Event.ViewFlags.bTransparentMask;
				bAttributeClash = Event.ViewFlags.bAttributeClash;
				ZXColorView->Options.bGrid = Event.ViewFlags.bGrid;
				ZXColorView->Options.bSnapToGrid = Event.ViewFlags.bSnapToGrid;
				ZXColorView->Options.bPixelGrid = Event.ViewFlags.bPixelGrid;
				ZXColorView->Options.bAttributeGrid = Event.ViewFlags.bAttributeGrid;
				ZXColorView->Options.bAlphaCheckerboardGrid = Event.ViewFlags.bAlphaCheckerboardGrid;
				ZXColorView->Options.GridSettingSize = Event.ViewFlags.GridSettingSize;
				ZXColorView->Options.GridSettingOffset = Event.ViewFlags.GridSettingOffset;
				
				ZXColorView->TransparentColor = Event.ViewFlags.TransparentColor;
				bTransparentMask = Event.ViewFlags.bTransparentMask;

				ChangeFrameMode(Event.ViewFlags.FrameMode);
				bRefreshCanvas |= bAttributeClashChanged;
			}
			else if (Event.Tag == FEventTag::CanvasViewScaleTag)
			{
				if (Event.CanvasWidth != Width || Event.CanvasHeight != Height)
				{
					return;
				}
				UI::Set_ZXViewScale(ZXColorView, Event.MouseWheel);
			}
			else if (Event.Tag == FEventTag::CanvasViewPositionTag)
			{
				if (Event.CanvasWidth != Width || Event.CanvasHeight != Height)
				{
					return;
				}
				UI::Add_ZXViewDeltaPosition(ZXColorView, Event.ImagePosition);
			}

			bRefreshCanvas = true;
		});

	SubscribeEvent<FEvent_Color>(
		[this](const FEvent_Color& Event)
		{
			Event.ButtonIndex;				// pressed mouse button
			Event.SelectedColorIndex;		// zx color
			Event.SelectedSubcolorIndex;	// type ink/paper/bright

			// Update only the selected button's pixel operation.
			if (Event.Tag == FEventTag::ChangePixelOperationTag && Event.ButtonIndex < 2)
			{
				ButtonPixelOperation[Event.ButtonIndex] = Event.PixelOperation;
				LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
			}

			// Keep the standalone mask preset independent of the per-button pixel operations.
			if (Event.Tag == FEventTag::ChangeMaskOperationTag)
			{
				MaskOperation = Event.PixelOperation;
				LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
			}

			// Keep standalone attribute operations separate from pixel operations.
			if (Event.Tag == FEventTag::ChangeAttributeOperationTag && Event.ButtonIndex < 2)
			{
				ButtonAttributeOperation[Event.ButtonIndex] = Event.PixelOperation;
				LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
			}

			if (Event.Tag == FEventTag::ChangeColorTag)
			{
				// Store the selected color without replacing the button's other component.
				if (Event.ButtonIndex < 2 && Event.SelectedSubcolorIndex < ESubcolor::MAX)
				{
					// Keep brightness settings out of the raw mouse button color.
					if (Event.SelectedSubcolorIndex <= ESubcolor::Paper)
					{
						ButtonColor[Event.ButtonIndex] = Event.SelectedColorIndex;
					}
					// Store this button's components while Flash remains shared.
					if (Event.SelectedSubcolorIndex <= ESubcolor::Bright)
					{
						ButtonSubcolor[Event.ButtonIndex][Event.SelectedSubcolorIndex] = Event.SelectedColorIndex;
					}
				}

				// Update the shared palette settings.
				if (Event.SelectedSubcolorIndex < ESubcolor::MAX)
				{
					Subcolor[Event.SelectedSubcolorIndex] = Event.SelectedColorIndex;
				}
				// Apply the sampled Ink, Paper and brightness only to the pressed mouse button.
				else if (Event.SelectedSubcolorIndex == ESubcolor::All && Event.ButtonIndex < 2)
				{
					// Extract both colors from the sampled attribute.
					const uint8_t AttributeInkColor = Event.SelectedColorIndex & 0x07;
					const uint8_t AttributePaperColor = (Event.SelectedColorIndex >> 3) & 0x07;
					const uint8_t Shade = (Event.SelectedColorIndex & 0x40) >> 3;
					// Preserve the sampled shade and keep black opaque.
					ButtonSubcolor[Event.ButtonIndex][ESubcolor::Ink] = AttributeInkColor == 0 ? EZXColor::Black_ : AttributeInkColor | Shade;
					ButtonSubcolor[Event.ButtonIndex][ESubcolor::Paper] = AttributePaperColor == 0 ? EZXColor::Black_ : AttributePaperColor | Shade;
					ButtonSubcolor[Event.ButtonIndex][ESubcolor::Bright] = Shade ? EZXColor::True : EZXColor::False;
				}

				// Allow the next stroke to apply the changed palette settings.
				LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
			}
		});

	SubscribeEvent<FEvent_ToolBar>(
		[this](const FEvent_ToolBar& Event)
		{
			if (Event.Tag == FEventTag::ChangeToolModeTag)
			{
				SetToolMode(Event.ChangeToolMode.ToolMode, true, true);
			}
		});

	SubscribeEvent<FEvent_Timeline>(
		[this](const FEvent_Timeline& Event)
		{
			if (Event.Tag == FEventTag::TimelineLayerVisibilityChangedTag &&
				Event.Sprite == AsepriteSprite)
			{
				bFroceRebuiltSpriteFrame = true;
				bRefreshCanvas = true;
			}
			else if (Event.Tag == FEventTag::TimelineLayerAssignmentChangedTag &&
				Event.Sprite == AsepriteSprite)
			{
				for (int32_t Frame = 0; Frame < static_cast<int32_t>(AsepriteSprite->Frames.size()); ++Frame)
				{
					std::vector<uint8_t> InkData;
					std::vector<uint8_t> AttributeData;
					std::vector<uint8_t> MaskData;
					if (!BuildAsepriteFrameZXData(Frame, InkData, AttributeData, MaskData))
						continue;

					std::vector<uint8_t> IndexedData;
					ConvertZXDataToIndexed(
						Width,
						Height,
						InkData,
						AttributeData,
						MaskData,
						IndexedData);
					NotifySpritesUpdated(Frame, IndexedData, InkData, AttributeData, MaskData);
				}
				LastRebuiltSpriteFrame = INDEX_NONE;
				bFroceRebuiltSpriteFrame = true;
				bRefreshCanvas = true;
			}
		});

	SubscribeEvent<FEvent_SelectedSprite>(
		[this](const FEvent_SelectedSprite& Event)
		{
			if (Event.Tag == FEventTag::SelectedSpritesChangedTag)
			{
				if (!Event.Sprite)
				{
					SelectedSprite.reset();
					ZXColorView->bVisibilityRectangleMarquee = false;
					return;
				}

				const std::filesystem::path CanvasSourcePath = GetSpriteSourcePath();
				if (CanvasSourcePath != Event.Sprite->SourcePathFile)
				{
					return;
				}
				// Check whether the selected sprite belongs to the loaded Aseprite source.
				if (ImageFormat == EImageFormat::Aseprite && AsepriteSprite)
				{
					// Calculate the frame restored for the selected sprite.
					int32_t SpriteFrame = 0;
					// Check whether the stored frame belongs to the loaded Aseprite source.
					if (Event.Sprite->AsepriteIndex >= 0 && Event.Sprite->AsepriteIndex <= MaxFramesInSprites)
					{
						SpriteFrame = Event.Sprite->AsepriteIndex;
					}

					// Calculate the source layer restored for the selected sprite.
					const int32_t LayerCount = static_cast<int32_t>(AsepriteSprite->Layers.size());
					int32_t SpriteLayer = 0;
					// Check whether the stored layer belongs to the loaded Aseprite source.
					if (Event.Sprite->LayerIndex >= 0 && Event.Sprite->LayerIndex < LayerCount)
					{
						SpriteLayer = Event.Sprite->LayerIndex;
					}

					// Check that pending frame edits can be saved before changing the selected sprite source.
					if (SpriteFrame != SelectedSpritesFrame && !PrepareToChangeFrame())
					{
						return;
					}

					// Apply the stored source frame before refreshing the selected sprite.
					SelectedSpritesFrame = SpriteFrame;
					bRefreshCanvas = true;

					// Restore the frame and source layer stored by the selected sprite.
					FEvent_Timeline SourceSelectionEvent(FEventTag::TimelineInitializeTag);
					SourceSelectionEvent.Keyframes = Keyframes;
					SourceSelectionEvent.Sprite = AsepriteSprite;
					SourceSelectionEvent.Format = ImageFormat;
					SourceSelectionEvent.Frame = SpriteFrame;
					SourceSelectionEvent.LayerIndex = SpriteLayer;
					SendEvent(SourceSelectionEvent);
				}

				SelectedSprite = Event.Sprite;
				bPlay = false;
				PlayDuration = 0.0f;
				ZXColorView->bVisibilityRectangleMarquee = true;
				ZXColorView->RectangleMarqueeRect.Min = ImVec2((float)SelectedSprite->SpritePositionToImageX, (float)SelectedSprite->SpritePositionToImageY);
				ZXColorView->RectangleMarqueeRect.Max = ImVec2((float)SelectedSprite->SpritePositionToImageX + (float)SelectedSprite->Width, (float)SelectedSprite->SpritePositionToImageY + (float)SelectedSprite->Height);
				// ToDo: screen space rect
			}
			else if (Event.Tag == FEventTag::SelectedSpritesChangedFrameTag)
			{
				if (ActiveCanvas.lock().get() != this ||
					Event.Format != ImageFormat ||
					Event.Frame < 0 ||
					Event.Frame > MaxFramesInSprites)
				{
					return;
				}

				if (Event.Frame != SelectedSpritesFrame && !PrepareToChangeFrame())
				{
					return;
				}
				SelectedSpritesFrame = Event.Frame;
				bRefreshCanvas = true;
			}
		});

	SubscribeEvent<FEvent_Sprite>(
		[this](const FEvent_Sprite& Event)
		{
			if (Event.Tag == FEventTag::RenamedSpriteTag)
			{
				SpriteNames[Event.UniqueID] = Event.SpriteName;
			}
			else if (Event.Tag == FEventTag::ResponseAllSpritesTag)
			{
				SpriteNames[Event.UniqueID] = Event.SpriteName;
			}
		});
}

void SCanvas::Initialize(const std::vector<std::any>& Args)
{
	ZXColorView = std::make_shared<UI::FZXColorView>();
	ZXColorView->Scale = ImVec2(2.5f, 2.5f);
	ZXColorView->ImagePosition = ImVec2(0.0f, 0.0f);
	// Fit the new canvas once its visible drawing area has a valid size.
	ZXColorView->bFitToView = true;
	const std::vector<uint8_t>* ScreenData = nullptr;

	for (const auto& Arg : Args)
	{
		if (Arg.type() == typeid(std::filesystem::path))
		{
			SourcePathFile = std::any_cast<std::filesystem::path>(Arg);
		}
		else if (Arg.type() == typeid(EImageFormat))
		{
			ImageFormat = std::any_cast<EImageFormat>(Arg);
		}
		else if (Arg.type() == typeid(std::shared_ptr<AsepriteFormat::FSprite>))
		{
			AsepriteSprite = std::any_cast<std::shared_ptr<AsepriteFormat::FSprite>>(Arg);
		}
		else if (const auto* Bytes = std::any_cast<std::vector<uint8_t>>(&Arg))
		{
			ScreenData = Bytes;
		}
		else if (Arg.type() == typeid(ImVec2))
		{
			const ImVec2 CanvasSize = std::any_cast<ImVec2>(Arg);
			ImageFormat = EImageFormat::Create;

			Width = (int32_t)CanvasSize.x;
			Height = (int32_t)CanvasSize.y;
			const int32_t Size = Width * Height;
			ZXColorView->IndexedData.resize(Size, 0);

			UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height, true);
			UI::FConversationSettings Settings
			{
				.InkAlways = EZXColor::Black_,
				.TransparentIndex = EZXColor::Transparent,
				.ReplaceTransparent = EZXColor::White,
			};
			ConversionToZX(Settings);

			ZXColorView->Device = Data.Device;
			ZXColorView->DeviceContext = Data.DeviceContext;
			Draw_ZXColorView_Initialize(ZXColorView, UI::ERenderType::Canvas);

			{
				FEvent_StatusBar Event;
				Event.Tag = FEventTag::CanvasSizeTag;
				Event.CanvasSize = ImVec2((float)Width, (float)Height);
				SendEvent(Event);
			}
		}
	}

	switch (ImageFormat)
	{
	case EImageFormat::SCR:
	{
		// Initialize the canvas from the validated screen and show the ZX planes.
		if (!ScreenData || ScreenData->size() != CodeGenerator::ZX_SCREEN_SIZE)
		{
			break;
		}
		ApplySCR(*ScreenData);
		OptionsFlags[0] = FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask;
		ZXColorView->Device = Data.Device;
		ZXColorView->DeviceContext = Data.DeviceContext;
		Draw_ZXColorView_Initialize(ZXColorView, UI::ERenderType::Canvas);
		UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height, true);
		bRefreshCanvas = true;

		FEvent_StatusBar StatusEvent(FEventTag::CanvasSizeTag);
		StatusEvent.CanvasSize = ImVec2(static_cast<float>(Width), static_cast<float>(Height));
		SendEvent(StatusEvent);

		FEvent_AppSprite AppSpriteEvent(FEventTag::NotificationAddCanvasTag);
		AppSpriteEvent.Canvas = shared_from_this();
		SendEvent(AppSpriteEvent);
		break;
	}

	case EImageFormat::Create:
	{
		LOG_DISPLAY("[{}]\t Create canvas.", (__FUNCTION__));
		// Register new canvases so they can be exported from the File menu.
		FEvent_AppSprite AppSprite_Event(FEventTag::NotificationAddCanvasTag);
		AppSprite_Event.Canvas = shared_from_this();
		SendEvent(AppSprite_Event);
		break;
	}

	case EImageFormat::PNG:
	{
		if (!SourcePathFile.empty())
		{
			TransparentColor = UI::ToU32(COLOR(0, 0, 0, 0));

			std::filesystem::path LoadPath = SourcePathFile.parent_path();
			std::filesystem::path LoadName = SourcePathFile.stem();

			Load(LoadPath, LoadName);
			
			ZXColorView->Device = Data.Device;
			ZXColorView->DeviceContext = Data.DeviceContext;
			Draw_ZXColorView_Initialize(ZXColorView, UI::ERenderType::Canvas);

			{
				FEvent_StatusBar Event;
				Event.Tag = FEventTag::CanvasSizeTag;
				Event.CanvasSize = ImVec2((float)Width, (float)Height);
				SendEvent(Event);
			}

			// Register the PNG canvas for active canvas commands.
			FEvent_AppSprite AppSprite_Event(FEventTag::NotificationAddCanvasTag);
			{
				AppSprite_Event.Canvas = shared_from_this();
				SendEvent(AppSprite_Event);
			}
		}
		break;
	}

	case EImageFormat::Aseprite:
	{
		Width = AsepriteSprite->Width;
		Height = AsepriteSprite->Height;
		Keyframes = std::make_shared<FKeyframes>();
		Keyframes->Make((int32_t)AsepriteSprite->Frames.size(), (int32_t)AsepriteSprite->Layers.size());
		TransparentColor = UI::ToU32(COLOR(0, 0, 0, 0));

		FEvent_Timeline Timeline_Event(FEventTag::TimelineInitializeTag);
		{
			Timeline_Event.Keyframes = Keyframes;
			Timeline_Event.Sprite = AsepriteSprite;
			Timeline_Event.Format = EImageFormat::Aseprite;
			Timeline_Event.Frame = 0;
			Timeline_Event.LayerIndex = INDEX_NONE;
			SendEvent(Timeline_Event);
		}

		FEvent_StatusBar Status_Event(FEventTag::CanvasSizeTag);
		{
			Status_Event.CanvasSize = ImVec2((float)Width, (float)Height);
			SendEvent(Status_Event);
		}

		FEvent_AppSprite AppSprite_Event(FEventTag::NotificationAddCanvasTag);
		{
			AppSprite_Event.Canvas = shared_from_this();
			SendEvent(AppSprite_Event);
		}

		if (AsepriteSprite->Frames.empty())
		{
			LOG_ERROR("[{}]\t *.aseprite file does not have frames.", (__FUNCTION__));
			break;
		}

		ZXColorView->Device = Data.Device;
		ZXColorView->DeviceContext = Data.DeviceContext;
		Draw_ZXColorView_Initialize(ZXColorView, UI::ERenderType::Canvas);

		SelectedSpritesFrame = 0;
		MaxFramesInSprites = (int32_t)AsepriteSprite->Frames.size() - 1;

		UI::QuantizeToZX(AsepriteSprite->Frames[0].data(), Width, Height, 4, ZXColorView->IndexedData, TransparentColor);
		UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height, true);
		ConversionToZX(ConversationSettings);
		LoadAsepriteFrameOverride(0, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
		ApplyAsepriteLayerOverrides(0, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
		LastRebuiltSpriteFrame = 0;

		// Update the canvas from the loaded Aseprite frame before displaying it.
		bRefreshCanvas = true;

		break;
	}

	//case EImageFormat::Aseprite_Frame:
	//{
	//	Width = Frame.Width;
	//	Height = Frame.Height;
	//	TransparentColor = UI::ToU32(COLOR(0, 0, 0, 0));
	//
	//	UI::QuantizeToZX(Frame.Image.data(), Width, Height, 4, ZXColorView->IndexedData, TransparentColor);
	//	UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height, true);
	//	ConversionToZX(ConversationSettings);
	//
	//	ZXColorView->Device = Data.Device;
	//	ZXColorView->DeviceContext = Data.DeviceContext;
	//	Draw_ZXColorView_Initialize(ZXColorView, UI::ERenderType::Canvas);
	//
	//	{
	//		std::filesystem::path LoadPath = Frame.Path;
	//		std::filesystem::path LoadName = Frame.Name;
	//
	//		Load(LoadPath, LoadName, false);
	//	}
	//
	//	{
	//		FEvent_StatusBar Event;
	//		Event.Tag = FEventTag::CanvasSizeTag;
	//		Event.CanvasSize = ImVec2((float)Width, (float)Height);
	//		SendEvent(Event);
	//	}
	//
	//	break;
	//}

	default:
	{
		LOG_ERROR("[{}]\t Unknown format image.", (__FUNCTION__));
		break;
	}

	}

	// request for receiving current statuses
	{
		// canvas view flags
		FEvent_Canvas Event_Canvas(FEventTag::RequestCanvasViewFlagsTag);
		SendEvent(Event_Canvas);

		// sprite names
		FEvent_Sprite Event_Sprite(FEventTag::RequestAllSpritesTag);
		SendEvent(Event_Sprite);

		// tools
		FEvent_ToolBar Event_ToolBar(FEventTag::RequestToolModeTag);
		SendEvent(Event_ToolBar);
	}
	// Request source comparison after the canvas has finished loading.
	bCheckSourceZXDiff = CanReloadFromSource();
}

bool SCanvas::HasTimeline() const
{
	if (ImageFormat == EImageFormat::GIF)
	{
		return MaxFramesInSprites > 0;
	}

	return ImageFormat == EImageFormat::Aseprite &&
		AsepriteSprite &&
		(AsepriteSprite->Frames.size() > 1 ||
		 AsepriteSprite->Layers.size() > 1);
}

bool SCanvas::CanReloadFromSource() const
{
	return !SourcePathFile.empty() &&
		(ImageFormat == EImageFormat::PNG || ImageFormat == EImageFormat::Aseprite || ImageFormat == EImageFormat::SCR);
}

bool SCanvas::ReloadFromSource()
{
	if (!CanReloadFromSource())
	{
		return false;
	}

	const int32_t PreviousWidth = Width;
	const int32_t PreviousHeight = Height;
	const int32_t PreviousFrame = SelectedSpritesFrame;

	auto LoadOverride = [](const std::filesystem::path& Path, size_t ExpectedSize, std::vector<uint8_t>& Output)
		{
			if (!std::filesystem::exists(Path))
			{
				return;
			}

			std::vector<uint8_t> Data;
			const std::error_code Error = IO::LoadBinaryData(Data, Path);
			if (Error || Data.size() != ExpectedSize)
			{
				LOG_ERROR("[ReloadFromSource] Invalid override file: {}", Path.string());
				return;
			}
			Output = std::move(Data);
		};

	if (ImageFormat == EImageFormat::PNG)
	{
		int32_t NewWidth = 0;
		int32_t NewHeight = 0;
		std::vector<uint8_t> IndexedData;
		std::vector<uint8_t> InkData;
		std::vector<uint8_t> AttributeData;
		std::vector<uint8_t> MaskData;
		// Convert the source into temporary ZX data before loading saved overrides.
		if (!BuildPNGSourceZXData(NewWidth, NewHeight, IndexedData, InkData, AttributeData, MaskData))
		{
			LOG_ERROR("[ReloadFromSource] Failed to reload '{}'.", SourcePathFile.string());
			return false;
		}

		const std::filesystem::path LoadPath = SourcePathFile.parent_path();
		const std::filesystem::path LoadName = SourcePathFile.stem();
		const size_t ExpectedPixelSize = static_cast<size_t>(NewWidth >> 3) * NewHeight;
		const size_t ExpectedAttributeSize = static_cast<size_t>(NewWidth >> 3) * (NewHeight >> 3);
		LoadOverride(IO::NormalizePath(std::filesystem::absolute(LoadPath / std::format("{}.ink", LoadName.string()))), ExpectedPixelSize, InkData);
		LoadOverride(IO::NormalizePath(std::filesystem::absolute(LoadPath / std::format("{}.attr", LoadName.string()))), ExpectedAttributeSize, AttributeData);
		LoadOverride(IO::NormalizePath(std::filesystem::absolute(LoadPath / std::format("{}.mask", LoadName.string()))), ExpectedPixelSize, MaskData);

		Width = NewWidth;
		Height = NewHeight;
		ZXColorView->IndexedData = std::move(IndexedData);
		ZXColorView->InkData = std::move(InkData);
		ZXColorView->AttributeData = std::move(AttributeData);
		ZXColorView->MaskData = std::move(MaskData);
	}
	else if (ImageFormat == EImageFormat::SCR)
	{
		// Keep the current canvas intact if the replacement screen cannot be read.
		std::vector<uint8_t> ScreenData;
		if (!ReadSCR(SourcePathFile, ScreenData))
		{
			return false;
		}
		ApplySCR(ScreenData);
	}
	else
	{
		std::shared_ptr<AsepriteFormat::FSprite> ReloadedSprite = std::make_shared<AsepriteFormat::FSprite>();
		if (!AsepriteFormat::Load(SourcePathFile, *ReloadedSprite) || !ReloadedSprite->IsValid())
		{
			LOG_ERROR("[ReloadFromSource] Failed to reload '{}'.", SourcePathFile.string());
			return false;
		}

		const size_t PreviousFrameCount = AsepriteSprite ? AsepriteSprite->Frames.size() : 0;
		const size_t PreviousLayerCount = AsepriteSprite ? AsepriteSprite->Layers.size() : 0;
		if (AsepriteSprite)
		{
			ReloadedSprite->InkLayer = AsepriteSprite->InkLayer;
			ReloadedSprite->AttributeLayer = AsepriteSprite->AttributeLayer;
			ReloadedSprite->MaskLayer = AsepriteSprite->MaskLayer;
		}

		AsepriteSprite = std::move(ReloadedSprite);
		Width = AsepriteSprite->Width;
		Height = AsepriteSprite->Height;
		MaxFramesInSprites = static_cast<int32_t>(AsepriteSprite->Frames.size()) - 1;
		SelectedSpritesFrame = ImClamp(PreviousFrame, 0, MaxFramesInSprites);
		if (!Keyframes ||
			PreviousFrameCount != AsepriteSprite->Frames.size() ||
			PreviousLayerCount != AsepriteSprite->Layers.size())
		{
			Keyframes = std::make_shared<FKeyframes>();
			Keyframes->Make(
				static_cast<int32_t>(AsepriteSprite->Frames.size()),
				static_cast<int32_t>(AsepriteSprite->Layers.size()));
		}

		UI::QuantizeToZX(AsepriteSprite->Frames[SelectedSpritesFrame].data(), Width, Height, 4, ZXColorView->IndexedData, TransparentColor);
		UI::ZXIndexColorToZXAttributeColor(ZXColorView->IndexedData, Width, Height, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData, ConversationSettings);
		LoadAsepriteFrameOverride(SelectedSpritesFrame, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
		ApplyAsepriteLayerOverrides(SelectedSpritesFrame, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);

		FEvent_Timeline TimelineEvent(FEventTag::TimelineInitializeTag);
		TimelineEvent.Keyframes = Keyframes;
		TimelineEvent.Sprite = AsepriteSprite;
		TimelineEvent.Format = ImageFormat;
		TimelineEvent.Frame = SelectedSpritesFrame;
		TimelineEvent.LayerIndex = INDEX_NONE;
		SendEvent(TimelineEvent);
	}

	const bool bCreateTexture = !ZXColorView->Image.IsValid() ||
		PreviousWidth != Width || PreviousHeight != Height;
	UI::ZXIndexColorToImage(
		ZXColorView->Image,
		ZXColorView->IndexedData,
		Width,
		Height,
		bCreateTexture);

	FEvent_StatusBar StatusEvent(FEventTag::CanvasSizeTag);
	StatusEvent.CanvasSize = ImVec2(static_cast<float>(Width), static_cast<float>(Height));
	SendEvent(StatusEvent);

	if (ImageFormat == EImageFormat::Aseprite)
	{
		for (int32_t Frame = 0; Frame <= MaxFramesInSprites; ++Frame)
		{
			std::vector<uint8_t> InkData;
			std::vector<uint8_t> AttributeData;
			std::vector<uint8_t> MaskData;
			if (!BuildAsepriteFrameZXData(Frame, InkData, AttributeData, MaskData))
			{
				continue;
			}

			std::vector<uint8_t> IndexedData;
			UI::QuantizeToZX(AsepriteSprite->Frames[Frame].data(), Width, Height, 4, IndexedData, TransparentColor);
			NotifySpritesUpdated(Frame, IndexedData, InkData, AttributeData, MaskData);
		}
	}
	else
	{
		NotifySpritesUpdated(ImageFrameIndex, ZXColorView->IndexedData, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
	}

	if (UndoQueue.IsContinuous())
	{
		UndoQueue.EndContinuous();
	}
	ResetInvertStroke();
	UndoQueue.Clear();
	bPlay = false;
	bSourceDirty = false;
	bAsepriteSourceDirty = false;
	bIPMDirty = false;
	bNeedConvertCanvasToZX = false;
	bNeedConvertZXToCanvas = false;
	LastRebuiltSpriteFrame = SelectedSpritesFrame;
	bFroceRebuiltSpriteFrame = true;
	bRefreshCanvas = true;

	LOG_DISPLAY("[ReloadFromSource] Reloaded '{}'.", SourcePathFile.string());
	// Request comparison against the source that has just been reloaded.
	bCheckSourceZXDiff = ImageFormat != EImageFormat::SCR;
	return true;
}

void SCanvas::SetAsepriteLayerAssignments(
	const std::string& InkLayer,
	const std::string& AttributeLayer,
	const std::string& MaskLayer)
{
	if (!AsepriteSprite || ImageFormat != EImageFormat::Aseprite)
	{
		return;
	}
	AsepriteSprite->InkLayer = InkLayer;
	AsepriteSprite->AttributeLayer = AttributeLayer;
	AsepriteSprite->MaskLayer = MaskLayer;
	LastRebuiltSpriteFrame = INDEX_NONE;
	bFroceRebuiltSpriteFrame = true;
	bRefreshCanvas = true;
}

void SCanvas::SetupHotKeys()
{
	auto Self = std::dynamic_pointer_cast<SCanvas>(shared_from_this());
	Hotkeys =
	{
		{ ImGuiKey_M,									ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SetToolMode_RectangleMarquee,	Self)	},	// 
		{ ImGuiKey_B,									ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SetToolMode_Pencil,				Self)	},	// 
		{ ImGuiKey_E,									ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SetToolMode_Eraser,				Self)	},	// 
		{ ImGuiKey_G,									ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SetToolMode_PaintBucket,		Self)	},	// (G)
		{ ImGuiKey_I,									ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SetToolMode_Eyedropper,			Self)	},	//
		{ ImGuiKey_V,									ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SetToolMode_Invert,				Self)	},	// (V)

		{ ImGuiMod_Ctrl | ImGuiKey_A,					ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_SelectAll,						Self)	},	// (ctrl + A)
		{ ImGuiMod_Ctrl | ImGuiKey_C,					ImGuiInputFlags_None,	std::bind(&ThisClass::Imput_Copy,							Self)	},	// (ctrl + C)
		{ ImGuiMod_Ctrl | ImGuiKey_X,					ImGuiInputFlags_None,	std::bind(&ThisClass::Imput_Cut,							Self)	},	// (ctrl + X)
		{ ImGuiKey_Delete,								ImGuiInputFlags_None,	std::bind(&ThisClass::Imput_Delete,							Self)	},	// (delete)
		{ ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z,	ImGuiInputFlags_Repeat,	std::bind(&ThisClass::Imput_Redo,							Self)	},	// (ctrl + shift + Z)

		// global
		{ ImGuiKey_F,									ImGuiInputFlags_RouteGlobal | ImGuiInputFlags_RouteUnlessBgFocused,	std::bind(&ThisClass::Imput_Fill,			Self)	},	// (F)
		{ ImGuiMod_Ctrl | ImGuiKey_V,					ImGuiInputFlags_RouteGlobal | ImGuiInputFlags_RouteUnlessBgFocused,	std::bind(&ThisClass::Imput_Paste,							Self)	},	// (ctrl + V)
		{ ImGuiMod_Ctrl | ImGuiKey_S,					ImGuiInputFlags_Repeat | ImGuiInputFlags_RouteGlobal,	std::bind(&ThisClass::Imput_Save,							Self)	},	// (ctrl + S)
		{ ImGuiKey_Comma,								ImGuiInputFlags_Repeat | ImGuiInputFlags_RouteGlobal,	std::bind(&ThisClass::Imput_PreviousFrame,					Self)	},	// (<)
		{ ImGuiKey_Enter,								ImGuiInputFlags_Repeat | ImGuiInputFlags_RouteGlobal,	std::bind(&ThisClass::Imput_Play,							Self)	},	// (Enter)
		{ ImGuiKey_Period,								ImGuiInputFlags_Repeat | ImGuiInputFlags_RouteGlobal,	std::bind(&ThisClass::Imput_NextFrame,						Self)	},	// (>)
	};
}

void SCanvas::Tick(float DeltaTime)
{
	ZXColorView->TimeCounter += DeltaTime;
	const bool bAttributeClashPhase = fmodf(ZXColorView->TimeCounter, 0.5f) >= 0.25f;
	if (bAttributeClash &&
		!(OptionsFlags[0] & FCanvasOptionsFlags::Source) &&
		FrameMode == EFrameMode::None &&
		bAttributeClashPhase != bLastAttributeClashPhase)
	{
		bLastAttributeClashPhase = bAttributeClashPhase;
		bRefreshCanvas = true;
	}
	if (SelectedSprite)
	{
		SelectedSprite->ZXColorView->TimeCounter += DeltaTime;
	}

	if (bPlay)
	{
		PlayDuration -= DeltaTime;
		if (PlayDuration < 0.0f)
		{
			Imput_NextFrame();
		}
	}
}

bool SCanvas::IsActiveCanvas() const
{
	return ActiveCanvas.lock().get() == this;
}

std::shared_ptr<SCanvas> SCanvas::GetActiveCanvas()
{
	const std::shared_ptr<SCanvas> Canvas = ActiveCanvas.lock();
	return Canvas && Canvas->IsOpen() ? Canvas : nullptr;
}

const FImage* SCanvas::GetPreviewImage() const
{
	return ZXColorView && ZXColorView->Image.IsValid() ? &ZXColorView->Image : nullptr;
}

ImRect SCanvas::GetVisibleImageRect() const
{
	return ZXColorView ? ZXColorView->VisibleImageRect : ImRect(0.0f, 0.0f, 0.0f, 0.0f);
}

void SCanvas::Render()
{
	SWindow::Render();

	if (!IsOpen())
	{
		Close();
		return;
	}
	if (NeedFocus())
	{
		ImGui::SetNextWindowFocus();
		ResetFocus();
	}

	const bool bInk = OptionsFlags[0] & FCanvasOptionsFlags::Ink;
	const bool bDirty = bSourceDirty || bIPMDirty || bAsepriteSourceDirty;
	const bool bMask = OptionsFlags[0] & FCanvasOptionsFlags::Mask;
	const bool bPaper = OptionsFlags[0] & FCanvasOptionsFlags::Attribute;
	const bool bSource = OptionsFlags[0] & FCanvasOptionsFlags::Source;

	if (bRefreshCanvas)
	{
		RebuildCanvasFromAseprite(SelectedSpritesFrame);
		bRefreshCanvas = false;
		bSourceZXPreviewActive = false;
		if (FloatingPaste)
		{
			FloatingPaste->ResetPreview();
		}
	}

	// Cancel the placement when the backing frame or view changes.
	if (FloatingPaste && (FloatingPaste->Frame != SelectedSpritesFrame ||
		FloatingPaste->Generation != ZXDataGeneration ||
		FloatingPaste->CanvasWidth != Width || FloatingPaste->CanvasHeight != Height ||
		FloatingPaste->bSource != bSource || FrameMode != EFrameMode::None))
	{
		FinishFloatingPaste(false);
	}

	const bool bNoMove = ToolMode[0] == EToolMode::RectangleMarquee || FloatingPaste;
	//const std::string Title = /*bDirty ? "* " + GetWindowName() : */GetWindowName();
	//const std::string UniqueID = Title + "##" + GetWindowName();

	ImGui::Begin(GetWindowName().c_str(), &bOpen, bNoMove ? ImGuiWindowFlags_NoMove : ImGuiWindowFlags_None);
	SetFocus(ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
	if (IsFocus())
	{
		std::shared_ptr<SCanvas> Self = std::dynamic_pointer_cast<SCanvas>(shared_from_this());
		std::shared_ptr<SCanvas> PreviousCanvas = ActiveCanvas.lock();
		if (PreviousCanvas != Self)
		{
			if (PreviousCanvas)
			{
				PreviousCanvas->bPlay = false;
				PreviousCanvas->SelectedSpritesFrame = 0;
				PreviousCanvas->PlayDuration = 0.0f;
				PreviousCanvas->bRefreshCanvas = true;
			}

			bPlay = false;
			PlayDuration = 0.0f;
			bRefreshCanvas = true;
			ActiveCanvas = Self;

			if (ImageFormat == EImageFormat::Aseprite)
			{
				FEvent_Timeline TimelineEvent(FEventTag::TimelineInitializeTag);
				TimelineEvent.Keyframes = Keyframes;
				TimelineEvent.Sprite = AsepriteSprite;
				TimelineEvent.Format = ImageFormat;
				TimelineEvent.Frame = SelectedSpritesFrame;
				TimelineEvent.LayerIndex = INDEX_NONE;
				// Apply the layer stored by the selected sprite when its Canvas becomes active.
				if (SelectedSprite && AsepriteSprite)
				{
					TimelineEvent.LayerIndex = 0;
					const int32_t LayerCount = static_cast<int32_t>(AsepriteSprite->Layers.size());
					// Check whether the stored layer belongs to the loaded Aseprite source.
					if (SelectedSprite->LayerIndex >= 0 && SelectedSprite->LayerIndex < LayerCount)
					{
						TimelineEvent.LayerIndex = SelectedSprite->LayerIndex;
					}
				}
				SendEvent(TimelineEvent);
			}
			else
			{
				// Clear the previous source's timeline when this Canvas has no timeline data.
				FEvent_Timeline TimelineEvent(FEventTag::TimelineInitializeTag);
				TimelineEvent.Format = ImageFormat;
				TimelineEvent.Frame = 0;
				TimelineEvent.LayerIndex = INDEX_NONE;
				SendEvent(TimelineEvent);
			}
		}
	}
	{
		if (bNoMove)
		{
			ImGuiIO& IO = ImGui::GetIO();
			ImGuiStyle& Style = ImGui::GetStyle();
			ImVec2 WindowsPos = ImGui::GetWindowPos();
			ImVec2 WindowsSize = ImGui::GetWindowSize();

			const float TitleHeight = ImGui::GetFontSize() + Style.FramePadding.y * 2.0f;

			const ImVec2 TitleMin = WindowsPos;
			const ImVec2 TitleMax = ImVec2(WindowsPos.x + WindowsSize.x, WindowsPos.y + TitleHeight);

			if (ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
				ImGui::IsMouseHoveringRect(TitleMin, TitleMax, false))
			{
				ImGui::SetWindowPos(ImVec2(WindowsPos.x + IO.MouseDelta.x, WindowsPos.y + IO.MouseDelta.y));
			}
		}

		Input_HotKeys();
		Input_Mouse();
		// Stop the stroke on release and break interpolation outside the canvas.
		if (bErasingMask)
		{
			const ImGuiWindow* Hovered = ImGui::GetCurrentContext()->HoveredWindow;
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || !IsActiveCanvas() || !IsIPMMode())
			{
				ResetEraserStroke();
			}
			else if (!Hovered || Hovered->ID != CanvasID)
			{
				LastEraserPixel = ImVec2(-1.0f, -1.0f);
			}
		}
		if (FloatingPaste)
		{
			HandleFloatingPaste();
		}
		else
		{
			ApplyToolMode();
			Draw_PopupMenu();
		}
		Draw_FrameInversionPopup();
		Draw_SourceZXDiffPopup();

		const float WindowWidth = ImGui::GetWindowContentRegionMax().x;
		const float WidthDirty = 25.0f;
		const float WidthSource = 25.0f;
		const float WidthConvert = 25.0f;
		const float WidthInk = 25.0f;
		const float WidthPaper = 25.0f;
		const float WidthMask = 25.0f;
		const float Spacing = ImGui::GetStyle().ItemSpacing.x;
		const float TotalWidth = WidthDirty + WidthSource + WidthConvert + WidthInk + WidthPaper + WidthMask + Spacing * 5.0f;
		const float StartButtons = WindowWidth - TotalWidth;

		const bool bSourceEnabled = ZXColorView->IndexedData.size() > 0;
		const bool bConvertToIPM = bSource && bNeedConvertCanvasToZX;
		const bool bConvertToSource = !bSource && bNeedConvertZXToCanvas;
		const bool bConvertEnabled = bConvertToIPM || bConvertToSource;
		const bool bInkEnabled = ZXColorView->InkData.size() > 0;
		const bool bPaperEnabled = ZXColorView->AttributeData.size() > 0;
		const bool bMaskEnabled = ZXColorView->MaskData.size() > 0;

		if (!bSource && IsEqualToolMode(EToolMode::Invert))
		{
			ImGui::PushID("Invert");
			if (UI::Button("I", bInvertInk, { WidthInk, WidthInk }))
			{
				bInvertInk = !bInvertInk;
			}
			ImGui::SameLine();
			if (UI::Button("P", bInvertPaper, { WidthPaper, WidthPaper }))
			{
				bInvertPaper = !bInvertPaper;
			}
			ImGui::PopID();
		}
		else if (!bSource && IsEqualToolMode(EToolMode::Eraser))
		{
			// Fit both brush controls into the space to the left of the canvas buttons.
			const float ComboWidth = ImMin(76.0f, StartButtons - ImGui::GetCursorPosX() - WidthDirty - Spacing * 2.0f);
			if (ComboWidth >= WidthDirty)
			{
				if (UI::Button("##EraserShape", false, ImVec2(WidthDirty, WidthDirty)))
				{
					bRoundEraser = !bRoundEraser;
				}
				if (ImGui::IsItemVisible())
				{
					const ImVec2 Center = (ImGui::GetItemRectMin() + ImGui::GetItemRectMax()) * 0.5f;
					const ImU32 ShapeColor = IM_COL32(168, 130, 0, 255);
					const float Radius = 5.0f;
					ImDrawList* DrawList = ImGui::GetWindowDrawList();
					if (bRoundEraser)
					{
						DrawList->AddCircleFilled(Center, Radius, ShapeColor);
					}
					else
					{
						const ImVec2 HalfSize(Radius, Radius);
						DrawList->AddRectFilled(Center - HalfSize, Center + HalfSize, ShapeColor);
					}
				}
				ImGui::SameLine();
				const float PaddingY = ImMax(0.0f, (WidthDirty - ImGui::GetFontSize()) * 0.5f);
				ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, PaddingY));
				ImGui::SetNextItemWidth(ComboWidth);
				const std::string SizePreview = std::to_string(EraserSize);
				if (ImGui::BeginCombo("##EraserSize", SizePreview.c_str()))
				{
					for (int32_t Size = 1; Size <= MaxEraserSize; ++Size)
					{
						const bool bSelected = Size == EraserSize;
						const std::string SizeLabel = std::to_string(Size);
						if (ImGui::Selectable(SizeLabel.c_str(), bSelected))
						{
							EraserSize = Size;
						}
						if (bSelected)
						{
							ImGui::SetItemDefaultFocus();
						}
					}
					ImGui::EndCombo();
				}
				ImGui::PopStyleVar();
			}
		}

		ImGui::SameLine(StartButtons);
		if (UI::Button("*", bDirty, { WidthDirty, WidthDirty }))
		{
			Imput_Save();
		}
		ImGui::SameLine();
		if (UI::Button("S", bSource, { WidthSource, WidthSource }, bSourceEnabled))
		{
			if (!(OptionsFlags[0] & FCanvasOptionsFlags::Source))
			{
				LastOptionsFlags = OptionsFlags[0];
			}

			OptionsFlags[0] ^= FCanvasOptionsFlags::Source;
			if (OptionsFlags[0] & FCanvasOptionsFlags::Source)
			{
				OptionsFlags[0] &= ~(
					(bInkEnabled   ?	FCanvasOptionsFlags::Ink		: FCanvasOptionsFlags::None) |
					(bPaperEnabled ?	FCanvasOptionsFlags::Attribute	: FCanvasOptionsFlags::None) |
					(bMaskEnabled  ?	FCanvasOptionsFlags::Mask		: FCanvasOptionsFlags::None)
					);
			}
			else
			{
				if (LastOptionsFlags == FCanvasOptionsFlags::None)
				{
					OptionsFlags[0] |=
						(bInkEnabled   ?	FCanvasOptionsFlags::Ink		: FCanvasOptionsFlags::None) |
						(bPaperEnabled ?	FCanvasOptionsFlags::Attribute	: FCanvasOptionsFlags::None) |
						(bMaskEnabled  ?	FCanvasOptionsFlags::Mask		: FCanvasOptionsFlags::None) ;
				}
				else
				{
					OptionsFlags[0] = LastOptionsFlags;
				}
			}
			bRefreshCanvas = true;
		}
		ImGui::SameLine();
		const char* Symbol = !bConvertEnabled ? "=" : bConvertToIPM ? ">" : "<";
		if (UI::Button(Symbol, bSource, { WidthConvert, WidthConvert }, bConvertEnabled))
		{
			if (bConvertToIPM)
			{
				ConversionToZX(ConversationSettings);
				bIPMDirty = true;
			}
			else if (bConvertToSource)
			{
				ConversionToCanvas(ConversationSettings);
				if (ImageFormat == EImageFormat::Aseprite && UpdateAsepriteFrameFromSource())
				{
					bSourceDirty = false;
					bAsepriteSourceDirty = true;
				}
				else
				{
					bSourceDirty = true;
				}
				NotifySpritesUpdated(
					SelectedSpritesFrame,
					ZXColorView->IndexedData,
					ZXColorView->InkData,
					ZXColorView->AttributeData,
					ZXColorView->MaskData);
			}
			bNeedConvertCanvasToZX = false;
			bNeedConvertZXToCanvas = false;
			bRefreshCanvas = true;
		}
		ImGui::SameLine();
		if (UI::Button("I", bInk, { WidthInk, WidthInk }, bInkEnabled))
		{
			OptionsFlags[0] ^= FCanvasOptionsFlags::Ink;
			if (OptionsFlags[0] & FCanvasOptionsFlags::Ink)
			{
				OptionsFlags[0] &= ~FCanvasOptionsFlags::Source;
			}

			bRefreshCanvas = true;
		}
		ImGui::SameLine(); 
		if (UI::Button("P", bPaper, { WidthPaper, WidthPaper }, bPaperEnabled))
		{
			OptionsFlags[0] ^= FCanvasOptionsFlags::Attribute;
			if (OptionsFlags[0] & FCanvasOptionsFlags::Attribute)
			{
				OptionsFlags[0] &= ~FCanvasOptionsFlags::Source;
			}
			bRefreshCanvas = true;
		}
		ImGui::SameLine(); 
		if (UI::Button("M", bMask, { WidthMask, WidthMask }, bMaskEnabled))
		{
			OptionsFlags[0] ^= FCanvasOptionsFlags::Mask;
			if (OptionsFlags[0] & FCanvasOptionsFlags::Mask)
			{
				OptionsFlags[0] &= ~FCanvasOptionsFlags::Source;
			}
			bRefreshCanvas = true;
		}

		if (OptionsFlags[0] == FCanvasOptionsFlags::None)
		{
			OptionsFlags[0] |= FCanvasOptionsFlags::Source;
			bRefreshCanvas = true;
		}

		if (OptionsFlags[0] != OptionsFlags[1])
		{
			// Allow drawing at the same position after the enabled planes change.
			LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
			OptionsFlags[1] = OptionsFlags[0];
			FEvent_Canvas Event;
			Event.Tag = FEventTag::CanvasOptionsFlagsTag;
			Event.CanvasName = GetWindowWName();
			Event.OptionsFlags = OptionsFlags[0];
			SendEvent(Event);
		}

		ImGui::BeginChild("Child", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBringToFrontOnFocus);
		CanvasID = ImGui::GetCurrentWindow()->ID;
		// Update only the displayed image after the comparison controls have been processed.
		if (FloatingPaste && FloatingPaste->bSource != ((OptionsFlags[0] & FCanvasOptionsFlags::Source) != 0))
		{
			FinishFloatingPaste(false);
		}
		if (FloatingPaste)
		{
			UpdateFloatingPastePreview();
		}
		else
		{
			UpdateSourceZXDiffPreview();
		}
		// Keep the full outline visible until the floating paste is confirmed or cancelled.
		const ImRect FloatingOutline = FloatingPaste ? FloatingPaste->GetRect() : ImRect();
		UI::Draw_ZXColorView(ZXColorView, FloatingPaste ? &FloatingOutline : nullptr);
		Draw_EraserOutline();
		// Check that only the active canvas reports its zoom after fitting and drawing.
		if (IsActiveCanvas())
		{
			// Update the status bar with the scale actually used to draw the image.
			FEvent_StatusBar Event(FEventTag::CanvasViewScaleTag);
			Event.CanvasScale = ZXColorView->Scale.y;
			SendEvent(Event);
		}
		ImGui::EndChild();

		ImGui::End();
	}

	if (!IsOpen())
	{
		DestroyWindow();
	}
}

void SCanvas::Destroy()
{
	FEvent_AppSprite AppSprite_Event(FEventTag::NotificationRemoveCanvasTag);
	{
		AppSprite_Event.Canvas = shared_from_this();
		SendEvent(AppSprite_Event);
	}

	UI::Draw_ZXColorView_Shutdown(ZXColorView);
	UnsubscribeAll();
}

void SCanvas::Draw_PopupMenu()
{
	const ImGuiID CreateSpriteID = ImGui::GetCurrentWindow()->GetID(CreateSpriteName);
	auto DrawLastItemTooltip = [](const char* Tooltip)
		{
			if (ImGui::IsItemHovered())
			{
				ImGui::BeginTooltip();
				ImGui::TextUnformatted(Tooltip);
				ImGui::EndTooltip();
			}
		};

	auto AddRegionLambda = [=, this]() -> bool
		{
			const std::shared_ptr<FSprite>& Sprite = SelectedSprite;
			ImRect SpriteRect(
				float(Sprite->SpritePositionToImageX), float(Sprite->SpritePositionToImageY),
				float(Sprite->SpritePositionToImageX + Sprite->Width), float(Sprite->SpritePositionToImageY + Sprite->Height));
			ImRect RegionRect = ZXColorView->RectangleMarqueeRect;
			if (!SpriteRect.Overlaps(RegionRect))
			{
				return false;
			}
			RegionRect.ClipWith(SpriteRect);
			ImRect LocalRegionRect = ImRect(
				RegionRect.Min.x - (float)Sprite->SpritePositionToImageX, RegionRect.Min.y - (float)Sprite->SpritePositionToImageY,
				RegionRect.Max.x - (float)Sprite->SpritePositionToImageX, RegionRect.Max.y - (float)Sprite->SpritePositionToImageY);

			FSpriteMetaRegion NewRegion
			{
				.Rect = LocalRegionRect,
				.ZXColorView = std::make_shared<UI::FZXColorView>(),
			};

			NewRegion.ZXColorView->bOnlyNearestSampling = true;
			NewRegion.ZXColorView->Device = Data.Device;
			NewRegion.ZXColorView->DeviceContext = Data.DeviceContext;
			UI::Draw_ZXColorView_Initialize(NewRegion.ZXColorView, UI::ERenderType::Sprite);
			{
				const int32_t Size = Sprite->Width * Sprite->Height;
				std::vector<uint32_t> RGBA(Size, 0);

				if (!NewRegion.ZXColorView->Image.IsValid())
				{
					for (uint32_t y = (uint32_t)NewRegion.Rect.Min.y; y < (uint32_t)NewRegion.Rect.Max.y; ++y)
					{
						for (uint32_t x = (uint32_t)NewRegion.Rect.Min.x; x < (uint32_t)NewRegion.Rect.Max.x; ++x)
						{
							const int8_t Color = EZXColor::Black_;
							const ImU32 ColorRGBA = UI::ToU32(UI::ZXSpectrumColorRGBA[Color]);

							const uint32_t Index = y * Sprite->Width + x;
							RGBA[Index] = ColorRGBA;
						}
					}
					NewRegion.ZXColorView->Image = FImageBase::Get().CreateTexture(RGBA.data(), Sprite->Width, Sprite->Height, D3D11_CPU_ACCESS_READ, D3D11_USAGE_DEFAULT);
				}
			}

			Sprite->Regions.push_back(NewRegion);
			return true;
		};

	if (bOpenPopupMenu = ImGui::BeginPopup(PopupMenuName))
	{
		if (ImGui::MenuItem("Add Sprite"))
		{
			ImGui::OpenPopup(CreateSpriteID);
		}
		if (SelectedSprite && ImGui::MenuItem("Add Region"))
		{
			AddRegionLambda();
		}
		auto ApplyLimitArea = [this](bool bAllFrames)
		{
			const ImRect SelectedArea = ZXColorView->RectangleMarqueeRect;
			FEvent_RequestTimelineState Event_Timeline;
			Event_Timeline.Callback =
				[this, SelectedArea, bAllFrames](const FTimelineState& TimelineState)
				{
					const int32_t FirstFrame = bAllFrames ? 0 : TimelineState.CurrentFrame;
					const int32_t LastFrame = bAllFrames && AsepriteSprite
						? static_cast<int32_t>(AsepriteSprite->Frames.size())
						: FirstFrame + 1;
					const FTilemapCellData_Rect LimitArea(SelectedArea);
					for (int32_t Frame = FirstFrame; Frame < LastFrame; ++Frame)
					{
						FPropertyBag* Property = Keyframes
							? Keyframes->GetMutableProperty(Frame, TimelineState.CurrentLayer)
							: nullptr;
						if (Property != nullptr && !Property->SetStruct(FPropertyTag::LimitArea, LimitArea))
						{
							Property->AddStruct(FPropertyTag::LimitArea, LimitArea);
						}
					}
				};
			SendEvent(Event_Timeline);
		};

		if (AsepriteSprite && AsepriteSprite->IsValid() && ImGui::MenuItem("Limit Area"))
		{
			ApplyLimitArea(false);
		}
		if (AsepriteSprite && AsepriteSprite->IsValid() && ImGui::MenuItem("Limit Area (All Frames)"))
		{
			ApplyLimitArea(true);
		}
		DrawLastItemTooltip("Применить текущее выделение ко всем кадрам текущего слоя.");
		// Show inversion for any canvas with ZX pixel and attribute data.
		if (!ZXColorView->InkData.empty() && !ZXColorView->AttributeData.empty())
		{
			if (ImGui::MenuItem("Инверсия..."))
			{
				FrameInversionRect = ZXColorView->RectangleMarqueeRect;
				FrameInversionError.clear();
				bOpenFrameInversionPopup = true;
			}
			DrawLastItemTooltip("Инвертировать пиксели и/или поменять местами INK и PAPER в выделенной области.");
		}
		ImGui::EndPopup();	
	}
	
	Draw_PopupMenu_CreateSprite();
}

void SCanvas::Draw_FrameInversionPopup()
{
	static const char* PopupName = "Инверсия ZX##FrameInversion";
	if (bOpenFrameInversionPopup)
	{
		ImGui::OpenPopup(PopupName);
		bOpenFrameInversionPopup = false;
	}

	if (!ImGui::BeginPopupModal(PopupName, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		return;
	}

	auto DrawLastItemTooltip = [](const char* Tooltip)
	{
		if (ImGui::IsItemHovered())
		{
			ImGui::BeginTooltip();
			ImGui::TextUnformatted(Tooltip);
			ImGui::EndTooltip();
		}
	};

	ImGui::Checkbox("Пиксели", &bInvertFramePixels);
	DrawLastItemTooltip("Инвертировать bitmap-биты только внутри выделения.");

	ImGui::Checkbox("Атрибуты", &bInvertFrameAttributes);
	DrawLastItemTooltip("Поменять местами цвета INK и PAPER в затронутых знакоместах.");

	// Offer batch inversion only when the canvas has Aseprite frames.
	if (AsepriteSprite && AsepriteSprite->IsValid())
	{
		ImGui::Checkbox("Все кадры", &bInvertAllFrames);
		DrawLastItemTooltip("Применить операцию ко всем кадрам и сохранить покадровые override-файлы.");
	}

	if (!FrameInversionError.empty())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f), "%s", FrameInversionError.c_str());
	}

	ImGui::Separator();
	ImGui::BeginDisabled(!bInvertFramePixels && !bInvertFrameAttributes);
	if (ImGui::Button("Применить") && ApplyFrameInversion())
	{
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("Отмена"))
	{
		FrameInversionError.clear();
		ImGui::CloseCurrentPopup();
	}

	ImGui::EndPopup();
}

void SCanvas::Draw_SourceZXDiffPopup()
{
	const std::string PopupName = std::format("ZX Differences##SourceZXDiff_{}", GetWindowName());
	// Check whether this canvas can show its pending comparison without replacing another popup.
	if (bCheckSourceZXDiff && IsActiveCanvas() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
	{
		bCheckSourceZXDiff = false;
		// Discard the previous comparison before checking a newly loaded source.
		SourceZXDiff.reset();
		// Create the old and new ZX versions for this comparison.
		auto Diff = std::make_shared<FSourceZXDiff>();
		// Check whether the current source frame can be compared with its saved ZX files.
		if (BuildSourceZXDiff(SelectedSpritesFrame, *Diff))
		{
			const bool bHasSavedData = Diff->Ink.State != FZXDataDiff::EState::Missing || Diff->Attribute.State != FZXDataDiff::EState::Missing || Diff->Mask.State != FZXDataDiff::EState::Missing;
			bool bHasDifferences = Diff->Ink.State != FZXDataDiff::EState::Equal || Diff->Attribute.State != FZXDataDiff::EState::Equal || Diff->Mask.State != FZXDataDiff::EState::Equal;
			auto CanMergeData = [](const FZXDataDiff& Data) -> bool
			{
				// Check that both versions were read and have matching byte positions.
				return Data.State == FZXDataDiff::EState::Equal || Data.State == FZXDataDiff::EState::Different;
			};
			// Use default merge results only when a visual comparison was unavailable.
			if (Diff->EquivalentCells.empty() && CanMergeData(Diff->Ink) && CanMergeData(Diff->Attribute) && CanMergeData(Diff->Mask))
			{
				// Calculate the result of applying the default operations to the saved files again.
				Diff->UpdatePreviewData();
				// Check whether applying this result would change any saved component.
				bHasDifferences = Diff->PreviewInk != Diff->Ink.SavedData || Diff->PreviewAttribute != Diff->Attribute.SavedData || Diff->PreviewMask != Diff->Mask.SavedData;
			}
			// Check whether existing ZX files require a choice instead of a first conversion.
			if (bHasSavedData && bHasDifferences)
			{
				SourceZXDiff = std::move(Diff);
				// Show all three ZX components when the comparison window opens.
				OptionsFlags[0] = FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask;
				bRefreshCanvas = true;
				bPlay = false;
			}
		}
	}

	// Check whether this canvas has a comparison dialog to draw.
	if (!SourceZXDiff)
	{
		return;
	}
	// Draw a floating window so the canvas remains available for navigation.
	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	bool bWindowOpen = true;
	const bool bVisible = ImGui::Begin(PopupName.c_str(), &bWindowOpen, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking);
	// Check whether the comparison window was collapsed or closed.
	if (!bVisible || !bWindowOpen)
	{
		ImGui::End();
		// Check whether the user closed the window rather than collapsed it.
		if (!bWindowOpen)
		{
			// Release the temporary comparison when its window is closed.
			SourceZXDiff.reset();
		}
		return;
	}

	auto DrawTooltip = [](const char* Text) -> void
	{
		// Check whether the pointer is over this item, including disabled controls.
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			ImGui::SetTooltip("%s", Text);
		}
	};

	ImGui::TextUnformatted(SourcePathFile.filename().string().c_str());
	DrawTooltip("Исходный файл, с которым сравниваются сохранённые ZX-данные.");
	// Check whether the source comparison belongs to a numbered animation frame.
	if (SourceZXDiff->Frame != INDEX_NONE)
	{
		ImGui::Text("Frame: %d", SourceZXDiff->Frame);
		DrawTooltip("Кадр исходника, использованный для сравнения.");
	}
	ImGui::TextUnformatted("Saved ZX data differs from the source conversion.");
	DrawTooltip("Сравниваются сохранённые ZX-файлы и новая конвертация исходника.");
	ImGui::Separator();

	static const char* OperationNames[] = { "AND", "OR", "XOR" };
	auto DrawRow = [this, &DrawTooltip](const char* Label, const char* Tooltip, const FZXDataDiff& Diff, FSourceZXDiff::EOperation& Operation) -> void
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(Label);
		DrawTooltip(Tooltip);
		ImGui::TableNextColumn();
		switch (Diff.State)
		{
		case FZXDataDiff::EState::Equal:
			ImGui::TextUnformatted("Identical");
			DrawTooltip(SourceZXDiff->EquivalentCells.empty()
				? "Сохранённые данные и новая конвертация совпадают побайтно."
				: "После исключения визуально одинаковых знакомест различий нет.");
			break;
		case FZXDataDiff::EState::Different:
			ImGui::Text("%zu of %zu bytes differ", Diff.DifferentBytes, Diff.SourceData.size());
			DrawTooltip(SourceZXDiff->EquivalentCells.empty()
				? "Количество отличающихся байтов и общий размер данных."
				: "Количество отличающихся байтов без учёта визуально одинаковых знакомест и общий размер данных.");
			break;
		case FZXDataDiff::EState::Missing:
			ImGui::TextUnformatted("File missing");
			DrawTooltip("Сохранённый ZX-файл отсутствует, сравнение и выбор операции недоступны.");
			break;
		case FZXDataDiff::EState::SizeMismatch:
			ImGui::Text("Size mismatch: %zu / %zu bytes", Diff.SavedData.size(), Diff.SourceData.size());
			DrawTooltip("Размеры не совпадают, сначала указан размер сохранённого файла, затем новой конвертации. Выбор операции недоступен.");
			break;
		case FZXDataDiff::EState::ReadError:
			ImGui::TextUnformatted("Read error");
			DrawTooltip("Не удалось прочитать сохранённый ZX-файл, сравнение и выбор операции недоступны.");
			break;
		}
		ImGui::TableNextColumn();
		ImGui::PushID(Label);
		ImGui::SetNextItemWidth(90.0f);
		ImGui::BeginDisabled(Diff.State != FZXDataDiff::EState::Equal && Diff.State != FZXDataDiff::EState::Different);
		int32_t OperationIndex = static_cast<int32_t>(Operation);
		// Check whether the user selected another operation for this ZX component.
		if (ImGui::Combo("##Operation", &OperationIndex, OperationNames, IM_ARRAYSIZE(OperationNames)))
		{
			Operation = static_cast<FSourceZXDiff::EOperation>(OperationIndex);
			SourceZXDiff->bPreviewDirty = true;
		}
		ImGui::EndDisabled();
		DrawTooltip("Операция применяется к соответствующим битам сохранённых данных и новой конвертации.\nAND: бит 1, только если он 1 в обеих версиях.\nOR: бит 1, если он 1 хотя бы в одной версии.\nXOR: бит 1, если значения бита различаются.");
		ImGui::PopID();
	};

	// Create the three component rows with their comparison results and operations.
	if (ImGui::BeginTable("##SourceZXDiff", 3, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
	{
		ImGui::TableSetupColumn("Type");
		ImGui::TableSetupColumn("Differences");
		ImGui::TableSetupColumn("Operation");
		ImGui::TableHeadersRow();
		DrawRow("Ink", "Пиксельные данные из файла .ink.", SourceZXDiff->Ink, SourceZXDiff->InkOperation);
		DrawRow("Paper (.attr)", "Байты атрибутов из файла .attr целиком, включая цвета INK и PAPER, BRIGHT и FLASH.", SourceZXDiff->Attribute, SourceZXDiff->AttributeOperation);
		DrawRow("Mask", "Маска прозрачности из файла .mask.", SourceZXDiff->Mask, SourceZXDiff->MaskOperation);
		ImGui::EndTable();
	}

	ImGui::Separator();
	const bool bCanPreview = CanPreviewSourceZXDiff();
	ImGui::BeginDisabled(!bCanPreview);
	ImGui::Checkbox("Preview", &SourceZXDiff->bPreview);
	ImGui::EndDisabled();
	DrawTooltip(bCanPreview ? "Показывать результат выбранных операций на канвасе без изменения рабочих данных и файлов." : "Предпросмотр доступен при совпадении кадра, размеров и наличии всех ZX-данных.");
	// Check whether this comparison can be displayed on the current canvas frame.
	if (!bCanPreview)
	{
		ImGui::TextDisabled("Preview unavailable.");
		DrawTooltip("Предпросмотр доступен при совпадении кадра, размеров и наличии всех ZX-данных.");
	}
	ImGui::Separator();
	ImGui::BeginDisabled(!bCanPreview);
	// Check whether the user wants to commit the selected operations to the canvas.
	if (ImGui::Button("Apply"))
	{
		ApplySourceZXDiff();
	}
	ImGui::EndDisabled();
	DrawTooltip(bCanPreview ? "Применить выбранные операции к ZX-данным канваса одним действием Undo, без записи файлов." : "Применение доступно при совпадении кадра, размеров и наличии всех ZX-данных.");
	ImGui::SameLine();
	// Check whether the user wants to close the comparison without applying it.
	if (ImGui::Button("Cancel"))
	{
		// Release the temporary comparison when its dialog is closed.
		SourceZXDiff.reset();
	}
	DrawTooltip("Закрыть окно и вернуть обычное отображение канваса без применения результата.");
	ImGui::End();
}

bool SCanvas::CanPreviewSourceZXDiff() const
{
	// Check whether the comparison still belongs to the loaded canvas and selected frame.
	if (!SourceZXDiff || bCheckSourceZXDiff || bFroceRebuiltSpriteFrame || !ZXColorView->Image.IsValid() ||
		Width <= 0 || Height <= 0 || Width % 8 != 0 || Height % 8 != 0 ||
		SourceZXDiff->Width != Width || SourceZXDiff->Height != Height ||
		(ImageFormat == EImageFormat::Aseprite && (SourceZXDiff->Frame != SelectedSpritesFrame || LastRebuiltSpriteFrame != SelectedSpritesFrame)))
	{
		return false;
	}

	// Calculate the byte counts required to display the complete canvas.
	const size_t PixelSize = static_cast<size_t>(Width >> 3) * Height;
	const size_t AttributeSize = static_cast<size_t>(Width >> 3) * (Height >> 3);
	auto HasValidData = [](const FZXDataDiff& Diff, size_t ExpectedSize) -> bool
	{
		// Check that both versions were read completely and have matching byte positions.
		return (Diff.State == FZXDataDiff::EState::Equal || Diff.State == FZXDataDiff::EState::Different) && Diff.SavedData.size() == ExpectedSize && Diff.SourceData.size() == ExpectedSize;
	};
	return HasValidData(SourceZXDiff->Ink, PixelSize) && HasValidData(SourceZXDiff->Attribute, AttributeSize) && HasValidData(SourceZXDiff->Mask, PixelSize);
}

void SCanvas::UpdateSourceZXDiffPreview()
{
	// Check whether preview is enabled and its data can be displayed on this frame.
	if (!CanPreviewSourceZXDiff() || !SourceZXDiff->bPreview)
	{
		// Check whether the texture still contains a preview that must be removed.
		if (bSourceZXPreviewActive)
		{
			// Restore the ordinary display from the unchanged canvas data.
			RebuildCanvasFromAseprite(SelectedSpritesFrame);
			bSourceZXPreviewActive = false;
		}
		return;
	}

	// Build the same temporary result that Apply will use.
	SourceZXDiff->UpdatePreviewData();

	// Select the visible components, showing the complete merged result in source view.
	const bool bSource = OptionsFlags[0] & FCanvasOptionsFlags::Source;
	const bool bInk = bSource || bTransparentMask || (OptionsFlags[0] & FCanvasOptionsFlags::Ink);
	const bool bPaper = bSource || bTransparentMask || (OptionsFlags[0] & FCanvasOptionsFlags::Attribute);
	const bool bMask = bSource || (OptionsFlags[0] & FCanvasOptionsFlags::Mask);
	const bool bTransparentPaper = AsepriteSprite && !AsepriteSprite->InkLayer.empty();
	// Convert only the display texture, leaving working arrays, dirty flags and Undo unchanged.
	UI::ZXAttributeColorToImage(ZXColorView->Image, Width, Height, bInk ? SourceZXDiff->PreviewInk.data() : nullptr, bPaper ? SourceZXDiff->PreviewAttribute.data() : nullptr, bMask ? SourceZXDiff->PreviewMask.data() : nullptr, false, nullptr, true, bTransparentMask, bTransparentPaper);
	bSourceZXPreviewActive = true;
}

void SCanvas::ApplySourceZXDiff()
{
	// Check that both versions still describe the complete current canvas.
	if (!CanPreviewSourceZXDiff())
	{
		return;
	}
	// Build the result even when Preview is switched off.
	SourceZXDiff->UpdatePreviewData();
	// Check whether applying the result would actually change any ZX data.
	if (ZXColorView->InkData == SourceZXDiff->PreviewInk && ZXColorView->AttributeData == SourceZXDiff->PreviewAttribute && ZXColorView->MaskData == SourceZXDiff->PreviewMask)
	{
		// Check whether the unchanged canvas result still differs from the saved ZX files.
		bIPMDirty |= ZXColorView->InkData != SourceZXDiff->Ink.SavedData || ZXColorView->AttributeData != SourceZXDiff->Attribute.SavedData || ZXColorView->MaskData != SourceZXDiff->Mask.SavedData;
		// Check whether the unchanged ZX result is currently hidden by the source view.
		if (OptionsFlags[0] & FCanvasOptionsFlags::Source)
		{
			OptionsFlags[0] = FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask;
		}
		SourceZXDiff.reset();
		RebuildCanvasFromAseprite(SelectedSpritesFrame);
		bRefreshCanvas = false;
		bSourceZXPreviewActive = false;
		return;
	}

	// Create one action that is also its own Undo and Redo boundary.
	auto Action = std::make_shared<FSourceZXApplyAction>();
	Action->InkData = SourceZXDiff->PreviewInk;
	Action->AttributeData = SourceZXDiff->PreviewAttribute;
	Action->MaskData = SourceZXDiff->PreviewMask;
	Action->Swap = [this, Frame = SelectedSpritesFrame, CanvasWidth = Width, CanvasHeight = Height, Generation = ZXDataGeneration](FSourceZXApplyAction& Param) -> void
	{
		// Check that this snapshot still belongs to the current frame and loaded ZX data.
		if (SelectedSpritesFrame != Frame || Width != CanvasWidth || Height != CanvasHeight || ZXDataGeneration != Generation || bFroceRebuiltSpriteFrame)
		{
			LOG_WARNING("[ApplySourceZXDiff] Undo snapshot no longer matches the loaded canvas.");
			return;
		}
		// Exchange the complete ZX result with the state stored for the next Undo or Redo.
		ZXColorView->InkData.swap(Param.InkData);
		ZXColorView->AttributeData.swap(Param.AttributeData);
		ZXColorView->MaskData.swap(Param.MaskData);
		std::swap(bNeedConvertZXToCanvas, Param.bNeedConvertZXToCanvas);
		// Check whether the changed ZX data needs to be shown instead of the source.
		if (OptionsFlags[0] & FCanvasOptionsFlags::Source)
		{
			OptionsFlags[0] = FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask;
		}
		// Mark restored data as unsaved even when Save was used between Apply and Undo.
		bIPMDirty = true;
		bRefreshCanvas = true;
	};
	// Check whether an earlier pencil stroke needs its own boundary closed first.
	if (UndoQueue.IsContinuous())
	{
		UndoQueue.EndContinuous();
	}
	UndoQueue.SetWithUndo(Action);
	// Close the comparison and display the applied working data immediately.
	SourceZXDiff.reset();
	RebuildCanvasFromAseprite(SelectedSpritesFrame);
	bRefreshCanvas = false;
	bSourceZXPreviewActive = false;
}

void SCanvas::Draw_PopupMenu_CreateSprite()
{
	// always center this window when appearing
	if (ImGui::IsWindowAppearing())
	{
		ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	}

	bool bUpdateSize = false;
	if (ImGui::BeginPopupModal(CreateSpriteName, NULL, ImGuiWindowFlags_AlwaysAutoResize))
	{
		std::vector<FSpriteNameOption> SpriteNameOptions;
		if (ImGui::IsWindowAppearing())
		{
			CreateSpriteSize = ZXColorView->RectangleMarqueeRect.GetSize();

			SpriteNames.clear();
			FEvent_Sprite RequestNames(FEventTag::RequestAllSpritesTag);
			SendEvent(RequestNames);
			SpriteNameOptions = GetSpriteNameOptions();
			auto LastSelected = std::find_if(SpriteNameOptions.begin(), SpriteNameOptions.end(),
				[](const FSpriteNameOption& Option) { return Option.Base == LastSelectedSpriteNameBase; });
			SelectedSpriteNameBase = LastSelected != SpriteNameOptions.end()
				? LastSelected->Base
				: (SpriteNameOptions.empty() ? std::string{} : SpriteNameOptions.front().Base);
			const std::string NextSpriteName = GetNextSpriteName(SpriteNameOptions, SelectedSpriteNameBase);
			snprintf(CreateSpriteNameBuffer, IM_ARRAYSIZE(CreateSpriteNameBuffer), "%s", NextSpriteName.c_str());
			sprintf(CreateSpriteWidthBuffer, "%i\n", int(CreateSpriteSize.x));
			sprintf(CreateSpriteHeightBuffer, "%i\n", int(CreateSpriteSize.y));

			bRoundingToMultipleEight = true;
			bRectangularSprite = false;

			const ImVec2 OriginalSpriteSize = ZXColorView->RectangleMarqueeRect.GetSize();
			Log2SpriteSize = { powf(2.0f, ceilf(log2f(OriginalSpriteSize.x))), powf(2.0f, ceilf(log2f(OriginalSpriteSize.y))) };

			bUpdateSize = true;
		}
		else
		{
			SpriteNameOptions = GetSpriteNameOptions();
		}

		const float TextWidth = ImGui::CalcTextSize("A").x;
		const float TextHeight = ImGui::GetTextLineHeightWithSpacing();

		const ImGuiInputTextFlags InputNumberTextFlags = ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_CallbackEdit;

		ImGui::Dummy(ImVec2(0.0f, TextHeight * 0.5f));
		ImGui::Text("Name : ");
		ImGui::SameLine(50.0f);
		if (SpriteNameOptions.size() > 1)
		{
			ImGui::SetNextItemWidth(TextWidth * 18.0f);
			const std::string PreviewBase = SelectedSpriteNameBase.empty() ? "Select name" : SelectedSpriteNameBase;
			if (ImGui::BeginCombo("##SpriteNameBase", PreviewBase.c_str()))
			{
				for (const FSpriteNameOption& Option : SpriteNameOptions)
				{
					const bool bSelected = Option.Base == SelectedSpriteNameBase;
					const std::string OptionLabel = std::format("{} ({})##{}", Option.Base, Option.Count, Option.Base);
					if (ImGui::Selectable(OptionLabel.c_str(), bSelected))
					{
						SelectedSpriteNameBase = Option.Base;
						LastSelectedSpriteNameBase = Option.Base;
						const std::string NextSpriteName = GetNextSpriteName(SpriteNameOptions, Option.Base);
						snprintf(CreateSpriteNameBuffer, IM_ARRAYSIZE(CreateSpriteNameBuffer), "%s", NextSpriteName.c_str());
					}
					if (bSelected)
					{
						ImGui::SetItemDefaultFocus();
					}
				}
				ImGui::EndCombo();
			}
			ImGui::SameLine();
		}
		ImGui::InputTextEx("##Name", NULL, CreateSpriteNameBuffer, IM_ARRAYSIZE(CreateSpriteNameBuffer), ImVec2(TextWidth * 20.0f, TextHeight), ImGuiInputTextFlags_None);
		ImGui::Dummy(ImVec2(0.0f, TextHeight * 0.5f));
		ImGui::SeparatorText("Size : ");

		if (ImGui::Checkbox("Multiple of 8", &bRoundingToMultipleEight))
		{
			if (!bRoundingToMultipleEight)
			{
				const ImVec2 OriginalSpriteSize = ZXColorView->RectangleMarqueeRect.GetSize();
				Log2SpriteSize = { powf(2.0f, ceilf(log2f(OriginalSpriteSize.x))), powf(2.0f, ceilf(log2f(OriginalSpriteSize.y))) };
				CreateSpriteSize = ZXColorView->RectangleMarqueeRect.GetSize();
			}
			bUpdateSize = true;
		}
		if (ImGui::Checkbox("Rectangular sprite", &bRectangularSprite))
		{
			if (!bRectangularSprite)
			{
				const ImVec2 OriginalSpriteSize = ZXColorView->RectangleMarqueeRect.GetSize();
				Log2SpriteSize = { powf(2.0f, ceilf(log2f(OriginalSpriteSize.x))), powf(2.0f, ceilf(log2f(OriginalSpriteSize.y))) };
				CreateSpriteSize = ZXColorView->RectangleMarqueeRect.GetSize();
			}

			bUpdateSize = true;
		}
		ImGui::Dummy(ImVec2(0.0f, TextHeight * 1.0f));

		ImGui::Text("Width :");
		ImGui::SameLine(50.0f);
		ImGui::InputTextEx("##Width", NULL, CreateSpriteWidthBuffer, IM_ARRAYSIZE(CreateSpriteWidthBuffer), ImVec2(TextWidth * 10.0f, TextHeight), InputNumberTextFlags, &TextEditNumberCallback, (void*)&CreateSpriteSize.x);
		ImGui::SameLine(150.0f);

		if (ImGui::SliderFloat("##FineTuningX", &CreateSpriteSize.x, 8.0f, Log2SpriteSize.x, "%.0f"))
		{
			if (bRectangularSprite)
			{
				CreateSpriteSize.y = CreateSpriteSize.x;
				Log2SpriteSize.y = Log2SpriteSize.x;
			}
			bUpdateSize = true;
		}

		ImGui::Text("Height :");
		ImGui::SameLine(50.0f);
		ImGui::InputTextEx("##Height", NULL, CreateSpriteHeightBuffer, IM_ARRAYSIZE(CreateSpriteHeightBuffer), ImVec2(TextWidth * 10.0f, TextHeight), InputNumberTextFlags, &TextEditNumberCallback, (void*)&CreateSpriteSize.y);
		ImGui::SameLine(150.0f);
		if (ImGui::SliderFloat("##FineTuningY", &CreateSpriteSize.y, bRoundingToMultipleEight ? 8.0f : 1.0f, Log2SpriteSize.y, "%.0f"))
		{
			if (bRectangularSprite)
			{
				CreateSpriteSize.x = CreateSpriteSize.y;
				Log2SpriteSize.x = Log2SpriteSize.y;
			}

			bUpdateSize = true;
		}

		if (bUpdateSize)
		{
			if (bRectangularSprite)
			{
				const float MinSize = ImMin(CreateSpriteSize.x, CreateSpriteSize.y);
				CreateSpriteSize = { MinSize, MinSize };
			}
			if (bRoundingToMultipleEight)
			{
				CreateSpriteSize.x = ceilf(CreateSpriteSize.x / 8.0f) * 8.0f;
				CreateSpriteSize.y = ceilf(CreateSpriteSize.y / 8.0f) * 8.0f;
			}
			sprintf(CreateSpriteWidthBuffer, "%i\n", int32_t(CreateSpriteSize.x));
			sprintf(CreateSpriteHeightBuffer, "%i\n", int32_t(CreateSpriteSize.y));
		}

		ImGui::Dummy(ImVec2(0.0f, TextHeight * 1.0f));

		if (ImGui::ButtonEx("OK", ImVec2(TextWidth * 11.0f, TextHeight * 1.5f)))
		{
			std::string SelectedBase;
			int32_t SelectedNumber = 0;
			if (SplitSpriteName(CreateSpriteNameBuffer, SelectedBase, SelectedNumber))
			{
				SelectedSpriteNameBase = SelectedBase;
				LastSelectedSpriteNameBase = SelectedBase;
			}
			ImRect SpriteRect(ZXColorView->RectangleMarqueeRect.Min, ZXColorView->RectangleMarqueeRect.Min + CreateSpriteSize);
			{	
				// clamp right-down
				SpriteRect.Min = ImClamp(SpriteRect.Min, ImVec2(0, 0), ZXColorView->Image.Size);
				SpriteRect.Max = ImClamp(SpriteRect.Max, ImVec2(0, 0), ZXColorView->Image.Size);

				// clamp left-up
				SpriteRect.Min = ImClamp(SpriteRect.Max - CreateSpriteSize, ImVec2(0, 0), ZXColorView->Image.Size);
			}

			FEvent_Sprite Event;
			Event.Tag = FEventTag::AddSpriteTag;
			Event.Width = Width;
			Event.Height = Height;
			Event.SpriteRect = SpriteRect;
			Event.SpriteName = CreateSpriteNameBuffer;
			Event.SourcePathFile = GetSpriteSourcePath();

			Event.IndexedData = ZXColorView->IndexedData;
			Event.InkData = ZXColorView->InkData;
			Event.AttributeData = ZXColorView->AttributeData;
			Event.MaskData = ZXColorView->MaskData;
			Event.AsepriteIndex = ImageFormat == EImageFormat::Aseprite ? SelectedSpritesFrame : ImageFrameIndex;
			if (ImageFormat == EImageFormat::Aseprite && AsepriteSprite)
			{
				// Request the active editor layer before creating the sprite.
				FEvent_RequestTimelineState RequestLayerState;
				RequestLayerState.Callback =
					[this, &Event](const FTimelineState& EditorState)
					{
						// Calculate the number of source layers available for the new sprite.
						const int32_t LayerCount = static_cast<int32_t>(AsepriteSprite->Layers.size());
						// Check that the active editor layer belongs to the loaded Aseprite source.
						if (EditorState.CurrentLayer < 0 || EditorState.CurrentLayer >= LayerCount)
						{
							return;
						}

						// Calculate the internal Aseprite layer index stored from bottom to top.
						Event.LayerIndex = LayerCount - EditorState.CurrentLayer - 1;
					};
				SendEvent(RequestLayerState);

				Event.InkLayer = AsepriteSprite->InkLayer;
				Event.AttributeLayer = AsepriteSprite->AttributeLayer;
				Event.MaskLayer = AsepriteSprite->MaskLayer;
			}
			SendEvent(Event);

			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(TextWidth * 11.0f, TextHeight * 1.5f)))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

void SCanvas::Input_HotKeys()
{
	if (ActiveCanvas.lock().get() != this)
	{
		return;
	}

	// Give pending selection actions priority over resetting the current tool.
	const bool bHasMarquee = bRectangleMarqueeActive || ZXColorView->bVisibilityRectangleMarquee;
	const bool bCancelAcrossEditor = FloatingPaste || bHasMarquee || IsEqualToolMode(EToolMode::Invert);
	const ImGuiInputFlags CancelRoute = bCancelAcrossEditor
		? ImGuiInputFlags_RouteGlobal | ImGuiInputFlags_RouteUnlessBgFocused
		: ImGuiInputFlags_RouteFocused;
	if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
		ImGui::Shortcut(ImGuiKey_Escape, CancelRoute))
	{
		if (FloatingPaste)
		{
			FinishFloatingPaste(true);
		}
		else if (bHasMarquee)
		{
			Reset_RectangleMarquee();
		}
		else
		{
			Imput_SetToolMode_None();
		}
		return;
	}

	// Route undo to the active canvas even while a floating fragment is open.
	if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z,
		ImGuiInputFlags_Repeat | ImGuiInputFlags_RouteGlobal | ImGuiInputFlags_RouteUnlessBgFocused))
	{
		Imput_Undo();
		return;
	}

	if (FloatingPaste)
	{
		if (ImGui::Shortcut(ImGuiKey_B, ImGuiInputFlags_RouteFocused))
		{
			Imput_SetToolMode_Pencil();
		}
		else if (IsIPMMode() && ImGui::Shortcut(ImGuiKey_V, ImGuiInputFlags_RouteFocused))
		{
			Imput_SetToolMode_Invert();
		}
		else if (IsIPMMode() && ImGui::Shortcut(ImGuiKey_E, ImGuiInputFlags_RouteFocused))
		{
			Imput_SetToolMode_Eraser();
		}

		// Place the fragment before editing it with Pencil or Invert, keeping its rectangle selected.
		if (IsEqualToolMode(EToolMode::Pencil) || (IsIPMMode() && IsEqualToolMode(EToolMode::Invert)))
		{
			FinishFloatingPaste(true, true);
		}
		else if (ImGui::Shortcut(ImGuiKey_Enter, ImGuiInputFlags_RouteFocused))
		{
			FinishFloatingPaste(true);
		}
		else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A, ImGuiInputFlags_RouteFocused))
		{
			Imput_SelectAll();
		}
		else if (ImGui::Shortcut(ImGuiKey_G, ImGuiInputFlags_RouteFocused))
		{
			Imput_SetToolMode_PaintBucket();
		}
		else if (ImGui::Shortcut(ImGuiKey_M, ImGuiInputFlags_RouteFocused))
		{
			Imput_SetToolMode_RectangleMarquee();
		}
		else if (ImGui::Shortcut(ImGuiKey_Delete, ImGuiInputFlags_RouteFocused))
		{
			// Remove only the uncommitted fragment and restore the canvas underneath.
			FinishFloatingPaste(false);
		}

		if (FloatingPaste)
		{
			return;
		}
	}
	else
	{
		Shortcut::Handler(Hotkeys);
	}

	// Restore Pencil after a temporary eyedropper, even when the pointer leaves the canvas.
	if (IsEqualToolMode(EToolMode::Eyedropper) && IsEqualToolMode(EToolMode::Pencil, 1) && !ImGui::GetIO().KeyAlt)
	{
		Imput_SetToolMode_Pencil();
	}

	ImGuiContext& Context = *ImGui::GetCurrentContext();
	ImGuiWindow* Window = Context.HoveredWindow;
	if (!Window || Window->Collapsed || Window->ID != CanvasID)
	{
		return;
	}

	// Only Pencil switches to the temporary eyedropper.
	if (IsEqualToolMode(EToolMode::Pencil) && ImGui::IsKeyPressed(ImGuiMod_Alt))
	{
		SetToolMode(EToolMode::Eyedropper, false);
	}
}

void SCanvas::Input_Mouse()
{
	bDragging = false;

	ImGuiContext& Context = *ImGui::GetCurrentContext();
	const float MouseWheel = ImGui::TestKeyOwner(ImGuiKey_MouseWheelY, ImGuiKeyOwner_NoOwner) ? Context.IO.MouseWheel : 0.0f;

	const bool bResizeEraser = Context.IO.KeyCtrl && IsActiveCanvas() && IsIPMMode() && IsEqualToolMode(EToolMode::Eraser);
	ImGuiWindow* Window = !bResizeEraser && Context.WheelingWindow ? Context.WheelingWindow : Context.HoveredWindow;
	if (!Window || Window->Collapsed || Window->ID != CanvasID)
	{
		return;
	}

	//// hard reset any popup menu
	//ImGui::CloseCurrentPopup();

	{
		ZXColorView->CursorPosition = UI::GetMouse(ZXColorView);
		FEvent_StatusBar Event;
		Event.Tag = FEventTag::MousePositionTag;
		Event.MousePosition = ZXColorView->CursorPosition;
		SendEvent(Event);
	}

	if (MouseWheel != 0.0f && !Context.IO.FontAllowUserScaling)
	{
		// Resize the eraser with Ctrl and keep plain wheel input for zoom.
		if (bResizeEraser && ZXColorView->VisibleImageRect.Contains(ZXColorView->CursorPosition))
		{
			const int32_t Steps = static_cast<int32_t>(MouseWheel > 0.0f ? ceilf(MouseWheel) : floorf(MouseWheel));
			EraserSize = ImClamp(EraserSize + Steps, 1, MaxEraserSize);
			return;
		}

		UI::Set_ZXViewScale(ZXColorView, MouseWheel);

		FEvent_Canvas Event;
		Event.Tag = FEventTag::CanvasViewScaleTag;
		Event.CanvasName = GetWindowWName();
		Event.CanvasWidth = Width;
		Event.CanvasHeight = Height;
		Event.MouseWheel = MouseWheel;
		SendEvent(Event);
	}
	else if (!bDragging && Context.IO.MouseDown[ImGuiMouseButton_Middle])
	{
		bDragging = true;
	}
	else if (Context.IO.MouseReleased[ImGuiMouseButton_Middle])
	{
		bDragging = false;
	}
	// dragging
	if (bDragging)
	{
		const ImVec2 Delta = ImGui::GetIO().MouseDelta;
		if (Delta.x != 0 || Delta.y != 0)
		{
			UI::Add_ZXViewDeltaPosition(ZXColorView, Delta);

			FEvent_Canvas Event;
			Event.Tag = FEventTag::CanvasViewPositionTag;
			Event.CanvasName = GetWindowWName();
			Event.CanvasWidth = Width;
			Event.CanvasHeight = Height;
			Event.ImagePosition = Delta;
			SendEvent(Event);
		}
	}
}

void SCanvas::Imput_SetToolMode_Invert()
{
	// Match the toolbar availability of Invert.
	if (IsIPMMode())
	{
		SetToolMode(EToolMode::Invert, true);
	}
}

void SCanvas::SetToolMode(EToolMode::Type NewToolMode, bool bForce /*= true*/, bool bEvent /*= false*/)
{
	const EToolMode::Type PreviousToolMode = ToolMode[0];
	// Close the current mask stroke when another tool takes over.
	if (PreviousToolMode == EToolMode::Eraser && NewToolMode != EToolMode::Eraser)
	{
		ResetEraserStroke();
	}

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

	if (PreviousToolMode == EToolMode::Invert && ToolMode[0] != EToolMode::Invert)
	{
		ResetInvertStroke();
	}

	// End an active drag when switching away from the rectangle tool.
	if (PreviousToolMode == EToolMode::RectangleMarquee && ToolMode[0] != EToolMode::RectangleMarquee)
	{
		bRectangleMarqueeActive = false;
		bMovingRectangleMarquee = false;
	}

	if (PreviousToolMode != ToolMode[0] && ToolMode[0] == EToolMode::None)
	{
		Reset_RectangleMarquee();
	}

	if (!bEvent)
	{
		FEvent_Canvas Event;
		Event.Tag = FEventTag::ChangeToolModeTag;
		Event.CanvasName = GetWindowWName();
		Event.ChangeToolMode.ToolMode = NewToolMode;
		SendEvent(Event);
	}
}

void SCanvas::ApplyToolMode()
{
	ImGuiContext& Context = *ImGui::GetCurrentContext();
	if (ToolMode[0] == EToolMode::Invert &&
		(!Context.IO.MouseDown[ImGuiMouseButton_Left] || !IsIPMMode() || bFroceRebuiltSpriteFrame))
	{
		ResetInvertStroke();
	}

	ImGuiWindow* Window = Context.WheelingWindow ? Context.WheelingWindow : Context.HoveredWindow;
	if (!Window || Window->Collapsed || Window->ID != CanvasID)
	{
		bInvertStrokeInsideCanvas = false;
		// Continue an active selection drag until release, even beyond the canvas edge.
		if (bRectangleMarqueeActive && IsEqualToolMode(EToolMode::RectangleMarquee) && IsActiveCanvas())
		{
			Handler_RectangleMarquee(false);
		}
		return;
	}

	bMouseInsideMarquee = ZXColorView->RectangleMarqueeRect.Contains(UI::ConverZXViewPositionToPixel(*ZXColorView, ImGui::GetMousePos()));

	switch (ToolMode[0])
	{
	case EToolMode::None:
		ZXColorView->bCursorEnable = false;
		break;
	case EToolMode::RectangleMarquee:
		ZXColorView->bCursorEnable = false;
		Handler_RectangleMarquee(true);
		break;
	case EToolMode::Pencil:
		UpdateCursorColor();
		ZXColorView->bCursorEnable = true;
		Handler_Pencil();
		break;
	case EToolMode::Eraser:
		ZXColorView->bCursorEnable = false;
		Handler_Eraser();
		break;
	case EToolMode::Eyedropper:
		ZXColorView->bCursorEnable = false;
		Handler_Eyedropper();
		break;
	case EToolMode::PaintBucket:
		ZXColorView->bCursorEnable = false;
		Handler_PaintBucket();
		break;
	case EToolMode::Invert:
		ZXColorView->bCursorEnable = false;
		Handler_Invert();
		break;
	}
}

void SCanvas::Imput_SelectAll()
{
	// Commit any floating fragment before creating a selection on the working canvas.
	if (FloatingPaste)
	{
		FinishFloatingPaste(true);
	}

	// Switch to the selection tool and synchronize the toolbar.
	if (ToolMode[0] != EToolMode::RectangleMarquee)
	{
		Imput_SetToolMode_RectangleMarquee();
	}

	ZXColorView->bVisibilityRectangleMarquee = true;
	// Select All is complete immediately and does not start a mouse drag.
	bRectangleMarqueeActive = false;
	bMovingRectangleMarquee = false;

	ImVec2 p1 = ImVec2();
	ImVec2 p2 = ImVec2(ZXColorView->Image.Size.x, ZXColorView->Image.Size.y);

	// normalize the rectangle (Min is always to the left/above, Max is to the right/below)
	ZXColorView->RectangleMarqueeRect.Min = ImVec2(ImMin(p1.x, p2.x), ImMin(p1.y, p2.y));
	ZXColorView->RectangleMarqueeRect.Max = ImVec2(ImMax(p1.x, p2.x), ImMax(p1.y, p2.y));

	// last pixel inclusion compensation
	ZXColorView->RectangleMarqueeRect.Max.x += 1.0f;
	ZXColorView->RectangleMarqueeRect.Max.y += 1.0f;

	ZXColorView->RectangleMarqueeRect.Min = ImClamp(ZXColorView->RectangleMarqueeRect.Min, ImVec2(0, 0), ZXColorView->Image.Size);
	ZXColorView->RectangleMarqueeRect.Max = ImClamp(ZXColorView->RectangleMarqueeRect.Max, ImVec2(0, 0), ZXColorView->Image.Size);
}

void SCanvas::CopySelectionToClipboard(bool bCut)
{
	// Check for a visible selection on the current editable canvas.
	if (!ZXColorView->bVisibilityRectangleMarquee || FrameMode != EFrameMode::None ||
		Width <= 0 || Height <= 0)
	{
		return;
	}

	// Clip the selected pixels to the storage bounds of the active representation.
	const bool bSource = OptionsFlags[0] & FCanvasOptionsFlags::Source;
	const int32_t RowBytes = Width >> 3;
	const int32_t CanvasWidth = bSource ? Width : Width & ~7;
	const int32_t CanvasHeight = bSource ? Height : Height & ~7;
	const ImRect& Selection = ZXColorView->RectangleMarqueeRect;
	const int32_t Left = ImClamp(static_cast<int32_t>(floorf(Selection.Min.x)), 0, CanvasWidth);
	const int32_t Top = ImClamp(static_cast<int32_t>(floorf(Selection.Min.y)), 0, CanvasHeight);
	const int32_t Right = ImClamp(static_cast<int32_t>(ceilf(Selection.Max.x)), 0, CanvasWidth);
	const int32_t Bottom = ImClamp(static_cast<int32_t>(ceilf(Selection.Max.y)), 0, CanvasHeight);
	if (Left >= Right || Top >= Bottom)
	{
		return;
	}

	FRGBAImage Image(Right - Left, Bottom - Top);
	Image.Data.resize(static_cast<size_t>(Image.Width) * Image.Height * 4);
	std::vector<FClipboardZXPixel> NativePixels;
	const uint32_t CopiedPlanes = bSource ? 0u : OptionsFlags[0] &
		(FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask);
	const bool bCopyMask = (CopiedPlanes & FCanvasOptionsFlags::Mask) != 0;
	if (bSource)
	{
		const size_t PixelCount = static_cast<size_t>(Width) * Height;
		if (ZXColorView->IndexedData.size() != PixelCount)
		{
			return;
		}

		// Copy the actual source colors when the clean Aseprite frame is visible.
		const uint8_t* Pixels = nullptr;
		if (!bSourceDirty && AsepriteSprite && AsepriteSprite->IsValid() &&
			SelectedSpritesFrame >= 0 && SelectedSpritesFrame < static_cast<int32_t>(AsepriteSprite->Frames.size()))
		{
			const auto& Frame = AsepriteSprite->Frames[SelectedSpritesFrame];
			if (Frame.size() == PixelCount * 4)
			{
				Pixels = Frame.data();
			}
		}

		std::vector<uint32_t> RGBA;
		if (!Pixels)
		{
			UI::ZXIndexColorToRGBA(RGBA, ZXColorView->IndexedData, Width, Height);
			Pixels = reinterpret_cast<const uint8_t*>(RGBA.data());
		}
		for (int32_t Y = 0; Y < Image.Height; ++Y)
		{
			const size_t SourceOffset = (static_cast<size_t>(Top + Y) * Width + Left) * 4;
			const size_t TargetOffset = static_cast<size_t>(Y) * Image.Width * 4;
			memcpy(Image.Data.data() + TargetOffset, Pixels + SourceOffset, static_cast<size_t>(Image.Width) * 4);
		}
	}
	else
	{
		// Check the planes required to encode the ZX image.
		const size_t PixelSize = static_cast<size_t>(RowBytes) * CanvasHeight;
		const size_t AttributeSize = static_cast<size_t>(RowBytes) * (CanvasHeight >> 3);
		if (ZXColorView->InkData.size() < PixelSize || ZXColorView->AttributeData.size() < AttributeSize ||
			(bCopyMask && ZXColorView->MaskData.size() < PixelSize))
		{
			return;
		}

		// Record the selected ZX planes and render a separate bitmap for other applications.
		NativePixels.resize(Image.Data.size() / 4);
		for (int32_t Y = Top; Y < Bottom; ++Y)
		{
			for (int32_t X = Left; X < Right; ++X)
			{
				const size_t ByteOffset = static_cast<size_t>(Y) * RowBytes + (X >> 3);
				const uint8_t Bit = static_cast<uint8_t>(1 << (7 - (X & 7)));
				const uint8_t Attribute = ZXColorView->AttributeData[static_cast<size_t>(Y >> 3) * RowBytes + (X >> 3)];
				const uint8_t Bright = (Attribute & 0x40) >> 3;
				const bool bInkPixel = (ZXColorView->InkData[ByteOffset] & Bit) != 0;
				const bool bVisiblePixel = !bCopyMask || (ZXColorView->MaskData[ByteOffset] & Bit) != 0;
				const uint8_t ColorBits = bInkPixel ? Attribute : (Attribute >> 3);
				const uint32_t Color = UI::ZXSpectrumColorRGBA[(ColorBits & 7) | Bright];
				const size_t TargetOffset = (static_cast<size_t>(Y - Top) * Image.Width + (X - Left)) * 4;
				Image.Data[TargetOffset + 0] = static_cast<uint8_t>(COLOR_R(Color));
				Image.Data[TargetOffset + 1] = static_cast<uint8_t>(COLOR_G(Color));
				Image.Data[TargetOffset + 2] = static_cast<uint8_t>(COLOR_B(Color));
				Image.Data[TargetOffset + 3] = bVisiblePixel ? 255 : 0;
				FClipboardZXPixel& NativePixel = NativePixels[TargetOffset / 4];
				NativePixel.Ink = (CopiedPlanes & FCanvasOptionsFlags::Ink) && bInkPixel;
				NativePixel.Attribute = (CopiedPlanes & FCanvasOptionsFlags::Attribute) ? Attribute : 0;
				NativePixel.Mask = bCopyMask && bVisiblePixel;
			}
		}
	}

	// Publish the block before changing any canvas data.
	const HWND Owner = static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
	if (!Window::SetClipboardImage(Owner, Image, { POINT{ Left, Top }, CopiedPlanes }, NativePixels) || !bCut)
	{
		return;
	}

	// Clear the selected pixels without changing the attribute bytes shared with their neighbors.
	const ImRect Rect(static_cast<float>(Left), static_cast<float>(Top), static_cast<float>(Right), static_cast<float>(Bottom));
	if (!bSource)
	{
		// Attribute-only blocks leave cell attributes in place until their native cut is supported.
		if ((CopiedPlanes & (FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Mask)) == 0)
		{
			return;
		}
		auto Action = std::make_shared<FSourceZXApplyAction>();
		Action->InkData = ZXColorView->InkData;
		Action->MaskData = ZXColorView->MaskData;
		Action->AttributeData = ZXColorView->AttributeData;
		UI::FillRegion(Rect, Width, Height,
			(CopiedPlanes & FCanvasOptionsFlags::Ink) ? Action->InkData.data() : nullptr,
			nullptr, bCopyMask ? Action->MaskData.data() : nullptr,
			EZXColor::False, EZXColor::False, EZXColor::Black, EZXColor::Black, EZXColor::False, EZXColor::False);
		CommitZXCanvasEdit(Action);
		return;
	}

	// Record the cleared source as one reversible edit.
	auto Action = std::make_shared<FSourceCanvasEditAction>();
	Action->IndexedData = ZXColorView->IndexedData;
	UI::FillRegion(Rect, Action->IndexedData, Width, Height, EZXColor::Transparent);
	CommitSourceCanvasEdit(Action);
}

void SCanvas::CommitSourceCanvasEdit(const std::shared_ptr<FSourceCanvasEditAction>& Action)
{
	Action->Swap = [this, Frame = SelectedSpritesFrame, Generation = ZXDataGeneration,
		SourceWidth = Width, SourceHeight = Height](std::vector<uint8_t>& IndexedData)
	{
		if (SelectedSpritesFrame != Frame || ZXDataGeneration != Generation ||
			Width != SourceWidth || Height != SourceHeight || bFroceRebuiltSpriteFrame)
		{
			return;
		}
		ZXColorView->IndexedData.swap(IndexedData);
		bNeedConvertCanvasToZX = true;
		bSourceDirty = true;
		bRefreshCanvas = true;
	};
	if (UndoQueue.IsContinuous())
	{
		UndoQueue.EndContinuous();
	}
	UndoQueue.SetWithUndo(Action);
}

void SCanvas::Imput_Paste()
{
	// Check the active representation and the available canvas storage.
	const bool bSource = (OptionsFlags[0] & FCanvasOptionsFlags::Source) != 0;
	if (FrameMode != EFrameMode::None || Width <= 0 || Height <= 0)
	{
		return;
	}
	if (bSource)
	{
		if (ZXColorView->IndexedData.size() != static_cast<size_t>(Width) * Height)
		{
			return;
		}
	}
	else
	{
		const size_t PixelSize = static_cast<size_t>(Width >> 3) * Height;
		const size_t AttributeSize = static_cast<size_t>(Width >> 3) * (Height >> 3);
		if (AttributeSize == 0 || ZXColorView->InkData.size() != PixelSize ||
			ZXColorView->MaskData.size() != PixelSize || ZXColorView->AttributeData.size() != AttributeSize)
		{
			return;
		}
	}

	// Read a bitmap for Source and prefer the original planes for ZX.
	FRGBAImage ClipboardImage;
	FClipboardImagePlacement ClipboardPlacement;
	std::vector<FClipboardZXPixel> NativePixels;
	if (!Window::ClipboardData(ClipboardImage, &ClipboardPlacement, bSource ? nullptr : &NativePixels) ||
		ClipboardImage.Width <= 0 || ClipboardImage.Height <= 0 ||
		ClipboardImage.Data.size() / 4 != static_cast<size_t>(ClipboardImage.Width) * ClipboardImage.Height)
	{
		return;
	}

	// Keep the incoming pixels separate until the user confirms the placement.
	auto Paste = std::make_shared<FFloatingPaste>();
	constexpr uint32_t AllZXPlanes = FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask;
	const uint32_t CopiedPlanes = ClipboardPlacement.ZXPlanes & AllZXPlanes;
	Paste->ZXPlanes = CopiedPlanes ? CopiedPlanes : AllZXPlanes;
	Paste->bSource = bSource;
	Paste->Width = ClipboardImage.Width;
	Paste->Height = ClipboardImage.Height;
	Paste->CanvasWidth = Width;
	Paste->CanvasHeight = Height;
	Paste->Frame = SelectedSpritesFrame;
	Paste->Generation = ZXDataGeneration;
	Paste->SourceOrigin = ClipboardPlacement.Origin;
	if (!bSource && CopiedPlanes)
	{
		Paste->NativePixels = std::move(NativePixels);
	}
	if (Paste->NativePixels.empty())
	{
		UI::QuantizeToZX(ClipboardImage.Data.data(), Paste->Width, Paste->Height, 4, Paste->IndexedData, 0);
	}

	// Use the original position when it is visible and the entire fragment fits on the canvas.
	const ImVec2 FragmentSize(static_cast<float>(Paste->Width), static_cast<float>(Paste->Height));
	const ImVec2 EditableSize = Paste->GetEditableSize();
	const POINT& ClipboardOrigin = ClipboardPlacement.Origin;
	const ImVec2 OriginalPosition(static_cast<float>(ClipboardOrigin.x), static_cast<float>(ClipboardOrigin.y));
	ImRect VisibleArea = ZXColorView->VisibleImageRect;
	VisibleArea.ClipWith(ImRect(ImVec2(), EditableSize));
	const bool bVisibleArea = VisibleArea.GetWidth() > 0.0f && VisibleArea.GetHeight() > 0.0f;
	const bool bOriginalPositionFits = bVisibleArea && VisibleArea.Contains(OriginalPosition) &&
		ClipboardOrigin.x >= 0 && ClipboardOrigin.y >= 0 &&
		OriginalPosition.x + FragmentSize.x <= EditableSize.x && OriginalPosition.y + FragmentSize.y <= EditableSize.y;
	const ImVec2 VisibleCenter = bVisibleArea ? VisibleArea.GetCenter() : EditableSize * 0.5f;
	const ImVec2 CenteredPosition = ImFloor(VisibleCenter - FragmentSize * 0.5f);
	Paste->Position = Paste->ClampPosition(bOriginalPositionFits ? OriginalPosition : CenteredPosition);
	bPlay = false;
	if (!IsEqualToolMode(EToolMode::RectangleMarquee))
	{
		Imput_SetToolMode_RectangleMarquee();
	}
	Reset_RectangleMarquee();
	bSourceZXPreviewActive = false;
	FloatingPaste = std::move(Paste);
}

void SCanvas::HandleFloatingPaste()
{
	auto& Paste = *FloatingPaste;
	ZXColorView->bCursorEnable = false;
	// Edit the floating mask without committing the paste or starting a move.
	if (IsEqualToolMode(EToolMode::Eraser) && IsIPMMode() && !Paste.bDragging)
	{
		Handler_Eraser();
		return;
	}
	const ImVec2 Mouse = UI::GetMouse(ZXColorView);
	const ImGuiWindow* HoveredWindow = ImGui::GetCurrentContext()->HoveredWindow;
	const ImRect Rect = Paste.GetRect();

	// Check the rectangle and its visible outline with a small screen-space hit margin.
	const ImVec2 Margin = ImVec2(3.0f, 3.0f) / ZXColorView->Scale;
	const bool bCanvasHovered = HoveredWindow && HoveredWindow->ID == CanvasID;
	const bool bOverPaste = bCanvasHovered && ImRect(Rect.Min - Margin, Rect.Max + Margin).Contains(Mouse);

	// With Paint Bucket selected, click inside the fragment to edit it in place.
	if (IsEqualToolMode(EToolMode::PaintBucket) && !Paste.bDragging)
	{
		if (bCanvasHovered && Rect.Contains(Mouse) &&
			(ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
		{
			UpdateFloatingPastePreview();
			Handler_PaintBucket();
		}
		return;
	}

	if (bOverPaste || Paste.bDragging)
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}

	// Calculate drag positions from the original grab offset in canvas pixels.
	if (Paste.bDragging)
	{
		if (ImGui::IsMousePosValid())
		{
			const UI::FZXViewOptions* Grid = ImGui::GetIO().KeyAlt ? &ZXColorView->Options : nullptr;
			const ImVec2 Position = Paste.ClampDraggedPosition(ImFloor(Mouse) - Paste.DragOffset, Grid);
			if (Position != Paste.Position)
			{
				Paste.Position = Position;
				Paste.ResetPreview();
			}
		}
		Paste.bDragging = ImGui::IsMouseDown(ImGuiMouseButton_Left);
	}
	else if (bCanvasHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		if (bOverPaste)
		{
			Paste.DragOffset = ImFloor(Mouse) - Paste.Position;
			Paste.bDragging = true;
		}
		else
		{
			FinishFloatingPaste(true);
		}
	}
}

void SCanvas::UpdateFloatingPastePreview()
{
	auto& Paste = *FloatingPaste;
	const int32_t Left = static_cast<int32_t>(Paste.Position.x);
	const int32_t Top = static_cast<int32_t>(Paste.Position.y);
	const int32_t RowBytes = Width >> 3;
	const int32_t CellRows = Height >> 3;
	ZXColorView->RectangleMarqueeRect = Paste.GetClippedRect();
	ZXColorView->bVisibilityRectangleMarquee = true;

	if (Paste.bSource)
	{
		// Blend the fragment over the indexed Source pixels without modifying the working canvas.
		if (!Paste.SourcePreview)
		{
			auto Preview = std::make_shared<FSourceCanvasEditAction>();
			Preview->IndexedData = ZXColorView->IndexedData;
			const ImRect& Rect = ZXColorView->RectangleMarqueeRect;
			const int32_t MinX = static_cast<int32_t>(Rect.Min.x);
			const int32_t MinY = static_cast<int32_t>(Rect.Min.y);
			const int32_t MaxX = static_cast<int32_t>(Rect.Max.x);
			const int32_t MaxY = static_cast<int32_t>(Rect.Max.y);
			for (int32_t Y = MinY; Y < MaxY; ++Y)
			{
				const size_t SourceRow = static_cast<size_t>(Y - Top) * Paste.Width;
				const size_t TargetRow = static_cast<size_t>(Y) * Width;
				for (int32_t X = MinX; X < MaxX; ++X)
				{
					const uint8_t Color = Paste.IndexedData[SourceRow + (X - Left)];
					if (Color != EZXColor::Transparent)
					{
						Preview->IndexedData[TargetRow + X] = Color;
					}
				}
			}
			// Replay fills at the fragment's current position before displaying it.
			for (const FPaintBucketFill& Fill : Paste.Fills)
			{
				ApplyPaintBucketFill(Fill, Paste.Position, Rect, Preview.get(), nullptr);
			}
			UI::ZXIndexColorToImage(ZXColorView->Image, Preview->IndexedData, Width, Height);
			Paste.SourcePreview = std::move(Preview);
		}
		return;
	}

	// Rebuild the preview from the original fragment and working canvas at each new position.
	const bool bNewPreview = !Paste.Preview;
	if (!Paste.Preview)
	{
		auto Preview = std::make_shared<FSourceZXApplyAction>();
		Preview->InkData = ZXColorView->InkData;
		Preview->AttributeData = ZXColorView->AttributeData;
		Preview->MaskData = ZXColorView->MaskData;

		if (!Paste.NativePixels.empty())
		{
			ApplyNativeZXClipboardBlock(Paste, ZXColorView->RectangleMarqueeRect, *Preview);
		}
		else
		{
			// Calculate the clipped rectangle and the complete 8x8 cells it touches.
			const int32_t MinX = ImMax(Left, 0);
			const int32_t MinY = ImMax(Top, 0);
			const int32_t MaxX = ImMin(Left + Paste.Width, RowBytes * 8);
			const int32_t MaxY = ImMin(Top + Paste.Height, CellRows * 8);
			const int32_t CellLeft = MinX & ~7;
			const int32_t CellTop = MinY & ~7;
			const int32_t AlignedWidth = ((MaxX + 7) & ~7) - CellLeft;
			const int32_t AlignedHeight = ((MaxY + 7) & ~7) - CellTop;
			std::vector<uint8_t> AlignedData(static_cast<size_t>(AlignedWidth) * AlignedHeight, EZXColor::Transparent);
			for (int32_t Y = MinY; Y < MaxY; ++Y)
			{
				const size_t SourceOffset = static_cast<size_t>(Y - Top) * Paste.Width + (MinX - Left);
				const size_t TargetOffset = static_cast<size_t>(Y - CellTop) * AlignedWidth + (MinX - CellLeft);
				std::copy_n(Paste.IndexedData.data() + SourceOffset, MaxX - MinX, AlignedData.data() + TargetOffset);
			}

			// Calculate destination attributes from the visible fragment colors on the 8x8 grid.
			std::vector<uint8_t> ConvertedInk, ConvertedAttributes, ConvertedMask;
			UI::ZXIndexColorToZXAttributeColor(AlignedData, AlignedWidth, AlignedHeight,
				ConvertedInk, ConvertedAttributes, ConvertedMask, ConversationSettings, true);
			const int32_t AlignedRowBytes = AlignedWidth >> 3;
			const auto ColorDistance = [](uint32_t A, uint32_t B)
			{
				return FMath::Square(static_cast<int32_t>(COLOR_R(A)) - static_cast<int32_t>(COLOR_R(B))) +
					FMath::Square(static_cast<int32_t>(COLOR_G(A)) - static_cast<int32_t>(COLOR_G(B))) +
					FMath::Square(static_cast<int32_t>(COLOR_B(A)) - static_cast<int32_t>(COLOR_B(B)));
			};

			for (int32_t CellY = 0; CellY < AlignedHeight; CellY += 8)
			{
				for (int32_t ByteX = 0; ByteX < AlignedRowBytes; ++ByteX)
				{
					const int32_t CanvasByteX = (CellLeft >> 3) + ByteX;
					const int32_t AttributeOffset = ((CellTop + CellY) >> 3) * RowBytes + CanvasByteX;
					// Skip cells where the fragment covers no pixels.
					uint8_t CellCoverage = 0;
					for (int32_t Row = 0; Row < 8; ++Row)
					{
						CellCoverage |= ConvertedMask[(CellY + Row) * AlignedRowBytes + ByteX];
					}
					if (CellCoverage == 0)
					{
						continue;
					}

					// Use a pasted attribute only when the copied block includes that plane.
					uint8_t& Attribute = Preview->AttributeData[AttributeOffset];
					if (Paste.ZXPlanes & FCanvasOptionsFlags::Attribute)
					{
						Attribute = ConvertedAttributes[(CellY >> 3) * AlignedRowBytes + ByteX];
					}
					const uint8_t Bright = (Attribute & 0x40) >> 3;
					const uint32_t InkColor = UI::ZXSpectrumColorRGBA[(Attribute & 7) | Bright];
					const uint32_t PaperColor = UI::ZXSpectrumColorRGBA[((Attribute >> 3) & 7) | Bright];
					for (int32_t Row = 0; Row < 8; ++Row)
					{
						const int32_t Y = CellY + Row;
						const int32_t PixelOffset = (CellTop + Y) * RowBytes + CanvasByteX;
						const uint8_t Coverage = ConvertedMask[Y * AlignedRowBytes + ByteX];
						uint8_t Ink = 0;
						for (int32_t Bit = 0; Bit < 8; ++Bit)
						{
							const uint32_t Color = UI::ZXSpectrumColorRGBA[AlignedData[Y * AlignedWidth + ByteX * 8 + Bit]];
							Ink = static_cast<uint8_t>((Ink << 1) | (ColorDistance(Color, InkColor) < ColorDistance(Color, PaperColor)));
						}
						if (Paste.ZXPlanes & FCanvasOptionsFlags::Ink)
						{
							Preview->InkData[PixelOffset] = (Preview->InkData[PixelOffset] & ~Coverage) | (Ink & Coverage);
						}
						if (Paste.ZXPlanes & FCanvasOptionsFlags::Mask)
						{
							Preview->MaskData[PixelOffset] |= Coverage;
						}
					}
				}
			}
		}
		// Replay edits after compositing the moved fragment with the ZX planes.
		for (const FPaintBucketFill& Fill : Paste.Fills)
		{
			ApplyPaintBucketFill(Fill, Paste.Position, ZXColorView->RectangleMarqueeRect, nullptr, Preview.get());
		}
		Paste.Preview = std::move(Preview);
	}

	// Draw the candidate without changing the editable ZX arrays.
	if (bNewPreview)
	{
		DrawZXCanvasImage(Paste.Preview->InkData, Paste.Preview->AttributeData, Paste.Preview->MaskData);
	}
}

void SCanvas::FinishFloatingPaste(bool bApply, bool bKeepMarquee)
{
	ResetEraserStroke();
	// Commit the preview as a single reversible edit.
	if (bApply)
	{
		UpdateFloatingPastePreview();
		if (FloatingPaste->bSource)
		{
			CommitSourceCanvasEdit(FloatingPaste->SourcePreview);
		}
		else
		{
			CommitZXCanvasEdit(FloatingPaste->Preview);
		}
	}

	// Restore the working canvas and remove the rectangle when requested.
	FloatingPaste.reset();
	if (!bKeepMarquee)
	{
		Reset_RectangleMarquee();
	}
	RebuildCanvasFromAseprite(SelectedSpritesFrame);
}

void SCanvas::CommitZXCanvasEdit(const std::shared_ptr<FSourceZXApplyAction>& Action)
{
	Action->Swap = [this, Frame = SelectedSpritesFrame, Generation = ZXDataGeneration,
		CanvasWidth = Width, CanvasHeight = Height](FSourceZXApplyAction& Param)
	{
		// Check that the undo snapshot belongs to the current ZX frame and dimensions.
		if (SelectedSpritesFrame != Frame || ZXDataGeneration != Generation ||
			Width != CanvasWidth || Height != CanvasHeight || bFroceRebuiltSpriteFrame)
		{
			return;
		}
		ZXColorView->InkData.swap(Param.InkData);
		ZXColorView->AttributeData.swap(Param.AttributeData);
		ZXColorView->MaskData.swap(Param.MaskData);
		std::swap(bNeedConvertZXToCanvas, Param.bNeedConvertZXToCanvas);
		bIPMDirty = true;
		bRefreshCanvas = true;
	};
	if (UndoQueue.IsContinuous())
	{
		UndoQueue.EndContinuous();
	}
	UndoQueue.SetWithUndo(Action);
}

void SCanvas::Imput_Fill()
{
	// Wait for an in-progress selection to finish before filling the editable frame.
	if (bRectangleMarqueeActive ||
		FrameMode != EFrameMode::None || Width <= 0 || Height <= 0 ||
		ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
	{
		return;
	}

	// Use the selection when visible and otherwise fill the entire editable canvas.
	const bool bSource = !IsIPMMode();
	const int32_t FillWidth = bSource ? Width : (Width & ~7);
	const int32_t FillHeight = bSource ? Height : (Height & ~7);
	const ImRect FillRect = ZXColorView->bVisibilityRectangleMarquee
		? ZXColorView->RectangleMarqueeRect
		: ImRect(0.0f, 0.0f, float(FillWidth), float(FillHeight));

	// Clip the rectangle to the available pixels or to complete ZX attribute cells.
	const int32_t Left = ImClamp(static_cast<int32_t>(floorf(FillRect.Min.x)), 0, FillWidth);
	const int32_t Top = ImClamp(static_cast<int32_t>(floorf(FillRect.Min.y)), 0, FillHeight);
	const int32_t Right = ImClamp(static_cast<int32_t>(ceilf(FillRect.Max.x)), 0, FillWidth);
	const int32_t Bottom = ImClamp(static_cast<int32_t>(ceilf(FillRect.Max.y)), 0, FillHeight);
	if (Left >= Right || Top >= Bottom)
	{
		return;
	}

	// Fill source pixels with the primary color and record the result as one edit.
	if (bSource)
	{
		if (ZXColorView->IndexedData.size() != static_cast<size_t>(Width) * Height)
		{
			return;
		}
		auto Action = std::make_shared<FSourceCanvasEditAction>();
		Action->IndexedData = ZXColorView->IndexedData;
		UI::FillRegion(ImRect(float(Left), float(Top), float(Right), float(Bottom)),
			Action->IndexedData, Width, Height, ButtonColor[0]);
		CommitSourceCanvasEdit(Action);
		return;
	}

	// Check that the brush can access all three ZX planes.
	const size_t PixelSize = static_cast<size_t>(Width >> 3) * Height;
	const size_t AttributeSize = static_cast<size_t>(Width >> 3) * (Height >> 3);
	if (ZXColorView->InkData.size() != PixelSize || ZXColorView->MaskData.size() != PixelSize ||
		ZXColorView->AttributeData.size() != AttributeSize)
	{
		return;
	}

	// In attribute-only mode, apply the brush once per cell touched by the rectangle.
	FPixelToCanvas Brush = GetBrushOperation(0);
	const bool bAttributeOnly = Brush.Canvas == FCanvasOptionsFlags::Attribute;
	const int32_t Step = bAttributeOnly ? 8 : 1;
	const int32_t StartX = bAttributeOnly ? (Left & ~7) : Left;
	const int32_t StartY = bAttributeOnly ? (Top & ~7) : Top;
	for (int32_t Y = StartY; Y < Bottom; Y += Step)
	{
		for (int32_t X = StartX; X < Right; X += Step)
		{
			Brush.Position.emplace_back(float(X), float(Y));
		}
	}
	Brush.Color.resize(Brush.Position.size(), ButtonColor[0]);

	// Apply the brush to a copy so undo swaps the complete ZX edit in one step.
	auto Action = std::make_shared<FSourceZXApplyAction>();
	Action->InkData = ZXColorView->InkData;
	Action->AttributeData = ZXColorView->AttributeData;
	Action->MaskData = ZXColorView->MaskData;
	SwapZXPixels(Brush, Action->InkData, Action->AttributeData, Action->MaskData);
	CommitZXCanvasEdit(Action);
}

void SCanvas::Imput_Delete()
{
	if (!bRectangleMarqueeActive)
	{
		ImRect FullRect;

		if (ZXColorView->RectangleMarqueeRect.GetSize() != ImVec2())
		{
			FullRect = ZXColorView->RectangleMarqueeRect;
		}

		if (OptionsFlags[0] & FCanvasOptionsFlags::Source)
		{
			bSourceDirty = true;
			UI::FillRegion(FullRect, ZXColorView->IndexedData, Width, Height, EZXColor::Transparent);
			bNeedConvertCanvasToZX = true;
		}
		else
		{
			bIPMDirty = true;
			const uint8_t Flags = OptionsFlags[0] & ~FCanvasOptionsFlags::Source;

			// Clear the enabled mask bits so the deleted region becomes transparent.
			UI::FillRegion(FullRect,
				(int32_t)ZXColorView->Image.Width, (int32_t)ZXColorView->Image.Height,
				Flags & FCanvasOptionsFlags::Ink ? ZXColorView->InkData.data() : nullptr, 
				Flags & FCanvasOptionsFlags::Attribute ? ZXColorView->AttributeData.data() : nullptr,
				Flags & FCanvasOptionsFlags::Mask ? ZXColorView->MaskData.data() : nullptr,
				EZXColor::False,
				EZXColor::False,
				EZXColor::Black,
				EZXColor::White,
				EZXColor::False,
				EZXColor::False);
			bNeedConvertZXToCanvas = true;
		}
	}

	bRefreshCanvas = true;
}

void SCanvas::Imput_Undo()
{
	// Keep canvas undo from running behind an open popup.
	if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
	{
		return;
	}
	ResetEraserStroke();

	// Undo the latest floating edit without changing the canvas or closing the fragment.
	if (FloatingPaste)
	{
		if (!FloatingPaste->Fills.empty())
		{
			FloatingPaste->Fills.pop_back();
			FloatingPaste->ResetPreview();
		}
		return;
	}

	ResetInvertStroke();
	UndoQueue.Undo();
}

void SCanvas::Imput_Redo()
{
	ResetEraserStroke();
	ResetInvertStroke();
	UndoQueue.Redo();
}

void SCanvas::Imput_Save()
{
	// Select the modified representation for a new canvas and use ZX data for SCR.
	const bool bHasSaveAsFile = !SourcePathFile.empty() && (ImageFormat == EImageFormat::Create || ImageFormat == EImageFormat::SCR);
	const bool bSaveSCR = bHasSaveAsFile && (ImageFormat == EImageFormat::SCR || SourcePathFile.extension() == L".scr");
	const bool bSourceMode = OptionsFlags[0] & FCanvasOptionsFlags::Source;
	const bool bSource = !bSaveSCR && (bHasSaveAsFile
		? bSourceDirty && (!bIPMDirty || bSourceMode)
		: !bIPMDirty && bSourceMode);
	const bool bAsepriteSourcePending = bSource && ImageFormat == EImageFormat::Aseprite && bAsepriteSourceDirty;
	if ((bSource && !bSourceDirty && !bAsepriteSourcePending) ||
		(!bSource && !bIPMDirty))
	{
		return;
	}

	if (bSource && ImageFormat == EImageFormat::Aseprite)
	{
		if (bSourceDirty && UpdateAsepriteFrameFromSource())
		{
			bSourceDirty = false;
			bAsepriteSourceDirty = true;
			NotifySpritesUpdated(
				SelectedSpritesFrame,
				ZXColorView->IndexedData,
				ZXColorView->InkData,
				ZXColorView->AttributeData,
				ZXColorView->MaskData);
		}
		LOG_WARNING("[{}]\t Saving the Aseprite source file is not implemented yet.", (__FUNCTION__)); // ToDo: save *.aseprite
		return;
	}

	if (SourcePathFile.empty())
	{
		return;
	}

	// Write the bound file in its own format or save the data for an imported canvas.
	bool bSaved;
	if (bHasSaveAsFile)
	{
		bSaved = bSaveSCR ? ExportSCR(SourcePathFile) : ExportPNG(SourcePathFile, bSource);
	}
	else
	{
		const std::filesystem::path SavePath = SourcePathFile.parent_path();
		const std::filesystem::path SaveName = SourcePathFile.stem();
		bSaved = bSource ? SaveSource(SavePath, SaveName) : SaveIPM(SavePath, SaveName);
	}
	if (!bSaved)
	{
		return;
	}

	if (bSource)
	{
		bSourceDirty = false;
	}
	else
	{
		bIPMDirty = false;
	}

	NotifySpritesUpdated(
		ImageFormat == EImageFormat::Aseprite ? SelectedSpritesFrame : ImageFrameIndex,
		ZXColorView->IndexedData,
		ZXColorView->InkData,
		ZXColorView->AttributeData,
		ZXColorView->MaskData);
}

bool SCanvas::PrepareToChangeFrame()
{
	if (ImageFormat == EImageFormat::Aseprite && bSourceDirty)
	{
		if (!UpdateAsepriteFrameFromSource())
		{
			return false;
		}
		bSourceDirty = false;
		bAsepriteSourceDirty = true;
		NotifySpritesUpdated(
			SelectedSpritesFrame,
			ZXColorView->IndexedData,
			ZXColorView->InkData,
			ZXColorView->AttributeData,
			ZXColorView->MaskData);
	}

	const bool bSource = OptionsFlags[0] & FCanvasOptionsFlags::Source;
	if ((bSource && bSourceDirty) || (!bSource && bIPMDirty))
	{
		Imput_Save();
	}

	if (bIPMDirty || bSourceDirty)
	{
		return false;
	}
	return true;
}

void SCanvas::Imput_PreviousFrame()
{
	switch (ImageFormat)
	{
	case EImageFormat::None:
	case EImageFormat::Create:
	case EImageFormat::JSON:
	case EImageFormat::PNG:
	case EImageFormat::SCR:
	default:
		return;
	case EImageFormat::GIF:
	case EImageFormat::Aseprite:
		break;
	}

	if (!PrepareToChangeFrame())
	{
		return;
	}

	if (SelectedSpritesFrame == 0)
	{
		SelectedSpritesFrame = MaxFramesInSprites;
	}
	else
	{
		SelectedSpritesFrame--;
	}

	PlayDuration = ImageFormat == EImageFormat::Aseprite ? float(AsepriteSprite->DurationPerFrame[SelectedSpritesFrame]) * 0.001f : 0.05f;

	FEvent_Timeline Event(FEventTag::TimelineChangedFrameTag);
	{
		Event.Frame = SelectedSpritesFrame;
		Event.Format = ImageFormat;
		SendEvent(Event);
	}

	switch (ImageFormat)
	{
	case EImageFormat::GIF:
		break;
	case EImageFormat::Aseprite:
		bRefreshCanvas = true;
		break;
	}
}

void SCanvas::Imput_Play()
{
	if (ActiveCanvas.lock().get() != this)
	{
		return;
	}

	switch (ImageFormat)
	{
	case EImageFormat::None:
	case EImageFormat::Create:
	case EImageFormat::JSON:
	case EImageFormat::PNG:
	case EImageFormat::SCR:
	default:
		bPlay = false;
		return;
	case EImageFormat::GIF:
	case EImageFormat::Aseprite:
		break;
	}

	if (ImageFormat == EImageFormat::Aseprite)
	{
		if (!AsepriteSprite || AsepriteSprite->DurationPerFrame.empty())
		{
			bPlay = false;
			PlayDuration = 0.0f;
			return;
		}

		if (SelectedSpritesFrame < 0 ||
			SelectedSpritesFrame >= static_cast<int32_t>(AsepriteSprite->DurationPerFrame.size()))
		{
			SelectedSpritesFrame = 0;
			bRefreshCanvas = true;
		}
	}

	bPlay = !bPlay;
	PlayDuration = ImageFormat == EImageFormat::Aseprite ? float(AsepriteSprite->DurationPerFrame[SelectedSpritesFrame]) * 0.001f : 0.05f;
}

void SCanvas::Imput_NextFrame()
{
	switch (ImageFormat)
	{
	case EImageFormat::None:
	case EImageFormat::Create:
	case EImageFormat::JSON:
	case EImageFormat::PNG:
	case EImageFormat::SCR:
	default:
		return;
	case EImageFormat::GIF:
	case EImageFormat::Aseprite:
		break;
	}

	if (!PrepareToChangeFrame())
	{
		return;
	}

	if (SelectedSpritesFrame >= MaxFramesInSprites)
	{
		SelectedSpritesFrame = 0;
	}
	else
	{
		SelectedSpritesFrame++;
	}
	PlayDuration = ImageFormat == EImageFormat::Aseprite ? float(AsepriteSprite->DurationPerFrame[SelectedSpritesFrame]) * 0.001f : 0.05f;

	FEvent_Timeline Event(FEventTag::TimelineChangedFrameTag);
	{
		Event.Frame = SelectedSpritesFrame;
		Event.Format = ImageFormat;
		SendEvent(Event);
	}

	switch (ImageFormat)
	{
	case EImageFormat::GIF:
		break;
	case EImageFormat::Aseprite:
		bRefreshCanvas = true;
		break;
	}
}

void SCanvas::Reset_RectangleMarquee()
{
	ZXColorView->RectangleMarqueeRect = ImRect(0.0f, 0.0f, 0.0f, 0.0f);
	ZXColorView->bVisibilityRectangleMarquee = false;
	bRectangleMarqueeActive = false;
	bMovingRectangleMarquee = false;
	bOpenPopupMenu = false;
}

void SCanvas::Handler_RectangleMarquee(bool bHovered)
{
	const ImGuiIO& IO = ImGui::GetIO();
	auto UpdateRectangleMarquee = [this, &IO]()
		{
			const ImVec2& p1 = ZXColorView->RectStart;
			const ImVec2& p2 = ZXColorView->RectEnd;
			ZXColorView->RectangleMarqueeRect.Min = ImVec2(ImMin(p1.x, p2.x), ImMin(p1.y, p2.y));
			ZXColorView->RectangleMarqueeRect.Max = ImVec2(ImMax(p1.x, p2.x) + 1.0f, ImMax(p1.y, p2.y) + 1.0f);

			// Check that snapping is enabled in the menu or by held Alt and both grid steps are positive.
			if ((ZXColorView->Options.bSnapToGrid || IO.KeyAlt) && ZXColorView->Options.GridSettingSize.x > 0.0f && ZXColorView->Options.GridSettingSize.y > 0.0f)
			{
				const ImVec2& GridSize = ZXColorView->Options.GridSettingSize;
				const ImVec2& GridOffset = ZXColorView->Options.GridSettingOffset;

				// Expand the selection to whole grid cells relative to the configured offset.
				ZXColorView->RectangleMarqueeRect.Min.x = floorf((ZXColorView->RectangleMarqueeRect.Min.x - GridOffset.x) / GridSize.x) * GridSize.x + GridOffset.x;
				ZXColorView->RectangleMarqueeRect.Min.y = floorf((ZXColorView->RectangleMarqueeRect.Min.y - GridOffset.y) / GridSize.y) * GridSize.y + GridOffset.y;
				ZXColorView->RectangleMarqueeRect.Max.x = ceilf((ZXColorView->RectangleMarqueeRect.Max.x - GridOffset.x) / GridSize.x) * GridSize.x + GridOffset.x;
				ZXColorView->RectangleMarqueeRect.Max.y = ceilf((ZXColorView->RectangleMarqueeRect.Max.y - GridOffset.y) / GridSize.y) * GridSize.y + GridOffset.y;
			}

			ZXColorView->RectangleMarqueeRect.Min = ImClamp(ZXColorView->RectangleMarqueeRect.Min, ImVec2(0, 0), ZXColorView->Image.Size);
			ZXColorView->RectangleMarqueeRect.Max = ImClamp(ZXColorView->RectangleMarqueeRect.Max, ImVec2(0, 0), ZXColorView->Image.Size);
			ZXColorView->bVisibilityRectangleMarquee =
				ZXColorView->RectangleMarqueeRect.GetWidth() > 0.0f &&
				ZXColorView->RectangleMarqueeRect.GetHeight() > 0.0f;
		};

	const bool bOverMarquee = bHovered && ZXColorView->bVisibilityRectangleMarquee && bMouseInsideMarquee;
	if (bMovingRectangleMarquee || (bOverMarquee && !bRectangleMarqueeActive))
	{
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}
	if (bOverMarquee && IO.MouseReleased[ImGuiMouseButton_Right])
	{
		ImGui::OpenPopup(PopupMenuName);
	}

	// Stop creating or moving the selection when the mouse button is released.
	if (!IO.MouseDown[ImGuiMouseButton_Left])
	{
		bRectangleMarqueeActive = false;
		bMovingRectangleMarquee = false;
		return;
	}

	// Keep the frame in place while the pointer is unavailable or the context menu is open.
	if (!ImGui::IsMousePosValid() || bOpenPopupMenu)
	{
		return;
	}

	const ImVec2 MousePixel = UI::ConverZXViewPositionToPixel(*ZXColorView, ImGui::GetMousePos());
	ImRect& Marquee = ZXColorView->RectangleMarqueeRect;

	// A click inside grabs the frame, while a click outside clears it and starts a new selection.
	if (bHovered && IO.MouseClicked[ImGuiMouseButton_Left])
	{
		if (bOverMarquee)
		{
			RectangleMarqueeDragOffset = MousePixel - Marquee.Min;
			bMovingRectangleMarquee = true;
		}
		else
		{
			Reset_RectangleMarquee();
			ZXColorView->RectStart = ZXColorView->RectEnd = MousePixel;
		}
		bRectangleMarqueeActive = true;
		return;
	}

	// Start updating the frame only once the pointer begins to drag.
	if (!bRectangleMarqueeActive || !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
	{
		return;
	}

	if (bMovingRectangleMarquee)
	{
		// Keep the grab offset and frame size while clamping the translation to the canvas.
		const ImVec2 Size = Marquee.GetSize();
		const ImVec2 MaxPosition = ImMax(ImVec2(), ZXColorView->Image.Size - Size);
		ImVec2 Position = ImClamp(MousePixel - RectangleMarqueeDragOffset, ImVec2(), MaxPosition);
		const UI::FZXViewOptions& Grid = ZXColorView->Options;
		if (IO.KeyAlt && Grid.GridSettingSize.x > 0.0f && Grid.GridSettingSize.y > 0.0f)
		{
			Position.x = SnapDraggedAxis(Position.x, 0.0f, MaxPosition.x, Grid.GridSettingSize.x, Grid.GridSettingOffset.x);
			Position.y = SnapDraggedAxis(Position.y, 0.0f, MaxPosition.y, Grid.GridSettingSize.y, Grid.GridSettingOffset.y);
		}
		Marquee = ImRect(Position, Position + Size);
	}
	else
	{
		ZXColorView->RectEnd = MousePixel;
		UpdateRectangleMarquee();
	}
}

void SCanvas::Handler_Pencil()
{
	ImGuiContext& Context = *ImGui::GetCurrentContext();
	if (!Context.IO.MouseDown[ImGuiMouseButton_Left] && 
		!Context.IO.MouseDown[ImGuiMouseButton_Right])
	{
		if (UndoQueue.IsContinuous())
		{
			UndoQueue.EndContinuous();
		}
		return;
	}

	if (ZXColorView->bVisibilityRectangleMarquee && (!ZXColorView->bVisibilityRectangleMarquee || !bMouseInsideMarquee))
	{
		return;
	}

	if (!UndoQueue.IsContinuous())
	{
		UndoQueue.BeginContinuous();
		PixelStrokeBegin = UndoQueue.UndoSize();
	}

	const int8_t ButtonIndex = Context.IO.MouseDown[ImGuiMouseButton_Left] ? 0 : 1;
	// Allow a new press to invert the same pixel again without repeating while held.
	if (Context.IO.MouseClicked[ButtonIndex])
	{
		LastSetPixelPosition = ImVec2(-1.0f, -1.0f);
	}
	const float X = FMath::Clamp((float)FMath::FloorToInt32(ZXColorView->CursorPosition.x), 0.0f, (float)Width - 1);
	const float Y = FMath::Clamp((float)FMath::FloorToInt32(ZXColorView->CursorPosition.y), 0.0f, (float)Height - 1);
	Set_PixelToCanvas({ X, Y }, ButtonIndex);
}

ImRect SCanvas::GetEraserRect(const ImVec2& Pixel) const
{
	// Center the brush on the hovered pixel and limit it to editable mask pixels.
	const float HalfSize = static_cast<float>((EraserSize - 1) / 2);
	const ImVec2 Min = Pixel - ImVec2(HalfSize, HalfSize);
	const float Size = static_cast<float>(EraserSize);
	ImRect Rect(Min, Min + ImVec2(Size, Size));
	Rect.ClipWith(ImRect(ImVec2(), ImVec2(float(Width & ~7), float(Height & ~7))));
	if (FloatingPaste)
	{
		Rect.ClipWith(FloatingPaste->GetClippedRect());
	}
	else if (ZXColorView->bVisibilityRectangleMarquee)
	{
		Rect.ClipWith(ZXColorView->RectangleMarqueeRect);
	}
	return Rect;
}

bool SCanvas::IsEraserPixel(const ImVec2& BrushPixel, const ImVec2& Pixel) const
{
	// Use a pixel-centered circle, including the half-pixel offset for even sizes.
	const float CenterOffset = EraserSize % 2 == 0 ? 0.5f : 0.0f;
	const ImVec2 Offset = Pixel - BrushPixel - ImVec2(CenterOffset, CenterOffset);
	const float Radius = (static_cast<float>(EraserSize) - 0.5f) * 0.5f;
	return !bRoundEraser || ImLengthSqr(Offset) <= Radius * Radius;
}

void SCanvas::Draw_EraserOutline()
{
	if (!IsEqualToolMode(EToolMode::Eraser) || !IsIPMMode() || FrameMode != EFrameMode::None ||
		!ImGui::IsWindowHovered() || (FloatingPaste && FloatingPaste->bDragging))
	{
		return;
	}

	// Use the same mask area as the tool, then map it through the displayed image UVs.
	const ImVec2 Mouse = UI::GetMouse(ZXColorView);
	const ImRect& VisibleRect = ZXColorView->VisibleImageRect;
	if (!VisibleRect.Contains(Mouse))
	{
		return;
	}
	const ImVec2 BrushPixel = ImFloor(Mouse);
	const ImRect Rect = GetEraserRect(BrushPixel);
	if (Rect.GetWidth() <= 0.0f || Rect.GetHeight() <= 0.0f)
	{
		return;
	}

	const ImVec2 UVToScreen = ZXColorView->ViewSize / ZXColorView->ViewSizeUV;
	const ImVec2 Scale = UVToScreen / ZXColorView->Image.Size;
	const ImVec2 Origin = ZXColorView->ViewTopLeftPixel - ZXColorView->UV.Min * UVToScreen;
	ImDrawList* DrawList = ImGui::GetWindowDrawList();
	DrawList->PushClipRect(Origin + VisibleRect.Min * Scale, Origin + VisibleRect.Max * Scale, true);
	if (bRoundEraser)
	{
		// Draw only the edges that border pixels outside the clipped brush footprint.
		const auto DrawEdges = [&](ImU32 Color, float Thickness)
		{
			const auto DrawEdge = [&](const ImVec2& Neighbor, const ImVec2& A, const ImVec2& B)
			{
				if (!Rect.Contains(Neighbor) || !IsEraserPixel(BrushPixel, Neighbor))
				{
					DrawList->AddLine(Origin + A * Scale, Origin + B * Scale, Color, Thickness);
				}
			};
			for (float Y = Rect.Min.y; Y < Rect.Max.y; Y += 1.0f)
			{
				for (float X = Rect.Min.x; X < Rect.Max.x; X += 1.0f)
				{
					if (IsEraserPixel(BrushPixel, ImVec2(X, Y)))
					{
						DrawEdge(ImVec2(X - 1.0f, Y), ImVec2(X, Y), ImVec2(X, Y + 1.0f));
						DrawEdge(ImVec2(X + 1.0f, Y), ImVec2(X + 1.0f, Y), ImVec2(X + 1.0f, Y + 1.0f));
						DrawEdge(ImVec2(X, Y - 1.0f), ImVec2(X, Y), ImVec2(X + 1.0f, Y));
						DrawEdge(ImVec2(X, Y + 1.0f), ImVec2(X, Y + 1.0f), ImVec2(X + 1.0f, Y + 1.0f));
					}
				}
			}
		};
		DrawEdges(IM_COL32_BLACK, 3.0f);
		DrawEdges(IM_COL32_WHITE, 1.0f);
	}
	else
	{
		DrawList->AddRect(Origin + Rect.Min * Scale, Origin + Rect.Max * Scale, IM_COL32_BLACK, 0.0f, 0, 3.0f);
		DrawList->AddRect(Origin + Rect.Min * Scale, Origin + Rect.Max * Scale, IM_COL32_WHITE);
	}
	DrawList->PopClipRect();
}

void SCanvas::ResetEraserStroke()
{
	bErasingMask = false;
	bEraserStrokeRecorded = false;
	LastEraserPixel = ImVec2(-1.0f, -1.0f);
}

void SCanvas::Handler_Eraser()
{
	// Start editing only on a press inside the image of the active ZX canvas.
	const ImGuiWindow* Hovered = ImGui::GetCurrentContext()->HoveredWindow;
	if (!IsActiveCanvas() || !IsIPMMode() || FrameMode != EFrameMode::None ||
		!Hovered || Hovered->ID != CanvasID || !ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
		ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
	{
		return;
	}

	const ImVec2 Mouse = UI::GetMouse(ZXColorView);
	if (!ZXColorView->VisibleImageRect.Contains(Mouse))
	{
		LastEraserPixel = ImVec2(-1.0f, -1.0f);
		return;
	}
	if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		ResetEraserStroke();
		bErasingMask = true;
	}
	if (!bErasingMask)
	{
		return;
	}

	// Read opacity from the same data displayed on the canvas or floating preview.
	if (FloatingPaste)
	{
		UpdateFloatingPastePreview();
	}
	const auto& Mask = FloatingPaste ? FloatingPaste->Preview->MaskData : ZXColorView->MaskData;
	const int32_t RowBytes = Width >> 3;
	if (Mask.size() != static_cast<size_t>(RowBytes) * Height)
	{
		return;
	}

	// Sample every pixel along the drag so fast strokes leave no gaps.
	const ImVec2 Pixel = ImFloor(Mouse);
	const ImVec2 Start = LastEraserPixel.x >= 0.0f ? LastEraserPixel : Pixel;
	const ImVec2 Delta = Pixel - Start;
	const int32_t Steps = ImMax(1, static_cast<int32_t>(ImMax(fabsf(Delta.x), fabsf(Delta.y))));
	LastEraserPixel = Pixel;
	FPixelToCanvas Brush;
	Brush.Canvas = FCanvasOptionsFlags::Mask;
	Brush.PixelOperation = EPixelOperation::Res;
	for (int32_t Step = 0; Step <= Steps; ++Step)
	{
		const ImVec2 BrushPixel = ImFloor(Start + Delta * (float(Step) / Steps) + ImVec2(0.5f, 0.5f));
		const ImRect Rect = GetEraserRect(BrushPixel);
		for (int32_t Y = static_cast<int32_t>(Rect.Min.y); Y < static_cast<int32_t>(Rect.Max.y); ++Y)
		{
			for (int32_t X = static_cast<int32_t>(Rect.Min.x); X < static_cast<int32_t>(Rect.Max.x); ++X)
			{
				const size_t Offset = static_cast<size_t>(Y) * RowBytes + (X >> 3);
				const uint8_t Bit = 1 << (7 - (X & 7));
				if ((Mask[Offset] & Bit) && IsEraserPixel(BrushPixel, ImVec2(float(X), float(Y))))
				{
					Brush.Position.emplace_back(float(X), float(Y));
				}
			}
		}
	}
	if (Brush.Position.empty())
	{
		return;
	}

	// Keep an uncommitted stroke in fragment coordinates alongside the other preview edits.
	if (FloatingPaste)
	{
		for (ImVec2& Position : Brush.Position)
		{
			Position -= FloatingPaste->Position;
		}
		if (!bEraserStrokeRecorded)
		{
			FloatingPaste->Fills.push_back({ std::move(Brush), EZXColor::Transparent, {} });
		}
		else
		{
			auto& Positions = FloatingPaste->Fills.back().Brush.Position;
			Positions.insert(Positions.end(), Brush.Position.begin(), Brush.Position.end());
		}
		FloatingPaste->ResetPreview();
	}
	else
	{
		// Commit a snapshot once and apply the rest of the stroke to the live mask.
		Brush.Color.resize(Brush.Position.size(), EZXColor::Transparent);
		if (!bEraserStrokeRecorded)
		{
			auto Action = std::make_shared<FSourceZXApplyAction>();
			Action->InkData = ZXColorView->InkData;
			Action->AttributeData = ZXColorView->AttributeData;
			Action->MaskData = Mask;
			SwapZXPixels(Brush, Action->InkData, Action->AttributeData, Action->MaskData);
			CommitZXCanvasEdit(Action);
		}
		else
		{
			UndoSwapPixel(Brush);
		}
	}
	bEraserStrokeRecorded = true;
}

void SCanvas::Handler_PaintBucket()
{
	// Start a fill only on a new click on an editable frame.
	const ImGuiIO& IO = ImGui::GetIO();
	if ((!IO.MouseClicked[ImGuiMouseButton_Left] && !IO.MouseClicked[ImGuiMouseButton_Right]) ||
		bRectangleMarqueeActive || FrameMode != EFrameMode::None || Width <= 0 || Height <= 0 ||
		ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
	{
		return;
	}

	// Choose the data used to find the connected region.
	const uint32_t Mode = OptionsFlags[0];
	const bool bSource = Mode == FCanvasOptionsFlags::Source;
	const bool bAttribute = Mode == FCanvasOptionsFlags::Attribute;
	const bool bPackedBits = Mode == FCanvasOptionsFlags::Ink || Mode == FCanvasOptionsFlags::Mask;
	const bool bMask = (Mode & FCanvasOptionsFlags::Mask) != 0;
	const uint32_t ColorPlanes = Mode & (FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute);
	const bool bInkAndAttribute = ColorPlanes == (FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute);
	const bool bCombined = bInkAndAttribute || (bMask && ColorPlanes != 0);
	if (!bSource && !bAttribute && !bPackedBits && !bCombined)
	{
		return;
	}

	// Check the storage before reading the clicked pixel or applying the ZX brush.
	const int32_t CellsX = Width >> 3;
	const int32_t CellsY = Height >> 3;
	const size_t PixelSize = static_cast<size_t>(CellsX) * Height;
	const size_t AttributeSize = static_cast<size_t>(CellsX) * CellsY;
	const FFloatingPaste* Paste = FloatingPaste.get();
	const auto& IndexedData = Paste && bSource ? Paste->SourcePreview->IndexedData : ZXColorView->IndexedData;
	const auto& InkData = Paste && !bSource ? Paste->Preview->InkData : ZXColorView->InkData;
	const auto& AttributeData = Paste && !bSource ? Paste->Preview->AttributeData : ZXColorView->AttributeData;
	const auto& MaskData = Paste && !bSource ? Paste->Preview->MaskData : ZXColorView->MaskData;
	if (bSource ? IndexedData.size() != static_cast<size_t>(Width) * Height :
		(InkData.size() != PixelSize || MaskData.size() != PixelSize || AttributeData.size() != AttributeSize))
	{
		return;
	}

	// Restrict traversal to the canvas or the selection, independent of the current zoom.
	const int32_t Unit = bAttribute ? 8 : 1;
	const int32_t PixelWidth = bSource ? Width : CellsX * 8;
	const int32_t PixelHeight = bSource ? Height : CellsY * 8;
	ImRect FillArea(0.0f, 0.0f, float(PixelWidth), float(PixelHeight));
	if (ZXColorView->bVisibilityRectangleMarquee)
	{
		FillArea.ClipWith(ZXColorView->RectangleMarqueeRect);
	}

	// Require a click on a visible pixel inside the allowed area.
	const ImVec2 Cursor = ZXColorView->CursorPosition;
	if (!ZXColorView->VisibleImageRect.Contains(Cursor) || !FillArea.Contains(Cursor))
	{
		return;
	}

	// Limit an Alt-click to the intersection with the clicked 8x8 cell.
	if (IO.KeyAlt)
	{
		const ImVec2 CellTopLeft(float(FMath::FloorToInt32(Cursor.x) & ~7), float(FMath::FloorToInt32(Cursor.y) & ~7));
		FillArea.ClipWith(ImRect(CellTopLeft, CellTopLeft + ImVec2(8.0f, 8.0f)));
	}

	// Convert the bounds to 8x8 cells in P and to pixels in the other modes.
	const int32_t Left = static_cast<int32_t>(floorf(FillArea.Min.x / Unit));
	const int32_t Top = static_cast<int32_t>(floorf(FillArea.Min.y / Unit));
	const int32_t Right = static_cast<int32_t>(ceilf(FillArea.Max.x / Unit));
	const int32_t Bottom = static_cast<int32_t>(ceilf(FillArea.Max.y / Unit));
	const int32_t SeedX = static_cast<int32_t>(floorf(Cursor.x / Unit));
	const int32_t SeedY = static_cast<int32_t>(floorf(Cursor.y / Unit));
	const int32_t RowStride = bSource ? Width : CellsX;
	const std::vector<uint8_t>& Plane = bSource ? IndexedData :
		bAttribute ? AttributeData :
		Mode == FCanvasOptionsFlags::Ink ? InkData : MaskData;

	// A bitmap bit selects the Ink or Paper side of the attribute.
	auto IsInkPixel = [&InkData, RowStride](int32_t X, int32_t Y)
	{
		const size_t Offset = static_cast<size_t>(Y) * RowStride + (X >> 3);
		const uint8_t Bit = 1 << (7 - (X & 7));
		return (InkData[Offset] & Bit) != 0;
	};

	// In combined modes, compare the visible color including mask transparency.
	const bool bReadInk = bTransparentMask || (Mode & FCanvasOptionsFlags::Ink) != 0;
	const bool bReadAttribute = bTransparentMask || (Mode & FCanvasOptionsFlags::Attribute) != 0;
	const bool bTransparentPaper = AsepriteSprite && !AsepriteSprite->InkLayer.empty();
	auto ReadValue = [bCombined, bPackedBits, bMask, bReadInk, bReadAttribute, bTransparentPaper,
		RowStride, &Plane, &IsInkPixel, &MaskData, &AttributeData](int32_t X, int32_t Y) -> uint8_t
	{
		const size_t RowOffset = static_cast<size_t>(Y) * RowStride;
		if (bCombined)
		{
			const int32_t ByteX = X >> 3;
			const uint8_t PixelBit = 1 << (7 - (X & 7));
			const size_t PixelOffset = RowOffset + ByteX;

			// A cleared mask bit makes the pixel transparent regardless of its Ink and Paper.
			if (bMask && (MaskData[PixelOffset] & PixelBit) == 0)
			{
				return EZXColor::Transparent;
			}

			// Use the canvas defaults when the corresponding plane is disabled.
			const bool bInkPixel = bReadInk && IsInkPixel(X, Y);
			if (!bReadAttribute)
			{
				return bInkPixel ? EZXColor::Black_ : EZXColor::White_;
			}
			if (!bInkPixel && bReadInk && bTransparentPaper)
			{
				return EZXColor::Transparent;
			}

			const size_t AttributeOffset = static_cast<size_t>(Y >> 3) * RowStride + ByteX;
			const uint8_t Attribute = AttributeData[AttributeOffset];
			const uint8_t Color = (bInkPixel ? Attribute : (Attribute >> 3)) & 0x07;
			const uint8_t Bright = (Attribute & 0x40) >> 3;
			return Color == EZXColor::Black ? EZXColor::Black_ : (Color | Bright);
		}
		if (bPackedBits)
		{
			return (Plane[RowOffset + (X >> 3)] >> (7 - (X & 7))) & 1;
		}
		return Plane[RowOffset + X];
	};

	const uint8_t SeedValue = ReadValue(SeedX, SeedY);
	const uint8_t ButtonIndex = IO.MouseClicked[ImGuiMouseButton_Left] ? 0 : 1;
	FPixelToCanvas Brush = GetBrushOperation(ButtonIndex);
	const uint8_t FillColor = bSource ? ButtonColor[ButtonIndex] : Brush.Subcolor[ESubcolor::Ink];

	// An opaque region in I+P keeps its bitmap and recolors the attribute side of each matching pixel.
	const bool bRecolorSide = bInkAndAttribute && SeedValue != EZXColor::Transparent && FillColor != EZXColor::Transparent;

	// Skip a source-color fill that would leave the region unchanged.
	if (bSource && FillColor == SeedValue)
	{
		return;
	}

	// Fill with the selected Ink regardless of the pencil operation or selected Paper.
	Brush.PixelOperation = EPixelOperation::Set;
	const bool bFillAttributeWithoutInk = bReadAttribute && !bReadInk;
	Brush.Subcolor[ESubcolor::Paper] = bFillAttributeWithoutInk ? FillColor : EZXColor::Transparent;

	// Collect matching positions with a four-neighbor traversal before modifying any pixels.
	const int32_t RegionWidth = Right - Left;
	std::vector<uint8_t> Visited(static_cast<size_t>(RegionWidth) * (Bottom - Top));
	std::vector<uint8_t> AttributeColorShifts;
	auto Visit = [&](int32_t X, int32_t Y)
	{
		// Check the bounds before indexing the local visited map.
		if (X < Left || X >= Right || Y < Top || Y >= Bottom)
		{
			return;
		}
		uint8_t& bVisited = Visited[static_cast<size_t>(Y - Top) * RegionWidth + (X - Left)];
		if (bVisited)
		{
			return;
		}
		bVisited = true;
		if (ReadValue(X, Y) == SeedValue)
		{
			// Keep the representative point inside the frame even for partially covered attribute cells.
			Brush.Position.push_back(ImMax(ImVec2(float(X * Unit), float(Y * Unit)), FillArea.Min));
			if (bRecolorSide)
			{
				AttributeColorShifts.push_back(IsInkPixel(X, Y) ? 0 : 3);
			}
		}
	};
	Visit(SeedX, SeedY);
	for (size_t Index = 0; Index < Brush.Position.size(); ++Index)
	{
		const int32_t X = static_cast<int32_t>(Brush.Position[Index].x) / Unit;
		const int32_t Y = static_cast<int32_t>(Brush.Position[Index].y) / Unit;
		Visit(X - 1, Y);
		Visit(X + 1, Y);
		Visit(X, Y - 1);
		Visit(X, Y + 1);
	}

	FPaintBucketFill Fill{ std::move(Brush), FillColor, std::move(AttributeColorShifts) };

	// Store floating edits in fragment coordinates so they move with the preview.
	if (FloatingPaste)
	{
		for (ImVec2& Position : Fill.Brush.Position)
		{
			Position -= FloatingPaste->Position;
		}
		FloatingPaste->Fills.push_back(std::move(Fill));
		FloatingPaste->ResetPreview();
		return;
	}

	// Apply the selected button color to the source as a single reversible edit.
	if (bSource)
	{
		auto Action = std::make_shared<FSourceCanvasEditAction>();
		Action->IndexedData = ZXColorView->IndexedData;
		ApplyPaintBucketFill(Fill, ImVec2(), FillArea, Action.get(), nullptr);
		CommitSourceCanvasEdit(Action);
		return;
	}

	// Prepare the changed ZX data as one undoable edit.
	auto Action = std::make_shared<FSourceZXApplyAction>();
	Action->InkData = ZXColorView->InkData;
	Action->AttributeData = ZXColorView->AttributeData;
	Action->MaskData = ZXColorView->MaskData;
	ApplyPaintBucketFill(Fill, ImVec2(), FillArea, nullptr, Action.get());
	if (Action->InkData != ZXColorView->InkData || Action->AttributeData != ZXColorView->AttributeData ||
		Action->MaskData != ZXColorView->MaskData)
	{
		CommitZXCanvasEdit(Action);
	}
}

void SCanvas::ApplyPaintBucketFill(const FPaintBucketFill& Fill, const ImVec2& Offset, const ImRect& Bounds,
	FSourceCanvasEditAction* SourceEdit, FSourceZXApplyAction* ZXEdit) const
{
	// Apply the attribute sides captured at each position, including after moving a floating fragment.
	if (!Fill.AttributeColorShifts.empty())
	{
		const int32_t CellsX = Width >> 3;
		const uint8_t BrightMask = 0x40;
		for (size_t Index = 0; Index < Fill.Brush.Position.size(); ++Index)
		{
			const ImVec2 Position = Fill.Brush.Position[Index] + Offset;
			if (!Bounds.Contains(Position))
			{
				continue;
			}

			// Keep Flash and the opposite color number when changing this side.
			const int32_t ColorShift = Fill.AttributeColorShifts[Index];
			const uint8_t ColorMask = 0x07 << ColorShift;
			const uint8_t NewColor = (Fill.Color & 0x07) << ColorShift;
			const size_t CellX = static_cast<size_t>(Position.x) >> 3;
			const size_t CellY = static_cast<size_t>(Position.y) >> 3;
			uint8_t& Attribute = ZXEdit->AttributeData[CellY * CellsX + CellX];
			const uint8_t NewBright = (Fill.Color & 0x07) != 0 ? (Fill.Color & 0x08) << 3 : Attribute & BrightMask;
			Attribute = (Attribute & ~(ColorMask | BrightMask)) | NewColor | NewBright;
		}
		return;
	}

	// Clip recorded positions again when the fragment has moved.
	FPixelToCanvas Brush;
	for (const ImVec2& LocalPosition : Fill.Brush.Position)
	{
		const ImVec2 Position = LocalPosition + Offset;
		if (Bounds.Contains(Position))
		{
			Brush.Position.push_back(Position);
		}
	}

	if (SourceEdit)
	{
		for (const ImVec2& Position : Brush.Position)
		{
			const size_t PixelOffset = static_cast<size_t>(Position.y) * Width + static_cast<size_t>(Position.x);
			SourceEdit->IndexedData[PixelOffset] = Fill.Color;
		}
		return;
	}

	// Apply the brush when filling transparency or a mode with a single editable side.
	Brush.Canvas = Fill.Brush.Canvas;
	Brush.PixelOperation = Fill.Brush.PixelOperation;
	std::copy(std::begin(Fill.Brush.Subcolor), std::end(Fill.Brush.Subcolor), std::begin(Brush.Subcolor));
	Brush.Color.resize(Brush.Position.size(), Fill.Color);
	SwapZXPixels(Brush, ZXEdit->InkData, ZXEdit->AttributeData, ZXEdit->MaskData);
}

void SCanvas::Handler_Invert()
{
	if (!IsIPMMode() || bFroceRebuiltSpriteFrame || !ImGui::GetIO().MouseDown[ImGuiMouseButton_Left])
	{
		return;
	}

	const bool bNewStroke = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	if (bNewStroke)
	{
		ResetInvertStroke();
	}
	else if (LastInvertPosition.x < 0.0f)
	{
		return;
	}

	const int32_t CellsX = Width >> 3;
	const int32_t CellsY = Height >> 3;
	const ImVec2 Pixel = ZXColorView->CursorPosition;
	if (!ImRect(0.0f, 0.0f, float(CellsX * 8), float(CellsY * 8)).Contains(Pixel))
	{
		bInvertStrokeInsideCanvas = false;
		return;
	}

	const int32_t TargetX = int32_t(Pixel.x) >> 3;
	const int32_t TargetY = int32_t(Pixel.y) >> 3;
	if (bNewStroke)
	{
		InvertStrokeCell(TargetX, TargetY);
	}
	else
	{
		int32_t CellX = int32_t(LastInvertPosition.x) >> 3;
		int32_t CellY = int32_t(LastInvertPosition.y) >> 3;
		if (!bInvertStrokeInsideCanvas)
		{
			// Resume at the re-entry cell without drawing across the area outside the Canvas.
			if (CellX != TargetX || CellY != TargetY)
			{
				InvertStrokeCell(TargetX, TargetY);
			}
		}
		else
		{
			// Visit cell boundaries in the order crossed by the pointer segment.
			const float DeltaX = Pixel.x - LastInvertPosition.x;
			const float DeltaY = Pixel.y - LastInvertPosition.y;
			const int32_t StepX = TargetX > CellX ? 1 : -1;
			const int32_t StepY = TargetY > CellY ? 1 : -1;
			while (CellX != TargetX || CellY != TargetY)
			{
				const float NextX = CellX == TargetX ? FLT_MAX :
					(float((CellX + (StepX > 0)) * 8) - LastInvertPosition.x) / DeltaX;
				const float NextY = CellY == TargetY ? FLT_MAX :
					(float((CellY + (StepY > 0)) * 8) - LastInvertPosition.y) / DeltaY;
				if (NextX <= NextY)
				{
					CellX += StepX;
				}
				if (NextY <= NextX)
				{
					CellY += StepY;
				}
				InvertStrokeCell(CellX, CellY);
			}
		}
	}
	LastInvertPosition = Pixel;
	bInvertStrokeInsideCanvas = true;
}

void SCanvas::ResetInvertStroke()
{
	LastInvertPosition = ImVec2(-1.0f, -1.0f);
	bInvertStrokeInsideCanvas = false;
	InvertStrokeAction.reset();
}

void SCanvas::InvertStrokeCell(int32_t CellX, int32_t CellY)
{
	const int32_t CellsX = Width >> 3;
	const size_t LastInkByte = size_t(CellY * 8 + 7) * CellsX + CellX;
	const size_t AttributeByte = size_t(CellY) * CellsX + CellX;
	const bool bInvertPixels = bInvertInk && LastInkByte < ZXColorView->InkData.size();
	bool bInvertAttributes = false;
	if (bInvertPaper && AttributeByte < ZXColorView->AttributeData.size())
	{
		const uint8_t Attribute = ZXColorView->AttributeData[AttributeByte];
		bInvertAttributes = (Attribute & 0x07) != ((Attribute >> 3) & 0x07);
	}
	if (!bInvertPixels && !bInvertAttributes)
	{
		return;
	}

	const ImRect Rect(float(CellX * 8), float(CellY * 8), float((CellX + 1) * 8), float((CellY + 1) * 8));
	const FInvertStrokeAction::FCell Cell = { Rect, bInvertPixels, bInvertAttributes };
	if (InvertStrokeAction)
	{
		InvertStrokeAction->Cells.push_back(Cell);
		InvertStrokeAction->Invert(Cell);
		return;
	}

	// Record the entire stroke as a single Undo and Redo step.
	auto Action = std::make_shared<FInvertStrokeAction>();
	Action->Cells.push_back(Cell);
	Action->Invert = [this, Frame = SelectedSpritesFrame, CanvasWidth = Width, CanvasHeight = Height,
		Generation = ZXDataGeneration](const FInvertStrokeAction::FCell& InvertCell)
	{
		if (SelectedSpritesFrame != Frame || Width != CanvasWidth || Height != CanvasHeight ||
			ZXDataGeneration != Generation || bFroceRebuiltSpriteFrame)
		{
			return;
		}
		InvertZXDataInRect(ZXColorView->InkData, ZXColorView->AttributeData,
			InvertCell.Rect, InvertCell.bInvertPixels, InvertCell.bInvertAttributes);
		bIPMDirty = true;
		bNeedConvertZXToCanvas = true;
		bRefreshCanvas = true;
	};

	if (UndoQueue.IsContinuous())
	{
		UndoQueue.EndContinuous();
	}
	UndoQueue.SetWithUndo(Action);
	InvertStrokeAction = Action;
}

void SCanvas::Handler_Eyedropper()
{
	ImGuiContext& Context = *ImGui::GetCurrentContext();
	if (!Context.IO.MouseDown[ImGuiMouseButton_Left] && !Context.IO.MouseDown[ImGuiMouseButton_Right])
	{
		return;
	}
	const uint8_t ButtonIndex = Context.IO.MouseDown[ImGuiMouseButton_Left] ? 0 : 1;
	const float X = FMath::Clamp((float)FMath::FloorToInt32(ZXColorView->CursorPosition.x), 0.0f, (float)Width - 1);
	const float Y = FMath::Clamp((float)FMath::FloorToInt32(ZXColorView->CursorPosition.y), 0.0f, (float)Height - 1);

	if (OptionsFlags[0] & FCanvasOptionsFlags::Source)
	{
		const uint32_t Offset = (uint32_t)Y * Width + (uint32_t)X;
		ButtonColor[ButtonIndex] = (UI::EZXSpectrumColor::Type)ZXColorView->IndexedData[Offset];

		FEvent_Color Event;
		{
			Event.Tag = FEventTag::ChangeColorTag;
			Event.ButtonIndex = ButtonIndex;								// pressed mouse button
			Event.SelectedColorIndex = ButtonColor[ButtonIndex];			// zx color
			Event.SelectedSubcolorIndex = (ESubcolor::Type)ButtonIndex;		// ink (LKM), paper (RKM)
		}
		SendEvent(Event);
		
	}
	else
	{
		const int32_t Boundary_X = Width >> 3;
		const int32_t Boundary_Y = Height >> 3;

		const int32_t x = (uint32_t)X;
		const int32_t y = (uint32_t)Y;

		const int32_t bx = x / 8;
		const int32_t dx = x % 8;
		const int32_t by = y / 8;
		const int32_t dy = y % 8;

		const int32_t InkMaskOffset = (by * 8 + dy) * Boundary_X + bx;
		uint8_t& Pixels = ZXColorView->InkData[InkMaskOffset];
		uint8_t& Mask = ZXColorView->MaskData[InkMaskOffset];

		const int32_t AttributeOffset = by * Boundary_X + bx;
		uint8_t& Attribute = ZXColorView->AttributeData[AttributeOffset];

		const bool bAttributeBright = (Attribute >> 6) & 0x01;
		const uint8_t AttributeInkColor = (Attribute & 0x07);
		const uint8_t AttributePaperColor = ((Attribute >> 3) & 0x07);

		const uint8_t PixelBit = 1 << (7 - dx);

		const uint8_t Flags = OptionsFlags[0] & ~FCanvasOptionsFlags::Source;
		switch (Flags)
		{
		case FCanvasOptionsFlags::Ink:																// 0010
			Subcolor[ESubcolor::Ink] = (EZXColor)AttributeInkColor;
			break;
		case FCanvasOptionsFlags::Attribute:														// 0100
		case FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute:								// 0110
			Subcolor[ESubcolor::Ink] = EZXColor(AttributeInkColor == EZXColor::Transparent ? EZXColor::Black_ : AttributeInkColor);
			Subcolor[ESubcolor::Paper] = EZXColor(AttributePaperColor == EZXColor::Transparent ? EZXColor::Black_ : AttributePaperColor);
			Subcolor[ESubcolor::Bright] = bAttributeBright ? EZXColor::True : EZXColor::False;
			break;
		case FCanvasOptionsFlags::Mask:																// 1000
		case FCanvasOptionsFlags::Mask | FCanvasOptionsFlags::Ink:									// 1010
			Subcolor[ESubcolor::Ink] = EZXColor(AttributeInkColor == EZXColor::Transparent ? EZXColor::Black_ : AttributeInkColor);
			break;
		case FCanvasOptionsFlags::Mask | FCanvasOptionsFlags::Attribute:							// 1100
		case FCanvasOptionsFlags::Mask | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Ink:	// 1110
			Subcolor[ESubcolor::Ink] = EZXColor(AttributeInkColor == EZXColor::Transparent ? EZXColor::Black_ : AttributeInkColor);
			Subcolor[ESubcolor::Paper] = EZXColor(AttributePaperColor == EZXColor::Transparent ? EZXColor::Black_ : AttributePaperColor);
			Subcolor[ESubcolor::Bright] = bAttributeBright ? EZXColor::True : EZXColor::False;
			break;
		}
		FEvent_Color Event;
		{
			Event.Tag = FEventTag::ChangeColorTag;
			Event.ButtonIndex = ButtonIndex;										// pressed mouse button
			Event.SelectedColorIndex = UI::EZXSpectrumColor::Type(Attribute);	// zx color
			Event.SelectedSubcolorIndex = ESubcolor::All;						// ink (LKM), paper (RKM)
		}
		SendEvent(Event); 
		
	}
}

std::filesystem::path SCanvas::GetAsepriteFrameOverridePath(int32_t Frame, const char* Extension) const
{
	if (SourcePathFile.empty() || Frame < 0)
	{
		return {};
	}

	const std::string Filename = std::format(
		"{}_frame_{}{}",
		SourcePathFile.stem().string(),
		Frame,
		Extension);
	return IO::NormalizePath(std::filesystem::absolute(SourcePathFile.parent_path() / Filename));
}

bool SCanvas::LoadAsepriteFrameOverride(
	int32_t Frame,
	std::vector<uint8_t>& InkData,
	std::vector<uint8_t>& AttributeData,
	std::vector<uint8_t>& MaskData) const
{
	if (ImageFormat != EImageFormat::Aseprite || SourcePathFile.empty())
	{
		return false;
	}

	const size_t ExpectedPixelSize = static_cast<size_t>(Width >> 3) * Height;
	const size_t ExpectedAttributeSize = static_cast<size_t>(Width >> 3) * (Height >> 3);
	bool bLoaded = false;

	auto LoadData = [&bLoaded](const std::filesystem::path& Path, size_t ExpectedSize, std::vector<uint8_t>& Output)
	{
		if (Path.empty() || !std::filesystem::exists(Path))
		{
			return;
		}

		std::vector<uint8_t> Data;
		const std::error_code Error = IO::LoadBinaryData(Data, Path);
		if (Error || Data.size() != ExpectedSize)
		{
			LOG_ERROR("[LoadAsepriteFrameOverride] Invalid override file: {}", Path.string());
			return;
		}

		Output = std::move(Data);
		bLoaded = true;
	};

	LoadData(GetAsepriteFrameOverridePath(Frame, ".ink"), ExpectedPixelSize, InkData);
	LoadData(GetAsepriteFrameOverridePath(Frame, ".attr"), ExpectedAttributeSize, AttributeData);
	LoadData(GetAsepriteFrameOverridePath(Frame, ".mask"), ExpectedPixelSize, MaskData);
	return bLoaded;
}

bool SCanvas::SaveAsepriteFrameOverride(
	int32_t Frame,
	const std::vector<uint8_t>& InkData,
	const std::vector<uint8_t>& AttributeData,
	const std::vector<uint8_t>& MaskData) const
{
	const size_t ExpectedPixelSize = static_cast<size_t>(Width >> 3) * Height;
	const size_t ExpectedAttributeSize = static_cast<size_t>(Width >> 3) * (Height >> 3);
	if (ImageFormat != EImageFormat::Aseprite ||
		SourcePathFile.empty() ||
		Frame < 0 ||
		InkData.size() != ExpectedPixelSize ||
		AttributeData.size() != ExpectedAttributeSize ||
		MaskData.size() != ExpectedPixelSize)
	{
		return false;
	}

	const std::error_code InkError = IO::SaveBinaryData(InkData, GetAsepriteFrameOverridePath(Frame, ".ink"), false);
	const std::error_code AttributeError = IO::SaveBinaryData(AttributeData, GetAsepriteFrameOverridePath(Frame, ".attr"), false);
	const std::error_code MaskError = IO::SaveBinaryData(MaskData, GetAsepriteFrameOverridePath(Frame, ".mask"), false);
	if (InkError || AttributeError || MaskError)
	{
		LOG_ERROR("[SaveAsepriteFrameOverride] Failed to save frame {}", Frame);
		return false;
	}
	return true;
}

bool SCanvas::ApplyAsepriteLayerOverrides(
	int32_t Frame,
	std::vector<uint8_t>& InkData,
	std::vector<uint8_t>& AttributeData,
	std::vector<uint8_t>& MaskData) const
{
	if (!AsepriteSprite || ImageFormat != EImageFormat::Aseprite)
	{
		return false;
	}

	auto ConvertAttributeLayer = [this](
		const std::vector<uint8_t>& RGBA,
		std::vector<uint8_t>& OutputAttributeData)
		{
			std::vector<uint8_t> IndexedData;
			std::vector<uint8_t> IgnoredInkData;
			std::vector<uint8_t> IgnoredMaskData;
			UI::QuantizeToZX(
				RGBA.data(),
				Width,
				Height,
				4,
				IndexedData,
				TransparentColor);
			UI::ZXIndexColorToZXAttributeColor(
				IndexedData,
				Width,
				Height,
				IgnoredInkData,
				OutputAttributeData,
				IgnoredMaskData,
				ConversationSettings);
		};

	bool bApplied = false;
	std::vector<uint8_t> LayerRGBA;
	if (AsepriteFormat::GetLayerFrameRGBA(*AsepriteSprite, Frame, AsepriteSprite->InkLayer, LayerRGBA))
	{
		UI::ZXAlphaToPixelData(LayerRGBA.data(), Width, Height, 4, InkData);
		bApplied = true;
	}
	if (AsepriteFormat::GetLayerFrameRGBA(*AsepriteSprite, Frame, AsepriteSprite->MaskLayer, LayerRGBA))
	{
		UI::ZXAlphaToPixelData(LayerRGBA.data(), Width, Height, 4, MaskData, true);
		bApplied = true;
	}
	if (AsepriteFormat::GetLayerFrameRGBA(*AsepriteSprite, Frame, AsepriteSprite->AttributeLayer, LayerRGBA))
	{
		ConvertAttributeLayer(LayerRGBA, AttributeData);
		bApplied = true;
	}
	return bApplied;
}

bool SCanvas::BuildAsepriteFrameZXData(
	int32_t Frame,
	std::vector<uint8_t>& InkData,
	std::vector<uint8_t>& AttributeData,
	std::vector<uint8_t>& MaskData,
	bool bLoadFrameOverride /*= true*/) const
{
	if (!AsepriteSprite ||
		!AsepriteSprite->IsValid() ||
		Frame < 0 ||
		Frame >= static_cast<int32_t>(AsepriteSprite->Frames.size()))
	{
		return false;
	}

	std::vector<uint8_t> IndexedData;
	UI::QuantizeToZX(AsepriteSprite->Frames[Frame].data(), Width, Height, 4, IndexedData, TransparentColor);
	UI::ZXIndexColorToZXAttributeColor(IndexedData, Width, Height, InkData, AttributeData, MaskData, ConversationSettings);
	// Check whether the caller needs saved edits in addition to the source data.
	if (bLoadFrameOverride)
	{
		// Load the saved frame data before applying the assigned source layers.
		LoadAsepriteFrameOverride(Frame, InkData, AttributeData, MaskData);
	}
	ApplyAsepriteLayerOverrides(Frame, InkData, AttributeData, MaskData);
	return true;
}

bool SCanvas::BuildPNGSourceZXData(
	int32_t& SourceWidth,
	int32_t& SourceHeight,
	std::vector<uint8_t>& IndexedData,
	std::vector<uint8_t>& InkData,
	std::vector<uint8_t>& AttributeData,
	std::vector<uint8_t>& MaskData) const
{
	// Check whether this canvas has a PNG source to convert.
	if (ImageFormat != EImageFormat::PNG || SourcePathFile.empty())
	{
		return false;
	}

	// Load the source image independently of the canvas and saved ZX data.
	uint8_t* ImageData = FImageBase::LoadToMemory(SourcePathFile, SourceWidth, SourceHeight);
	// Check whether the source image was loaded with valid dimensions.
	if (!ImageData || SourceWidth <= 0 || SourceHeight <= 0)
	{
		FImageBase::ReleaseLoadedIntoMemory(ImageData);
		return false;
	}

	// Convert the source pixels using the current transparency and ZX settings.
	UI::QuantizeToZX(ImageData, SourceWidth, SourceHeight, 4, IndexedData, TransparentColor);
	FImageBase::ReleaseLoadedIntoMemory(ImageData);
	UI::ZXIndexColorToZXAttributeColor(IndexedData, SourceWidth, SourceHeight, InkData, AttributeData, MaskData, ConversationSettings);
	return true;
}

bool SCanvas::BuildSourceZXDiff(int32_t Frame, FSourceZXDiff& Output) const
{
	// Check whether this canvas has a supported source file to compare.
	if (!CanReloadFromSource())
	{
		return false;
	}

	FSourceZXDiff Result;
	// Check which source format supplies the temporary ZX data.
	if (ImageFormat == EImageFormat::Aseprite)
	{
		// Convert the loaded source frame with its assigned layers and no saved ZX data.
		if (!BuildAsepriteFrameZXData(Frame, Result.Ink.SourceData, Result.Attribute.SourceData, Result.Mask.SourceData, false))
		{
			return false;
		}
		Result.Width = Width;
		Result.Height = Height;
		Result.Frame = Frame;
	}
	else
	{
		std::vector<uint8_t> IndexedData;
		// Convert the PNG source independently of the current canvas data.
		if (!BuildPNGSourceZXData(Result.Width, Result.Height, IndexedData, Result.Ink.SourceData, Result.Attribute.SourceData, Result.Mask.SourceData))
		{
			return false;
		}
	}

	auto LoadSavedData = [this, Frame](const char* Extension, FZXDataDiff& Diff) -> void
	{
		std::filesystem::path DataPath;
		// Check whether the saved ZX filename must include an Aseprite frame index.
		if (ImageFormat == EImageFormat::Aseprite)
		{
			DataPath = GetAsepriteFrameOverridePath(Frame, Extension);
		}
		else
		{
			// Replace the PNG extension with the corresponding ZX data extension.
			DataPath = SourcePathFile;
			DataPath.replace_extension(Extension);
			DataPath = IO::NormalizePath(std::filesystem::absolute(DataPath));
		}

		// Read the saved file size to distinguish missing, empty and inaccessible files.
		const uintmax_t FileSize = std::filesystem::file_size(DataPath, Diff.Error);
		// Check whether the file size could be read before loading its contents.
		if (Diff.Error)
		{
			Diff.State = Diff.Error == std::errc::no_such_file_or_directory ? FZXDataDiff::EState::Missing : FZXDataDiff::EState::ReadError;
			return;
		}

		// Check whether the saved file has any bytes to load.
		if (FileSize > 0)
		{
			// Load the saved bytes without replacing the source conversion.
			Diff.Error = IO::LoadBinaryData(Diff.SavedData, DataPath);
			// Check whether all saved bytes were read successfully.
			if (Diff.Error)
			{
				// Discard partial data so it cannot be used as a complete saved version.
				Diff.SavedData.clear();
				Diff.State = Diff.Error == std::errc::no_such_file_or_directory ? FZXDataDiff::EState::Missing : FZXDataDiff::EState::ReadError;
				return;
			}
		}

		// Check whether the two versions have matching byte positions to compare.
		if (Diff.SavedData.size() != Diff.SourceData.size())
		{
			Diff.State = FZXDataDiff::EState::SizeMismatch;
			return;
		}

		Diff.State = FZXDataDiff::EState::Equal;
	};

	// Load the three saved components before comparing complete PNG cells.
	LoadSavedData(".ink", Result.Ink);
	LoadSavedData(".attr", Result.Attribute);
	LoadSavedData(".mask", Result.Mask);
	if (ImageFormat == EImageFormat::PNG)
	{
		Result.FindEquivalentCells();
	}

	// Count differing bytes only in cells that can actually change the image.
	auto CountDifferences = [&Result](FZXDataDiff& Diff, bool bAttribute)
	{
		if (Diff.State != FZXDataDiff::EState::Equal)
		{
			return;
		}
		for (size_t Index = 0; Index < Diff.SourceData.size(); ++Index)
		{
			Diff.DifferentBytes += Diff.SavedData[Index] != Diff.SourceData[Index] && !Result.IsEquivalentByte(Index, bAttribute);
		}
		if (Diff.DifferentBytes > 0)
		{
			Diff.State = FZXDataDiff::EState::Different;
		}
	};
	CountDifferences(Result.Ink, false);
	CountDifferences(Result.Attribute, true);
	CountDifferences(Result.Mask, false);
	Output = std::move(Result);
	return true;
}

bool SCanvas::ReadSCR(const std::filesystem::path& FilePath, std::vector<uint8_t>& ScreenData)
{
	// Reject anything other than a complete 6912-byte screen dump.
	std::error_code Error;
	if (std::filesystem::file_size(FilePath, Error) != CodeGenerator::ZX_SCREEN_SIZE || Error ||
		IO::LoadBinaryData(ScreenData, FilePath) || ScreenData.size() != CodeGenerator::ZX_SCREEN_SIZE)
	{
		LOG_ERROR("[ReadSCR] Failed to read a 6912-byte screen from '{}'.", FilePath.string());
		return false;
	}
	return true;
}

void SCanvas::ApplySCR(const std::vector<uint8_t>& ScreenData)
{
	// Restore linear bitmap rows and copy attributes unchanged from ZX screen memory.
	Width = 256;
	Height = 192;
	ZXColorView->InkData.resize(CodeGenerator::ZX_PIXEL_SIZE);
	for (int32_t Index = 0; Index < CodeGenerator::ZX_PIXEL_SIZE; ++Index)
	{
		ZXColorView->InkData[Index] = ScreenData[GetZXScreenPixelOffset(Index)];
	}
	ZXColorView->AttributeData.assign(ScreenData.begin() + CodeGenerator::ZX_PIXEL_SIZE, ScreenData.end());

	// SCR has no separate mask, so every imported pixel is opaque.
	ZXColorView->MaskData.assign(CodeGenerator::ZX_PIXEL_SIZE, 0xFF);
	ConvertZXDataToIndexed(Width, Height, ZXColorView->InkData, ZXColorView->AttributeData,
		ZXColorView->MaskData, ZXColorView->IndexedData);
	// Source uses palette index zero for transparency, but black in SCR is opaque.
	std::replace(ZXColorView->IndexedData.begin(), ZXColorView->IndexedData.end(), EZXColor::Transparent, EZXColor::Black_);
}

bool SCanvas::CanExportSCR() const
{
	// Check for the 6144 bitmap bytes and 768 attribute bytes stored in a standard SCR.
	return ZXColorView && Width == 256 && Height == 192 &&
		ZXColorView->InkData.size() == CodeGenerator::ZX_PIXEL_SIZE &&
		ZXColorView->AttributeData.size() == CodeGenerator::ZX_ATTRIBUTE_SIZE;
}

bool SCanvas::SaveAs(const std::filesystem::path& FilePath)
{
	// Check the selected file format before writing the canvas.
	const std::filesystem::path Extension = FilePath.extension();
	const bool bSaveSCR = Extension == L".scr";
	if (!bSaveSCR && Extension != L".png")
	{
		return false;
	}

	// Save the ZX screen for SCR and the displayed representation for PNG.
	const bool bSource = !bSaveSCR && (OptionsFlags[0] & FCanvasOptionsFlags::Source);
	const bool bSaved = bSaveSCR ? ExportSCR(FilePath) : ExportPNG(FilePath, bSource);
	if (!bSaved)
	{
		return false;
	}

	// Bind the first saved file and mark the saved representation clean when writing to that path.
	if (ImageFormat == EImageFormat::Create && (SourcePathFile.empty() || SourcePathFile == FilePath))
	{
		SourcePathFile = FilePath;
		if (bSource)
		{
			bSourceDirty = false;
		}
		else
		{
			bIPMDirty = false;
		}
	}
	return true;
}

bool SCanvas::ExportPNG(const std::filesystem::path& FilePath, bool bSource) const
{
	// Check for a loaded canvas before reading the current frame.
	if (!ZXColorView || Width <= 0 || Height <= 0)
	{
		return false;
	}

	constexpr int32_t Channels = 4;
	const size_t PixelCount = static_cast<size_t>(Width) * Height;
	std::vector<uint32_t> RGBA;
	const void* Pixels = nullptr;

	// Preserve the original Aseprite colors when the source frame has no canvas edits.
	if (bSource && !bSourceDirty && AsepriteSprite && AsepriteSprite->IsValid() &&
		SelectedSpritesFrame >= 0 && SelectedSpritesFrame < static_cast<int32_t>(AsepriteSprite->Frames.size()))
	{
		const auto& Frame = AsepriteSprite->Frames[SelectedSpritesFrame];
		if (Frame.size() == PixelCount * Channels)
		{
			Pixels = Frame.data();
		}
	}

	// Convert the selected canvas representation to RGBA at its original size.
	if (!Pixels)
	{
		if (bSource)
		{
			if (ZXColorView->IndexedData.size() != PixelCount)
			{
				return false;
			}
			UI::ZXIndexColorToRGBA(RGBA, ZXColorView->IndexedData, Width, Height);
		}
		else
		{
			std::vector<uint8_t> IndexedData;
			ConvertZXDataToIndexed(Width, Height, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData, IndexedData);
			UI::ZXIndexColorToRGBA(RGBA, IndexedData, Width, Height);
		}
		Pixels = RGBA.data();
	}

	// Encode in memory so the file is opened through a Unicode filesystem path.
	std::vector<uint8_t> PNG;
	const auto WritePNG = [](void* Context, void* Data, int Size)
	{
		auto& Bytes = *static_cast<std::vector<uint8_t>*>(Context);
		const auto* Begin = static_cast<const uint8_t*>(Data);
		Bytes.insert(Bytes.end(), Begin, Begin + Size);
	};
	return stbi_write_png_to_func(WritePNG, &PNG, Width, Height, Channels, Pixels, Width * Channels) &&
		!IO::SaveBinaryData(PNG, FilePath, false);
}

bool SCanvas::ExportSCR(const std::filesystem::path& FilePath) const
{
	// Check that the selected canvas can still be represented as a complete ZX screen.
	if (!CanExportSCR())
	{
		return false;
	}

	// Reorder linear bitmap rows into ZX screen memory and append the attribute plane.
	std::vector<uint8_t> ScreenData(CodeGenerator::ZX_SCREEN_SIZE);
	for (int32_t Index = 0; Index < CodeGenerator::ZX_PIXEL_SIZE; ++Index)
	{
		ScreenData[GetZXScreenPixelOffset(Index)] = ZXColorView->InkData[Index];
	}
	std::copy(ZXColorView->AttributeData.begin(), ZXColorView->AttributeData.end(), ScreenData.begin() + CodeGenerator::ZX_PIXEL_SIZE);
	return !IO::SaveBinaryData(ScreenData, FilePath, false);
}

bool SCanvas::SaveSource(const std::filesystem::path& SavePath, const std::filesystem::path& SaveName)
{
	if (ImageFormat == EImageFormat::Aseprite)
	{
		UpdateAsepriteFrameFromSource();
		return false; // ToDo: save *.aseprite
	}

	std::vector<uint32_t> RGBA;
	UI::ZXIndexColorToRGBA(RGBA, ZXColorView->IndexedData, Width, Height);

	const std::filesystem::path PNGFilePath = IO::NormalizePath(SavePath / std::format("{}.png", SaveName.string()));
	constexpr int32_t Channels = 4;
	if (!stbi_write_png(PNGFilePath.string().c_str(), Width, Height, Channels, RGBA.data(), Width * Channels))
	{
		std::cerr << "Failed to write PNG!" << std::endl;
		LOG_ERROR("[{}]\t Failed to write PNG!", (__FUNCTION__));
		return false;
	}
	return true;
}

bool SCanvas::SaveIPM(const std::filesystem::path& SavePath, const std::filesystem::path& SaveName)
{
	if (ImageFormat == EImageFormat::Aseprite)
	{
		return SaveAsepriteFrameOverride(SelectedSpritesFrame, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
	}

	bool bSaved = true;
	if (ZXColorView->InkData.size() > 0)
	{
		const std::filesystem::path InkDataFilePath = IO::NormalizePath(std::filesystem::absolute(SavePath / std::format("{}.ink", SaveName.string())));
		bSaved &= !IO::SaveBinaryData(ZXColorView->InkData, InkDataFilePath, false);
	}

	if (ZXColorView->AttributeData.size() > 0)
	{
		const std::filesystem::path AttributeDataFilePath = IO::NormalizePath(std::filesystem::absolute(SavePath / std::format("{}.attr", SaveName.string())));
		bSaved &= !IO::SaveBinaryData(ZXColorView->AttributeData, AttributeDataFilePath, false);
	}

	if (ZXColorView->MaskData.size() > 0)
	{
		const std::filesystem::path MaskDataFilePath = IO::NormalizePath(std::filesystem::absolute(SavePath / std::format("{}.mask", SaveName.string())));
		bSaved &= !IO::SaveBinaryData(ZXColorView->MaskData, MaskDataFilePath, false);
	}

	if (!bSaved)
	{
		LOG_ERROR("[{}]\t Failed to save one or more IPM override files.", (__FUNCTION__));
	}
	return bSaved;
}

bool SCanvas::Load(const std::filesystem::path& LoadPath, const std::filesystem::path& LoadName, bool bLoadImage /*= true*/)
{
	if (bLoadImage)
	{
		uint8_t* ImageData = FImageBase::LoadToMemory(SourcePathFile, Width, Height);
		UI::QuantizeToZX(ImageData, Width, Height, 4, ZXColorView->IndexedData, TransparentColor);
		UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height, true);
		ConversionToZX(ConversationSettings);
		FImageBase::ReleaseLoadedIntoMemory(ImageData);
	}

	// ink
	{
		std::filesystem::path InkDataFilePath = IO::NormalizePath(std::filesystem::absolute(LoadPath / std::format("{}.ink", LoadName.string())));
		IO::LoadBinaryData(ZXColorView->InkData, InkDataFilePath);
	}

	// attribute
	{
		std::filesystem::path AttributeDataFilePath = IO::NormalizePath(std::filesystem::absolute(LoadPath / std::format("{}.attr", LoadName.string())));
		IO::LoadBinaryData(ZXColorView->AttributeData, AttributeDataFilePath);
	}

	// mask
	{
		std::filesystem::path MaskDataFilePath = IO::NormalizePath(std::filesystem::absolute(LoadPath / std::format("{}.mask", LoadName.string())));
		IO::LoadBinaryData(ZXColorView->MaskData, MaskDataFilePath);
	}

	return true;
}

void SCanvas::ConversionToZX(const UI::FConversationSettings& Settings)
{
	UI::ZXIndexColorToZXAttributeColor(ZXColorView->IndexedData, Width, Height, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData, Settings);
	UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height);
}

void SCanvas::ConversionToCanvas(const UI::FConversationSettings& Settings)
{
	UI::ZXAttributeColorToZXIndexColor(ZXColorView->Image, Width, Height, 
		ZXColorView->IndexedData, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData, 
		AsepriteSprite && !AsepriteSprite->InkLayer.empty());
}

bool SCanvas::UpdateAsepriteFrameFromSource()
{
	if (!AsepriteSprite ||
		SelectedSpritesFrame < 0 ||
		SelectedSpritesFrame >= static_cast<int32_t>(AsepriteSprite->Frames.size()))
	{
		return false;
	}

	std::vector<uint32_t> RGBA;
	UI::ZXIndexColorToRGBA(RGBA, ZXColorView->IndexedData, Width, Height);
	std::vector<uint8_t>& Frame = AsepriteSprite->Frames[SelectedSpritesFrame];
	Frame.resize(RGBA.size() * sizeof(uint32_t));
	std::memcpy(Frame.data(), RGBA.data(), Frame.size());
	return true;
}

std::filesystem::path SCanvas::GetSpriteSourcePath() const
{
	// Keep sprites linked to the name used before a new canvas received a file path.
	return ImageFormat == EImageFormat::Create || SourcePathFile.empty()
		? std::filesystem::path(GetWindowWName())
		: SourcePathFile;
}

void SCanvas::NotifySpritesUpdated(
	int32_t Frame,
	const std::vector<uint8_t>& IndexedData,
	const std::vector<uint8_t>& InkData,
	const std::vector<uint8_t>& AttributeData,
	const std::vector<uint8_t>& MaskData)
{
	FEvent_Sprite Event;
	Event.Tag = FEventTag::UpdateSpriteTag;
	Event.CanvasWidth = Width;
	Event.CanvasHeight = Height;
	Event.SourcePathFile = GetSpriteSourcePath();
	Event.IndexedData = IndexedData;
	Event.InkData = InkData;
	Event.AttributeData = AttributeData;
	Event.MaskData = MaskData;
	Event.AsepriteIndex = Frame;
	if (ImageFormat == EImageFormat::Aseprite && AsepriteSprite)
	{
		Event.InkLayer = AsepriteSprite->InkLayer;
		Event.AttributeLayer = AsepriteSprite->AttributeLayer;
		Event.MaskLayer = AsepriteSprite->MaskLayer;
	}
	SendEvent(Event);
}

void SCanvas::Set_PixelToCanvas(const ImVec2& Position, uint8_t ButtonIndex)
{
	const uint8_t ColorIndex = ButtonColor[ButtonIndex];
	ImVec2 DrawPosition = Position;
	// Treat an attribute cell as one XOR target while the pointer moves inside it.
	if (OptionsFlags[0] == FCanvasOptionsFlags::Attribute && ButtonAttributeOperation[ButtonIndex] == EPixelOperation::Xor)
	{
		DrawPosition = ImVec2((float)((int32_t)Position.x & ~7), (float)((int32_t)Position.y & ~7));
	}

	// Check whether this pixel already received the same button color.
	if (LastSetPixelPosition == DrawPosition &&
		LastSetButtonIndex == ButtonIndex &&
		LastSetPixelColorIndex == ColorIndex)
	{
		return;
	}

	LastSetPixelPosition = DrawPosition;
	LastSetButtonIndex = ButtonIndex;
	LastSetPixelColorIndex = ColorIndex;

	// Create the operation using the selected mouse button color.
	FPixelToCanvas Pixel = GetBrushOperation(ButtonIndex);
	// Pencil edits the mask only in the standalone mask mode.
	Pixel.bWriteMask = Pixel.Canvas == FCanvasOptionsFlags::Mask;
	Pixel.Position.push_back(DrawPosition);
	Pixel.Color.push_back(ColorIndex);

	UndoQueue.SetWithUndo(std::make_shared<Undo::TAction<FPixelToCanvas>>(
		std::bind(&ThisClass::UndoSwapPixel, this, std::placeholders::_1), Pixel));
}

FPixelToCanvas SCanvas::GetBrushOperation(uint8_t ButtonIndex) const
{
	FPixelToCanvas Pixel;
	Pixel.Canvas = OptionsFlags[0];
	Pixel.PixelOperation = ButtonPixelOperation[ButtonIndex];

	// Standalone pixels always have a bit operation, even if a combined mode selected None.
	if (Pixel.Canvas == FCanvasOptionsFlags::Ink && Pixel.PixelOperation == EPixelOperation::None)
	{
		Pixel.PixelOperation = ButtonIndex == 0 ? EPixelOperation::Set : EPixelOperation::Res;
	}
	// Record the selected standalone attribute operation for drawing and undo.
	if (Pixel.Canvas == FCanvasOptionsFlags::Attribute)
	{
		Pixel.PixelOperation = ButtonAttributeOperation[ButtonIndex];
	}

	// Resolve the shared mask preset into this stroke's actual bit operation.
	if (Pixel.Canvas == FCanvasOptionsFlags::Mask)
	{
		Pixel.PixelOperation = MaskOperation == EPixelOperation::Xor ? EPixelOperation::Xor :
			(ButtonIndex == 0 ? EPixelOperation::Set : EPixelOperation::Res);
	}

	// Copy this button's Ink, Paper and brightness together with shared Flash.
	for (uint8_t Index = 0; Index < ESubcolor::MAX; ++Index)
	{
		Pixel.Subcolor[Index] = Index <= ESubcolor::Bright ? ButtonSubcolor[ButtonIndex][Index] : Subcolor[Index];
	}
	return Pixel;
}

void SCanvas::UpdateCursorColor()
{
	// Follow the primary Ink in ZX mode and the primary palette color in Source.
	const uint8_t ColorIndex = IsIPMMode() ? ButtonSubcolor[0][ESubcolor::Ink] : ButtonColor[0];
	ZXColorView->CursorColor = UI::ToVec4(UI::ZXSpectrumColorRGBA[ColorIndex]);
}

void SCanvas::InvertZXDataInRect(
	std::vector<uint8_t>& InkData,
	std::vector<uint8_t>& AttributeData,
	const ImRect& Rect,
	bool bInvertPixels,
	bool bInvertAttributes) const
{
	// Clip the selection to the complete ZX cells stored by the canvas.
	const int32_t BoundaryX = Width >> 3;
	const int32_t ZXWidth = BoundaryX << 3;
	const int32_t ZXHeight = (Height >> 3) << 3;
	const int32_t MinX = ImClamp(static_cast<int32_t>(floorf(Rect.Min.x)), 0, ZXWidth);
	const int32_t MinY = ImClamp(static_cast<int32_t>(floorf(Rect.Min.y)), 0, ZXHeight);
	const int32_t MaxX = ImClamp(static_cast<int32_t>(ceilf(Rect.Max.x)), 0, ZXWidth);
	const int32_t MaxY = ImClamp(static_cast<int32_t>(ceilf(Rect.Max.y)), 0, ZXHeight);
	if (BoundaryX <= 0 || MinX >= MaxX || MinY >= MaxY)
	{
		return;
	}

	if (bInvertPixels)
	{
		for (int32_t Y = MinY; Y < MaxY; ++Y)
		{
			for (int32_t X = MinX; X < MaxX; ++X)
			{
				const int32_t PixelIndex = Y * BoundaryX + (X >> 3);
				if (PixelIndex >= 0 && PixelIndex < static_cast<int32_t>(InkData.size()))
				{
					InkData[PixelIndex] ^= static_cast<uint8_t>(1 << (7 - (X & 7)));
				}
			}
		}
	}

	if (bInvertAttributes)
	{
		const int32_t MinAttributeX = MinX >> 3;
		const int32_t MinAttributeY = MinY >> 3;
		const int32_t MaxAttributeX = (MaxX + 7) >> 3;
		const int32_t MaxAttributeY = (MaxY + 7) >> 3;
		for (int32_t AttributeY = MinAttributeY; AttributeY < MaxAttributeY; ++AttributeY)
		{
			for (int32_t AttributeX = MinAttributeX; AttributeX < MaxAttributeX; ++AttributeX)
			{
				const int32_t AttributeIndex = AttributeY * BoundaryX + AttributeX;
				if (AttributeIndex < 0 || AttributeIndex >= static_cast<int32_t>(AttributeData.size()))
				{
					continue;
				}

				const uint8_t Attribute = AttributeData[AttributeIndex];
				AttributeData[AttributeIndex] = static_cast<uint8_t>(
					(Attribute & 0xC0) |
					((Attribute & 0x07) << 3) |
					((Attribute >> 3) & 0x07));
			}
		}
	}
}

bool SCanvas::ApplyFrameInversion()
{
	FrameInversionError.clear();
	if (!bInvertFramePixels && !bInvertFrameAttributes)
	{
		return false;
	}
	if (FrameInversionRect.GetWidth() <= 0.0f || FrameInversionRect.GetHeight() <= 0.0f)
	{
		FrameInversionError = "Сначала выделите область на Canvas.";
		return false;
	}

	// Apply the inversion to the working ZX data on a single-image canvas.
	if (ImageFormat != EImageFormat::Aseprite)
	{
		InvertZXDataInRect(
			ZXColorView->InkData,
			ZXColorView->AttributeData,
			FrameInversionRect,
			bInvertFramePixels,
			bInvertFrameAttributes);
		// Display the edited ZX data when the source image was visible.
		if (OptionsFlags[0] & FCanvasOptionsFlags::Source)
		{
			OptionsFlags[0] = FCanvasOptionsFlags::Ink | FCanvasOptionsFlags::Attribute | FCanvasOptionsFlags::Mask;
		}
		bIPMDirty = true;
		bNeedConvertZXToCanvas = true;
		bRefreshCanvas = true;
		return true;
	}

	// Check that the Aseprite frame data is available before saving overrides.
	if (!AsepriteSprite || !AsepriteSprite->IsValid())
	{
		FrameInversionError = "Нет загруженной анимации Aseprite.";
		return false;
	}

	if (bIPMDirty && !SaveAsepriteFrameOverride(
		SelectedSpritesFrame,
		ZXColorView->InkData,
		ZXColorView->AttributeData,
		ZXColorView->MaskData))
	{
		FrameInversionError = "Не удалось сохранить текущие изменения кадра.";
		return false;
	}

	const int32_t FirstFrame = bInvertAllFrames ? 0 : SelectedSpritesFrame;
	const int32_t LastFrame = bInvertAllFrames
		? static_cast<int32_t>(AsepriteSprite->Frames.size())
		: SelectedSpritesFrame + 1;

	for (int32_t Frame = FirstFrame; Frame < LastFrame; ++Frame)
	{
		std::vector<uint8_t> InkData;
		std::vector<uint8_t> AttributeData;
		std::vector<uint8_t> MaskData;
		if (!BuildAsepriteFrameZXData(Frame, InkData, AttributeData, MaskData))
		{
			FrameInversionError = std::format("Не удалось подготовить кадр {}.", Frame);
			return false;
		}

		InvertZXDataInRect(
			InkData,
			AttributeData,
			FrameInversionRect,
			bInvertFramePixels,
			bInvertFrameAttributes);
		if (!SaveAsepriteFrameOverride(Frame, InkData, AttributeData, MaskData))
		{
			FrameInversionError = std::format("Не удалось сохранить кадр {}.", Frame);
			return false;
		}

		std::vector<uint8_t> IndexedData;
		ConvertZXDataToIndexed(
			Width,
			Height,
			InkData,
			AttributeData,
			MaskData,
			IndexedData);
		NotifySpritesUpdated(Frame, IndexedData, InkData, AttributeData, MaskData);
	}

	bIPMDirty = false;
	bNeedConvertZXToCanvas = true;
	LastRebuiltSpriteFrame = INDEX_NONE;
	bFroceRebuiltSpriteFrame = true;
	bRefreshCanvas = true;
	return true;
}

void SCanvas::ChangeFrameMode(EFrameMode::Type NewFrameMode)
{
	if (FrameMode == NewFrameMode)
	{
		return;
	}
	FrameMode = NewFrameMode;

	bRefreshCanvas = true;
}

void SCanvas::RebuildCanvasFromAseprite(int32_t Frame /*= 0*/)
{
	const bool bInk = OptionsFlags[0] & FCanvasOptionsFlags::Ink;
	const bool bMask = OptionsFlags[0] & FCanvasOptionsFlags::Mask;
	const bool bPaper = OptionsFlags[0] & FCanvasOptionsFlags::Attribute;
	const bool bSource = OptionsFlags[0] & FCanvasOptionsFlags::Source;
	const bool bTransparentPaper = AsepriteSprite && !AsepriteSprite->InkLayer.empty();
	const bool bDifference = FrameMode == EFrameMode::Difference || FrameMode == EFrameMode::ReverseDifference;
	const bool bReverseDifference = FrameMode == EFrameMode::ReverseDifference;
	const bool bValidAsepriteFrame = AsepriteSprite &&
		AsepriteSprite->IsValid() &&
		Frame >= 0 &&
		Frame < static_cast<int32_t>(AsepriteSprite->Frames.size());
	const bool bRebuildFrame = bValidAsepriteFrame &&
		(bFroceRebuiltSpriteFrame || LastRebuiltSpriteFrame != Frame);

	if (bRebuildFrame)
	{
		ResetEraserStroke();
		ResetInvertStroke();
		// Invalidate merge snapshots when another frame or layer state is loaded.
		++ZXDataGeneration;
		UI::QuantizeToZX(AsepriteSprite->Frames[Frame].data(), Width, Height, 4, ZXColorView->IndexedData, TransparentColor);
		UI::ZXIndexColorToZXAttributeColor(
			ZXColorView->IndexedData,
			Width, Height,
			ZXColorView->InkData,
			ZXColorView->AttributeData,
			ZXColorView->MaskData,
			ConversationSettings);
		LoadAsepriteFrameOverride(Frame, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
		ApplyAsepriteLayerOverrides(Frame, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
		LastRebuiltSpriteFrame = Frame;
	}

	if (bValidAsepriteFrame && bDifference && Frame != 0)
	{
		if (bSource)
		{
			std::vector<uint8_t> CurrentInkData;
			std::vector<uint8_t> CurrentAttributeData;
			std::vector<uint8_t> CurrentMaskData;
			std::vector<uint8_t> PreviousInkData;
			std::vector<uint8_t> PreviousAttributeData;
			std::vector<uint8_t> PreviousMaskData;
			if (BuildAsepriteFrameZXData(Frame, CurrentInkData, CurrentAttributeData, CurrentMaskData) &&
				BuildAsepriteFrameZXData(Frame - 1, PreviousInkData, PreviousAttributeData, PreviousMaskData))
			{
				std::vector<uint8_t> CurrentFrameIndexedData;
				std::vector<uint8_t> PreviousFrameIndexedData;
				ConvertZXDataToIndexed(Width, Height, CurrentInkData, CurrentAttributeData, CurrentMaskData, CurrentFrameIndexedData);
				ConvertZXDataToIndexed(Width, Height, PreviousInkData, PreviousAttributeData, PreviousMaskData, PreviousFrameIndexedData);

				std::vector<uint8_t> DifferenceIndexedData(CurrentFrameIndexedData.size());
				for (int32_t Index = 0; Index < static_cast<int32_t>(DifferenceIndexedData.size()); ++Index)
				{
					const uint8_t CurrentColor = CurrentFrameIndexedData[Index];
					const uint8_t PreviousColor = PreviousFrameIndexedData[Index];
					DifferenceIndexedData[Index] = CurrentColor != PreviousColor
						? (bReverseDifference ? PreviousColor : CurrentColor)
						: EZXColor::Transparent;
				}
				UI::ZXIndexColorToImage(ZXColorView->Image, DifferenceIndexedData, Width, Height);
			}
		}
		else
		{
			std::vector<uint8_t> DifferenceInkData(ZXColorView->InkData.size());
			std::vector<uint8_t> DifferenceAttributeData(ZXColorView->AttributeData.size());
			std::vector<uint8_t> DifferenceMaskData(ZXColorView->MaskData.size());
			if (FrameDifferenceZXColor(Frame, DifferenceInkData, DifferenceAttributeData, DifferenceMaskData, bReverseDifference))
			{
				UI::ZXAttributeColorToImage(
					ZXColorView->Image,
					Width, Height,
					(bTransparentMask || bInk) ? DifferenceInkData.data() : nullptr,
					(bTransparentMask || bPaper) ? DifferenceAttributeData.data() : nullptr,
					bMask ? DifferenceMaskData.data() : nullptr,
					false, nullptr, true,
					bTransparentMask,
					bTransparentPaper);
			}
		}
		bFroceRebuiltSpriteFrame = false;
		return;
	}

	if (bSource)
	{
		// Check whether the original Aseprite colors can be displayed without hiding source edits.
		if (bValidAsepriteFrame && FrameMode == EFrameMode::None && !bSourceDirty)
		{
			// Update the texture from the composed frame with its original colors and alpha.
			FImageBase::Get().UpdateTexture(
				ZXColorView->Image.Handle,
				AsepriteSprite->Frames[Frame].data());
		}
		else
		{
			UI::ZXIndexColorToImage(ZXColorView->Image, ZXColorView->IndexedData, Width, Height);
		}
	}
	else
	{
		DrawZXCanvasImage(ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
	}
	bFroceRebuiltSpriteFrame = false;
}

void SCanvas::DrawZXCanvasImage(const std::vector<uint8_t>& InkData,
	const std::vector<uint8_t>& AttributeData, const std::vector<uint8_t>& MaskData)
{
	const bool bInk = OptionsFlags[0] & FCanvasOptionsFlags::Ink;
	const bool bMask = OptionsFlags[0] & FCanvasOptionsFlags::Mask;
	const bool bPaper = OptionsFlags[0] & FCanvasOptionsFlags::Attribute;
	const bool bTransparentPaper = AsepriteSprite && !AsepriteSprite->InkLayer.empty();

	if (bAttributeClash && FrameMode == EFrameMode::None)
	{
		std::vector<uint8_t> FinalZXIndexedData;
		ConvertZXDataToIndexed(
			Width,
			Height,
			InkData,
			AttributeData,
			MaskData,
			FinalZXIndexedData);

		// Black and Transparent share index 0. Canonicalize opaque black so it
		// compares equal to the opaque black produced by source quantization.
		const int32_t BoundaryX = Width >> 3;
		for (int32_t Y = 0; Y < Height; ++Y)
		{
			for (int32_t X = 0; X < Width; ++X)
			{
				const int32_t ByteX = X >> 3;
				if (ByteX >= BoundaryX)
				{
					continue;
				}
				const size_t MaskIndex = static_cast<size_t>(Y) * BoundaryX + ByteX;
				const size_t PixelIndex = static_cast<size_t>(Y) * Width + X;
				const uint8_t PixelBit = static_cast<uint8_t>(1 << (7 - (X & 7)));
				if (MaskIndex < MaskData.size() &&
					PixelIndex < FinalZXIndexedData.size() &&
					(MaskData[MaskIndex] & PixelBit) != 0 &&
					FinalZXIndexedData[PixelIndex] == EZXColor::Black)
				{
					FinalZXIndexedData[PixelIndex] = EZXColor::Black_;
				}
			}
		}

		if (bLastAttributeClashPhase)
		{
			const size_t PixelCount = min(FinalZXIndexedData.size(), ZXColorView->IndexedData.size());
			for (size_t PixelIndex = 0; PixelIndex < PixelCount; ++PixelIndex)
			{
				if (ZXColorView->IndexedData[PixelIndex] != FinalZXIndexedData[PixelIndex])
				{
					FinalZXIndexedData[PixelIndex] = ZXColorView->IndexedData[PixelIndex];
				}
			}
		}

		UI::ZXIndexColorToImage(ZXColorView->Image, FinalZXIndexedData, Width, Height);
		return;
	}

	UI::ZXAttributeColorToImage(
		ZXColorView->Image,
		Width, Height,
		(bTransparentMask || bInk) ? InkData.data() : nullptr,
		(bTransparentMask || bPaper) ? AttributeData.data() : nullptr,
		bMask ? MaskData.data() : nullptr,
		false, nullptr, true,
		bTransparentMask,
		bTransparentPaper);
}

bool SCanvas::FrameDifferenceZXColor(
	int32_t Frame,
	std::vector<uint8_t>& OutputDifference_InkData,
	std::vector<uint8_t>& OutputDifference_AttributeData,
	std::vector<uint8_t>& OutputDifference_MaskData,
	bool bReverse)
{
	// current frame
	std::vector<uint8_t> CurrentFrame_InkData;
	std::vector<uint8_t> CurrentFrame_AttributeData;
	std::vector<uint8_t> CurrentFrame_MaskData;
	if (!BuildAsepriteFrameZXData(
		Frame,
		CurrentFrame_InkData,
		CurrentFrame_AttributeData,
		CurrentFrame_MaskData))
	{
		return false;
	}

	if (Frame == 0)
	{
		OutputDifference_InkData = CurrentFrame_InkData;
		OutputDifference_AttributeData = CurrentFrame_AttributeData;
		OutputDifference_MaskData = CurrentFrame_MaskData;
		return true;
	}

	// previous frame
	std::vector<uint8_t> PreviousFrame_InkData;
	std::vector<uint8_t> PreviousFrame_AttributeData;
	std::vector<uint8_t> PreviousFrame_MaskData;
	if (!BuildAsepriteFrameZXData(
		Frame - 1,
		PreviousFrame_InkData,
		PreviousFrame_AttributeData,
		PreviousFrame_MaskData))
	{
		return false;
	}


	const int32_t Boundary_X = Width >> 3;

	const int32_t Size_6912 = Boundary_X * Height;
	for (int32_t Index = 0; Index < Size_6912; ++Index)
	{
		// ink
		const uint8_t Current_InkData = CurrentFrame_InkData[Index];
		const uint8_t Previous_InkData = PreviousFrame_InkData[Index];
		const bool bDifference_Ink = Current_InkData ^ Previous_InkData;

		OutputDifference_InkData[Index] = bDifference_Ink
			? (bReverse ? Previous_InkData : Current_InkData)
			: EZXColor::Transparent;
		OutputDifference_MaskData[Index] = bDifference_Ink ? 0xFF : 0x00;

		// attribute
		const int32_t bx = Index % Boundary_X;
		const int32_t by = (Index / Boundary_X) / 8;
		const int32_t Index_Attribute = by * Boundary_X + bx;
		const uint8_t Current_AttributeData = CurrentFrame_AttributeData[Index_Attribute];
		const uint8_t Previous_AttributeData = PreviousFrame_AttributeData[Index_Attribute];
		const bool bDifference_Attribute = Current_AttributeData ^ Previous_AttributeData;

		OutputDifference_AttributeData[Index_Attribute] = bDifference_Attribute
			? (bReverse ? Previous_AttributeData : Current_AttributeData)
			: 0xFF;
	}

	return true;
}

void SCanvas::UndoSwapPixel(FPixelToCanvas& Param)
{
	// Use the mode recorded when this operation was created.
	if (Param.Canvas & FCanvasOptionsFlags::Source)
	{
		for (int32_t Index = (int32_t)Param.Color.size() - 1; Index >= 0; --Index)
		{
			const ImVec2& Position = Param.Position[Index];
			uint32_t& Color = Param.Color[Index];
			const uint32_t Offset = (uint32_t)Position.y * Width + (uint32_t)Position.x;
			std::swap(ZXColorView->IndexedData[Offset], (uint8_t&)Color);
		}
		bNeedConvertCanvasToZX = true;
		bSourceDirty = true;
	}
	else
	{
		bIPMDirty = true;
		SwapZXPixels(Param, ZXColorView->InkData, ZXColorView->AttributeData, ZXColorView->MaskData);
		bNeedConvertZXToCanvas = true;
	}
	bRefreshCanvas = true;
}

void SCanvas::SwapZXPixels(FPixelToCanvas& Param, std::vector<uint8_t>& InkData,
	std::vector<uint8_t>& AttributeData, std::vector<uint8_t>& MaskData) const
{
	// Use the palette recorded for this operation.
	const auto& Subcolor = Param.Subcolor;

	for (int32_t Index = (int32_t)Param.Color.size() - 1; Index >= 0 ; --Index)
	{
		const ImVec2& Position = Param.Position[Index];
		uint32_t& Color = Param.Color[Index];

		const int32_t Boundary_X = Width >> 3;
		const int32_t Boundary_Y = Height >> 3;

		const int32_t x = (uint32_t)Position.x;
		const int32_t y = (uint32_t)Position.y;

		const int32_t bx = x / 8;
		const int32_t dx = x % 8;
		const int32_t by = y / 8;
		const int32_t dy = y % 8;

		const int32_t InkMaskOffset = (by * 8 + dy) * Boundary_X + bx;
		uint8_t& Pixels = InkData[InkMaskOffset];
		// Preserve the original pixel byte for XOR before the undo exchange.
		const uint8_t _Pixels = Pixels;
		uint8_t& Mask = MaskData[InkMaskOffset];
		// Preserve the original mask byte for XOR before the undo exchange.
		const uint8_t _Mask = Mask;
		uint8_t& Attribute = AttributeData[by * Boundary_X + bx];
		uint8_t _Attribute = Attribute;

		// swap pixel color
		const uint8_t PixelBit = 1 << (7 - dx);
		const uint8_t Flags = Param.Canvas & ~FCanvasOptionsFlags::Source;

		// Keep pixels unchanged for None, including during undo and redo.
		if ((Flags & FCanvasOptionsFlags::Ink) && Param.PixelOperation != EPixelOperation::None)
		{
			uint8_t& PixelsByte = reinterpret_cast<uint8_t*>(&Color)[3];
			uint8_t Diff = (Pixels ^ PixelsByte) & PixelBit;
			Pixels ^= Diff;
			PixelsByte ^= Diff;
		}
		// Exchange the mask bit only for operations allowed to edit it.
		const bool bWriteMask = Param.bWriteMask && (Flags == FCanvasOptionsFlags::Mask ||
			((Flags & FCanvasOptionsFlags::Mask) && Subcolor[ESubcolor::Ink] != EZXColor::Transparent));
		if (bWriteMask)
		{
			uint8_t& MaskByte = reinterpret_cast<uint8_t*>(&Color)[2];
			uint8_t Diff = (Mask ^ MaskByte) & PixelBit;
			Mask ^= Diff;
			MaskByte ^= Diff;
		}
		// Save or restore the attribute whenever this operation can change it.
		if (Flags & FCanvasOptionsFlags::Attribute)
		{
			std::swap(Attribute, reinterpret_cast<uint8_t*>(&Color)[1]);
		}

		// set pixel color
		uint8_t& _Color = reinterpret_cast<uint8_t*>(&Color)[0];
		if (_Color != EZXColor::None)
		{
			// Apply the recorded pixel operation independently of the selected colors.
			if (Flags & FCanvasOptionsFlags::Ink)
			{
				switch (Param.PixelOperation)
				{
				case EPixelOperation::Set:
					Pixels |= PixelBit;
					break;
				case EPixelOperation::Res:
					Pixels &= ~PixelBit;
					break;
				case EPixelOperation::Xor:
					Pixels = _Pixels ^ PixelBit;
					break;
				case EPixelOperation::None:
					break;
				}
			}
			// Apply the resolved bit operation without using palette colors in standalone mask mode.
			if (bWriteMask && Flags == FCanvasOptionsFlags::Mask)
			{
				switch (Param.PixelOperation)
				{
				case EPixelOperation::Set:
					Mask |= PixelBit;
					break;
				case EPixelOperation::Res:
					Mask &= ~PixelBit;
					break;
				case EPixelOperation::Xor:
					Mask = _Mask ^ PixelBit;
					break;
				}
			}
			// Preserve the existing color-driven mask behavior in combined modes.
			else if (bWriteMask)
			{
				const uint8_t PixelBit = 1 << (7 - dx);
				const bool bOperation = _Color != EZXColor::Transparent;
				if (bOperation)
				{
					Mask |= PixelBit;										// set bit
				}
				else
				{
					Mask &= ~(PixelBit);									// reset bit
				}
			}
			// Write attributes only when this operation enables attribute editing.
			if (Flags & FCanvasOptionsFlags::Attribute)
			{
				// XOR in standalone attribute mode exchanges Ink/Paper and preserves Bright/Flash.
				if (Flags == FCanvasOptionsFlags::Attribute && Param.PixelOperation == EPixelOperation::Xor)
				{
					Attribute = (_Attribute & 0xc0) | ((_Attribute & 0x07) << 3) | ((_Attribute >> 3) & 0x07);
				}
				else
				{
					const bool bInkTransparent = Subcolor[ESubcolor::Ink] == EZXColor::Transparent;
					const bool bPaperTransparent = Subcolor[ESubcolor::Paper] == EZXColor::Transparent;
					const uint8_t InkColor = bInkTransparent ? (_Attribute & 0x07) : Subcolor[ESubcolor::Ink] & 0x07;
					const uint8_t PaperColor = bPaperTransparent ? ((_Attribute >> 3) & 0x07) : Subcolor[ESubcolor::Paper] & 0x07;

					// Resolve BRIGHT from the brush colors while preserving it in transparent view.
					const bool bCellBright = (_Attribute & 0x40) != 0;
					const bool bBright = bTransparentMask ? bCellBright :
						ResolveBrushBright(Subcolor[ESubcolor::Ink], Subcolor[ESubcolor::Paper], bCellBright);
					const bool bFlash = bTransparentMask ? (_Attribute & 0x80) : Subcolor[ESubcolor::Flash] == EZXColor::True;

					Attribute = (bFlash << 7) | (bBright << 6) | (PaperColor << 3) | InkColor;
				}
			}

			_Color = EZXColor::None;
		}
	}
}

bool SCanvas::SplitSpriteName(const std::string& Name, std::string& Base, int32_t& Number) const
{
	if (Name.empty())
	{
		return false;
	}

	int32_t Index = (int32_t)Name.size() - 1;

	// start from the end while there are numbers
	while (Index >= 0 && std::isdigit(static_cast<unsigned char>(Name[Index])))
	{
		--Index;
	}

	// if there are no numbers
	if (Index == (int32_t)Name.size() - 1)
	{
		Base = Name;
		Number = 0;
		return true;
	}

	Base = Name.substr(0, Index + 1);
	Number = std::stoi(Name.substr(Index + 1));

	return true;
}

std::vector<SCanvas::FSpriteNameOption> SCanvas::GetSpriteNameOptions() const
{
	std::map<std::string, FSpriteNameOption> OptionsByBase;

	for (const auto& [ID, Name] : SpriteNames)
	{
		int32_t Number;
		std::string Base;
		if (SplitSpriteName(Name, Base, Number))
		{
			FSpriteNameOption& Option = OptionsByBase[Base];
			Option.Base = Base;
			++Option.Count;
			Option.MaxNumber = max(Option.MaxNumber, Number);
		}
	}

	std::vector<FSpriteNameOption> Options;
	Options.reserve(OptionsByBase.size());
	for (auto& [Base, Option] : OptionsByBase)
	{
		Options.push_back(std::move(Option));
	}
	std::sort(Options.begin(), Options.end(),
		[](const FSpriteNameOption& Left, const FSpriteNameOption& Right)
		{
			if (Left.Count != Right.Count)
			{
				return Left.Count > Right.Count;
			}
			return Left.Base < Right.Base;
		});
	return Options;
}

std::string SCanvas::GetNextSpriteName(const std::vector<FSpriteNameOption>& Options, const std::string& Base /*= ""*/)
{
	const auto Selected = Base.empty()
		? Options.end()
		: std::find_if(Options.begin(), Options.end(), [&Base](const FSpriteNameOption& Option) { return Option.Base == Base; });
	if (Selected != Options.end())
	{
		return Selected->Base + std::to_string(Selected->MaxNumber + 1);
	}
	if (!Options.empty())
	{
		return Options.front().Base + std::to_string(Options.front().MaxNumber + 1);
	}
	if (!Base.empty())
	{
		return Base + "0";
	}
	else
	{
		return std::format("Sprite {}", ++SpriteCounter);
	}
}

CodeGenerator::FResult SCanvas::BuildCodeGenerationResult(const CodeGenerator::FOptions& Options, const std::string& LabelName, const CodeGenerator::FProgressInfo* Progress)
{
	CodeGenerator::FResult Result;
	CodeGenerator::FOptions EffectiveOptions = Options;
	auto HasFrameOverride = [this](int32_t Frame)
	{
		if (Frame < 0)
		{
			return false;
		}
		const std::filesystem::path InkPath = GetAsepriteFrameOverridePath(Frame, ".ink");
		const std::filesystem::path AttributePath = GetAsepriteFrameOverridePath(Frame, ".attr");
		const std::filesystem::path MaskPath = GetAsepriteFrameOverridePath(Frame, ".mask");
		return (!InkPath.empty() && std::filesystem::exists(InkPath)) ||
			(!AttributePath.empty() && std::filesystem::exists(AttributePath)) ||
			(!MaskPath.empty() && std::filesystem::exists(MaskPath));
	};
	EffectiveOptions.CurrentFrameOverride = HasFrameOverride(SelectedSpritesFrame);
	EffectiveOptions.PreviousFrameOverride = HasFrameOverride(SelectedSpritesFrame - 1);
	if (!Options.GeneratePixels && !Options.GenerateAttributes)
	{
		Result.Error = "Code generation: pixels and attributes are both disabled";
		return Result;
	}
	if (Options.ReverseFrameDifference && SelectedSpritesFrame == 0)
	{
		Result.Error = "Code generation: reverse difference requires frame 1 or later";
		return Result;
	}
	std::vector<uint8_t> Difference_InkData(CodeGenerator::ZX_PIXEL_SIZE);
	std::vector<uint8_t> Difference_AttributeData(CodeGenerator::ZX_ATTRIBUTE_SIZE);
	std::vector<uint8_t> Difference_MaskData(CodeGenerator::ZX_PIXEL_SIZE);
	if (!FrameDifferenceZXColor(
		SelectedSpritesFrame,
		Difference_InkData,
		Difference_AttributeData,
		Difference_MaskData,
		Options.ReverseFrameDifference))
	{
		Result.Error = std::format("Error: getting difference in ZX frame Color");
		return Result;
	}
	const std::string EffectiveLabelName = LabelName.empty() ? CodeGenerator::MakeFrameLabelName(SelectedSpritesFrame) : LabelName;
	return CodeGeneration(Difference_InkData, Difference_AttributeData, Difference_MaskData, EffectiveOptions, EffectiveLabelName, Progress);
}

CodeGenerator::FResult SCanvas::CodeGeneration(
	const std::vector<uint8_t>& InkData,
	const std::vector<uint8_t>& AttributeData,
	const std::vector<uint8_t>& MaskData,
	const CodeGenerator::FOptions& Options,
	const std::string& LabelName,
	const CodeGenerator::FProgressInfo* Progress)
{
	CodeGenerator::FResult Result;

	/*
	DirtyMask — это дифф-маска, то есть карта байтов, которые надо реально перезаписать.
		DirtyMask[i] = 1; // этот байт надо записать
		DirtyMask[i] = 0; // этот байт пропускаем
	*/
	// Пока прозрачности нет — DirtyMask пустой.
	std::vector<uint8_t> ScreenData(CodeGenerator::ZX_SCREEN_SIZE);
	std::vector<uint8_t> DirtyMask(CodeGenerator::ZX_SCREEN_SIZE);
	std::vector<uint8_t> PixelAllowedMask(CodeGenerator::ZX_PIXEL_SIZE, 1);
	std::vector<uint8_t> AttributeAllowedMask(CodeGenerator::ZX_ATTRIBUTE_SIZE, 1);

	int32_t SourceMinX = 0;
	int32_t SourceMinY = 0;
	int32_t SourceMaxX = 256;
	int32_t SourceMaxY = 192;
	CodeGenerator::FOptions EffectiveOptions = Options;
	EffectiveOptions.DestinationX = ImClamp(Options.DestinationX, 0, 255) & ~7;
	EffectiveOptions.DestinationY = ImClamp(Options.DestinationY, 0, 191);
	int32_t DestinationX = EffectiveOptions.DestinationX;
	int32_t DestinationY = EffectiveOptions.DestinationY;
	if (Options.ProjectSelection)
	{
		if (!ZXColorView || !ZXColorView->bVisibilityRectangleMarquee ||
			ZXColorView->RectangleMarqueeRect.GetWidth() <= 0.0f ||
			ZXColorView->RectangleMarqueeRect.GetHeight() <= 0.0f)
		{
			Result.Error = "Code generation: project selection requires an active canvas selection";
			return Result;
		}

		const ImRect& Selection = ZXColorView->RectangleMarqueeRect;
		SourceMinX = ImClamp(static_cast<int32_t>(floorf(Selection.Min.x)), 0, 255) & ~7;
		SourceMinY = ImClamp(static_cast<int32_t>(floorf(Selection.Min.y)), 0, 191);
		SourceMaxX = ImClamp((static_cast<int32_t>(ceilf(Selection.Max.x)) + 7) & ~7, 0, 256);
		SourceMaxY = ImClamp(static_cast<int32_t>(ceilf(Selection.Max.y)), 0, 192);
		EffectiveOptions.HasSelectionSource = true;
		EffectiveOptions.SelectionSourceMinX = SourceMinX;
		EffectiveOptions.SelectionSourceMinY = SourceMinY;
		EffectiveOptions.SelectionSourceMaxX = SourceMaxX;
		EffectiveOptions.SelectionSourceMaxY = SourceMaxY;
	}

	if (Keyframes && AsepriteSprite && AsepriteSprite->IsValid())
	{
		bool bHasCodeGenerationMask = false;
		std::vector<uint8_t> LimitedPixelAllowedMask(CodeGenerator::ZX_PIXEL_SIZE, 0);
		std::vector<uint8_t> LimitedAttributeAllowedMask(CodeGenerator::ZX_ATTRIBUTE_SIZE, 0);

		for (int32_t LayerIndex = 0; LayerIndex < (int32_t)AsepriteSprite->Layers.size(); ++LayerIndex)
		{
			const FPropertyBag& Property = Keyframes->GetProperty(SelectedSpritesFrame, LayerIndex);
			if (!Property.IsValid())
			{
				continue;
			}

			std::vector<uint8_t> LayerPixelAllowedMask(CodeGenerator::ZX_PIXEL_SIZE, 0);
			std::vector<uint8_t> LayerAttributeAllowedMask(CodeGenerator::ZX_ATTRIBUTE_SIZE, 0);
			bool bHasLayerMask = false;

			FTilemapCellData_Rect LimitArea;
			if (Property.GetStruct(FPropertyTag::LimitArea, LimitArea))
			{
				if (LimitArea.bActiveArea)
				{
					FTilemapCellData_ByteValues IgnoredPixels;
					Property.GetStruct(FPropertyTag::ActiveAreaIgnoredPixels, IgnoredPixels);
					ApplyActiveAreaToCodeGenerationMask(
						LimitArea.Rect,
						Width,
						Height,
						IgnoredPixels,
						InkData,
						AttributeData,
						MaskData,
						LayerPixelAllowedMask,
						LayerAttributeAllowedMask);
					bHasLayerMask = true;
				}
				else
				{
					FTilemapCellData_Rect LimitArea;
					if (Property.GetStruct(FPropertyTag::LimitArea, LimitArea))
					{
						ApplyLimitAreaToCodeGenerationMask(
							LimitArea.Rect,
							Width,
							Height,
							LayerPixelAllowedMask,
							LayerAttributeAllowedMask);
						bHasLayerMask = true;
					}
				}
			}

			if (!bHasLayerMask)
			{
				continue;
			}

			for (int32_t PixelIndex = 0; PixelIndex < CodeGenerator::ZX_PIXEL_SIZE; ++PixelIndex)
			{
				LimitedPixelAllowedMask[PixelIndex] = LimitedPixelAllowedMask[PixelIndex] || LayerPixelAllowedMask[PixelIndex] ? 1 : 0;
			}
			for (int32_t AttrIndex = 0; AttrIndex < CodeGenerator::ZX_ATTRIBUTE_SIZE; ++AttrIndex)
			{
				LimitedAttributeAllowedMask[AttrIndex] = LimitedAttributeAllowedMask[AttrIndex] || LayerAttributeAllowedMask[AttrIndex] ? 1 : 0;
			}
			bHasCodeGenerationMask = true;
		}

		if (bHasCodeGenerationMask)
		{
			PixelAllowedMask = std::move(LimitedPixelAllowedMask);
			AttributeAllowedMask = std::move(LimitedAttributeAllowedMask);
		}
	}

	// fill pixels
	if (Options.GeneratePixels)
	{
		for (int32_t PixelIndex = 0; PixelIndex < CodeGenerator::ZX_PIXEL_SIZE; ++PixelIndex)
		{
			const int32_t SourceY = PixelIndex / 32;
			const int32_t SourceByteX = PixelIndex % 32;
			const int32_t SourceX = SourceByteX * 8;
			if (SourceX < SourceMinX || SourceX >= SourceMaxX || SourceY < SourceMinY || SourceY >= SourceMaxY)
			{
				continue;
			}

			const int32_t TargetByteX = Options.ProjectSelection ? DestinationX / 8 + (SourceX - SourceMinX) / 8 : SourceByteX;
			const int32_t TargetY = Options.ProjectSelection ? DestinationY + SourceY - SourceMinY : SourceY;
			if (TargetByteX < 0 || TargetByteX >= 32 || TargetY < 0 || TargetY >= 192)
			{
				continue;
			}

			const uint8_t& Mask = MaskData[PixelIndex];
			const uint8_t& Pixels = InkData[PixelIndex];
			const int32_t ZXPixelOffset = GetZXScreenPixelOffset(TargetY * 32 + TargetByteX);
			const bool bAllowed = PixelAllowedMask[PixelIndex] != 0;

			DirtyMask[ZXPixelOffset] = Mask == 0x00 || !bAllowed ? 0 : 1;
			ScreenData[ZXPixelOffset] = Mask == 0x00 || !bAllowed ? 0 : Pixels;
		}
	}

	// fill attribute
	if (Options.GenerateAttributes)
	{
		const int32_t SourceMinAttrX = SourceMinX / 8;
		const int32_t SourceMinAttrY = SourceMinY / 8;
		const int32_t SourceMaxAttrX = (SourceMaxX + 7) / 8;
		const int32_t SourceMaxAttrY = (SourceMaxY + 7) / 8;
		for (int32_t AttrIndex = 0; AttrIndex < CodeGenerator::ZX_ATTRIBUTE_SIZE; ++AttrIndex)
		{
			const int32_t SourceAttrX = AttrIndex % 32;
			const int32_t SourceAttrY = AttrIndex / 32;
			if (SourceAttrX < SourceMinAttrX || SourceAttrX >= SourceMaxAttrX ||
				SourceAttrY < SourceMinAttrY || SourceAttrY >= SourceMaxAttrY)
			{
				continue;
			}

			const int32_t TargetAttrX = Options.ProjectSelection ? DestinationX / 8 + SourceAttrX - SourceMinAttrX : SourceAttrX;
			const int32_t TargetAttrY = Options.ProjectSelection ? DestinationY / 8 + SourceAttrY - SourceMinAttrY : SourceAttrY;
			if (TargetAttrX < 0 || TargetAttrX >= 32 || TargetAttrY < 0 || TargetAttrY >= 24)
			{
				continue;
			}

			const uint8_t& Attribute = AttributeData[AttrIndex];
			const bool bAllowed = AttributeAllowedMask[AttrIndex] != 0;
			const int32_t TargetAttrIndex = TargetAttrY * 32 + TargetAttrX;

			DirtyMask[CodeGenerator::ZX_PIXEL_SIZE + TargetAttrIndex] = Attribute == 0xFF || !bAllowed ? 0 : 1;
			ScreenData[CodeGenerator::ZX_PIXEL_SIZE + TargetAttrIndex] = Attribute == 0xFF || !bAllowed ? 0 : Attribute;
		}
	}

	CodeGenerator::FAnalysis Analysis;
	if (!BuildAnalysis(ScreenData, DirtyMask, EffectiveOptions, Analysis, Result.Error, Progress))
	{
		return Result;
	}

	CodeGenerator::FPlan Plan;
	if (!OptimizePlan(Analysis, EffectiveOptions, Plan, Result.Error, Progress))
	{
		return Result;
	}

	int32_t EmittedCycles = 0;
	if (!EmitAsm(Analysis, Plan, EffectiveOptions, Result.AsmCode, Result.ByteCode, EmittedCycles, Result.Error, LabelName.empty() ? "DrawFrame" : LabelName, Progress))
	{
		return Result;
	}

	Result.OperationCount = (int32_t)Plan.CandidateIds.size();
	Result.Cycles = EmittedCycles;
	Result.CodeBytes = (int32_t)Result.ByteCode.size();
	Result.DirtyBytes = 0;

	for (uint8_t Dirty : Analysis.Dirty)
	{
		Result.DirtyBytes += Dirty ? 1 : 0;
	}

	Result.bSuccess = true;
	if (Result.AsmCode.empty())
	{
		Result.bSuccess = false;
		Result.Error = "Code generation produced empty output.";
	}
	if (Result.ByteCode.empty())
	{
		Result.bSuccess = false;
		Result.Error = "Code generation produced empty bytecode.";
	}

	return Result;
}
