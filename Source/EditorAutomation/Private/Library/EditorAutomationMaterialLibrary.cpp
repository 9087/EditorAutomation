// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#include "EditorAutomationMaterialLibrary.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Factories/MaterialFactoryNew.h"
#include "Factories/MaterialInstanceConstantFactoryNew.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

namespace
{
	FEditorAutomationResult MaterialFailure(const FString& Message, const FString& Hint = FString())
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::EditorRefused, Message, Hint);
	}

	UMaterial* LoadMaterial(const FString& MaterialPath)
	{
		if (MaterialPath.IsEmpty()) return nullptr;
		return LoadObject<UMaterial>(nullptr, *MaterialPath);
	}
}

FEditorAutomationResult UEditorAutomationMaterialLibrary::CreateMaterial(
	const FString& AssetPath,
	FString& OutMaterialPath)
{
	if (AssetPath.IsEmpty())
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::InvalidArgument, TEXT("AssetPath is required."));
	}
	if (FPackageName::DoesPackageExist(AssetPath) || LoadObject<UObject>(nullptr, *AssetPath) != nullptr)
	{
		return MaterialFailure(
			FString::Printf(TEXT("Asset '%s' already exists."), *AssetPath),
			TEXT("Pass a new Material asset path."));
	}

	UPackage* Package = CreatePackage(*AssetPath);
	if (Package == nullptr)
	{
		return MaterialFailure(FString::Printf(TEXT("Could not create package '%s'."), *AssetPath));
	}
	UMaterialFactoryNew* Factory = NewObject<UMaterialFactoryNew>();
	UMaterial* Material = Cast<UMaterial>(Factory->FactoryCreateNew(
		UMaterial::StaticClass(),
		Package,
		FName(*FPaths::GetBaseFilename(AssetPath)),
		RF_Public | RF_Standalone,
		nullptr,
		GWarn));
	if (Material == nullptr)
	{
		return MaterialFailure(TEXT("MaterialFactoryNew failed."));
	}
	FAssetRegistryModule::AssetCreated(Material);
	Material->MarkPackageDirty();
	OutMaterialPath = Material->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationMaterialLibrary::CreateMaterialInstance(
	const FString& AssetPath,
	const FString& ParentMaterialPath,
	FString& OutInstancePath)
{
	UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, *ParentMaterialPath);
	if (Parent == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Parent material '%s' was not found."), *ParentMaterialPath));
	}
	if (AssetPath.IsEmpty())
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::InvalidArgument, TEXT("AssetPath is required."));
	}
	if (FPackageName::DoesPackageExist(AssetPath) || LoadObject<UObject>(nullptr, *AssetPath) != nullptr)
	{
		return MaterialFailure(FString::Printf(TEXT("Asset '%s' already exists."), *AssetPath));
	}

	UPackage* Package = CreatePackage(*AssetPath);
	UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
	Factory->InitialParent = Parent;
	UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Factory->FactoryCreateNew(
		UMaterialInstanceConstant::StaticClass(),
		Package,
		FName(*FPaths::GetBaseFilename(AssetPath)),
		RF_Public | RF_Standalone,
		nullptr,
		GWarn));
	if (Instance == nullptr)
	{
		return MaterialFailure(TEXT("MaterialInstanceConstantFactoryNew failed."));
	}
	FAssetRegistryModule::AssetCreated(Instance);
	Instance->MarkPackageDirty();
	OutInstancePath = Instance->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationMaterialLibrary::AddMaterialExpression(
	const FString& MaterialPath,
	const FString& ExpressionClassPath,
	const int32 NodePosX,
	const int32 NodePosY,
	FString& OutExpressionPath)
{
	UMaterial* Material = LoadMaterial(MaterialPath);
	if (Material == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Material '%s' was not found."), *MaterialPath));
	}
	UClass* ExpressionClass = LoadClass<UMaterialExpression>(nullptr, *ExpressionClassPath);
	if (ExpressionClass == nullptr || !ExpressionClass->IsChildOf(UMaterialExpression::StaticClass()))
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Material expression class '%s' was not found."), *ExpressionClassPath));
	}
	UMaterialExpression* Expression = UMaterialEditingLibrary::CreateMaterialExpression(Material, ExpressionClass, NodePosX, NodePosY);
	if (Expression == nullptr)
	{
		return MaterialFailure(TEXT("Could not create the material expression."));
	}
	OutExpressionPath = Expression->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationMaterialLibrary::ConnectMaterialExpressions(
	const FString& FromExpressionPath,
	const FString& FromOutputName,
	const FString& ToExpressionPath,
	const FString& ToInputName)
{
	UMaterialExpression* From = LoadObject<UMaterialExpression>(nullptr, *FromExpressionPath);
	UMaterialExpression* To = LoadObject<UMaterialExpression>(nullptr, *ToExpressionPath);
	if (From == nullptr || To == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			TEXT("From or To material expression was not found."));
	}
	if (!UMaterialEditingLibrary::ConnectMaterialExpressions(From, FromOutputName, To, ToInputName))
	{
		return MaterialFailure(
			TEXT("Could not connect the material expressions."),
			TEXT("Check the expression input/output names."));
	}
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationMaterialLibrary::ConnectMaterialProperty(
	const FString& FromExpressionPath,
	const FString& FromOutputName,
	const int32 Property)
{
	UMaterialExpression* From = LoadObject<UMaterialExpression>(nullptr, *FromExpressionPath);
	if (From == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			TEXT("Material expression was not found."));
	}
	UMaterial* Material = Cast<UMaterial>(From->GetOuter());
	if (Material == nullptr)
	{
		return MaterialFailure(TEXT("The expression is not owned by a Material."));
	}
	if (!UMaterialEditingLibrary::ConnectMaterialProperty(From, FromOutputName, static_cast<EMaterialProperty>(Property)))
	{
		return MaterialFailure(TEXT("Could not connect the expression to the material property."));
	}
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationMaterialLibrary::RecompileMaterial(const FString& MaterialPath)
{
	UMaterial* Material = LoadMaterial(MaterialPath);
	if (Material == nullptr)
	{
		return FEditorAutomationResult::Failure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Material '%s' was not found."), *MaterialPath));
	}
	Material->MarkPackageDirty();
	UMaterialEditingLibrary::RecompileMaterial(Material);
	return FEditorAutomationResult::Success();
}
