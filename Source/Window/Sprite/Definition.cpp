#include "Definition.h"
#include "stb/stb_image.h"
#include "stb/stb_image_write.h"

namespace
{
	constexpr wchar_t ClipboardOriginFormatName[] = L"ZX-Sprite.CanvasOrigin.v1";
	constexpr wchar_t ClipboardPlacementFormatName[] = L"ZX-Sprite.CanvasPlacement.v1";
	constexpr wchar_t ClipboardZXDataFormatName[] = L"ZX-Sprite.CanvasZXData.v1";
	constexpr wchar_t ClipboardPNGFormatName[] = L"PNG";

	bool ReadClipboardPNG(FRGBAImage& OutputImage)
	{
		// Read the registered PNG payload while the clipboard is open.
		const UINT Format = RegisterClipboardFormatW(ClipboardPNGFormatName);
		const HGLOBAL PNGData = Format ? GetClipboardData(Format) : nullptr;
		const size_t Size = PNGData ? GlobalSize(PNGData) : 0;
		if (Size == 0 || Size > INT_MAX)
		{
			return false;
		}

		const auto* Bytes = static_cast<const stbi_uc*>(GlobalLock(PNGData));
		if (!Bytes)
		{
			return false;
		}
		ON_SCOPE_EXIT
		{
			GlobalUnlock(PNGData);
		};

		// Check the decoded size before allocating the RGBA image.
		const int ByteCount = static_cast<int>(Size);
		int Width = 0;
		int Height = 0;
		if (!stbi_info_from_memory(Bytes, ByteCount, &Width, &Height, nullptr) ||
			Width <= 0 || Height <= 0 || static_cast<uint64_t>(Width) * Height * 4 > INT_MAX)
		{
			return false;
		}
		stbi_uc* Pixels = stbi_load_from_memory(Bytes, ByteCount, &Width, &Height, nullptr, 4);
		if (!Pixels)
		{
			return false;
		}
		ON_SCOPE_EXIT
		{
			stbi_image_free(Pixels);
		};

		OutputImage.Width = Width;
		OutputImage.Height = Height;
		OutputImage.Data.assign(Pixels, Pixels + static_cast<size_t>(Width) * Height * 4);
		// Normalize alpha-zero pixels to the transparent value used by the canvas importer.
		for (size_t Offset = 0; Offset < OutputImage.Data.size(); Offset += 4)
		{
			if (OutputImage.Data[Offset + 3] == 0)
			{
				OutputImage.Data[Offset + 0] = 0;
				OutputImage.Data[Offset + 1] = 0;
				OutputImage.Data[Offset + 2] = 0;
			}
		}
		return true;
	}
}

bool Window::SetClipboardImage(HWND Owner, const FRGBAImage& Image, const FClipboardImagePlacement& Placement,
	const std::vector<FClipboardZXPixel>& ZXData)
{
	// Check the owner and the complete 32-bit pixel buffer before opening the clipboard.
	if (!Owner || Image.Width <= 0 || Image.Height <= 0 ||
		static_cast<uint64_t>(Image.Width) * Image.Height * 4 != Image.Data.size() ||
		Image.Data.size() > static_cast<size_t>(INT_MAX - Image.Height) ||
		(!ZXData.empty() && ZXData.size() != Image.Data.size() / 4))
	{
		return false;
	}

	// Encode the RGBA pixels as PNG for applications that prefer an encoded clipboard image.
	std::vector<uint8_t> PNG;
	const auto WritePNG = [](void* Context, void* Data, int Size)
	{
		auto& Output = *static_cast<std::vector<uint8_t>*>(Context);
		const auto* Begin = static_cast<const uint8_t*>(Data);
		Output.insert(Output.end(), Begin, Begin + Size);
	};
	const UINT PNGFormat = RegisterClipboardFormatW(ClipboardPNGFormatName);
	if (!PNGFormat ||
		!stbi_write_png_to_func(WritePNG, &PNG, Image.Width, Image.Height, 4, Image.Data.data(), Image.Width * 4))
	{
		return false;
	}

	HGLOBAL PNGData = GlobalAlloc(GMEM_MOVEABLE, PNG.size());
	ON_SCOPE_EXIT
	{
		if (PNGData)
		{
			GlobalFree(PNGData);
		}
	};
	void* PNGBytes = PNGData ? GlobalLock(PNGData) : nullptr;
	if (!PNGBytes)
	{
		return false;
	}
	memcpy(PNGBytes, PNG.data(), PNG.size());
	GlobalUnlock(PNGData);

	// Use a top-down BGRA DIB without trailing color masks for clipboard compatibility.
	BITMAPV5HEADER Header{};
	Header.bV5Size = sizeof(Header);
	Header.bV5Width = Image.Width;
	Header.bV5Height = -Image.Height;
	Header.bV5Planes = 1;
	Header.bV5BitCount = 32;
	Header.bV5Compression = BI_RGB;
	Header.bV5SizeImage = static_cast<DWORD>(Image.Data.size());
	Header.bV5RedMask = 0x00FF0000;
	Header.bV5GreenMask = 0x0000FF00;
	Header.bV5BlueMask = 0x000000FF;
	Header.bV5AlphaMask = 0xFF000000;
	Header.bV5CSType = LCS_sRGB;
	Header.bV5Intent = LCS_GM_IMAGES;

	HGLOBAL Bitmap = GlobalAlloc(GMEM_MOVEABLE, sizeof(Header) + Image.Data.size());
	if (!Bitmap)
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		if (Bitmap)
		{
			GlobalFree(Bitmap);
		}
	};

	auto* Bytes = static_cast<uint8_t*>(GlobalLock(Bitmap));
	if (!Bytes)
	{
		return false;
	}
	memcpy(Bytes, &Header, sizeof(Header));
	// Convert RGBA to the byte order described by the DIB masks.
	auto* Pixels = Bytes + sizeof(Header);
	for (size_t Offset = 0; Offset < Image.Data.size(); Offset += 4)
	{
		Pixels[Offset + 0] = Image.Data[Offset + 2];
		Pixels[Offset + 1] = Image.Data[Offset + 1];
		Pixels[Offset + 2] = Image.Data[Offset + 0];
		Pixels[Offset + 3] = Image.Data[Offset + 3];
	}
	GlobalUnlock(Bitmap);

	// Store source coordinates and the selected ZX planes alongside the standard bitmap.
	const UINT PlacementFormat = RegisterClipboardFormatW(ClipboardPlacementFormatName);
	HGLOBAL PlacementData = PlacementFormat ? GlobalAlloc(GMEM_MOVEABLE, sizeof(Placement)) : nullptr;
	if (!PlacementData)
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		if (PlacementData)
		{
			GlobalFree(PlacementData);
		}
	};
	void* PlacementBytes = GlobalLock(PlacementData);
	if (!PlacementBytes)
	{
		return false;
	}
	memcpy(PlacementBytes, &Placement, sizeof(Placement));
	GlobalUnlock(PlacementData);

	// Store the original ZX planes separately from the bitmap intended for other applications.
	UINT ZXDataFormat = 0;
	HGLOBAL ZXDataBlock = nullptr;
	ON_SCOPE_EXIT
	{
		if (ZXDataBlock)
		{
			GlobalFree(ZXDataBlock);
		}
	};
	if (!ZXData.empty())
	{
		ZXDataFormat = RegisterClipboardFormatW(ClipboardZXDataFormatName);
		const size_t ZXDataSize = ZXData.size() * sizeof(FClipboardZXPixel);
		ZXDataBlock = ZXDataFormat ? GlobalAlloc(GMEM_MOVEABLE, ZXDataSize) : nullptr;
		void* ZXBytes = ZXDataBlock ? GlobalLock(ZXDataBlock) : nullptr;
		if (!ZXBytes)
		{
			return false;
		}
		memcpy(ZXBytes, ZXData.data(), ZXDataSize);
		GlobalUnlock(ZXDataBlock);
	}

	if (!OpenClipboard(Owner))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		CloseClipboard();
	};
	if (!EmptyClipboard() || !SetClipboardData(PNGFormat, PNGData))
	{
		return false;
	}
	PNGData = nullptr;

	// Transfer ownership of each block after its successful publication.
	if (!SetClipboardData(CF_DIBV5, Bitmap))
	{
		return false;
	}
	Bitmap = nullptr;
	if (!SetClipboardData(PlacementFormat, PlacementData))
	{
		return false;
	}
	PlacementData = nullptr;
	if (ZXDataBlock)
	{
		if (!SetClipboardData(ZXDataFormat, ZXDataBlock))
		{
			return false;
		}
		ZXDataBlock = nullptr;
	}
	return true;
}

bool Window::ClipboardData(FRGBAImage& OutputRGBAImage, FClipboardImagePlacement* OutputPlacement,
	std::vector<FClipboardZXPixel>* OutputZXData)
{
	if (OutputZXData)
	{
		OutputZXData->clear();
	}
	if (!OpenClipboard(nullptr))
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		CloseClipboard();
	};

	// Read editor placement data when available, including older entries with only coordinates.
	if (OutputPlacement)
	{
		*OutputPlacement = {};
		const auto ReadPlacement = [](const wchar_t* FormatName, void* Output, size_t Size)
		{
			const UINT Format = RegisterClipboardFormatW(FormatName);
			const HGLOBAL Data = Format ? GetClipboardData(Format) : nullptr;
			if (Data && GlobalSize(Data) >= Size)
			{
				if (const void* Bytes = GlobalLock(Data))
				{
					memcpy(Output, Bytes, Size);
					GlobalUnlock(Data);
					return true;
				}
			}
			return false;
		};
		if (!ReadPlacement(ClipboardPlacementFormatName, OutputPlacement, sizeof(*OutputPlacement)))
		{
			ReadPlacement(ClipboardOriginFormatName, &OutputPlacement->Origin, sizeof(OutputPlacement->Origin));
		}
	}

	// Prefer PNG for bitmap imports and keep the native ZX path for editor blocks.
	const bool bReadNativeZX = OutputZXData && OutputPlacement && OutputPlacement->ZXPlanes;
	if (!bReadNativeZX && ReadClipboardPNG(OutputRGBAImage))
	{
		return true;
	}

	// Read the alpha channel directly for the 32-bit DIB format used by the editor.
	if (HGLOBAL Bitmap = GetClipboardData(CF_DIBV5))
	{
		const size_t BufferSize = GlobalSize(Bitmap);
		if (BufferSize >= sizeof(BITMAPV5HEADER))
		{
			const auto* Bytes = static_cast<const uint8_t*>(GlobalLock(Bitmap));
			if (Bytes)
			{
				ON_SCOPE_EXIT
				{
					GlobalUnlock(Bitmap);
				};
				const auto& Header = *reinterpret_cast<const BITMAPV5HEADER*>(Bytes);
				const int64_t SignedHeight = Header.bV5Height;
				const int64_t Height = SignedHeight < 0 ? -SignedHeight : SignedHeight;
				const int64_t Width = Header.bV5Width;
				const uint64_t PixelBytes = Width > 0 ? static_cast<uint64_t>(Width) * Height * 4 : 0;
				// Check the layout before decoding. Other bitmap layouts use the GDI path below.
				if (Header.bV5Size == sizeof(Header) && Header.bV5Planes == 1 && Header.bV5BitCount == 32 &&
					(Header.bV5Compression == BI_RGB || Header.bV5Compression == BI_BITFIELDS) &&
					Header.bV5ClrUsed == 0 && Header.bV5ProfileSize == 0 &&
					Header.bV5RedMask == 0x00FF0000 && Header.bV5GreenMask == 0x0000FF00 &&
					Header.bV5BlueMask == 0x000000FF && Header.bV5AlphaMask == 0xFF000000 &&
					PixelBytes > 0 && PixelBytes <= INT_MAX && PixelBytes <= BufferSize - sizeof(Header))
				{
					OutputRGBAImage.Width = static_cast<int32_t>(Width);
					OutputRGBAImage.Height = static_cast<int32_t>(Height);
					OutputRGBAImage.Data.assign(static_cast<size_t>(PixelBytes), 0);

					// Convert BGRA to top-down RGBA and leave transparent pixels at zero.
					const size_t RowSize = static_cast<size_t>(Width) * 4;
					for (int32_t Y = 0; Y < OutputRGBAImage.Height; ++Y)
					{
						const size_t Row = SignedHeight < 0 ? Y : OutputRGBAImage.Height - 1 - Y;
						const auto* Source = Bytes + sizeof(Header) + Row * RowSize;
						auto* Destination = OutputRGBAImage.Data.data() + static_cast<size_t>(Y) * RowSize;
						for (size_t X = 0; X < RowSize; X += 4)
						{
							if (Source[X + 3] != 0)
							{
								Destination[X + 0] = Source[X + 2];
								Destination[X + 1] = Source[X + 1];
								Destination[X + 2] = Source[X + 0];
								Destination[X + 3] = Source[X + 3];
							}
						}
					}
					// Prefer a complete native block associated with the same bitmap dimensions.
					if (OutputZXData && OutputPlacement && OutputPlacement->ZXPlanes &&
						OutputPlacement->Origin.x >= 0 && OutputPlacement->Origin.y >= 0)
					{
						const UINT Format = RegisterClipboardFormatW(ClipboardZXDataFormatName);
						const HGLOBAL NativeData = Format ? GetClipboardData(Format) : nullptr;
						const size_t PixelCount = OutputRGBAImage.Data.size() / 4;
						const size_t NativeSize = PixelCount * sizeof(FClipboardZXPixel);
						if (NativeData && GlobalSize(NativeData) >= NativeSize)
						{
							if (const auto* NativeBytes = static_cast<const FClipboardZXPixel*>(GlobalLock(NativeData)))
							{
								ON_SCOPE_EXIT
								{
									GlobalUnlock(NativeData);
								};
								OutputZXData->resize(PixelCount);
								memcpy(OutputZXData->data(), NativeBytes, NativeSize);
							}
						}
					}
					return true;
				}
			}
		}
	}

	HBITMAP hBM = nullptr;
	if (IsClipboardFormatAvailable(CF_BITMAP))
	{
		hBM = (HBITMAP)GetClipboardData(CF_BITMAP);
	}
	else if (IsClipboardFormatAvailable(CF_DIB))
	{
		hBM = (HBITMAP)GetClipboardData(CF_DIB);
	}

	if (!hBM)
	{
		return false;
	}


	BITMAP BM{};
	GetObject(hBM, sizeof(BITMAP), &BM);

	OutputRGBAImage.Width = (int32_t)BM.bmWidth;
	OutputRGBAImage.Height = (int32_t)BM.bmHeight;
	OutputRGBAImage.Data.resize(BM.bmWidth * BM.bmHeight * 4);

	BITMAPINFOHEADER bi{};
	bi.biSize = sizeof(BITMAPINFOHEADER);
	bi.biWidth = BM.bmWidth;
	bi.biHeight = -BM.bmHeight;
	bi.biPlanes = 1;
	bi.biBitCount = 32;
	bi.biCompression = BI_RGB;
	bi.biSizeImage = 0;

	HDC hdc = GetDC(nullptr);
	if (!GetDIBits(hdc, hBM, 0, BM.bmHeight, OutputRGBAImage.Data.data(), (BITMAPINFO*)&bi, DIB_RGB_COLORS))
	{
		ReleaseDC(nullptr, hdc);
		return false;
	}
	ReleaseDC(nullptr, hdc);

	for (size_t i = 0; i < OutputRGBAImage.Data.size(); i += 4)
	{
		std::swap(OutputRGBAImage.Data[i + 0], OutputRGBAImage.Data[i + 2]); // B <-> R
		OutputRGBAImage.Data[i + 3] = 255; // Alpha = 255
	}

	return true;
}
