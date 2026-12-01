// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#include "EditorAutomationGraphLibrary.h"

#include "EditorAutomationBlueprintLibrary.h"
#include "EditorAutomationLog.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "EdGraphSchema_K2_Actions.h"
#include "Engine/Blueprint.h"
#include "K2Node_CallArrayFunction.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ComponentBoundEvent.h"
#include "K2Node_Composite.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_SwitchInteger.h"
#include "K2Node_Variable.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "ScopedTransaction.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/UnrealType.h"
#include "Misc/Guid.h"

namespace
{
	FEditorAutomationResult GraphFailure(const FString& Message)
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::InvalidArgument, Message);
	}

	FEditorAutomationResult GraphFailure(
		const EEditorAutomationResultCode Code,
		const FString& Message,
		const FString& Hint = FString())
	{
		return FEditorAutomationResult::Failure(Code, Message, Hint);
	}


	UEdGraphPin* FindPin(UEdGraphNode* Node, const FString& PinName, EEdGraphPinDirection Direction)
	{
		if (Node == nullptr) return nullptr;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin != nullptr && Pin->Direction == Direction && Pin->PinName.ToString() == PinName) return Pin;
		}
		return nullptr;
	}

	/** Find a member property of a Blueprint class, including widget variables that only exist after a compile. */
	FProperty* FindBlueprintMemberProperty(UBlueprint* Blueprint, const FName& PropertyName)
	{
		if (Blueprint == nullptr) return nullptr;
		if (UClass* SkeletonClass = Blueprint->SkeletonGeneratedClass)
		{
			if (FProperty* Property = FindFProperty<FProperty>(SkeletonClass, PropertyName)) return Property;
		}
		if (UClass* GeneratedClass = Blueprint->GeneratedClass)
		{
			if (FProperty* Property = FindFProperty<FProperty>(GeneratedClass, PropertyName)) return Property;
		}
		return nullptr;
	}

	/** Build a variable pin type for the primitive Type-grammar kinds AddBlueprintVariable supports. */
	bool MakePinTypeFromTypeString(const FString& TypeString, FEdGraphPinType& OutPinType)
	{
		FString ElementType = TypeString;
		if (TypeString.StartsWith(TEXT("array("), ESearchCase::IgnoreCase) && TypeString.EndsWith(TEXT(")")))
		{
			ElementType = TypeString.Mid(6, TypeString.Len() - 7).TrimStartAndEnd();
			OutPinType.ContainerType = EPinContainerType::Array;
		}
		else if (TypeString.EndsWith(TEXT("[]")))
		{
			ElementType = TypeString.LeftChop(2).TrimStartAndEnd();
			OutPinType.ContainerType = EPinContainerType::Array;
		}

		if (ElementType.Equals(TEXT("double"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Real;
			OutPinType.PinSubCategory = UEdGraphSchema_K2::PC_Double;
		}
		else if (ElementType.Equals(TEXT("float"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Real;
			OutPinType.PinSubCategory = UEdGraphSchema_K2::PC_Float;
		}
		else if (ElementType.Equals(TEXT("int32"), ESearchCase::IgnoreCase) || ElementType.Equals(TEXT("int"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Int;
		}
		else if (ElementType.Equals(TEXT("int64"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Int64;
		}
		else if (ElementType.Equals(TEXT("bool"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
		}
		else if (ElementType.Equals(TEXT("string"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_String;
		}
		else if (ElementType.Equals(TEXT("name"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Name;
		}
		else if (ElementType.Equals(TEXT("byte"), ESearchCase::IgnoreCase))
		{
			OutPinType.PinCategory = UEdGraphSchema_K2::PC_Byte;
		}
		else
		{
			return false;
		}
		return true;
	}

	/** Text form of a variable's default value, matching the Type-grammar kind. */
	FString DefaultValueForTypeString(const FString& TypeString)
	{
		if (TypeString.Equals(TEXT("bool"), ESearchCase::IgnoreCase)) return TEXT("false");
		if (TypeString.Equals(TEXT("string"), ESearchCase::IgnoreCase) || TypeString.Equals(TEXT("name"), ESearchCase::IgnoreCase)) return FString();
		if (TypeString.StartsWith(TEXT("array("), ESearchCase::IgnoreCase) || TypeString.EndsWith(TEXT("[]"))) return FString();
		return TEXT("0");
	}

	/** Add one Blueprint member variable; the caller reports OutError. */
	bool AddBlueprintVariableInternal(
		UBlueprint* Blueprint,
		const FString& VariableName,
		const FString& TypeString,
		FString& OutError)
	{
		if (Blueprint == nullptr)
		{
			OutError = TEXT("Blueprint is null.");
			return false;
		}
		const FName Name(*VariableName);
		if (Name.IsNone())
		{
			OutError = TEXT("Variable name is empty.");
			return false;
		}
		if (FBlueprintEditorUtils::FindNewVariableIndex(Blueprint, Name) != INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("Variable '%s' already exists on '%s'."), *VariableName, *Blueprint->GetName());
			return false;
		}
		FEdGraphPinType PinType;
		if (!MakePinTypeFromTypeString(TypeString, PinType))
		{
			OutError = FString::Printf(TEXT("Unsupported variable type '%s'."), *TypeString);
			return false;
		}
		if (!FBlueprintEditorUtils::AddMemberVariable(Blueprint, Name, PinType, DefaultValueForTypeString(TypeString)))
		{
			OutError = FString::Printf(TEXT("Could not add variable '%s'."), *VariableName);
			return false;
		}
		return true;
	}

	/** Create the right call-function node class for one UFunction (array functions use the wildcard-aware node). */
	UK2Node_CallFunction* CreateCallFunctionNode(UEdGraph* Graph, UFunction* Function, UClass* OwnerClass, int32 NodePosX, int32 NodePosY)
	{
		if (Function != nullptr && Function->HasMetaData(FBlueprintMetadata::MD_ArrayParam))
		{
			FGraphNodeCreator<UK2Node_CallArrayFunction> Creator(*Graph);
			UK2Node_CallArrayFunction* ArrayNode = Creator.CreateNode();
			ArrayNode->FunctionReference.SetExternalMember(Function->GetFName(), OwnerClass);
			ArrayNode->NodePosX = NodePosX;
			ArrayNode->NodePosY = NodePosY;
			Creator.Finalize();
			return ArrayNode;
		}
		FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
		UK2Node_CallFunction* CallNode = Creator.CreateNode();
		CallNode->FunctionReference.SetExternalMember(Function != nullptr ? Function->GetFName() : NAME_None, OwnerClass);
		CallNode->NodePosX = NodePosX;
		CallNode->NodePosY = NodePosY;
		Creator.Finalize();
		return CallNode;
	}

	/** Create a variable get or set node for a Blueprint member (including widget variables). */
	UEdGraphNode* CreateVariableNode(UEdGraph* Graph, const FName& VariableName, const bool bSet, FString& OutError)
	{
		UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
		FProperty* VariableProperty = FindBlueprintMemberProperty(Blueprint, VariableName);
		const bool bIsBlueprintVariable =
			Blueprint != nullptr && FBlueprintEditorUtils::FindNewVariableIndex(Blueprint, VariableName) != INDEX_NONE;
		if (VariableProperty == nullptr && !bIsBlueprintVariable)
		{
			OutError = FString::Printf(TEXT("Variable '%s' was not found on the Blueprint."), *VariableName.ToString());
			return nullptr;
		}
		UClass* OwnerClass = Blueprint != nullptr
			? (Blueprint->SkeletonGeneratedClass != nullptr ? Blueprint->SkeletonGeneratedClass : Blueprint->GeneratedClass)
			: nullptr;
		if (bSet)
		{
			FGraphNodeCreator<UK2Node_VariableSet> Creator(*Graph);
			UK2Node_VariableSet* SetNode = Creator.CreateNode();
			if (VariableProperty != nullptr) SetNode->SetFromProperty(VariableProperty, /*bSelfContext=*/true, OwnerClass);
			else SetNode->VariableReference.SetSelfMember(VariableName);
			Creator.Finalize();
			return SetNode;
		}
		FGraphNodeCreator<UK2Node_VariableGet> Creator(*Graph);
		UK2Node_VariableGet* GetNode = Creator.CreateNode();
		if (VariableProperty != nullptr) GetNode->SetFromProperty(VariableProperty, /*bSelfContext=*/true, OwnerClass);
		else GetNode->VariableReference.SetSelfMember(VariableName);
		Creator.Finalize();
		return GetNode;
	}
}

FEditorAutomationResult UEditorAutomationGraphLibrary::GetBlueprintGraphs(const TSoftObjectPtr<UBlueprint>& BlueprintRef, TArray<FEditorAutomationBlueprintGraphInfo>& OutGraphs)
{
	UBlueprint* Blueprint = BlueprintRef.LoadSynchronous();
	if (Blueprint == nullptr)
	{
		// Remote Control binds only the object-path form of a soft object path; the shared
		// resolver widens asset/package/class paths and reports its error through the envelope.
		const FEditorAutomationResult Resolution =
			UEditorAutomationBlueprintLibrary::ResolveBlueprintPath(BlueprintRef.ToString(), Blueprint);
		if (!Resolution.bSuccess)
		{
			return Resolution;
		}
	}
	const auto AddGraph = [&OutGraphs](UEdGraph* Graph)
	{
		if (Graph == nullptr) return;
		FEditorAutomationBlueprintGraphInfo Info;
		Info.GraphName = Graph->GetName();
		Info.GraphClassPath = Graph->GetClass()->GetPathName();
		Info.GraphObjectPath = Graph->GetPathName();
		OutGraphs.Add(Info);
	};
	for (UEdGraph* Graph : Blueprint->UbergraphPages) AddGraph(Graph);
	for (UEdGraph* Graph : Blueprint->FunctionGraphs) AddGraph(Graph);
	for (UEdGraph* Graph : Blueprint->MacroGraphs) AddGraph(Graph);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::GetGraphNodes(UEdGraph* Graph, bool bRecursive, TArray<FEditorAutomationGraphNodeInfo>& OutNodes)
{
	TArray<FEditorAutomationGraphNodeInfo> Nodes;
	if (Graph == nullptr)
	{
		return GraphFailure(EEditorAutomationResultCode::InvalidArgument, TEXT("Graph is null."), TEXT("Pass a UEdGraph object path from GetBlueprintGraphs."));
	}

	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (Node == nullptr) continue;
		FEditorAutomationGraphNodeInfo Info;
		Info.GraphObjectPath = Graph->GetPathName();
		Info.NodeObjectPath = Node->GetPathName();
		Info.NodeClassPath = Node->GetClass()->GetPathName();
		Info.NodeTitle = Node->GetNodeTitle(ENodeTitleType::ListView).ToString();
		Info.NodePosX = Node->NodePosX;
		Info.NodePosY = Node->NodePosY;
		if (UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(Node))
		{
			Info.MemberName = Call->GetFunctionName().ToString();
			if (UFunction* Target = Call->GetTargetFunction())
			{
				Info.TargetClassPath = Target->GetOuterUClass() != nullptr ? Target->GetOuterUClass()->GetPathName() : FString();
			}
		}
		else if (UK2Node_ComponentBoundEvent* BoundEvent = Cast<UK2Node_ComponentBoundEvent>(Node))
		{
			Info.MemberName = BoundEvent->ComponentPropertyName.ToString();
			Info.DelegateName = BoundEvent->DelegatePropertyName.ToString();
			if (BoundEvent->DelegateOwnerClass != nullptr)
			{
				Info.TargetClassPath = BoundEvent->DelegateOwnerClass->GetPathName();
			}
		}
		else if (UK2Node_Event* Event = Cast<UK2Node_Event>(Node))
		{
			Info.MemberName = Event->GetFunctionName().ToString();
		}
		else if (UK2Node_Variable* Variable = Cast<UK2Node_Variable>(Node))
		{
			Info.MemberName = Variable->GetVarName().ToString();
		}
		if (UK2Node_MacroInstance* Macro = Cast<UK2Node_MacroInstance>(Node))
		{
			if (UEdGraph* MacroGraph = Macro->GetMacroGraph())
			{
				Info.SubGraphObjectPath = MacroGraph->GetPathName();
			}
		}
		else if (UK2Node_Composite* Composite = Cast<UK2Node_Composite>(Node))
		{
			if (Composite->BoundGraph != nullptr)
			{
				Info.SubGraphObjectPath = Composite->BoundGraph->GetPathName();
			}
		}
		Nodes.Add(Info);
	}

	if (bRecursive)
	{
		// Depth-first through collapsed sub-graphs, so one call covers the whole logic.
		TSet<UEdGraph*> Visited;
		Visited.Add(Graph);
		TFunction<void(UEdGraph*)> Visit = [&Nodes, &Visited, &Visit](UEdGraph* Current)
		{
			if (Current == nullptr) return;
			TArray<FEditorAutomationGraphNodeInfo> SubNodes;
			if (UEditorAutomationGraphLibrary::GetGraphNodes(Current, false, SubNodes).bSuccess)
			{
				Nodes.Append(MoveTemp(SubNodes));
			}
			for (UEdGraphNode* Node : Current->Nodes)
			{
				UEdGraph* SubGraph = nullptr;
				if (UK2Node_MacroInstance* Macro = Cast<UK2Node_MacroInstance>(Node))
				{
					SubGraph = Macro->GetMacroGraph();
				}
				else if (UK2Node_Composite* Composite = Cast<UK2Node_Composite>(Node))
				{
					SubGraph = Composite->BoundGraph;
				}
				if (SubGraph != nullptr && !Visited.Contains(SubGraph))
				{
					Visited.Add(SubGraph);
					Visit(SubGraph);
				}
			}
		};
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			UEdGraph* SubGraph = nullptr;
			if (UK2Node_MacroInstance* Macro = Cast<UK2Node_MacroInstance>(Node))
			{
				SubGraph = Macro->GetMacroGraph();
			}
			else if (UK2Node_Composite* Composite = Cast<UK2Node_Composite>(Node))
			{
				SubGraph = Composite->BoundGraph;
			}
			if (SubGraph != nullptr && !Visited.Contains(SubGraph))
			{
				Visited.Add(SubGraph);
				Visit(SubGraph);
			}
		}
	}
	OutNodes = MoveTemp(Nodes);
	return FEditorAutomationResult::Success();
}
FEditorAutomationResult UEditorAutomationGraphLibrary::GetNodePins(UEdGraphNode* Node, TArray<FEditorAutomationGraphPinInfo>& OutPins)
{
	TArray<FEditorAutomationGraphPinInfo> Pins;
	if (Node == nullptr)
	{
		return GraphFailure(EEditorAutomationResultCode::InvalidArgument, TEXT("Node is null."), TEXT("Pass a UEdGraphNode object path from GetGraphNodes."));
	}
	for (UEdGraphPin* Pin : Node->Pins)
	{
		if (Pin == nullptr) continue;
		FEditorAutomationGraphPinInfo Info;
		Info.PinId = Pin->PinId.ToString();
		Info.PinName = Pin->PinName.ToString();
		Info.Direction = Pin->Direction == EGPD_Input ? TEXT("input") : TEXT("output");
		Info.PinType = UEdGraphSchema_K2::TypeToText(Pin->PinType).ToString();
		Info.DefaultValue = Pin->DefaultValue;
		Info.bLinked = Pin->LinkedTo.Num() > 0;
		Info.Category = Pin->PinType.PinCategory.ToString();
		Info.TypeName = (Pin->PinType.PinSubCategoryObject != nullptr)
			? Pin->PinType.PinSubCategoryObject->GetPathName()
			: Pin->PinType.PinSubCategory.ToString();
		if (Pin->DefaultObject != nullptr) Info.DefaultObjectPath = Pin->DefaultObject->GetPathName();
		for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
		{
			if (LinkedPin == nullptr) continue;
			Info.LinkedPinIds.Add(LinkedPin->PinId.ToString());
			if (LinkedPin->GetOwningNode() != nullptr)
			{
				Info.Connections.Add(FString::Printf(TEXT("%s::%s"),
					*LinkedPin->GetOwningNode()->NodeGuid.ToString(EGuidFormats::Digits),
					*LinkedPin->PinName.ToString()));
			}
		}
		Pins.Add(Info);
	}
	OutPins = MoveTemp(Pins);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddCallFunctionNode(
	UEdGraph* Graph,
	const FString& FunctionOwnerClassPath,
	const FString& FunctionName,
	int32 NodePosX,
	int32 NodePosY,
	FString& OutNodeObjectPath)
{
	if (Graph == nullptr || FunctionName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and FunctionName are required."));
	}
	UClass* OwnerClass = FunctionOwnerClassPath.IsEmpty() ? nullptr : LoadObject<UClass>(nullptr, *FunctionOwnerClassPath);
	if (OwnerClass == nullptr)
	{
		return GraphFailure(TEXT("Owner class was not found."));
	}
	UFunction* Function = OwnerClass->FindFunctionByName(FName(*FunctionName));
	if (Function == nullptr)
	{
		return GraphFailure(FString::Printf(TEXT("Function '%s' was not found on '%s'."), *FunctionName, *OwnerClass->GetName()));
	}
	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddCallFunctionNode")));
	Graph->Modify();
	UK2Node_CallFunction* Node = CreateCallFunctionNode(Graph, Function, OwnerClass, NodePosX, NodePosY);
	FBlueprintEditorUtils::MarkBlueprintAsModified(FBlueprintEditorUtils::FindBlueprintForGraphChecked(Graph));
	if (Node == nullptr)
	{
		return GraphFailure(EEditorAutomationResultCode::EditorRefused, TEXT("Could not create the call-function node."));
	}
	OutNodeObjectPath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddEventNode(
	UEdGraph* Graph,
	const FString& EventName,
	int32 NodePosX,
	int32 NodePosY,
	FString& OutNodeObjectPath)
{
	if (Graph == nullptr || EventName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and EventName are required."));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
	if (Blueprint == nullptr || Blueprint->ParentClass == nullptr)
	{
		return GraphFailure(TEXT("Graph does not belong to a Blueprint."));
	}
	UFunction* Function = Blueprint->ParentClass->FindFunctionByName(FName(*EventName));
	if (Function == nullptr)
	{
		return GraphFailure(FString::Printf(TEXT("Event function '%s' was not found."), *EventName));
	}
	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddEventNode")));
	Graph->Modify();
	FGraphNodeCreator<UK2Node_Event> Creator(*Graph);
	UK2Node_Event* Node = Creator.CreateNode();
	Node->EventReference.SetExternalMember(FName(*EventName), Blueprint->ParentClass);
	Node->bOverrideFunction = true;
	Node->NodePosX = NodePosX;
	Node->NodePosY = NodePosY;
	Creator.Finalize();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutNodeObjectPath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddComponentBoundEventNode(
	UEdGraph* Graph,
	const FString& WidgetName,
	const FString& DelegateName,
	FString& OutNodeObjectPath)
{
	if (Graph == nullptr || WidgetName.IsEmpty() || DelegateName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph, WidgetName and DelegateName are required."));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
	if (Blueprint == nullptr)
	{
		return GraphFailure(TEXT("Graph does not belong to a Blueprint."));
	}

	// Widgets/components become Blueprint variables (object properties) only when bIsVariable is set and the
	// Blueprint has been compiled, which is why the property is looked up on the skeleton/generated class.
	FObjectProperty* ComponentProperty = CastField<FObjectProperty>(FindBlueprintMemberProperty(Blueprint, FName(*WidgetName)));
	if (ComponentProperty == nullptr)
	{
		return GraphFailure(FString::Printf(
				TEXT("Component/widget variable '%s' was not found on Blueprint '%s'. Set bIsVariable=true on the widget and compile the Blueprint first."),
				*WidgetName,
				*Blueprint->GetName()));
	}
	UClass* DelegateOwnerClass = ComponentProperty->PropertyClass != nullptr
		? ComponentProperty->PropertyClass->GetAuthoritativeClass()
		: nullptr;
	if (DelegateOwnerClass == nullptr)
	{
		return GraphFailure(FString::Printf(TEXT("Component/widget variable '%s' has no object class."), *WidgetName));
	}
	FMulticastDelegateProperty* DelegateProperty = FindFProperty<FMulticastDelegateProperty>(DelegateOwnerClass, FName(*DelegateName));
	if (DelegateProperty == nullptr)
	{
		return GraphFailure(FString::Printf(TEXT("Delegate '%s' was not found on class '%s'."), *DelegateName, *DelegateOwnerClass->GetName()));
	}

	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddComponentBoundEventNode")));
	Graph->Modify();
	Blueprint->Modify();
	UK2Node_ComponentBoundEvent* Node = FEdGraphSchemaAction_K2NewNode::SpawnNode<UK2Node_ComponentBoundEvent>(
		Graph,
		Graph->GetGoodPlaceForNewNode(),
		EK2NewNodeFlags::None,
		[ComponentProperty, DelegateProperty](UK2Node_ComponentBoundEvent* NewNode)
		{
			NewNode->InitializeComponentBoundEventParams(ComponentProperty, DelegateProperty);
		});
	if (Node == nullptr)
	{
		return GraphFailure(TEXT("Could not create the component bound event node."));
	}
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutNodeObjectPath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddBranchNode(
	UEdGraph* Graph,
	int32 NodePosX,
	int32 NodePosY,
	FString& OutNodeObjectPath)
{
	if (Graph == nullptr)
	{
		return GraphFailure(TEXT("Graph is required."));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
	if (Blueprint == nullptr)
	{
		return GraphFailure(TEXT("Graph does not belong to a Blueprint."));
	}
	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddBranchNode")));
	Graph->Modify();
	FGraphNodeCreator<UK2Node_IfThenElse> Creator(*Graph);
	UK2Node_IfThenElse* Node = Creator.CreateNode();
	Node->NodePosX = NodePosX;
	Node->NodePosY = NodePosY;
	Creator.Finalize();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutNodeObjectPath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddVariableGetNode(
	UEdGraph* Graph,
	const FString& VariableName,
	FString& OutNodeObjectPath)
{
	if (Graph == nullptr || VariableName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and VariableName are required."));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
	if (Blueprint == nullptr)
	{
		return GraphFailure(TEXT("Graph does not belong to a Blueprint."));
	}
	const FName VariableFName(*VariableName);
	FProperty* VariableProperty = FindBlueprintMemberProperty(Blueprint, VariableFName);
	bool bIsBlueprintVariable = false;
	for (const FBPVariableDescription& Variable : Blueprint->NewVariables)
	{
		if (Variable.VarName == VariableFName)
		{
			bIsBlueprintVariable = true;
			break;
		}
	}
	if (VariableProperty == nullptr && !bIsBlueprintVariable)
	{
		return GraphFailure(FString::Printf(TEXT("Variable '%s' was not found on Blueprint '%s'."), *VariableName, *Blueprint->GetName()));
	}

	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddVariableGetNode")));
	Graph->Modify();
	FGraphNodeCreator<UK2Node_VariableGet> Creator(*Graph);
	UK2Node_VariableGet* Node = Creator.CreateNode();
	if (VariableProperty != nullptr)
	{
		UClass* OwnerClass = Blueprint->SkeletonGeneratedClass != nullptr
			? Blueprint->SkeletonGeneratedClass
			: Blueprint->GeneratedClass;
		Node->SetFromProperty(VariableProperty, /*bSelfContext=*/true, OwnerClass);
	}
	else
	{
		Node->VariableReference.SetSelfMember(VariableFName);
	}
	const FVector2D Place = Graph->GetGoodPlaceForNewNode();
	Node->NodePosX = FMath::RoundToInt(Place.X);
	Node->NodePosY = FMath::RoundToInt(Place.Y);
	Creator.Finalize();
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutNodeObjectPath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddVariableSetNode(
	UEdGraph* Graph,
	const FString& VariableName,
	FString& OutNodeObjectPath)
{
	if (Graph == nullptr || VariableName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and VariableName are required."));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
	if (Blueprint == nullptr)
	{
		return GraphFailure(TEXT("Graph does not belong to a Blueprint."));
	}

	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddVariableSetNode")));
	Graph->Modify();
	Blueprint->Modify();
	FString CreateError;
	UEdGraphNode* Node = CreateVariableNode(Graph, FName(*VariableName), /*bSet=*/true, CreateError);
	if (Node == nullptr)
	{
		return GraphFailure(CreateError);
	}
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	OutNodeObjectPath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddBlueprintVariable(
	const TSoftObjectPtr<UBlueprint>& BlueprintRef,
	const FString& VariableName,
	const FString& TypeString)
{
	UBlueprint* Blueprint = BlueprintRef.LoadSynchronous();
	if (Blueprint == nullptr)
	{
		// Remote Control binds a package-only soft path when the caller passes an asset path.
		const FEditorAutomationResult Resolution =
			UEditorAutomationBlueprintLibrary::ResolveBlueprintPath(BlueprintRef.ToString(), Blueprint);
		if (!Resolution.bSuccess)
		{
			return Resolution;
		}
	}
	if (Blueprint == nullptr)
	{
		return GraphFailure(FString::Printf(
			TEXT("AddBlueprintVariable: Blueprint '%s' could not be loaded (pass /Game/Dir/Asset or /Game/Dir/Asset.Asset)."),
			BlueprintRef.IsNull() ? TEXT("") : *BlueprintRef.ToString()));
	}
	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationAddBlueprintVariable")));
	Blueprint->Modify();
	FString AddError;
	if (!AddBlueprintVariableInternal(Blueprint, VariableName, TypeString, AddError))
	{
		return GraphFailure(AddError);
	}
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::ConnectPins(
	UEdGraphNode* FromNode,
	const FString& FromPinName,
	UEdGraphNode* ToNode,
	const FString& ToPinName)
{
	UEdGraphPin* OutputPin = FindPin(FromNode, FromPinName, EGPD_Output);
	UEdGraphPin* InputPin = FindPin(ToNode, ToPinName, EGPD_Input);
	if (OutputPin == nullptr || InputPin == nullptr)
	{
		return GraphFailure(TEXT("Output or input pin was not found."));
	}
	if (!FromNode->GetGraph()->GetSchema()->TryCreateConnection(OutputPin, InputPin))
	{
		return GraphFailure(TEXT("Schema rejected the connection."));
	}
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::SetPinDefaultValue(
	UEdGraphNode* Node,
	const FString& PinName,
	const FString& DefaultValue)
{
	UEdGraphPin* Pin = FindPin(Node, PinName, EGPD_Input);
	if (Pin == nullptr)
	{
		return GraphFailure(TEXT("Input pin was not found."));
	}
	Pin->DefaultValue = DefaultValue;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::SetNodePosition(UEdGraphNode* Node, int32 NodePosX, int32 NodePosY)
{
	if (Node == nullptr) return GraphFailure(TEXT("Node is null."));
	Node->NodePosX = NodePosX;
	Node->NodePosY = NodePosY;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::SetPinDefaultObject(
	UEdGraphNode* Node,
	const FString& PinName,
	const FString& ObjectPath)
{
	UEdGraphPin* Pin = FindPin(Node, PinName, EGPD_Input);
	if (Pin == nullptr)
	{
		return GraphFailure(TEXT("Input pin was not found."));
	}
	UObject* Object = FindObject<UObject>(nullptr, *ObjectPath);
	if (Object == nullptr)
	{
		Object = LoadObject<UObject>(nullptr, *ObjectPath);
	}
	if (Object == nullptr)
	{
		return GraphFailure(TEXT("Default object was not found."));
	}
	Pin->DefaultObject = Object;
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::SetPinDefaultClass(
	UEdGraphNode* Node,
	const FString& PinName,
	const FString& ClassPath)
{
	UEdGraphPin* Pin = FindPin(Node, PinName, EGPD_Input);
	if (Pin == nullptr)
	{
		return GraphFailure(TEXT("Input pin was not found."));
	}
	UClass* Class = LoadClass<UObject>(nullptr, *ClassPath);
	if (Class == nullptr)
	{
		Class = LoadObject<UClass>(nullptr, *ClassPath);
	}
	if (Class == nullptr)
	{
		return GraphFailure(TEXT("Default class was not found."));
	}
	Pin->DefaultObject = Class;
	// A class-reference pin must carry the class through DefaultObject only.
	// A stale DefaultValue string from an earlier SetPinDefaultValue call makes
	// the Blueprint compiler reject the pin even when DefaultObject is correct.
	Pin->DefaultValue.Reset();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::CompileGraphBlueprint(UEdGraph* Graph)
{
	if (Graph == nullptr)
	{
		return GraphFailure(TEXT("Graph is null."));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);
	if (Blueprint == nullptr)
	{
		return GraphFailure(TEXT("No Blueprint owns this graph."));
	}
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
	FKismetEditorUtilities::CompileBlueprint(Blueprint);
	if (Blueprint->Status == BS_Error)
	{
		return GraphFailure(TEXT("Blueprint compile failed; check the compiler log."));
	}
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::RemoveGraphNode(UEdGraphNode* Node)
{
	if (Node == nullptr)
	{
		return GraphFailure(TEXT("Node is null."));
	}
	UEdGraph* Graph = Node->GetGraph();
	UBlueprint* Blueprint = Graph != nullptr ? FBlueprintEditorUtils::FindBlueprintForGraph(Graph) : nullptr;
	if (Graph == nullptr || Blueprint == nullptr)
	{
		return GraphFailure(TEXT("Node does not belong to a Blueprint graph."));
	}
	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationRemoveGraphNode")));
	Blueprint->Modify();
	Graph->Modify();
	Graph->RemoveNode(Node);
	FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::RemoveGraphNodesByClass(
	UEdGraph* Graph,
	const FString& NodeClassPath,
	int32& OutRemovedCount)
{
	if (Graph == nullptr || NodeClassPath.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and NodeClassPath are required."));
	}
	UClass* NodeClass = LoadObject<UClass>(nullptr, *NodeClassPath);
	if (NodeClass == nullptr || !NodeClass->IsChildOf(UEdGraphNode::StaticClass()))
	{
		return GraphFailure(FString::Printf(TEXT("'%s' is not a graph node class."), *NodeClassPath));
	}
	UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph);

	TArray<UEdGraphNode*> NodesToRemove;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (Node != nullptr && Node->IsA(NodeClass))
		{
			NodesToRemove.Add(Node);
		}
	}
	if (NodesToRemove.IsEmpty())
	{
		OutRemovedCount = 0;
		return FEditorAutomationResult::Success();
	}

	FScopedTransaction Transaction(FText::FromString(TEXT("EditorAutomationRemoveGraphNodesByClass")));
	if (Blueprint != nullptr) Blueprint->Modify();
	Graph->Modify();
	for (UEdGraphNode* Node : NodesToRemove)
	{
		Graph->RemoveNode(Node);
	}
	if (Blueprint != nullptr)
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
	OutRemovedCount = NodesToRemove.Num();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddBlueprintFunctionGraph(
	const FString& BlueprintPath,
	const FString& GraphName,
	FString& OutGraphPath)
{
	UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, *BlueprintPath);
	if (Blueprint == nullptr)
	{
		return GraphFailure(TEXT("Blueprint could not be loaded."));
	}
	if (GraphName.IsEmpty())
	{
		return GraphFailure(TEXT("GraphName is empty."));
	}
	UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(
		Blueprint, FName(*GraphName), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
	if (Graph == nullptr)
	{
		return GraphFailure(TEXT("Could not create the function graph."));
	}
	FBlueprintEditorUtils::AddFunctionGraph<UFunction>(Blueprint, Graph, true, nullptr);
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
	OutGraphPath = Graph->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddFunctionParameter(
	UEdGraph* Graph,
	const FString& ParameterName,
	const FString& TypeCategory,
	FString& OutPinId)
{
	if (Graph == nullptr || ParameterName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and ParameterName are required."));
	}
	UK2Node_FunctionEntry* Entry = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		Entry = Cast<UK2Node_FunctionEntry>(Node);
		if (Entry != nullptr) break;
	}
	if (Entry == nullptr)
	{
		return GraphFailure(TEXT("Function entry node was not found."));
	}
	FEdGraphPinType PinType;
	if (TypeCategory == TEXT("int")) PinType.PinCategory = UEdGraphSchema_K2::PC_Int;
	else if (TypeCategory == TEXT("float") || TypeCategory == TEXT("double")) PinType.PinCategory = UEdGraphSchema_K2::PC_Real;
	else if (TypeCategory == TEXT("bool")) PinType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
	else if (TypeCategory == TEXT("string")) PinType.PinCategory = UEdGraphSchema_K2::PC_String;
	else return GraphFailure(TEXT("Unsupported parameter type. Use int, float, double, bool or string."));
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Real)
	{
		PinType.PinSubCategory = UEdGraphSchema_K2::PC_Double;
	}
	UEdGraphPin* Pin = Entry->CreateUserDefinedPin(FName(*ParameterName), PinType, EGPD_Output);
	if (Pin == nullptr)
	{
		return GraphFailure(TEXT("Could not add the function parameter."));
	}
	OutPinId = Pin->PinId.ToString();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddSelfFunctionCallNode(
	UEdGraph* Graph,
	const FString& FunctionName,
	FString& OutNodePath)
{
	if (Graph == nullptr || FunctionName.IsEmpty())
	{
		return GraphFailure(TEXT("Graph and FunctionName are required."));
	}
	UK2Node_CallFunction* Node = NewObject<UK2Node_CallFunction>(Graph);
	Node->FunctionReference.SetSelfMember(FName(*FunctionName));
	Node->AllocateDefaultPins();
	Graph->AddNode(Node, true, false);
	Node->NodePosX = 400;
	Node->NodePosY = 200;
	OutNodePath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}

FEditorAutomationResult UEditorAutomationGraphLibrary::AddSwitchIntNode(
	UEdGraph* Graph,
	const TArray<int32>& Cases,
	FString& OutNodePath)
{
	if (Graph == nullptr)
	{
		return GraphFailure(TEXT("Graph is null."));
	}
	FGraphNodeCreator<UK2Node_SwitchInteger> Creator(*Graph);
	UK2Node_SwitchInteger* Node = Creator.CreateNode();
	Node->NodePosX = 100;
	Node->NodePosY = 300;
	Creator.Finalize();
	for (int32 Index = 0; Index < Cases.Num(); ++Index)
	{
		Node->AddPinToSwitchNode();
	}
	// Case pins are the exec outputs except the default exec pins.
	TArray<UEdGraphPin*> CasePins;
	for (UEdGraphPin* Pin : Node->Pins)
	{
		if (Pin != nullptr && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec)
		{
			CasePins.Add(Pin);
		}
	}
	for (int32 Index = 0; Index < Cases.Num() && Index < CasePins.Num(); ++Index)
	{
		CasePins[Index]->PinName = FName(*FString::FromInt(Cases[Index]));
	}
	Node->ReconstructNode();
	OutNodePath = Node->GetPathName();
	return FEditorAutomationResult::Success();
}
