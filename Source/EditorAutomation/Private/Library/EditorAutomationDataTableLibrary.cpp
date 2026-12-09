// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#include "EditorAutomationDataTableLibrary.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "DataTableEditorUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/DataTable.h"
#include "JsonObjectConverter.h"
#include "Misc/PackageName.h"
#include "ObjectTools.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StructOnScope.h"

namespace
{
	/** How many row names one info read returns; RowCount still reports the whole table. */
	constexpr int32 MaxListedRowNames = 2048;

	/** Resolve one DataTable path: an object path or a long package name. */
	UDataTable* ResolveDataTable(const FString& DataTablePath, FString& OutError)
	{
		const FString Trimmed = DataTablePath.TrimStartAndEnd();
		if (Trimmed.IsEmpty())
		{
			OutError = TEXT("DataTable is empty.");
			return nullptr;
		}
		UDataTable* Table = LoadObject<UDataTable>(nullptr, *Trimmed);
		if (Table == nullptr && FPackageName::IsValidLongPackageName(Trimmed))
		{
			const FString ObjectPath = FString::Printf(TEXT("%s.%s"), *Trimmed, *FPackageName::GetShortName(Trimmed));
			Table = LoadObject<UDataTable>(nullptr, *ObjectPath);
		}
		if (Table == nullptr)
		{
			OutError = FString::Printf(TEXT("DataTable '%s' could not be loaded."), *Trimmed);
		}
		return Table;
	}

	FEditorAutomationResult LoadFailure(const FString& Error)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			Error,
			TEXT("Pass a DataTable object path (\"/Game/Data/DT_X.DT_X\") or a package name (\"/Game/Data/DT_X\")."));
	}

	FEditorAutomationResult MissingRowStruct()
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotReady,
			TEXT("The DataTable has no row struct."),
			TEXT("Set the table's Row Struct in the DataTable asset first."));
	}

	/** The row name a write targets; a write never accepts an empty name. */
	FName RowKey(const FString& RowName)
	{
		return FName(*RowName.TrimStartAndEnd());
	}

	/** The object path behind a canonical `struct(...)` Type, or the path as given. */
	FString StructPathFromType(const FString& StructType)
	{
		const FString Trimmed = StructType.TrimStartAndEnd();
		if (Trimmed.StartsWith(TEXT("struct(")) && Trimmed.EndsWith(TEXT(")")))
		{
			return Trimmed.Mid(7, Trimmed.Len() - 8).TrimStartAndEnd();
		}
		return Trimmed;
	}

	/** Broadcast one row change so an open DataTable editor refreshes instead of showing stale rows. */
	void NotifyChange(UDataTable* Table, const FDataTableEditorUtils::EDataTableChangeInfo Info)
	{
		Table->MarkPackageDirty();
		FDataTableEditorUtils::BroadcastPostChange(Table, Info);
	}

	/**
	 * Parse one JSON object into a freshly initialized row struct.
	 *
	 * The target struct decides what a field means: structs are nested objects and a
	 * name field is an FName, exactly as FJsonObjectConverter writes them back out.
	 * Enum fields accept a number or the entry name.
	 */
	bool ParseRowJson(
		UScriptStruct* RowStruct,
		const FString& RowJson,
		uint8* OutRowMemory,
		FString& OutError)
	{
		TSharedPtr<FJsonObject> JsonObject;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(RowJson);
		if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
		{
			OutError = TEXT("RowJson is not a JSON object.");
			return false;
		}
		FText FailReason;
		if (!FJsonObjectConverter::JsonObjectToUStruct(JsonObject.ToSharedRef(), RowStruct, OutRowMemory, 0, 0, false, &FailReason))
		{
			OutError = FailReason.IsEmpty()
				? FString(TEXT("RowJson could not be applied to the row struct."))
				: FailReason.ToString();
			return false;
		}
		return true;
	}
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::GetDataTableInfo(
	const FString& DataTable,
	FEditorAutomationDataTableInfo& OutInfo)
{
	FString Error;
	UDataTable* Table = ResolveDataTable(DataTable, Error);
	if (Table == nullptr)
	{
		return LoadFailure(Error);
	}

	const UScriptStruct* RowStruct = Table->GetRowStruct();
	const TArray<FName> RowNames = Table->GetRowNames();
	OutInfo.TablePath = Table->GetPathName();
	OutInfo.bDirty = Table->GetOutermost() != nullptr && Table->GetOutermost()->IsDirty();
	if (RowStruct != nullptr)
	{
		OutInfo.RowStructPath = RowStruct->GetPathName();
		OutInfo.RowStructType = FString::Printf(TEXT("struct(%s)"), *RowStruct->GetPathName());
	}
	OutInfo.RowCount = RowNames.Num();
	const int32 Listed = FMath::Min(RowNames.Num(), MaxListedRowNames);
	OutInfo.RowNames.Reserve(Listed);
	for (int32 Index = 0; Index < Listed; ++Index)
	{
		OutInfo.RowNames.Add(RowNames[Index].ToString());
	}
	OutInfo.bRowNamesTruncated = RowNames.Num() > Listed;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::GetDataTableRow(
	const FString& DataTable,
	const FString& RowName,
	bool& bFound,
	FString& OutRowJson)
{
	FString Error;
	UDataTable* Table = ResolveDataTable(DataTable, Error);
	if (Table == nullptr)
	{
		return LoadFailure(Error);
	}
	const UScriptStruct* RowStruct = Table->GetRowStruct();
	if (RowStruct == nullptr)
	{
		return MissingRowStruct();
	}

	bFound = false;
	OutRowJson.Reset();
	const uint8* RowData = Table->FindRowUnchecked(RowKey(RowName));
	if (RowData == nullptr)
	{
		return FEditorAutomationResult::Success();
	}
	if (!FJsonObjectConverter::UStructToJsonObjectString(RowStruct, RowData, OutRowJson, 0, 0, 0))
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::SerializationFailed,
			TEXT("The row could not be serialized to JSON."),
			TEXT("Retry; if it persists the row struct may hold data the JSON writer does not support."));
	}
	bFound = true;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::SetDataTableRow(
	const FString& DataTable,
	const FString& RowName,
	const FString& RowJson,
	bool& bChanged)
{
	FString Error;
	UDataTable* Table = ResolveDataTable(DataTable, Error);
	if (Table == nullptr)
	{
		return LoadFailure(Error);
	}
	const UScriptStruct* RowStruct = Table->GetRowStruct();
	if (RowStruct == nullptr)
	{
		return MissingRowStruct();
	}
	bChanged = false;

	const FName Key = RowKey(RowName);
	if (Key.IsNone())
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("RowName is empty."),
			TEXT("Pass the row name, e.g. \"Sword_01\"."));
	}
	uint8* RowData = Table->FindRowUnchecked(Key);
	if (RowData == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("The DataTable has no row named '%s'."), *RowName),
			TEXT("Use AddDataTableRow to create it (this function replaces an existing row only)."));
	}

	FStructOnScope NewRow(const_cast<UScriptStruct*>(RowStruct));
	if (!ParseRowJson(const_cast<UScriptStruct*>(RowStruct), RowJson, NewRow.GetStructMemory(), Error))
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidJson,
			Error,
			TEXT("Pass the whole row as one JSON object keyed by the row struct's fields."));
	}

	Table->Modify();
	RowStruct->CopyScriptStruct(RowData, NewRow.GetStructMemory());
	NotifyChange(Table, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
	bChanged = true;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::AddDataTableRow(
	const FString& DataTable,
	const FString& RowName,
	const FString& RowJson,
	bool& bAdded)
{
	FString Error;
	UDataTable* Table = ResolveDataTable(DataTable, Error);
	if (Table == nullptr)
	{
		return LoadFailure(Error);
	}
	const UScriptStruct* RowStruct = Table->GetRowStruct();
	if (RowStruct == nullptr)
	{
		return MissingRowStruct();
	}
	bAdded = false;

	const FName Key = RowKey(RowName);
	if (Key.IsNone())
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("RowName is empty."),
			TEXT("Pass the row name, e.g. \"Sword_01\"."));
	}
	if (Table->FindRowUnchecked(Key) != nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("A row named '%s' already exists."), *RowName),
			TEXT("Use SetDataTableRow to replace an existing row."));
	}
	if (!RowStruct->IsChildOf(FTableRowBase::StaticStruct()))
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::WrongType,
			TEXT("The DataTable's row struct does not derive from FTableRowBase, so rows cannot be added."),
			TEXT("Pick a row struct that derives from FTableRowBase."));
	}

	FStructOnScope NewRow(const_cast<UScriptStruct*>(RowStruct));
	if (!ParseRowJson(const_cast<UScriptStruct*>(RowStruct), RowJson, NewRow.GetStructMemory(), Error))
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidJson,
			Error,
			TEXT("Pass the whole row as one JSON object keyed by the row struct's fields."));
	}

	Table->Modify();
#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 8)
	Table->AddRow(Key, NewRow.GetStructMemory(), RowStruct);
#else
	// Older engines only expose the typed overload publicly; the row struct
	// derives from FTableRowBase, whose subobject starts at offset 0.
	const FTableRowBase* BaseRow = reinterpret_cast<const FTableRowBase*>(NewRow.GetStructMemory());
	Table->AddRow(Key, *BaseRow);
#endif
	NotifyChange(Table, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
	bAdded = true;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::RemoveDataTableRow(
	const FString& DataTable,
	const FString& RowName,
	bool& bRemoved)
{
	FString Error;
	UDataTable* Table = ResolveDataTable(DataTable, Error);
	if (Table == nullptr)
	{
		return LoadFailure(Error);
	}
	bRemoved = false;

	const FName Key = RowKey(RowName);
	if (Key.IsNone())
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("RowName is empty."),
			TEXT("Pass the row name, e.g. \"Sword_01\"."));
	}
	if (Table->FindRowUnchecked(Key) == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("The DataTable has no row named '%s'."), *RowName),
			TEXT("Use GetDataTableInfo to list the table's row names."));
	}

	Table->Modify();
	Table->RemoveRow(Key);
	NotifyChange(Table, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
	bRemoved = true;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::CreateDataTable(
	const FString& AssetPath,
	const FString& RowStructType,
	const bool bReplaceExisting,
	const bool bSave,
	FString& OutTablePath)
{
	const FString Trimmed = AssetPath.TrimStartAndEnd();
	if (Trimmed.IsEmpty())
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("AssetPath is empty."),
			TEXT("Pass a content path, e.g. \"/Game/Data/DT_X\"."));
	}

	// Accept both a package path and an object path; the asset name is the tail.
	FString PackageName = Trimmed;
	const int32 DotIndex = PackageName.Find(TEXT("."), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
	if (DotIndex != INDEX_NONE)
	{
		PackageName.LeftInline(DotIndex);
	}
	if (!FPackageName::IsValidLongPackageName(PackageName))
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("'%s' is not a valid content path."), *Trimmed),
			TEXT("Pass a /Game content path, e.g. \"/Game/Data/DT_X\"."));
	}
	const FString AssetName = FPackageName::GetShortName(PackageName);
	const FString ObjectPath = FString::Printf(TEXT("%s.%s"), *PackageName, *AssetName);

	UObject* Existing = LoadObject<UObject>(nullptr, *ObjectPath);
	if (Existing != nullptr)
	{
		if (!bReplaceExisting)
		{
			return FEditorAutomationResult::Failure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("An asset named '%s' already exists."), *AssetName),
				TEXT("Pass bReplaceExisting=true to replace it."));
		}
		ObjectTools::DeleteSingleObject(Existing);
	}

	UScriptStruct* RowStruct = nullptr;
	const FString StructType = RowStructType.TrimStartAndEnd();
	if (!StructType.IsEmpty())
	{
		RowStruct = LoadObject<UScriptStruct>(nullptr, *StructPathFromType(StructType));
		if (RowStruct == nullptr)
		{
			return FEditorAutomationResult::Failure(
				EEditorAutomationResultCode::NotFound,
				FString::Printf(TEXT("Row struct '%s' could not be loaded."), *StructType),
				TEXT("Pass a canonical struct Type (\"struct(/Script/Module.Name)\") or a struct object path."));
		}
		if (!RowStruct->IsChildOf(FTableRowBase::StaticStruct()))
		{
			return FEditorAutomationResult::Failure(
				EEditorAutomationResultCode::WrongType,
				TEXT("The row struct does not derive from FTableRowBase, so a DataTable cannot use it."),
				TEXT("Pick a struct that derives from FTableRowBase."));
		}
	}

	UPackage* Package = CreatePackage(*PackageName);
	if (Package == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::EditorRefused,
			FString::Printf(TEXT("Could not create package '%s'."), *PackageName));
	}
	UDataTable* Table = NewObject<UDataTable>(Package, FName(*AssetName), RF_Public | RF_Standalone);
	Table->RowStruct = RowStruct;
	Table->MarkPackageDirty();
	FAssetRegistryModule::AssetCreated(Table);

	if (bSave)
	{
		const FString FileName = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.SaveFlags = SAVE_NoError;
		SaveArgs.bSlowTask = false;
		if (!UPackage::SavePackage(Package, Table, *FileName, SaveArgs))
		{
			return FEditorAutomationResult::Failure(
				EEditorAutomationResultCode::EditorRefused,
				FString::Printf(TEXT("Failed to save DataTable package '%s'."), *PackageName));
		}
	}

	OutTablePath = Table->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationDataTableLibrary::DeleteDataTable(
	const FString& DataTable,
	bool& bDeleted)
{
	FString Error;
	UDataTable* Table = ResolveDataTable(DataTable, Error);
	if (Table == nullptr)
	{
		return LoadFailure(Error);
	}
	bDeleted = false;
	TArray<UObject*> Objects;
	Objects.Add(Table);
	const int32 Deleted = ObjectTools::DeleteObjectsUnchecked(Objects);
	if (Deleted == 0)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::EditorRefused,
			FString::Printf(TEXT("The DataTable '%s' could not be deleted."), *DataTable),
			TEXT("It may still be referenced by another loaded asset; close its editor tab and retry."));
	}
	bDeleted = true;
	return FEditorAutomationResult::Success();
}
