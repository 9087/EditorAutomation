// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#include "EditorAutomationUMGEditorLibrary.h"

#include "Blueprint/UserWidget.h"
#include "BaseWidgetBlueprint.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintFactory.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "UObject/Package.h"
#include "Blueprint/WidgetTree.h"
#include "Components/ContentWidget.h"
#include "Components/SlateWrapperTypes.h"
#include "Components/TextBlock.h"
#include "Components/PanelWidget.h"
#include "Components/PanelSlot.h"
#include "EditorAutomationCoreLibrary.h"
#include "EditorAutomationBlueprintLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "WidgetBlueprintEditor.h"
#include "WidgetBlueprintEditorUtils.h"
#include "Animation/WidgetAnimation.h"
#include "Animation/MovieSceneWidgetMaterialTrack.h"
#include "Animation/WidgetMaterialTrackUtilities.h"
#include "Sections/MovieSceneParameterSection.h"
#include "Curves/RichCurve.h"
#include "MovieScene.h"
#include "Sections/MovieSceneDoubleSection.h"
#include "Sections/MovieSceneFloatSection.h"
#include "Tracks/MovieSceneDoubleTrack.h"
#include "Tracks/MovieSceneFloatTrack.h"
#include "Tracks/MovieScenePropertyTrack.h"
#include "BlueprintModes/WidgetBlueprintApplicationModes.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor.h"

#include <type_traits>

namespace
{
	FEditorAutomationResult UMGEditorFailure(const FString& Message)
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::InvalidArgument, Message);
	}

	FEditorAutomationResult UMGEditorFailure(
		const EEditorAutomationResultCode Code,
		const FString& Message,
		const FString& Hint = FString())
	{
		return FEditorAutomationResult::Failure(Code, Message, Hint);
	}

	UWidgetBlueprint* LoadWidgetBlueprint(const FString& Path)
	{
		if (Path.IsEmpty()) return nullptr;
		if (UWidgetBlueprint* Found = LoadObject<UWidgetBlueprint>(nullptr, *Path)) return Found;
		if (!Path.Contains(TEXT(".")))
		{
			return LoadObject<UWidgetBlueprint>(nullptr, *(Path + TEXT(".") + FPaths::GetBaseFilename(Path)));
		}
		return nullptr;
	}

	UWidgetTree* WidgetTreeOf(UWidget* Widget)
	{
		return Widget != nullptr ? Widget->GetTypedOuter<UWidgetTree>() : nullptr;
	}

	/**
	 * Any object already living under the WidgetTree with this name.
	 *
	 * FindWidget() only walks widgets attached to the root, but ConstructWidget()
	 * allocates in the WidgetTree's outer and therefore also collides with detached
	 * widgets. NewObject() treats a same-name object of a different class as a fatal
	 * error, so the name must be checked against every object in that outer, not just
	 * the attached tree.
	 */
	UObject* FindWidgetTreeNamedObject(UWidgetTree* Tree, const FName WidgetName)
	{
		if (Tree == nullptr || WidgetName.IsNone()) return nullptr;
		return StaticFindObject(UObject::StaticClass(), Tree, *WidgetName.ToString());
	}

	/** A unique widget name in this tree, including detached widgets that still reserve their names. */
	FString MakeUniqueWidgetName(UWidgetTree* Tree, const FString& BaseName)
	{
		FString Base = BaseName.IsEmpty() ? TEXT("Widget") : BaseName;
		FString Candidate = Base;
		int32 Suffix = 1;
		while (Tree->FindWidget(FName(*Candidate)) != nullptr
			|| FindWidgetTreeNamedObject(Tree, FName(*Candidate)) != nullptr)
		{
			Candidate = FString::Printf(TEXT("%s_%d"), *Base, Suffix++);
		}
		return Candidate;
	}

	/** Load a UPanelWidget subclass suitable for wrapping or replacing a widget. */
	UClass* LoadPanelWidgetClass(const FString& WidgetClassPath, FEditorAutomationResult& OutError)
	{
		UClass* WidgetClass = LoadClass<UWidget>(nullptr, *WidgetClassPath);
		if (WidgetClass == nullptr)
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::NotFound,
				FString::Printf(TEXT("Widget class '%s' was not found."), *WidgetClassPath),
				TEXT("Pass a UMG panel class path, e.g. /Script/UMG.VerticalBox."));
			return nullptr;
		}
		if (!WidgetClass->IsChildOf(UPanelWidget::StaticClass()))
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("Widget class '%s' is not a UPanelWidget subclass."), *WidgetClass->GetPathName()),
				TEXT("Wrap/Replace need a container class, e.g. /Script/UMG.VerticalBox or /Script/UMG.Border."));
			return nullptr;
		}
		if (WidgetClass->HasAnyClassFlags(CLASS_Abstract))
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("Widget class '%s' is abstract."), *WidgetClass->GetPathName()),
				TEXT("Pass a concrete UMG panel class."));
			return nullptr;
		}
		return WidgetClass;
	}

	/** Construct one widget with a validated unique name. */
	UWidget* ConstructNamedWidget(
		UWidgetTree* Tree,
		UClass* WidgetClass,
		const FString& RequestedName,
		const FString& AutoBaseName,
		FString& OutName,
		FEditorAutomationResult& OutError)
	{
		const bool bExplicitName = !RequestedName.IsEmpty();
		const FString Name = bExplicitName ? RequestedName : MakeUniqueWidgetName(Tree, AutoBaseName);
		if (bExplicitName
			&& (Tree->FindWidget(FName(*Name)) != nullptr
				|| FindWidgetTreeNamedObject(Tree, FName(*Name)) != nullptr))
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("Widget name '%s' is already used."), *Name),
				TEXT("Pass a unique widget name (detached widgets under the same WidgetTree also reserve their names)."));
			return nullptr;
		}

		UWidget* Widget = Tree->ConstructWidget<UWidget>(WidgetClass, FName(*Name));
		if (Widget == nullptr)
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::EditorRefused,
				TEXT("Could not construct the widget."));
			return nullptr;
		}
		OutName = Name;
		return Widget;
	}

	/** Rename one template widget out of the way so its name can be reused. */
	void RetireWidget(UWidget* Widget)
	{
		if (Widget == nullptr) return;
		Widget->Rename(nullptr, GetTransientPackage(), REN_DoNotDirty | REN_DontCreateRedirectors);
	}

	// UE 5.6+ keeps UWidgetBlueprint::WidgetVariableNameToGuidMap in sync from the
	// editor hierarchy through these hooks. Widgets constructed directly with
	// UWidgetTree::ConstructWidget bypass that path, so the first compile sees an
	// incomplete map and ValidateAndFixUpVariableGuids assigns fresh, non-deterministic
	// GUIDs. Detect the hooks instead of guarding on an engine version, because some
	// branches backport only part of the API.
	template <typename T, typename = void>
	struct THasWidgetVariableAdded : std::false_type
	{
	};

	template <typename T>
	struct THasWidgetVariableAdded<T, std::void_t<
		decltype(std::declval<T*>()->OnVariableAdded(std::declval<const FName&>()))>> : std::true_type
	{
	};

	template <typename T, typename = void>
	struct THasWidgetVariableGuidMap : std::false_type
	{
	};

	template <typename T>
	struct THasWidgetVariableGuidMap<T, std::void_t<
		decltype(std::declval<T*>()->WidgetVariableNameToGuidMap)>> : std::true_type
	{
	};

	template <typename T, typename = void>
	struct THasWidgetVariableRemoved : std::false_type
	{
	};

	template <typename T>
	struct THasWidgetVariableRemoved<T, std::void_t<
		decltype(std::declval<T*>()->OnVariableRemoved(std::declval<const FName&>()))>> : std::true_type
	{
	};

	template <typename T, typename = void>
	struct THasWidgetVariableRenamed : std::false_type
	{
	};

	template <typename T>
	struct THasWidgetVariableRenamed<T, std::void_t<
		decltype(std::declval<T*>()->OnVariableRenamed(
			std::declval<const FName&>(),
			std::declval<const FName&>()))>> : std::true_type
	{
	};

	template <typename TBlueprint>
	bool WidgetVariableGuidMapContains(TBlueprint* Blueprint, const FName& VariableName)
	{
		if constexpr (THasWidgetVariableGuidMap<TBlueprint>::value)
		{
			return Blueprint->WidgetVariableNameToGuidMap.Contains(VariableName);
		}
		return false;
	}

	template <typename TBlueprint>
	void NotifyWidgetVariableAdded(TBlueprint* Blueprint, const FName& VariableName)
	{
		// OnVariableAdded allocates a new GUID. Never call it for a name that is
		// already mapped: replacement can reuse the old name and must keep its GUID.
		if constexpr (THasWidgetVariableGuidMap<TBlueprint>::value)
		{
			if (Blueprint->WidgetVariableNameToGuidMap.Contains(VariableName)) return;
		}
		if constexpr (THasWidgetVariableAdded<TBlueprint>::value)
		{
			Blueprint->OnVariableAdded(VariableName);
		}
	}

	template <typename TBlueprint>
	void NotifyWidgetVariableRemoved(TBlueprint* Blueprint, const FName& VariableName)
	{
		if constexpr (THasWidgetVariableGuidMap<TBlueprint>::value)
		{
			if (!Blueprint->WidgetVariableNameToGuidMap.Contains(VariableName)) return;
		}
		if constexpr (THasWidgetVariableRemoved<TBlueprint>::value)
		{
			Blueprint->OnVariableRemoved(VariableName);
		}
	}

	template <typename TBlueprint>
	void NotifyWidgetVariableRenamed(TBlueprint* Blueprint, const FName& OldName, const FName& NewName)
	{
		if constexpr (THasWidgetVariableGuidMap<TBlueprint>::value)
		{
			if (!Blueprint->WidgetVariableNameToGuidMap.Contains(OldName))
			{
				// No saved GUID to move (for example a legacy widget created before
				// the hooks were wired up); record the new name instead.
				NotifyWidgetVariableAdded(Blueprint, NewName);
				return;
			}
		}
		if constexpr (THasWidgetVariableRenamed<TBlueprint>::value)
		{
			Blueprint->OnVariableRenamed(OldName, NewName);
		}
	}

	/** Keep animation bindings pointing at a renamed widget. */
	void RetargetAnimationBindings(UWidgetBlueprint* Blueprint, const FName& OldName, const FName& NewName)
	{
		if (Blueprint == nullptr || OldName == NewName) return;
		for (UWidgetAnimation* Animation : Blueprint->Animations)
		{
			if (Animation == nullptr) continue;
			bool bChanged = false;
			for (FWidgetAnimationBinding& Binding : Animation->AnimationBindings)
			{
				if (Binding.WidgetName == OldName)
				{
					Binding.WidgetName = NewName;
					bChanged = true;
				}
				if (Binding.SlotWidgetName == OldName)
				{
					Binding.SlotWidgetName = NewName;
					bChanged = true;
				}
			}
			if (bChanged) Animation->Modify();
		}
	}

	/** Drop animation bindings that referenced a removed widget. */
	void RemoveAnimationBindings(UWidgetBlueprint* Blueprint, const FName& RemovedName)
	{
		if (Blueprint == nullptr) return;
		for (UWidgetAnimation* Animation : Blueprint->Animations)
		{
			if (Animation == nullptr) continue;
			const int32 Removed = Animation->AnimationBindings.RemoveAll(
				[&RemovedName](const FWidgetAnimationBinding& Binding)
				{
					return Binding.WidgetName == RemovedName || Binding.SlotWidgetName == RemovedName;
				});
			if (Removed > 0) Animation->Modify();
		}
	}

	void MarkOwningBlueprintDirty(UWidget* Widget)
	{
		if (UWidgetBlueprint* Blueprint = Widget != nullptr ? Widget->GetTypedOuter<UWidgetBlueprint>() : nullptr)
		{
			Blueprint->Modify();
			FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		}
	}

	void MarkOwningBlueprintDirty(UPanelSlot* Slot)
	{
		if (UWidgetBlueprint* Blueprint = Slot != nullptr ? Slot->GetTypedOuter<UWidgetBlueprint>() : nullptr)
		{
			Blueprint->Modify();
			FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		}
	}

	void CollectWidgets(UWidget* Widget, TArray<UWidget*>& Out)
	{
		if (Widget == nullptr) return;
		Out.Add(Widget);
		if (Widget->IsA<UUserWidget>()) return;
		if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (int32 Index = 0; Index < Panel->GetChildrenCount(); ++Index)
			{
				CollectWidgets(Panel->GetChildAt(Index), Out);
			}
		}
		else if (UContentWidget* Content = Cast<UContentWidget>(Widget))
		{
			CollectWidgets(Content->GetContent(), Out);
		}
	}
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::OpenWidgetGraph(const FString& WidgetBlueprintPath)
{
	UWidgetBlueprint* Blueprint = LoadWidgetBlueprint(WidgetBlueprintPath);
	if (Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("WidgetBlueprint '%s' could not be loaded."), *WidgetBlueprintPath),
			TEXT("Pass a WidgetBlueprint asset path (/Game/Dir/WBP) or object path (/Game/Dir/WBP.WBP)."));
	}
	if (GEditor == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotReady,
			TEXT("The editor is not available."),
			TEXT("Run this call inside the Unreal editor process."));
	}
	UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (Subsystem == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotReady,
			TEXT("The asset editor subsystem is not available."),
			TEXT("Run this call inside the Unreal editor process."));
	}
	Subsystem->OpenEditorForAsset(Blueprint);
	IAssetEditorInstance* Instance = Subsystem->FindEditorForAsset(Blueprint, true);
	if (FWidgetBlueprintEditor* WidgetEditor = static_cast<FWidgetBlueprintEditor*>(Instance))
	{
		WidgetEditor->SetCurrentMode(FWidgetBlueprintApplicationModes::GraphMode);
		return FEditorAutomationResult::Success();
	}
	return UMGEditorFailure(
		EEditorAutomationResultCode::EditorRefused,
		TEXT("The WidgetBlueprint editor did not open in graph mode."),
		TEXT("Check GetRecentLog for the editor reason."));
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::CreateWidgetBlueprint(
	const FString& AssetPath,
	const FString& ParentClassPath,
	FString& OutWidgetBlueprintPath)
{
	if (AssetPath.IsEmpty())
	{
		return UMGEditorFailure(TEXT("AssetPath is required."));
	}
	if (LoadObject<UObject>(nullptr, *AssetPath) != nullptr)
	{
		return UMGEditorFailure(FString::Printf(TEXT("Asset '%s' already exists."), *AssetPath));
	}
	UClass* ParentClass = ParentClassPath.IsEmpty() ? UUserWidget::StaticClass() : LoadObject<UClass>(nullptr, *ParentClassPath);
	if (ParentClass == nullptr || !ParentClass->IsChildOf(UUserWidget::StaticClass()))
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Parent class '%s' is not a UUserWidget subclass."), *ParentClassPath),
			TEXT("Pass /Script/UMG.UserWidget or a WidgetBlueprint generated class path."));
	}
	UPackage* Package = CreatePackage(*AssetPath);
	if (Package == nullptr)
	{
		return UMGEditorFailure(FString::Printf(TEXT("Could not create the target package '%s'."), *AssetPath));
	}
	UWidgetBlueprintFactory* Factory = NewObject<UWidgetBlueprintFactory>();
	Factory->BlueprintType = BPTYPE_Normal;
	Factory->ParentClass = ParentClass;
	UWidgetBlueprint* Blueprint = Cast<UWidgetBlueprint>(Factory->FactoryCreateNew(
		UWidgetBlueprint::StaticClass(),
		Package,
		FName(*FPaths::GetBaseFilename(AssetPath)),
		RF_Public | RF_Standalone,
		nullptr,
		GWarn));
	if (Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("WidgetBlueprintFactory failed."),
			TEXT("Check that the path is writable and no asset already exists there."));
	}
	FAssetRegistryModule::AssetCreated(Blueprint);
	OutWidgetBlueprintPath = Blueprint->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::AddRootWidget(
	const FString& WidgetBlueprintPath,
	const FString& WidgetClassPath,
	const FName WidgetName,
	FString& OutWidgetPath)
{
	UWidgetBlueprint* Blueprint = LoadWidgetBlueprint(WidgetBlueprintPath);
	if (Blueprint == nullptr || Blueprint->WidgetTree == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("WidgetBlueprint '%s' could not be loaded."), *WidgetBlueprintPath),
			TEXT("Pass a WidgetBlueprint asset path (/Game/Dir/WBP) or object path (/Game/Dir/WBP.WBP)."));
	}
	if (Blueprint->WidgetTree->RootWidget != nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("WidgetBlueprint already has a root widget."),
			TEXT("Use AddWidget on the existing root instead."));
	}
	UClass* WidgetClass = LoadClass<UWidget>(nullptr, *WidgetClassPath);
	if (WidgetClass == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Widget class '%s' was not found."), *WidgetClassPath),
			TEXT("Pass a UMG widget class path, e.g. /Script/UMG.VerticalBox."));
	}
	if (WidgetName.IsNone()
		|| Blueprint->WidgetTree->FindWidget(WidgetName) != nullptr
		|| FindWidgetTreeNamedObject(Blueprint->WidgetTree, WidgetName) != nullptr)
	{
		return UMGEditorFailure(TEXT("WidgetName is empty or already used."));
	}
	UWidget* Root = Blueprint->WidgetTree->ConstructWidget<UWidget>(WidgetClass, WidgetName);
	if (Root == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("Could not construct the root widget."));
	}
	Blueprint->WidgetTree->RootWidget = Root;
	Blueprint->Modify();
	NotifyWidgetVariableAdded(Blueprint, WidgetName);
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutWidgetPath = Root->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetTree(
	const FString& WidgetBlueprintPath,
	TArray<UWidget*>& OutWidgets)
{
	UWidgetBlueprint* Blueprint = LoadWidgetBlueprint(WidgetBlueprintPath);
	if (Blueprint == nullptr || Blueprint->WidgetTree == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("WidgetBlueprint '%s' could not be loaded."), *WidgetBlueprintPath),
			TEXT("Pass a WidgetBlueprint asset path (/Game/Dir/WBP) or object path (/Game/Dir/WBP.WBP)."));
	}
	CollectWidgets(Blueprint->WidgetTree->RootWidget, OutWidgets);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetParent(UWidget* Widget, UWidget*& OutParent)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is null."),
			TEXT("Pass a UWidget object path from GetWidgetTree."));
	}
	OutParent = Widget->Slot != nullptr ? Widget->Slot->Parent : nullptr;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetChildren(
	UWidget* Widget,
	TArray<UWidget*>& OutChildren)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is null."),
			TEXT("Pass a UWidget object path from GetWidgetTree."));
	}
	// A UserWidget's design-time tree hangs off WidgetTree->RootWidget; returning empty hid
	// NamedSlot content (the slot widget lives inside that tree).
	if (UUserWidget* UserWidget = Cast<UUserWidget>(Widget))
	{
		if (UserWidget->WidgetTree != nullptr && UserWidget->WidgetTree->RootWidget != nullptr)
		{
			OutChildren.Add(UserWidget->WidgetTree->RootWidget);
		}
		return FEditorAutomationResult::Success();
	}
	if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
	{
		for (int32 Index = 0; Index < Panel->GetChildrenCount(); ++Index)
		{
			OutChildren.Add(Panel->GetChildAt(Index));
		}
	}
	else if (UContentWidget* Content = Cast<UContentWidget>(Widget))
	{
		if (Content->GetContent() != nullptr) OutChildren.Add(Content->GetContent());
	}
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetSlot(UWidget* Widget, UPanelSlot*& OutSlot)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is null."),
			TEXT("Pass a UWidget object path from GetWidgetTree."));
	}
	OutSlot = Widget->Slot;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::AddWidget(
	UWidget* Parent,
	const FString& WidgetClassPath,
	const FName WidgetName,
	int32 ChildIndex,
	FString& OutWidgetPath)
{
	UWidgetTree* Tree = WidgetTreeOf(Parent);
	if (Parent == nullptr || Tree == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Parent widget is invalid or not owned by a WidgetTree."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}
	UClass* WidgetClass = LoadClass<UWidget>(nullptr, *WidgetClassPath);
	if (WidgetClass == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("Widget class '%s' was not found."), *WidgetClassPath),
			TEXT("Pass a UMG widget class path, e.g. /Script/UMG.TextBlock."));
	}
	if (WidgetName.IsNone()
		|| Tree->FindWidget(WidgetName) != nullptr
		|| FindWidgetTreeNamedObject(Tree, WidgetName) != nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Widget name '%s' is empty or already used."), *WidgetName.ToString()),
			TEXT("Pass a unique widget name (detached widgets under the same WidgetTree also reserve their names)."));
	}

	UWidget* NewWidget = Tree->ConstructWidget<UWidget>(WidgetClass, WidgetName);
	if (NewWidget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("Could not construct the widget."));
	}

	if (UPanelWidget* Panel = Cast<UPanelWidget>(Parent))
	{
		if (ChildIndex >= 0 && ChildIndex <= Panel->GetChildrenCount())
		{
			Panel->InsertChildAt(ChildIndex, NewWidget);
		}
		else if (ChildIndex < 0)
		{
			Panel->AddChild(NewWidget);
		}
		else
		{
			Tree->RemoveWidget(NewWidget);
			return UMGEditorFailure(TEXT("ChildIndex is outside the parent's child range."));
		}
	}
	else if (UContentWidget* Content = Cast<UContentWidget>(Parent))
	{
		if (ChildIndex > 0)
		{
			Tree->RemoveWidget(NewWidget);
			return UMGEditorFailure(TEXT("A content parent supports only child index 0."));
		}
		Content->SetContent(NewWidget);
	}
	else
	{
		Tree->RemoveWidget(NewWidget);
		return UMGEditorFailure(TEXT("Parent must be a PanelWidget or ContentWidget."));
	}

	MarkOwningBlueprintDirty(NewWidget);
	if (UWidgetBlueprint* Blueprint = NewWidget->GetTypedOuter<UWidgetBlueprint>())
	{
		NotifyWidgetVariableAdded(Blueprint, NewWidget->GetFName());
	}
	OutWidgetPath = NewWidget->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::WrapWidget(
	UWidget* Widget,
	const FString& WrapperClassPath,
	FName WidgetName,
	FString& OutWidgetPath)
{
	UWidgetTree* Tree = WidgetTreeOf(Widget);
	UWidgetBlueprint* Blueprint = Widget != nullptr ? Widget->GetTypedOuter<UWidgetBlueprint>() : nullptr;
	if (Widget == nullptr || Tree == nullptr || Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is invalid or not owned by a WidgetBlueprint."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}

	FEditorAutomationResult Error;
	UClass* WrapperClass = LoadPanelWidgetClass(WrapperClassPath, Error);
	if (WrapperClass == nullptr) return Error;

	int32 ChildIndex = INDEX_NONE;
	UPanelWidget* Parent = Tree->FindWidgetParent(Widget, ChildIndex);
	const TScriptInterface<INamedSlotInterface> NamedSlotHost =
		FWidgetBlueprintEditorUtils::FindNamedSlotHostForContent(Widget, Tree);
	const bool bIsRoot = Tree->RootWidget == Widget;
	if (NamedSlotHost.GetObject() == nullptr && Parent == nullptr && !bIsRoot)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is not in a panel slot, root position, or named slot."),
			TEXT("Only attached widgets and the root widget can be wrapped."));
	}

	FString WrapperName;
	UWidget* WrapperWidget = ConstructNamedWidget(
		Tree,
		WrapperClass,
		WidgetName.IsNone() ? FString() : WidgetName.ToString(),
		TEXT("Wrapper"),
		WrapperName,
		Error);
	if (WrapperWidget == nullptr) return Error;

	UPanelWidget* Wrapper = Cast<UPanelWidget>(WrapperWidget);
	if (Wrapper == nullptr || !Wrapper->CanAddMoreChildren())
	{
		Tree->RemoveWidget(WrapperWidget);
		RetireWidget(WrapperWidget);
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Wrapper class '%s' cannot accept a child."), *WrapperClass->GetPathName()),
			TEXT("Choose a container class that accepts at least one child."));
	}

	bool bPlaced = false;
	if (NamedSlotHost.GetObject() != nullptr)
	{
		bPlaced = FWidgetBlueprintEditorUtils::ReplaceNamedSlotHostContent(Widget, NamedSlotHost, Wrapper);
	}
	else if (Parent != nullptr)
	{
		bPlaced = Parent->ReplaceChildAt(ChildIndex, Wrapper);
	}
	else
	{
		Tree->RootWidget = Wrapper;
		bPlaced = true;
	}

	if (!bPlaced)
	{
		Tree->RemoveWidget(Wrapper);
		RetireWidget(Wrapper);
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("Could not place the wrapper in the widget's current slot."));
	}

	if (Wrapper->AddChild(Widget) == nullptr)
	{
		// The wrapper is empty and was validated as able to accept a child; this is
		// only reachable if the container class overrides child handling.
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("Wrapper was created but could not accept the wrapped widget."));
	}

	Tree->Modify();
	Blueprint->Modify();
	NotifyWidgetVariableAdded(Blueprint, Wrapper->GetFName());
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutWidgetPath = Wrapper->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::ReplaceWidget(
	UWidget* Widget,
	const FString& ReplacementClassPath,
	FName WidgetName,
	FString& OutWidgetPath)
{
	UWidgetTree* Tree = WidgetTreeOf(Widget);
	UWidgetBlueprint* Blueprint = Widget != nullptr ? Widget->GetTypedOuter<UWidgetBlueprint>() : nullptr;
	if (Widget == nullptr || Tree == nullptr || Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is invalid or not owned by a WidgetBlueprint."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}

	FEditorAutomationResult Error;
	UClass* ReplacementClass = LoadPanelWidgetClass(ReplacementClassPath, Error);
	if (ReplacementClass == nullptr) return Error;

	const UPanelWidget* ReplacementCDO = Cast<UPanelWidget>(ReplacementClass->GetDefaultObject());
	if (ReplacementCDO == nullptr || !ReplacementCDO->CanHaveMultipleChildren())
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Replacement class '%s' cannot hold multiple children."), *ReplacementClass->GetPathName()),
			TEXT("Replace With only accepts panels that can preserve all existing children (e.g. VerticalBox, CanvasPanel)."));
	}

	// Replacing deletes the old template; generated widget variables and property
	// bindings would point at a class that no longer exists or has a different type.
	if (Widget->bIsVariable)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Widget '%s' is exposed as a variable and cannot be replaced safely."), *Widget->GetName()),
			TEXT("Clear 'Is Variable' on the widget first, or wrap it instead of replacing it."));
	}
	for (const FDelegateEditorBinding& Binding : Blueprint->Bindings)
	{
		if (Binding.ObjectName == Widget->GetFName())
		{
			return UMGEditorFailure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("Widget '%s' has a Blueprint property/animation binding and cannot be replaced safely."), *Widget->GetName()),
				TEXT("Remove the binding first, or wrap the widget instead of replacing it."));
		}
	}

	int32 ChildIndex = INDEX_NONE;
	UPanelWidget* Parent = Tree->FindWidgetParent(Widget, ChildIndex);
	const TScriptInterface<INamedSlotInterface> NamedSlotHost =
		FWidgetBlueprintEditorUtils::FindNamedSlotHostForContent(Widget, Tree);
	const bool bIsRoot = Tree->RootWidget == Widget;
	if (NamedSlotHost.GetObject() == nullptr && Parent == nullptr && !bIsRoot)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is not in a panel slot, root position, or named slot."),
			TEXT("Only attached widgets and the root widget can be replaced."));
	}

	const FString OldName = Widget->GetName();
	const FString FinalName = WidgetName.IsNone() ? OldName : WidgetName.ToString();
	if (FinalName != OldName && FindWidgetTreeNamedObject(Tree, FName(*FinalName)) != nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Replacement name '%s' is already used."), *FinalName),
			TEXT("Pass a unique widget name, or omit it to keep the old name."));
	}

	FString TemporaryName;
	UWidget* NewWidget = ConstructNamedWidget(
		Tree,
		ReplacementClass,
		FString(),
		FString::Printf(TEXT("%s_Replacement"), *OldName),
		TemporaryName,
		Error);
	if (NewWidget == nullptr) return Error;

	UPanelWidget* NewPanel = Cast<UPanelWidget>(NewWidget);
	if (NewPanel == nullptr)
	{
		Tree->RemoveWidget(NewWidget);
		RetireWidget(NewWidget);
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Replacement widget is not a panel."));
	}

	bool bPlaced = false;
	if (NamedSlotHost.GetObject() != nullptr)
	{
		bPlaced = FWidgetBlueprintEditorUtils::ReplaceNamedSlotHostContent(Widget, NamedSlotHost, NewWidget);
	}
	else if (Parent != nullptr)
	{
		bPlaced = Parent->ReplaceChildAt(ChildIndex, NewWidget);
	}
	else
	{
		Tree->RootWidget = NewWidget;
		bPlaced = true;
	}

	if (!bPlaced)
	{
		Tree->RemoveWidget(NewWidget);
		RetireWidget(NewWidget);
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("Could not place the replacement widget in the old widget's slot."));
	}

	// Panels keep their children: move them from the old panel to the new panel.
	if (UPanelWidget* OldPanel = Cast<UPanelWidget>(Widget))
	{
		while (OldPanel->GetChildrenCount() > 0)
		{
			UWidget* Child = OldPanel->GetChildAt(0);
			if (Child == nullptr || NewPanel->AddChild(Child) == nullptr)
			{
				return UMGEditorFailure(
					EEditorAutomationResultCode::EditorRefused,
					FString::Printf(TEXT("Could not move child widgets into replacement class '%s'."), *ReplacementClass->GetPathName()),
					TEXT("The old panel's children were not all transferred; inspect the tree before saving."));
			}
		}
	}

	// The new widget keeps the old name, so graph-independent references in the
	// widget tree remain readable after the replacement.
	RetireWidget(Widget);
	if (!NewWidget->Rename(*FinalName, Tree, REN_DoNotDirty | REN_DontCreateRedirectors))
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			FString::Printf(TEXT("Could not rename replacement widget to '%s'."), *FinalName),
			TEXT("The replacement exists under its temporary name; rename it manually in the designer."));
	}

	Tree->Modify();
	Blueprint->Modify();
	if (FinalName != OldName)
	{
		NotifyWidgetVariableRenamed(Blueprint, FName(*OldName), FName(*FinalName));
		RetargetAnimationBindings(Blueprint, FName(*OldName), FName(*FinalName));
	}
	else
	{
		// The replacement took the old name. Keep the existing GUID if it was
		// already recorded; the hook is a no-op when the name is already mapped.
		NotifyWidgetVariableAdded(Blueprint, FName(*FinalName));
	}
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutWidgetPath = NewWidget->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::RemoveWidget(UWidget* Widget)
{
	UWidgetTree* Tree = WidgetTreeOf(Widget);
	if (Widget == nullptr || Tree == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is invalid."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}
	UWidgetBlueprint* Blueprint = Widget->GetTypedOuter<UWidgetBlueprint>();
	const FName RemovedName = Widget->GetFName();
	const bool bRemoved = Tree->RemoveWidget(Widget);
	if (bRemoved && Blueprint != nullptr)
	{
		NotifyWidgetVariableRemoved(Blueprint, RemovedName);
		RemoveAnimationBindings(Blueprint, RemovedName);
	}
	MarkOwningBlueprintDirty(Tree->RootWidget);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::RenameWidget(
	UWidget* Widget,
	const FName NewName,
	FString& OutWidgetPath)
{
	UWidgetTree* Tree = WidgetTreeOf(Widget);
	if (Widget == nullptr || Tree == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is invalid."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}
	if (NewName.IsNone()
		|| Tree->FindWidget(NewName) != nullptr
		|| FindWidgetTreeNamedObject(Tree, NewName) != nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Widget name '%s' is empty or already used."), *NewName.ToString()),
			TEXT("Pass a unique widget name (detached widgets under the same WidgetTree also reserve their names)."));
	}
	UWidgetBlueprint* Blueprint = Widget->GetTypedOuter<UWidgetBlueprint>();
	const FName OldName = Widget->GetFName();
	if (!Widget->Rename(*NewName.ToString(), Tree, REN_DoNotDirty | REN_DontCreateRedirectors))
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("Could not rename the widget."));
	}
	if (Blueprint != nullptr)
	{
		NotifyWidgetVariableRenamed(Blueprint, OldName, NewName);
		RetargetAnimationBindings(Blueprint, OldName, NewName);
	}
	MarkOwningBlueprintDirty(Widget);
	OutWidgetPath = Widget->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::ReparentWidget(
	UWidget* Widget,
	UWidget* NewParent,
	const int32 ChildIndex)
{
	if (Widget == nullptr || NewParent == nullptr)
	{
		return UMGEditorFailure(TEXT("Widget and NewParent are required."));
	}
	UWidget* OldParent = Widget->Slot != nullptr ? Widget->Slot->Parent : nullptr;
	if (OldParent == nullptr)
	{
		return UMGEditorFailure(TEXT("Widget has no parent."));
	}
	if (UPanelWidget* OldPanel = Cast<UPanelWidget>(OldParent))
	{
		OldPanel->RemoveChild(Widget);
	}
	else if (UContentWidget* OldContent = Cast<UContentWidget>(OldParent))
	{
		OldContent->SetContent(nullptr);
	}
	else
	{
		return UMGEditorFailure(TEXT("Old parent is unsupported."));
	}

	if (UPanelWidget* NewPanel = Cast<UPanelWidget>(NewParent))
	{
		if (ChildIndex >= 0 && ChildIndex <= NewPanel->GetChildrenCount()) NewPanel->InsertChildAt(ChildIndex, Widget);
		else if (ChildIndex < 0) NewPanel->AddChild(Widget);
		else return UMGEditorFailure(TEXT("ChildIndex is outside the new parent's range."));
	}
	else if (UContentWidget* NewContent = Cast<UContentWidget>(NewParent))
	{
		if (ChildIndex > 0) return UMGEditorFailure(TEXT("A content parent supports only child index 0."));
		NewContent->SetContent(Widget);
	}
	else
	{
		return UMGEditorFailure(TEXT("NewParent must be a PanelWidget or ContentWidget."));
	}
	MarkOwningBlueprintDirty(Widget);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::SetWidgetProperty(
	UWidget* Widget,
	const FString& PropertyPath,
	const FString& ValueJson)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is invalid."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}
	FEditorAutomationPropertyWrite Write;
	const FEditorAutomationResult WriteResult = UEditorAutomationCoreLibrary::SetPropertyValue(
		Widget->GetPathName(), PropertyPath, ValueJson, false, Write);
	if (!WriteResult.bSuccess)
	{
		return WriteResult;
	}
	if (PropertyPath.Equals(TEXT("bIsVariable"), ESearchCase::IgnoreCase))
	{
		if (UWidgetBlueprint* Blueprint = Widget->GetTypedOuter<UWidgetBlueprint>())
		{
			if (Widget->bIsVariable)
			{
				NotifyWidgetVariableAdded(Blueprint, Widget->GetFName());
			}
			else
			{
				NotifyWidgetVariableRemoved(Blueprint, Widget->GetFName());
			}
		}
	}
	MarkOwningBlueprintDirty(Widget);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::SetWidgetSlotProperty(
	UPanelSlot* Slot,
	const FString& PropertyPath,
	const FString& ValueJson)
{
	if (Slot == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Slot is invalid."),
			TEXT("Pass a UPanelSlot object path from GetWidgetSlot."));
	}
	FEditorAutomationPropertyWrite Write;
	const FEditorAutomationResult WriteResult = UEditorAutomationCoreLibrary::SetPropertyValue(
		Slot->GetPathName(), PropertyPath, ValueJson, false, Write);
	if (!WriteResult.bSuccess)
	{
		return WriteResult;
	}
	MarkOwningBlueprintDirty(Slot);
	return FEditorAutomationResult::Success();
}

namespace
{
	/** Depth-first design-time widgets, including UUserWidget trees and NamedSlot content. */
	void CollectDesignTimeWidgets(UWidget* Widget, TArray<UWidget*>& Out)
	{
		if (Widget == nullptr) return;
		Out.Add(Widget);

		TArray<UWidget*> Children;
		if (UUserWidget* UserWidget = Cast<UUserWidget>(Widget))
		{
			if (UserWidget->WidgetTree != nullptr && UserWidget->WidgetTree->RootWidget != nullptr)
			{
				Children.Add(UserWidget->WidgetTree->RootWidget);
			}
		}
		else if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (int32 Index = 0; Index < Panel->GetChildrenCount(); ++Index)
			{
				Children.Add(Panel->GetChildAt(Index));
			}
		}
		else if (UContentWidget* Content = Cast<UContentWidget>(Widget))
		{
			if (Content->GetContent() != nullptr) Children.Add(Content->GetContent());
		}
		for (UWidget* Child : Children)
		{
			CollectDesignTimeWidgets(Child, Out);
		}
	}

	/** The user widget that owns a widget, walking up outers (or the widget itself). */
	UUserWidget* OwningUserWidget(UWidget* Widget)
	{
		if (Widget == nullptr) return nullptr;
		if (UUserWidget* Self = Cast<UUserWidget>(Widget)) return Self;
		return Widget->GetTypedOuter<UUserWidget>();
	}
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::IsWidgetVariable(
	UWidget* Widget,
	const TSoftObjectPtr<UBlueprint>& WidgetBlueprint,
	bool& OutIsVariable)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is null."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}
	UBlueprint* Blueprint = WidgetBlueprint.LoadSynchronous();
	if (Blueprint == nullptr)
	{
		// Remote Control binds a package-only soft path when the caller passes an asset path.
		const FEditorAutomationResult Resolution =
			UEditorAutomationBlueprintLibrary::ResolveBlueprintPath(WidgetBlueprint.ToString(), Blueprint);
		if (!Resolution.bSuccess)
		{
			return Resolution;
		}
	}
	if (Blueprint->GeneratedClass == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotReady,
			FString::Printf(TEXT("Blueprint '%s' has no generated class yet; compile it first."), *Blueprint->GetPathName()),
			TEXT("Call CompileBlueprint, then retry."));
	}
	OutIsVariable = FindFProperty<FProperty>(Blueprint->GeneratedClass, Widget->GetFName()) != nullptr;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetUserWidgetRoot(UWidget* Widget, UWidget*& OutRootWidget)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is null."),
			TEXT("Pass a template widget object path from GetWidgetTree."));
	}
	UUserWidget* UserWidget = OwningUserWidget(Widget);
	if (UserWidget != nullptr && UserWidget->WidgetTree != nullptr)
	{
		OutRootWidget = UserWidget->WidgetTree->RootWidget;
		return FEditorAutomationResult::Success();
	}
	// Design-time template tree: there is no UUserWidget instance, so resolve the owning
	// Widget Blueprint's tree root instead (that is what a template widget's "user root" is).
	if (UBaseWidgetBlueprint* WidgetBlueprint = Widget->GetTypedOuter<UBaseWidgetBlueprint>())
	{
		if (WidgetBlueprint->WidgetTree != nullptr)
		{
			OutRootWidget = WidgetBlueprint->WidgetTree->RootWidget;
			return FEditorAutomationResult::Success();
		}
	}
	return UMGEditorFailure(
		EEditorAutomationResultCode::NotFound,
		FString::Printf(TEXT("Widget '%s' has no owning user-widget root."), *Widget->GetPathName()),
		TEXT("Pass a widget that belongs to a WidgetBlueprint tree or a live user widget."));
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetTextActiveStates(
	UWidget* Widget,
	TArray<FEditorAutomationWidgetTextState>& OutStates)
{
	if (Widget == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Widget is null."),
			TEXT("Pass a widget or its root from GetWidgetTree."));
	}
	const UEnum* VisibilityEnum = StaticEnum<ESlateVisibility>();
	TArray<UWidget*> Widgets;
	CollectDesignTimeWidgets(Widget, Widgets);
	for (UWidget* Candidate : Widgets)
	{
		const UTextBlock* TextBlock = Cast<UTextBlock>(Candidate);
		if (TextBlock == nullptr) continue;
		FEditorAutomationWidgetTextState State;
		State.WidgetPath = TextBlock->GetPathName();
		State.Text = TextBlock->GetText().ToString();
		State.Visibility = VisibilityEnum != nullptr
			? VisibilityEnum->GetDisplayNameTextByValue(static_cast<int64>(TextBlock->GetVisibility())).ToString()
			: FString();
		State.bIsEnabled = TextBlock->GetIsEnabled();
		State.bIsVisible = TextBlock->IsVisible();
		OutStates.Add(MoveTemp(State));
	}
	return FEditorAutomationResult::Success();
}

namespace
{
	UWidgetBlueprint* WidgetBlueprintOfAnimation(UWidgetAnimation* Animation)
	{
		return Animation != nullptr ? Animation->GetTypedOuter<UWidgetBlueprint>() : nullptr;
	}

	/** The existing possessable binding for this widget, or a new one added to the animation. */
	FGuid FindOrAddAnimationBinding(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		UWidgetBlueprint* Blueprint,
		FEditorAutomationResult& OutError)
	{
		if (Widget == nullptr || Blueprint == nullptr || Blueprint->WidgetTree == nullptr)
		{
			OutError = UMGEditorFailure(TEXT("Widget or WidgetBlueprint is invalid."));
			return FGuid();
		}
		const bool bIsRoot = Blueprint->WidgetTree->RootWidget == Widget;
		for (const FWidgetAnimationBinding& Binding : Animation->AnimationBindings)
		{
			if (Binding.WidgetName == Widget->GetFName())
			{
				return Binding.AnimationGuid;
			}
		}

		UMovieScene* MovieScene = Animation->MovieScene;
		if (MovieScene == nullptr || MovieScene->IsReadOnly())
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::NotReady,
				TEXT("Animation has no editable MovieScene."));
			return FGuid();
		}
		const FGuid BindingGuid = MovieScene->AddPossessable(Widget->GetName(), Widget->GetClass());
		if (!BindingGuid.IsValid())
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::EditorRefused,
				TEXT("Could not add a possessable binding for the widget."));
			return FGuid();
		}

		FWidgetAnimationBinding NewBinding;
		NewBinding.AnimationGuid = BindingGuid;
		NewBinding.WidgetName = Widget->GetFName();
		NewBinding.bIsRootWidget = bIsRoot;
		Animation->AnimationBindings.Add(NewBinding);
		return BindingGuid;
	}

	/** Resolve the widget property and make sure it is a float/double track property. */
	bool IsAnimatableScalarProperty(
		UWidget* Widget,
		const FName PropertyName,
		bool& bOutIsFloat,
		FEditorAutomationResult& OutError)
	{
		if (Widget == nullptr || PropertyName.IsNone())
		{
			OutError = UMGEditorFailure(TEXT("Widget and PropertyName are required."));
			return false;
		}
		const FProperty* Property = Widget->GetClass()->FindPropertyByName(PropertyName);
		if (Property == nullptr)
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::NotFound,
				FString::Printf(TEXT("Property '%s' was not found on '%s'."), *PropertyName.ToString(), *Widget->GetClass()->GetName()),
				TEXT("Use a scalar widget property such as RenderOpacity."));
			return false;
		}
		if (Property->IsA<FFloatProperty>())
		{
			bOutIsFloat = true;
			return true;
		}
		if (Property->IsA<FDoubleProperty>())
		{
			bOutIsFloat = false;
			return true;
		}
		OutError = UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Property '%s' is not a float or double property."), *PropertyName.ToString()),
			TEXT("This tool currently supports scalar animation tracks; struct/transform tracks need a dedicated tool."));
		return false;
	}

	UMovieScenePropertyTrack* FindAnimationPropertyTrack(
		UMovieScene* MovieScene,
		const FGuid& BindingGuid,
		const FName PropertyName,
		const FName PropertyPath)
	{
		if (MovieScene == nullptr) return nullptr;
		for (const FMovieSceneBinding& Binding : MovieScene->GetBindings())
		{
			if (Binding.GetObjectGuid() != BindingGuid) continue;
			for (UMovieSceneTrack* Track : Binding.GetTracks())
			{
				UMovieScenePropertyTrack* PropertyTrack = Cast<UMovieScenePropertyTrack>(Track);
				if (PropertyTrack != nullptr
					&& PropertyTrack->GetPropertyName() == PropertyName
					&& PropertyTrack->GetPropertyPath() == PropertyPath)
				{
					return PropertyTrack;
				}
			}
		}
		return nullptr;
	}

	/** Add the scalar property track (and its initial section) when it is missing. */
	UMovieScenePropertyTrack* EnsureAnimationPropertyTrack(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		const FName PropertyName,
		const FString& PropertyPath,
		FEditorAutomationResult& OutError)
	{
		UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
		if (Blueprint == nullptr || Animation->MovieScene == nullptr)
		{
			OutError = UMGEditorFailure(TEXT("Animation or owning WidgetBlueprint is invalid."));
			return nullptr;
		}

		bool bIsFloat = false;
		if (!IsAnimatableScalarProperty(Widget, PropertyName, bIsFloat, OutError))
		{
			return nullptr;
		}
		const FName PathName = PropertyPath.IsEmpty() ? PropertyName : FName(*PropertyPath);
		const FGuid BindingGuid = FindOrAddAnimationBinding(Animation, Widget, Blueprint, OutError);
		if (!BindingGuid.IsValid()) return nullptr;

		UMovieScene* MovieScene = Animation->MovieScene;
		UMovieScenePropertyTrack* Track = FindAnimationPropertyTrack(MovieScene, BindingGuid, PropertyName, PathName);
		if (Track == nullptr)
		{
			Track = bIsFloat
				? Cast<UMovieScenePropertyTrack>(MovieScene->AddTrack(UMovieSceneFloatTrack::StaticClass(), BindingGuid))
				: Cast<UMovieScenePropertyTrack>(MovieScene->AddTrack(UMovieSceneDoubleTrack::StaticClass(), BindingGuid));
			if (Track == nullptr)
			{
				OutError = UMGEditorFailure(
					EEditorAutomationResultCode::EditorRefused,
					TEXT("Could not add the property track."));
				return nullptr;
			}
			Track->SetPropertyNameAndPath(PropertyName, PathName.ToString());
			Track->Modify();
		}

		if (Track->GetAllSections().Num() == 0)
		{
			UMovieSceneSection* Section = Track->CreateNewSection();
			if (Section == nullptr)
			{
				OutError = UMGEditorFailure(TEXT("Could not create the animation section."));
				return nullptr;
			}
			Section->SetRange(MovieScene->GetPlaybackRange());
			Section->Modify();
			Track->AddSection(*Section);
		}
		return Track;
	}
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetAnimations(
	const FString& WidgetBlueprintPath,
	TArray<FEditorAutomationWidgetAnimationInfo>& OutAnimations)
{
	UWidgetBlueprint* Blueprint = LoadWidgetBlueprint(WidgetBlueprintPath);
	if (Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("WidgetBlueprint '%s' could not be loaded."), *WidgetBlueprintPath),
			TEXT("Pass a WidgetBlueprint asset path (/Game/Dir/WBP) or object path (/Game/Dir/WBP.WBP)."));
	}

	for (UWidgetAnimation* Animation : Blueprint->Animations)
	{
		if (Animation == nullptr) continue;
		FEditorAutomationWidgetAnimationInfo Info;
		Info.AnimationPath = Animation->GetPathName();
		Info.Name = Animation->GetName();
		Info.DisplayLabel = Animation->GetDisplayLabel();
		Info.StartTime = Animation->GetStartTime();
		Info.EndTime = Animation->GetEndTime();
		Info.BindingCount = Animation->AnimationBindings.Num();
		if (Animation->MovieScene != nullptr)
		{
			for (const FMovieSceneBinding& Binding : Animation->MovieScene->GetBindings())
			{
				Info.TrackCount += Binding.GetTracks().Num();
			}
		}
		OutAnimations.Add(MoveTemp(Info));
	}
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::CreateWidgetAnimation(
	const FString& WidgetBlueprintPath,
	const FName AnimationName,
	const float StartTime,
	const float EndTime,
	FString& OutAnimationPath)
{
	UWidgetBlueprint* Blueprint = LoadWidgetBlueprint(WidgetBlueprintPath);
	if (Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::NotFound,
			FString::Printf(TEXT("WidgetBlueprint '%s' could not be loaded."), *WidgetBlueprintPath),
			TEXT("Pass a WidgetBlueprint asset path (/Game/Dir/WBP)."));
	}
	if (AnimationName.IsNone())
	{
		return UMGEditorFailure(TEXT("AnimationName is required."));
	}
	if (EndTime <= StartTime)
	{
		return UMGEditorFailure(TEXT("EndTime must be greater than StartTime."));
	}
	if (FindObject<UObject>(Blueprint, *AnimationName.ToString()) != nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Animation name '%s' is already used in this WidgetBlueprint."), *AnimationName.ToString()),
			TEXT("Pass a unique animation name."));
	}
	for (const UWidgetAnimation* Existing : Blueprint->Animations)
	{
		if (Existing != nullptr && Existing->GetFName() == AnimationName)
		{
			return UMGEditorFailure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("Animation '%s' already exists."), *AnimationName.ToString()));
		}
	}

	UWidgetAnimation* Animation = NewObject<UWidgetAnimation>(Blueprint, AnimationName, RF_Transactional);
	if (Animation == nullptr)
	{
		return UMGEditorFailure(TEXT("Could not create the WidgetAnimation."));
	}
	Animation->SetDisplayLabel(AnimationName.ToString());
	Animation->MovieScene = NewObject<UMovieScene>(Animation, AnimationName, RF_Transactional);
	if (Animation->MovieScene == nullptr)
	{
		return UMGEditorFailure(TEXT("Could not create the animation MovieScene."));
	}

	Animation->MovieScene->SetDisplayRate(FFrameRate(20, 1));
	const FFrameRate TickResolution = Animation->MovieScene->GetTickResolution();
	const FFrameTime InFrame = StartTime * TickResolution;
	const FFrameTime OutFrame = EndTime * TickResolution;
	Animation->MovieScene->SetPlaybackRange(TRange<FFrameNumber>(InFrame.FrameNumber, OutFrame.FrameNumber + 1));
	Animation->MovieScene->GetEditorData().WorkStart = StartTime;
	Animation->MovieScene->GetEditorData().WorkEnd = EndTime;
	Animation->Modify();

	Blueprint->Animations.Add(Animation);
	NotifyWidgetVariableAdded(Blueprint, AnimationName);
	Blueprint->Modify();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutAnimationPath = Animation->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::DeleteWidgetAnimation(UWidgetAnimation* Animation)
{
	UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
	if (Blueprint == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Animation is invalid or not owned by a WidgetBlueprint."),
			TEXT("Pass a UWidgetAnimation object path from GetWidgetAnimations."));
	}

	const FName AnimationName = Animation->GetFName();
	NotifyWidgetVariableRemoved(Blueprint, AnimationName);
	Blueprint->Animations.RemoveAll([Animation](const TObjectPtr<UWidgetAnimation>& Candidate)
	{
		return Candidate == Animation;
	});
	Animation->Rename(nullptr, GetTransientPackage(), REN_DoNotDirty | REN_DontCreateRedirectors);
	Blueprint->Modify();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::AddWidgetAnimationTrack(
	UWidgetAnimation* Animation,
	UWidget* Widget,
	const FName PropertyName,
	const FString& PropertyPath)
{
	UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
	if (Blueprint == nullptr || Widget == nullptr || Widget->GetTypedOuter<UWidgetBlueprint>() != Blueprint)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Animation and Widget must belong to the same WidgetBlueprint."));
	}

	FEditorAutomationResult Error;
	UMovieScenePropertyTrack* Track = EnsureAnimationPropertyTrack(Animation, Widget, PropertyName, PropertyPath, Error);
	if (Track == nullptr) return Error;

	Animation->MovieScene->Modify();
	Animation->Modify();
	Blueprint->Modify();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::AddWidgetAnimationKeyframe(
	UWidgetAnimation* Animation,
	UWidget* Widget,
	const FName PropertyName,
	const FString& PropertyPath,
	const float TimeSeconds,
	const float Value,
	const bool bLinear)
{
	UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
	if (Blueprint == nullptr || Widget == nullptr || Widget->GetTypedOuter<UWidgetBlueprint>() != Blueprint)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Animation and Widget must belong to the same WidgetBlueprint."));
	}
	if (Animation->MovieScene == nullptr)
	{
		return UMGEditorFailure(TEXT("Animation has no MovieScene."));
	}
	if (TimeSeconds < Animation->GetStartTime() || TimeSeconds > Animation->GetEndTime())
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Key time %.3f is outside the animation range [%.3f, %.3f]."),
				TimeSeconds, Animation->GetStartTime(), Animation->GetEndTime()),
			TEXT("Create a key inside the animation playback range."));
	}

	FEditorAutomationResult Error;
	UMovieScenePropertyTrack* Track = EnsureAnimationPropertyTrack(Animation, Widget, PropertyName, PropertyPath, Error);
	if (Track == nullptr) return Error;
	if (Track->GetAllSections().Num() == 0)
	{
		return UMGEditorFailure(TEXT("Animation track has no section."));
	}

	const FFrameRate TickResolution = Animation->MovieScene->GetTickResolution();
	const FFrameNumber Frame = (TimeSeconds * TickResolution).RoundToFrame();
	UMovieSceneSection* Section = Track->GetAllSections()[0];
	bool bAdded = false;
	if (UMovieSceneFloatSection* FloatSection = Cast<UMovieSceneFloatSection>(Section))
	{
		FMovieSceneFloatChannel& Channel = FloatSection->GetChannel();
		bAdded = bLinear
			? Channel.AddLinearKey(Frame, Value) != INDEX_NONE
			: Channel.AddCubicKey(Frame, Value) != INDEX_NONE;
	}
	else if (UMovieSceneDoubleSection* DoubleSection = Cast<UMovieSceneDoubleSection>(Section))
	{
		FMovieSceneDoubleChannel& Channel = DoubleSection->GetChannel();
		bAdded = bLinear
			? Channel.AddLinearKey(Frame, static_cast<double>(Value)) != INDEX_NONE
			: Channel.AddCubicKey(Frame, static_cast<double>(Value)) != INDEX_NONE;
	}
	if (!bAdded)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::EditorRefused,
			TEXT("The property track did not accept the keyframe."));
	}

	Section->Modify();
	Track->Modify();
	Animation->MovieScene->Modify();
	Animation->Modify();
	Blueprint->Modify();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::GetWidgetAnimationTracks(
	UWidgetAnimation* Animation,
	TArray<FEditorAutomationWidgetAnimationTrackInfo>& OutTracks)
{
	if (Animation == nullptr || Animation->MovieScene == nullptr)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Animation is invalid or has no MovieScene."),
			TEXT("Pass a UWidgetAnimation object path from GetWidgetAnimations."));
	}

	for (const FMovieSceneBinding& Binding : Animation->MovieScene->GetBindings())
	{
		FString WidgetName;
		for (const FWidgetAnimationBinding& AnimationBinding : Animation->AnimationBindings)
		{
			if (AnimationBinding.AnimationGuid == Binding.GetObjectGuid())
			{
				WidgetName = AnimationBinding.WidgetName.ToString();
				break;
			}
		}

		for (UMovieSceneTrack* Track : Binding.GetTracks())
		{
			if (Track == nullptr) continue;
			FEditorAutomationWidgetAnimationTrackInfo Info;
			Info.AnimationPath = Animation->GetPathName();
			Info.BindingGuid = Binding.GetObjectGuid().ToString();
			Info.WidgetName = WidgetName;
			if (const UMovieScenePropertyTrack* PropertyTrack = Cast<UMovieScenePropertyTrack>(Track))
			{
				Info.PropertyName = PropertyTrack->GetPropertyName().ToString();
				Info.PropertyPath = PropertyTrack->GetPropertyPath().ToString();
			}
			Info.SectionCount = Track->GetAllSections().Num();
			for (UMovieSceneSection* Section : Track->GetAllSections())
			{
				if (UMovieSceneFloatSection* FloatSection = Cast<UMovieSceneFloatSection>(Section))
				{
					Info.KeyCount += FloatSection->GetChannel().GetData().GetTimes().Num();
				}
				else if (UMovieSceneDoubleSection* DoubleSection = Cast<UMovieSceneDoubleSection>(Section))
				{
					Info.KeyCount += DoubleSection->GetChannel().GetData().GetTimes().Num();
				}
			}
			OutTracks.Add(MoveTemp(Info));
		}
	}
	return FEditorAutomationResult::Success();
}

namespace
{
	bool GetFirstWidgetMaterialBrushPath(UWidget* Widget, TArray<FName>& OutPath)
	{
		if (Widget == nullptr) return false;
		TArray<FWidgetMaterialPropertyPath> Paths;
		WidgetMaterialTrackUtilities::GetMaterialBrushPropertyPaths(Widget, Paths);
		for (const FWidgetMaterialPropertyPath& Path : Paths)
		{
			TArray<FName> Names;
			for (FProperty* Property : Path.PropertyPath)
			{
				if (Property != nullptr) Names.Add(Property->GetFName());
			}
			if (Names.Num() == 0) continue;
			if (WidgetMaterialTrackUtilities::GetMaterialHandle(Widget, Names).IsValid())
			{
				OutPath = MoveTemp(Names);
				return true;
			}
		}
		return false;
	}

	UMovieSceneWidgetMaterialTrack* EnsureWidgetMaterialTrack(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		FName ParameterName,
		FEditorAutomationResult& OutError)
	{
		UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
		if (Blueprint == nullptr || Animation->MovieScene == nullptr || Widget == nullptr)
		{
			OutError = UMGEditorFailure(TEXT("Animation, MovieScene or Widget is invalid."));
			return nullptr;
		}
		if (ParameterName.IsNone())
		{
			OutError = UMGEditorFailure(TEXT("ParameterName is required."));
			return nullptr;
		}

		TArray<FName> BrushPath;
		if (!GetFirstWidgetMaterialBrushPath(Widget, BrushPath))
		{
			OutError = UMGEditorFailure(
				EEditorAutomationResultCode::InvalidArgument,
				FString::Printf(TEXT("Widget '%s' has no material brush to animate."), *Widget->GetName()),
				TEXT("Use an Image/Button/Border whose brush has a material assigned."));
			return nullptr;
		}

		const FGuid BindingGuid = FindOrAddAnimationBinding(Animation, Widget, Blueprint, OutError);
		if (!BindingGuid.IsValid()) return nullptr;
		UMovieScene* MovieScene = Animation->MovieScene;
		UMovieSceneWidgetMaterialTrack* Track = nullptr;
		for (const FMovieSceneBinding& Binding : MovieScene->GetBindings())
		{
			if (Binding.GetObjectGuid() != BindingGuid) continue;
			for (UMovieSceneTrack* Candidate : Binding.GetTracks())
			{
				UMovieSceneWidgetMaterialTrack* MaterialTrack = Cast<UMovieSceneWidgetMaterialTrack>(Candidate);
				if (MaterialTrack != nullptr && MaterialTrack->GetBrushPropertyNamePath() == BrushPath)
				{
					Track = MaterialTrack;
					break;
				}
			}
			if (Track != nullptr) break;
		}
		if (Track == nullptr)
		{
			Track = MovieScene->AddTrack<UMovieSceneWidgetMaterialTrack>(BindingGuid);
			if (Track == nullptr)
			{
				OutError = UMGEditorFailure(TEXT("Could not add the widget material track."));
				return nullptr;
			}
			Track->SetBrushPropertyNamePath(BrushPath);
		}
		if (Track->GetAllSections().Num() == 0)
		{
			UMovieSceneParameterSection* Section = Cast<UMovieSceneParameterSection>(Track->CreateNewSection());
			if (Section == nullptr)
			{
				OutError = UMGEditorFailure(TEXT("Could not create the material parameter section."));
				return nullptr;
			}
			Section->SetRange(MovieScene->GetPlaybackRange());
			Track->AddSection(*Section);
		}
		Track->Modify();
		return Track;
	}
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::AddWidgetAnimationMaterialTrack(
	UWidgetAnimation* Animation,
	UWidget* Widget,
	const FName ParameterName)
{
	UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
	if (Blueprint == nullptr || Widget == nullptr || Widget->GetTypedOuter<UWidgetBlueprint>() != Blueprint)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Animation and Widget must belong to the same WidgetBlueprint."));
	}
	FEditorAutomationResult Error;
	if (EnsureWidgetMaterialTrack(Animation, Widget, ParameterName, Error) == nullptr) return Error;
	Animation->MovieScene->Modify();
	Animation->Modify();
	Blueprint->Modify();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationUMGEditorLibrary::AddWidgetAnimationMaterialKeyframe(
	UWidgetAnimation* Animation,
	UWidget* Widget,
	const FName ParameterName,
	const float TimeSeconds,
	const float Value)
{
	UWidgetBlueprint* Blueprint = WidgetBlueprintOfAnimation(Animation);
	if (Blueprint == nullptr || Widget == nullptr || Widget->GetTypedOuter<UWidgetBlueprint>() != Blueprint)
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			TEXT("Animation and Widget must belong to the same WidgetBlueprint."));
	}
	if (Animation->MovieScene == nullptr)
	{
		return UMGEditorFailure(TEXT("Animation has no MovieScene."));
	}
	if (TimeSeconds < Animation->GetStartTime() || TimeSeconds > Animation->GetEndTime())
	{
		return UMGEditorFailure(
			EEditorAutomationResultCode::InvalidArgument,
			FString::Printf(TEXT("Key time %.3f is outside the animation range [%.3f, %.3f]."),
				TimeSeconds, Animation->GetStartTime(), Animation->GetEndTime()));
	}
	FEditorAutomationResult Error;
	UMovieSceneWidgetMaterialTrack* Track = EnsureWidgetMaterialTrack(Animation, Widget, ParameterName, Error);
	if (Track == nullptr) return Error;
	if (Track->GetAllSections().Num() == 0)
	{
		return UMGEditorFailure(TEXT("Material track has no section."));
	}
	UMovieSceneParameterSection* Section = Cast<UMovieSceneParameterSection>(Track->GetAllSections()[0]);
	if (Section == nullptr)
	{
		return UMGEditorFailure(TEXT("Material track section has the wrong type."));
	}
	const FFrameNumber Frame = (TimeSeconds * Animation->MovieScene->GetTickResolution()).RoundToFrame();
	Section->AddScalarParameterKey(ParameterName, Frame, Value);
	Section->Modify();
	Track->Modify();
	Animation->MovieScene->Modify();
	Animation->Modify();
	Blueprint->Modify();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	return FEditorAutomationResult::Success();
}
