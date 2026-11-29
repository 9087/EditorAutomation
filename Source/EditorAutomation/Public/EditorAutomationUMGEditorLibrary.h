// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "EditorAutomationCoreLibrary.h"
#include "EditorAutomationUMGEditorLibrary.generated.h"

class UBlueprint;
class UWidget;
class UPanelSlot;
class UWidgetBlueprint;
class UWidgetTree;
class UWidgetAnimation;

/** One animation authored in a Widget Blueprint. */
USTRUCT(BlueprintType)
struct FEditorAutomationWidgetAnimationInfo
{
	GENERATED_BODY()

	/** Object path of the UWidgetAnimation. */
	UPROPERTY(BlueprintReadOnly) FString AnimationPath;
	/** Object name of the animation. */
	UPROPERTY(BlueprintReadOnly) FString Name;
	/** Friendly name shown in the UMG animation list. */
	UPROPERTY(BlueprintReadOnly) FString DisplayLabel;
	/** Playback range start, in seconds. */
	UPROPERTY(BlueprintReadOnly) float StartTime = 0.0f;
	/** Playback range end, in seconds. */
	UPROPERTY(BlueprintReadOnly) float EndTime = 0.0f;
	/** Number of tracks across all object bindings. */
	UPROPERTY(BlueprintReadOnly) int32 TrackCount = 0;
	/** Number of bound widgets/slots. */
	UPROPERTY(BlueprintReadOnly) int32 BindingCount = 0;
};

/** One authored track inside a Widget Blueprint animation. */
USTRUCT(BlueprintType)
struct FEditorAutomationWidgetAnimationTrackInfo
{
	GENERATED_BODY()

	/** Object path of the UWidgetAnimation. */
	UPROPERTY(BlueprintReadOnly) FString AnimationPath;
	/** Guid of the possessed widget/slot binding. */
	UPROPERTY(BlueprintReadOnly) FString BindingGuid;
	/** Widget name recorded by FWidgetAnimationBinding. */
	UPROPERTY(BlueprintReadOnly) FString WidgetName;
	/** Property animated by the track (empty for non-property tracks). */
	UPROPERTY(BlueprintReadOnly) FString PropertyName;
	/** Property path animated by the track. */
	UPROPERTY(BlueprintReadOnly) FString PropertyPath;
	/** Number of sections in the track. */
	UPROPERTY(BlueprintReadOnly) int32 SectionCount = 0;
	/** Number of float/double keys across the track's sections. */
	UPROPERTY(BlueprintReadOnly) int32 KeyCount = 0;
};

/** One text widget and its current visual state. */
USTRUCT(BlueprintType)
struct FEditorAutomationWidgetTextState
{
	GENERATED_BODY()

	/** Object path of the text widget. */
	UPROPERTY(BlueprintReadOnly) FString WidgetPath;
	/** Current text as a plain string. */
	UPROPERTY(BlueprintReadOnly) FString Text;
	/** ESlateVisibility display name, e.g. "Visible", "Collapsed", "Hidden". */
	UPROPERTY(BlueprintReadOnly) FString Visibility;
	/** Whether the widget is enabled (UWidget::GetIsEnabled). */
	UPROPERTY(BlueprintReadOnly) bool bIsEnabled = true;
	/** Whether the widget is currently visible (UWidget::IsVisible). */
	UPROPERTY(BlueprintReadOnly) bool bIsVisible = false;
};

UCLASS()
class EDITORAUTOMATION_API UEditorAutomationUMGEditorLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult OpenWidgetGraph(const FString& WidgetBlueprintPath);

	/** Create a Widget Blueprint asset; OutWidgetBlueprintPath receives its object path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult CreateWidgetBlueprint(
		const FString& AssetPath,
		const FString& ParentClassPath,
		FString& OutWidgetBlueprintPath);

	/** Add the first root widget; OutWidgetPath receives the new widget's object path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult AddRootWidget(
		const FString& WidgetBlueprintPath,
		const FString& WidgetClassPath,
		FName WidgetName,
		FString& OutWidgetPath);

	/** Read the design-time widget tree of one Widget Blueprint (root first, depth-first). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetTree(const FString& WidgetBlueprintPath, TArray<UWidget*>& OutWidgets);

	/** Parent widget; null for a root widget (that is data, not an error). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetParent(UWidget* Widget, UWidget*& OutParent);

	/** Child widgets (NamedSlot content included). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetChildren(UWidget* Widget, TArray<UWidget*>& OutChildren);

	/** Slot widget; null for a root widget (that is data, not an error). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetSlot(UWidget* Widget, UPanelSlot*& OutSlot);

	/** Add a widget under a panel/content parent; OutWidgetPath receives the new widget's object path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult AddWidget(
		UWidget* Parent,
		const FString& WidgetClassPath,
		FName WidgetName,
		int32 ChildIndex,
		FString& OutWidgetPath);

	/**
	 * Wrap a widget in a new panel widget.
	 *
	 * The wrapped widget is removed from its current slot (panel, root or named slot)
	 * and becomes the only child of the new wrapper; the wrapper takes its place.
	 * Only UPanelWidget subclasses are valid wrappers.
	 */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult WrapWidget(
		UWidget* Widget,
		const FString& WrapperClassPath,
		FName WidgetName,
		FString& OutWidgetPath);

	/**
	 * Replace a widget with a new multi-child panel, preserving its slot and moving
	 * its existing panel children into the replacement. Rejects widgets referenced by
	 * the Blueprint graph or animation bindings.
	 */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult ReplaceWidget(
		UWidget* Widget,
		const FString& ReplacementClassPath,
		FName WidgetName,
		FString& OutWidgetPath);

	/** Remove a widget. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult RemoveWidget(UWidget* Widget);

	/** Rename a widget; OutWidgetPath receives the new object path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult RenameWidget(UWidget* Widget, FName NewName, FString& OutWidgetPath);

	/** Move a widget under another parent. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult ReparentWidget(UWidget* Widget, UWidget* NewParent, int32 ChildIndex);

	/** Write one widget property through the core property writer. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult SetWidgetProperty(
		UWidget* Widget,
		const FString& PropertyPath,
		const FString& ValueJson);

	/** Write one widget slot property through the core property writer. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult SetWidgetSlotProperty(
		UPanelSlot* Slot,
		const FString& PropertyPath,
		const FString& ValueJson);

	/** Whether a widget name is exposed as a variable of one Widget Blueprint. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult IsWidgetVariable(
		UWidget* Widget,
		const TSoftObjectPtr<UBlueprint>& WidgetBlueprint,
		bool& OutIsVariable);

	/** The root widget of the user widget that owns this widget (design-time trees use the Widget Blueprint root). */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetUserWidgetRoot(UWidget* Widget, UWidget*& OutRootWidget);

	/** Every UTextBlock in one subtree with its text and current visual state. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetTextActiveStates(
		UWidget* Widget,
		TArray<FEditorAutomationWidgetTextState>& OutStates);

	/** List the animations authored by one Widget Blueprint. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetAnimations(
		const FString& WidgetBlueprintPath,
		TArray<FEditorAutomationWidgetAnimationInfo>& OutAnimations);

	/** Create a Widget Blueprint animation with the default 20 fps display rate. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult CreateWidgetAnimation(
		const FString& WidgetBlueprintPath,
		FName AnimationName,
		float StartTime,
		float EndTime,
		FString& OutAnimationPath);

	/** Delete one Widget Blueprint animation. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult DeleteWidgetAnimation(UWidgetAnimation* Animation);

	/** Add a float/double property track for one widget in an animation. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult AddWidgetAnimationTrack(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		FName PropertyName,
		const FString& PropertyPath);

	/** Add a float/double keyframe; creates the track first when it does not exist. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult AddWidgetAnimationKeyframe(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		FName PropertyName,
		const FString& PropertyPath,
		float TimeSeconds,
		float Value,
		bool bLinear);

	/** List the tracks and key counts inside one animation. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult GetWidgetAnimationTracks(
		UWidgetAnimation* Animation,
		TArray<FEditorAutomationWidgetAnimationTrackInfo>& OutTracks);

	/** Add a material parameter track for a widget brush, auto-detecting the first material brush path. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult AddWidgetAnimationMaterialTrack(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		FName ParameterName);

	/** Add a material scalar parameter key; creates the material track first when missing. */
	UFUNCTION(BlueprintCallable, Category = "EditorAutomationUMGEditor")
	static FEditorAutomationResult AddWidgetAnimationMaterialKeyframe(
		UWidgetAnimation* Animation,
		UWidget* Widget,
		FName ParameterName,
		float TimeSeconds,
		float Value);
};