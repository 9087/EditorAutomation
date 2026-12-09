// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"

#include "EditorAutomationCoreLibrary.h"

#include "EditorAutomationDataTableLibrary.generated.h"

/**
 * One DataTable's shape: which asset, which row struct, and the rows it holds.
 *
 * The row names are a listing budget, not the whole truth: a huge table reports
 * its full RowCount but caps RowNames so one read cannot answer megabytes.
 */
USTRUCT(BlueprintType)
struct FEditorAutomationDataTableInfo
{
	GENERATED_BODY()

	/** Object path of the table asset. */
	UPROPERTY(BlueprintReadOnly) FString TablePath;

	/** Canonical Type of the row struct, e.g. "struct(/Script/Game.DTRow_Item)". */
	UPROPERTY(BlueprintReadOnly) FString RowStructType;

	/** Object path of the row struct, e.g. /Script/Game.DTRow_Item. */
	UPROPERTY(BlueprintReadOnly) FString RowStructPath;

	/** How many rows the table holds. */
	UPROPERTY(BlueprintReadOnly) int32 RowCount = 0;

	/** Row names in the table's own order, capped by the read budget. */
	UPROPERTY(BlueprintReadOnly) TArray<FString> RowNames;

	/** Whether RowNames was cut short by the read budget. */
	UPROPERTY(BlueprintReadOnly) bool bRowNamesTruncated = false;

	/** Whether the table's package has unsaved changes. */
	UPROPERTY(BlueprintReadOnly) bool bDirty = false;
};

/**
 * DataTable reads and writes through the asset itself.
 *
 * Remote Control addresses editor objects, not spreadsheet rows, so these
 * functions are the row-level bridge: the tool layer reads a row as JSON, edits
 * that JSON, and writes it back. Every write goes through Modify + MarkPackageDirty
 * and broadcasts DataTableEditorUtils' change, so an open DataTable editor
 * refreshes rather than showing stale rows.
 */
UCLASS()
class EDITORAUTOMATION_API UEditorAutomationDataTableLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Describe one DataTable asset: row struct, row count, row names (capped) and dirty state. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult GetDataTableInfo(
		const FString& DataTable,
		FEditorAutomationDataTableInfo& OutInfo);

	/**
	 * Read one row as pretty JSON.
	 *
	 * bFound is data: a missing row is not an error, so a caller can probe a row
	 * name without turning "not there" into a failed call.
	 */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult GetDataTableRow(
		const FString& DataTable,
		const FString& RowName,
		bool& bFound,
		FString& OutRowJson);

	/** Replace one existing row from JSON; bChanged reports whether a write happened. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult SetDataTableRow(
		const FString& DataTable,
		const FString& RowName,
		const FString& RowJson,
		bool& bChanged);

	/** Add one row from JSON; fails when the row already exists (use SetDataTableRow for that). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult AddDataTableRow(
		const FString& DataTable,
		const FString& RowName,
		const FString& RowJson,
		bool& bAdded);

	/** Remove one row; fails when the row does not exist. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult RemoveDataTableRow(
		const FString& DataTable,
		const FString& RowName,
		bool& bRemoved);

	/**
	 * Create one DataTable asset.
	 *
	 * AssetPath is a package path ("/Game/Data/DT_X") or an object path
	 * ("/Game/Data/DT_X.DT_X"). RowStructType is a canonical "struct(...)" Type or a
	 * struct object path; an empty value creates a table without a row struct (one
	 * can be picked in the DataTable editor later). bSave writes the package to
	 * disk; without it the new asset stays unsaved in the content browser.
	 */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult CreateDataTable(
		const FString& AssetPath,
		const FString& RowStructType,
		bool bReplaceExisting,
		bool bSave,
		FString& OutTablePath);

	/** Delete one DataTable asset (object path or package name); bDeleted reports the outcome. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomation|DataTable")
	static FEditorAutomationResult DeleteDataTable(
		const FString& DataTable,
		bool& bDeleted);
};
