#include "FileDialog.h"

namespace FilterType
{
	const std::string ALL_FILES = "*.*";
	const std::string PNG_FILES = "*.png";
	const std::string SCR_FILES = "*.scr";
}

namespace
{
	static const wchar_t* ThisWindowName = L"FileDialog";
	static const char* OverwritePopupName = "Replace file?";

	std::map<std::string, std::string> KnownFilterTypes = 
	{ {FilterType::ALL_FILES, "All Files (*.*)"},
	  {FilterType::PNG_FILES, "PNG (*.png)"},
	  {FilterType::SCR_FILES, "ZX Spectrum screen (*.scr)"} };
}

void SFileDialog::Initialize(const std::vector<std::any>& Args)
{
	CurrentPath = CurrentPath.empty() ? std::filesystem::current_path() : std::filesystem::absolute(CurrentPath);
	ReadDirectory(CurrentPath);

	CurrentFile.clear();
	CurrentFolder = "";
	FileSelectIndex = 0;
	FolderSelectIndex = 0;

	DialogStage = EDialogStage::Unknown;
	SavePath.clear();
	SaveError = nullptr;
	bOpenFolderAfterSaving = true;
}

void SFileDialog::Render()
{
	if (!IsOpen())
	{
		Close();
		return;
	}

	if (ImGui::Begin(FileDialogName.c_str(), &bOpen, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse))
	{
		if (ImGui::IsWindowAppearing())
		{
			ImGui::SetWindowSize(ImVec2(850.0f, 420.0f));
			ImGui::SetWindowCollapsed(false);
		}

		ImVec2 DirectorySize;
		ImVec2 FilesSize;
		float LeftButton;

		{
			ImGuiStyle& Style = ImGui::GetStyle();
			ImVec2 Size = ImGui::GetWindowSize();

			float HeightItem = ImGui::CalcTextSize("").y;
			float HeightButton = HeightItem * 5.0f;

			DirectorySize.x = Size.x * 0.3f;
			DirectorySize.y = Size.y * 1.0f - Style.WindowPadding.y * 3 - HeightButton - HeightItem;

			FilesSize.x = Size.x * 0.7f - Style.WindowPadding.x * 3;
			FilesSize.y = Size.y * 1.0f - Style.WindowPadding.y * 3 - HeightButton - HeightItem;
			// Leave room for the filename field and feedback in save mode.
			if (DialogMode == EDialogMode::Save)
			{
				DirectorySize.y -= ImGui::GetFrameHeightWithSpacing();
				FilesSize.y = DirectorySize.y;
			}

			LeftButton = Size.x - Style.WindowPadding.x * 5.0f - 100.0f - ImGui::CalcTextSize("Select").x - ImGui::CalcTextSize("Cancel").x;
		}

		ImGui::TextUnformatted(Utils::Utf16ToUtf8(CurrentPath.wstring()).c_str());
		ShowDirectory(DirectorySize);
		ImGui::SameLine();
		ShowFiles(FilesSize);

		// Show filename entry for saving and selection controls for opening.
		if (DialogMode == EDialogMode::Save)
		{
			ShowSaveControls();
		}
		else
		{
			ImGui::SetCursorPosX(LeftButton);
			ShowFilterDropBox();
			ImGui::SameLine();
			ImGui::BeginDisabled(DialogMode != EDialogMode::Select && CurrentFile.empty());
			if (ImGui::Button("Select"))
			{
				DialogStage = EDialogStage::Selected;
			}
			ImGui::EndDisabled();
		}

		ImGui::SameLine();
		if (ImGui::Button("Cancel") || !IsOpen())
		{
			DialogStage = EDialogStage::Close;
		}
	}
	ImGui::End();

	switch (DialogStage)
	{
	case EDialogStage::Unknown:
		break;

	case EDialogStage::Close:
		CloseCallback("", DialogStage);
		break;

	case EDialogStage::Selected:
	{
		const std::filesystem::path SelectedPath = CurrentFile.empty() ? CurrentPath : CurrentPath / CurrentFile;
		CloseCallback(DialogMode == EDialogMode::Save ? SavePath : SelectedPath, DialogStage);
		break;
	}
	}
}

void SFileDialog::Destroy()
{
	Release();
}

std::shared_ptr<SFileDialog> SFileDialog::Get()
{
	static std::shared_ptr<SFileDialog> Instance = std::make_shared<SFileDialog>(NAME_DOS_12);
	return Instance;
}

void SFileDialog::OpenWindow(
	std::shared_ptr<SViewerBase> Viewer,
	const std::string& FileDialogName,
	EDialogMode Mode,
	std::function<void(std::filesystem::path, EDialogStage Selected)>&& OnCallback,
	const std::filesystem::path& Path,
	const std::string& FilterTypes,
	const std::wstring& DefaultFilename)
{
	std::shared_ptr<SFileDialog> FileDialog = SFileDialog::Get();
	// Keep the pending request intact if the shared dialog is already open.
	if (Viewer->GetWindow(NAME_FileDialog, ThisWindowName))
	{
		return;
	}
	FileDialog->Reinitialize();
	FileDialog->FileDialogName = FileDialogName;
	FileDialog->DialogMode = Mode;
	FileDialog->CloseCallback = std::move(OnCallback);
	FileDialog->CurrentPath = Path;
	Utils::CopyToBuffer(FileDialog->SaveFilename, IM_ARRAYSIZE(FileDialog->SaveFilename), Utils::Utf16ToUtf8(DefaultFilename));
	FileDialog->SetFilterTypes(FilterTypes);
	Viewer->AddWindow(NAME_FileDialog, FileDialog, Viewer->GetNativeDataInitialize(), {});
}

void SFileDialog::CloseWindow()
{
	std::shared_ptr<SFileDialog> FileDialog = SFileDialog::Get();
	std::shared_ptr<SViewerBase> Viewer = FileDialog->GetParent();
	Viewer->RemoveWindow(NAME_FileDialog, FileDialog);
}

SFileDialog::SFileDialog(EFont::Type _FontName, const std::wstring& Name)
	: Super(FWindowInitializer()
		.SetName(ThisWindowName)
		.SetFontName(_FontName)
		.SetIncludeInWindows(false))
{}

void SFileDialog::Release()
{
	Files.clear();
	Folders.clear();

	DialogStage = EDialogStage::Unknown;
}

void SFileDialog::SetFilterTypes(const std::string& InFilterTypes)
{
	SelectedFilterIndex = 0;
	FilterTypes.clear();

	if (InFilterTypes.empty())
	{
		bAllFiles = true;
		FilterTypes.push_back(FilterType::ALL_FILES);
	}
	else
	{
		bAllFiles = false;

		std::string FilterTypesLower(InFilterTypes);
		std::transform(FilterTypesLower.begin(), FilterTypesLower.end(), FilterTypesLower.begin(),
		[](uint8_t c) -> uint8_t
		{
			return std::tolower(c);
		});

		// separate filters
		std::string FilterType;
		std::istringstream FilterTypesStream(FilterTypesLower);
		while (std::getline(FilterTypesStream, FilterType, ','))
		{
			if (FilterType.empty())
			{
				continue;
			}

			FilterType.erase(remove(FilterType.begin(), FilterType.end(), ' '), FilterType.end());
			FilterTypes.push_back(FilterType);
		}
	}
}

void SFileDialog::ReadDirectory(const std::filesystem::path& Path)
{
	Files.clear();
	Folders.clear();

	try
	{
		std::error_code ErrorCode;
		for (std::filesystem::directory_entry FileIt : std::filesystem::directory_iterator(Path, std::filesystem::directory_options::skip_permission_denied, ErrorCode))
		{
			if (ErrorCode)
			{
				LOG_ERROR("Can't open file : %s", FileIt.path().string().c_str());
				continue;
			}

			if (FileIt.is_directory())
			{
				Folders.push_back(FileIt);
			}
			else
			{
				Files.push_back(FileIt);
			}
		}	
	}
	catch (const std::exception& Exception)
	{
		LOG_ERROR(Exception.what());
	}

	ApplyFilterTypes();
}

void SFileDialog::ShowDirectory(const ImVec2& Size)
{
	ImGui::BeginChild("Directories", Size, true, ImGuiWindowFlags_HorizontalScrollbar);
	if (ImGui::Selectable("..", false, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(ImGui::GetContentRegionAvail().x, 0)))
	{
		if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
		{
			CurrentFile.clear();
			CurrentPath = CurrentPath.parent_path();
			ReadDirectory(CurrentPath);
		}
	}

	for (int i = 0; i < Folders.size(); ++i)
	{
		std::string FolderName = Utils::Utf16ToUtf8(Folders[i].path().filename().wstring());
		if (ImGui::Selectable(FolderName.c_str(), i == FolderSelectIndex, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(ImGui::GetContentRegionAvail().x, 0)))
		{
			CurrentFolder = FolderName;
			if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			{
				CurrentFile.clear();
				CurrentPath = Folders[i].path();
				FolderSelectIndex = 0;
				FileSelectIndex = 0;
				ImGui::SetScrollHereY(0.0f);
			}
			else
			{
				FolderSelectIndex = i;
			}
			ReadDirectory(CurrentPath);
		}
	}
	ImGui::EndChild();
}

void SFileDialog::ShowFiles(const ImVec2& Size)
{
	ImGui::BeginChild("Files", Size, true, ImGuiWindowFlags_HorizontalScrollbar);
	ImGui::Columns(4);

	if (ImGui::IsWindowAppearing())
	{
		ImGui::SetColumnWidth(0, Size.x * 0.5f);
		ImGui::SetColumnWidth(1, Size.x * 0.1f);
		ImGui::SetColumnWidth(2, Size.x * 0.13f);
	}

	if (ImGui::Selectable("File"))
	{
		NameSortOrder = FlipFlopOrder(NameSortOrder);
		std::sort(Files.begin(), Files.end(), [=](const std::filesystem::directory_entry& A, const std::filesystem::directory_entry& B) -> bool
		{
			const std::wstring NameA = A.path().filename().wstring();
			const std::wstring NameB = B.path().filename().wstring();
			return NameSortOrder == EFileSortOrder::Down ? NameA > NameB : NameA < NameB;
		});
	}
	ImGui::NextColumn();
	if (ImGui::Selectable("Size"))
	{
		SizeSortOrder = FlipFlopOrder(SizeSortOrder);
		std::sort(Files.begin(), Files.end(), [=](const std::filesystem::directory_entry& A, const std::filesystem::directory_entry& B) -> bool
		{
			const size_t& NameA = A.file_size();
			const size_t& NameB = B.file_size();
			return SizeSortOrder == EFileSortOrder::Down ? NameA > NameB : NameA < NameB;
		});
	}
	ImGui::NextColumn();
	if (ImGui::Selectable("Type"))
	{
		TypeSortOrder = FlipFlopOrder(TypeSortOrder);
		std::sort(Files.begin(), Files.end(), [=](const std::filesystem::directory_entry& A, const std::filesystem::directory_entry& B) -> bool
		{
			const std::wstring NameA = A.path().extension().wstring();
			const std::wstring NameB = B.path().extension().wstring();
			return TypeSortOrder == EFileSortOrder::Down ? NameA > NameB : NameA < NameB;
		});
	}
	ImGui::NextColumn();
	if (ImGui::Selectable("Date"))
	{
		DateSortOrder = FlipFlopOrder(DateSortOrder);
		std::sort(Files.begin(), Files.end(), [=](const std::filesystem::directory_entry& A, const std::filesystem::directory_entry& B) -> bool
		{
			const std::filesystem::file_time_type& NameA = A.last_write_time();
			const std::filesystem::file_time_type& NameB = B.last_write_time();
			return DateSortOrder == EFileSortOrder::Down ? NameA > NameB : NameA < NameB;
		});
	}
	ImGui::NextColumn();
	ImGui::Separator();

	for (int32_t i = 0; i < Files.size(); ++i)
	{
		const std::filesystem::path Filename = Files[i].path().filename();
		const std::string DisplayName = Utils::Utf16ToUtf8(Filename.wstring());
		if (ImGui::Selectable(DisplayName.c_str(), i == FileSelectIndex, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(ImGui::GetContentRegionAvail().x, 0)))
		{
			FileSelectIndex = i;
			CurrentFile = Filename;

			// Use the selected name as a starting point for the save request.
			if (DialogMode == EDialogMode::Save)
			{
				Utils::CopyToBuffer(SaveFilename, IM_ARRAYSIZE(SaveFilename), DisplayName);
				SaveError = nullptr;
			}
			else if (ImGui::IsMouseDoubleClicked(0))
			{
				DialogStage = EDialogStage::Selected;
			}
		}
		ImGui::NextColumn();
		ImGui::TextUnformatted(std::to_string(Files[i].file_size()).c_str());
		ImGui::NextColumn();
		ImGui::TextUnformatted(Utils::Utf16ToUtf8(Filename.extension().wstring()).c_str());
		ImGui::NextColumn();
		std::filesystem::file_time_type Time = Files[i].last_write_time();
		auto ST = std::chrono::time_point_cast<std::chrono::system_clock::duration>(Time - decltype(Time)::clock::now() + std::chrono::system_clock::now());
		std::time_t Clock = std::chrono::system_clock::to_time_t(ST);
		std::tm* TimeInfo = std::localtime(&Clock);
		std::string DateName = std::format("{}/{}/{} {:02}:{:02}:{:02}", TimeInfo->tm_mday, TimeInfo->tm_mon+1, TimeInfo->tm_year+1900, TimeInfo->tm_hour, TimeInfo->tm_min, TimeInfo->tm_sec);
		ImGui::TextUnformatted(DateName.c_str());
		ImGui::NextColumn();
	}

	ImGui::EndChild();
}

void SFileDialog::ShowFilterDropBox()
{
	ImGui::PushItemWidth(100.0f);
	if (ImGui::BeginCombo("##FilterTypes", FilterTypes[SelectedFilterIndex].c_str()))
	{
		for (std::vector<std::string>::size_type Index = 0; Index < FilterTypes.size(); ++Index)
		{
			const std::map<std::string, std::string>::iterator& SearchIt = KnownFilterTypes.find(FilterTypes[Index]);
			const std::string LabelText = SearchIt != KnownFilterTypes.end() ? SearchIt->second : FilterTypes[Index];
			if (ImGui::Selectable(LabelText.c_str(), SelectedFilterIndex == Index))
			{
				SelectedFilterIndex = int32_t(Index);
				SaveError = nullptr;
				ReadDirectory(CurrentPath);
			}
		}
		ImGui::EndCombo();
	}
	ImGui::PopItemWidth();
}

void SFileDialog::ShowSaveControls()
{
	ImGui::SetNextItemWidth(-FLT_MIN);
	if (ImGui::InputTextWithHint("##SaveFilename", "File name", SaveFilename, IM_ARRAYSIZE(SaveFilename)))
	{
		SaveError = nullptr;
	}
	if (SaveError)
	{
		ImGui::TextUnformatted(SaveError);
	}
	ShowFilterDropBox();
	ImGui::SameLine();
	ImGui::Checkbox("Open folder after saving", &bOpenFolderAfterSaving);
	ImGui::SameLine();

	// Validate the name and resolve the selected format before checking for an existing file.
	if (ImGui::Button("Save"))
	{
		SaveError = nullptr;
		const std::wstring Filename = Utils::Utf8ToUtf16(SaveFilename);
		if (Filename.empty() || Filename.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos ||
			Filename.back() == L'.' || Filename.back() == L' ')
		{
			SaveError = "Enter a valid file name.";
		}
		else
		{
			std::filesystem::path Target(Filename);
			const std::filesystem::path Extension = std::filesystem::path(FilterTypes[SelectedFilterIndex]).extension();
			const std::wstring CurrentExtension = Target.extension().wstring();
			if (_wcsicmp(CurrentExtension.c_str(), L".png") == 0 || _wcsicmp(CurrentExtension.c_str(), L".scr") == 0)
			{
				Target.replace_extension(Extension);
			}
			else
			{
				Target += Extension;
			}
			SavePath = CurrentPath / Target;

			// Confirm replacement of a file and reject destinations that cannot be inspected.
			std::error_code Error;
			const bool bExists = std::filesystem::exists(SavePath, Error);
			if (Error || (bExists && !std::filesystem::is_regular_file(SavePath, Error)))
			{
				SaveError = "The destination cannot be used.";
			}
			else if (bExists)
			{
				ImGui::OpenPopup(OverwritePopupName);
			}
			else
			{
				DialogStage = EDialogStage::Selected;
			}
		}
	}

	if (ImGui::BeginPopupModal(OverwritePopupName, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("Replace %s?", Utils::Utf16ToUtf8(SavePath.filename().wstring()).c_str());
		if (ImGui::Button("Replace"))
		{
			DialogStage = EDialogStage::Selected;
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::EndPopup();
	}
}

void SFileDialog::ApplyFilterTypes()
{
	if (bAllFiles)
	{
		return;
	}

	// filtration files
	const std::string& Filter = FilterTypes[SelectedFilterIndex];
	if (DialogMode == EDialogMode::Save)
	{
		const std::wstring Extension = std::filesystem::path(Filter).extension().wstring();
		if (Extension != L".*")
		{
			std::erase_if(Files, [&Extension](const std::filesystem::directory_entry& File)
			{
				return _wcsicmp(File.path().extension().c_str(), Extension.c_str()) != 0;
			});
		}
		return;
	}
	{
		const size_t DotPosition = Filter.find_last_of('.');
		if (DotPosition == std::string::npos)
		{
			return;
		}
		const std::string LeftFilter = Filter.substr(0, DotPosition);
		const std::string RightFilter = Filter.substr(DotPosition + 1);
		if (LeftFilter.empty() || RightFilter.empty())
		{
			return;
		}
		std::vector<std::filesystem::directory_entry>::iterator FileIt = Files.begin();

		for (; FileIt != Files.end();)
		{
			std::string Name = Utils::Utf16ToUtf8(FileIt->path().filename().wstring());
			const size_t DotPosition = Name.find_last_of('.');
			if (DotPosition == std::string::npos)
			{
				++FileIt;
				continue;
			}

			bool bRemove = false;
			const std::string Filename = Name.substr(0, DotPosition);
			const std::string FileExt = Name.substr(DotPosition + 1);			
			if (!Filename.empty() && LeftFilter.compare("*") != 0)
			{

			}
			else if (!FileExt.empty() && RightFilter.compare("*") != 0)
			{
				if (FileExt.find(RightFilter) == std::string::npos)
				{
					bRemove = true;
				}
			}

			if (bRemove)
			{
				FileIt = Files.erase(FileIt);
			}
			else
			{
				++FileIt;
			}
		}
	}
}
