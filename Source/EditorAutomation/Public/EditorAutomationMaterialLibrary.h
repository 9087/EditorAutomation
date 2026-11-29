// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "EditorAutomationCoreLibrary.h"
#include "EditorAutomationMaterialLibrary.generated.h"

class UMaterial;
class UMaterialExpression;
class UMaterialInstanceConstant;

/** Material asset and graph editing used by the UMG animation/materials workflow. */
UCLASS()
class EDITORAUTOMATION_API UEditorAutomationMaterialLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Create an empty Material asset; OutMaterialPath receives its object path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationMaterial")
	static FEditorAutomationResult CreateMaterial(const FString& AssetPath, FString& OutMaterialPath);

	/** Create a Material Instance Constant from a parent Material. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationMaterial")
	static FEditorAutomationResult CreateMaterialInstance(
		const FString& AssetPath,
		const FString& ParentMaterialPath,
		FString& OutInstancePath);

	/** Add one material expression node; OutExpressionPath receives its object path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationMaterial")
	static FEditorAutomationResult AddMaterialExpression(
		const FString& MaterialPath,
		const FString& ExpressionClassPath,
		int32 NodePosX,
		int32 NodePosY,
		FString& OutExpressionPath);

	/** Connect one expression output to another expression input. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationMaterial")
	static FEditorAutomationResult ConnectMaterialExpressions(
		const FString& FromExpressionPath,
		const FString& FromOutputName,
		const FString& ToExpressionPath,
		const FString& ToInputName);

	/** Connect an expression output to a material property input (EMaterialProperty numeric value). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationMaterial")
	static FEditorAutomationResult ConnectMaterialProperty(
		const FString& FromExpressionPath,
		const FString& FromOutputName,
		int32 Property);

	/** Recompile the material and its dependent instances. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationMaterial")
	static FEditorAutomationResult RecompileMaterial(const FString& MaterialPath);
};
