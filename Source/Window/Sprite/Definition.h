#pragma once

#include <CoreMinimal.h>

struct FRGBAImage
{
	int32_t Width;
	int32_t Height;
	std::vector<uint8_t> Data;

	FRGBAImage(int32_t _Width = INDEX_NONE, int32_t _Height = INDEX_NONE)
		: Width(_Width)
		, Height(_Height)
	{}

	bool IsValid() const
	{
		return Width != INDEX_NONE && Height != INDEX_NONE && Data.size() > 1;
	}
};

struct FClipboardImagePlacement
{
	POINT Origin{ -1, -1 };
	uint32_t ZXPlanes = 0;
};

struct FClipboardZXPixel
{
	uint8_t Ink = 0;
	uint8_t Attribute = 0;
	uint8_t Mask = 0;
};

namespace Window
{
	bool ClipboardData(FRGBAImage& OutputRGBAImage, FClipboardImagePlacement* OutputPlacement = nullptr,
		std::vector<FClipboardZXPixel>* OutputZXData = nullptr);
	bool SetClipboardImage(HWND Owner, const FRGBAImage& Image, const FClipboardImagePlacement& Placement,
		const std::vector<FClipboardZXPixel>& ZXData);
}
