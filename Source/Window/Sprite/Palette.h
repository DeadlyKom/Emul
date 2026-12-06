#pragma once

#include <CoreMinimal.h>
#include <Core/ViewerBase.h>

namespace ESubcolor
{
	enum Type : uint8_t
	{
		Ink,
		Paper,
		Bright,
		Flash,

		MAX,

		All,
		None = (uint8_t)INDEX_NONE,
	};
}

// Use the Ink shade first, then Paper, and preserve the cell for black or transparent colors.
constexpr bool ResolveBrushBright(uint8_t InkColor, uint8_t PaperColor, bool bCellBright)
{
	if ((InkColor & 0x07) != 0)
	{
		return (InkColor & 0x08) != 0;
	}
	if ((PaperColor & 0x07) != 0)
	{
		return (PaperColor & 0x08) != 0;
	}
	return bCellBright;
}

namespace EPixelOperation
{
	enum Type : uint8_t
	{
		Set,
		Res,
		Xor,
		None,
	};
}

class SPalette : public SViewerChildBase
{
	using Super = SViewerChildBase;
	using ThisClass = SPalette;
public:
	SPalette(EFont::Type _FontName, std::string _DockSlot = "");
	virtual ~SPalette() = default;

	virtual void NativeInitialize(const FNativeDataInitialize& Data) override;
	virtual void Render() override;
	virtual void Destroy() override;

private:
	void Display_Colors();

	uint32_t OptionsFlags;
	uint8_t ButtonColor[2];
	uint8_t ButtonSubcolor[2][ESubcolor::Bright + 1];
	EPixelOperation::Type ButtonPixelOperation[2] = { EPixelOperation::Set, EPixelOperation::Res };
	EPixelOperation::Type MaskOperation = EPixelOperation::Set;
	EPixelOperation::Type ButtonAttributeOperation[2] = { EPixelOperation::Set, EPixelOperation::Set };
	uint8_t Subcolor[ESubcolor::MAX];
};
