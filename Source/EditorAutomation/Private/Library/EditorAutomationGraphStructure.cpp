// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#include "EditorAutomationGraphLibrary.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "K2Node_BaseMCDelegate.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ComponentBoundEvent.h"
#include "K2Node_Composite.h"
#include "K2Node_CreateDelegate.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_MathExpression.h"
#include "K2Node_StructOperation.h"
#include "K2Node_Timeline.h"
#include "K2Node_Variable.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	FEditorAutomationResult StructureFailure(const FString& Message)
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::InvalidArgument, Message);
	}

	/** C++ spelling for a reflected class/struct, including U/A/F prefixes. */
	FString CppTypeName(const UObject* TypeObject)
	{
		if (TypeObject == nullptr) return TEXT("UObject");
		if (const UClass* Class = Cast<UClass>(TypeObject))
		{
			if (Cast<UBlueprintGeneratedClass>(Class) != nullptr) return Class->GetName();
			return FString::Printf(TEXT("%s%s"), Class->GetPrefixCPP(), *Class->GetName());
		}
		if (const UScriptStruct* Struct = Cast<UScriptStruct>(TypeObject))
		{
			return FString::Printf(TEXT("%s%s"), Struct->GetPrefixCPP(), *Struct->GetName());
		}
		return TypeObject->GetName();
	}

	FString PinTypeCppName(const FEdGraphPinType& Type)
	{
		const FName Category = Type.PinCategory;
		FString Result;
		if (Category == UEdGraphSchema_K2::PC_Boolean) Result = TEXT("boolean");
		else if (Category == UEdGraphSchema_K2::PC_Int || Category == UEdGraphSchema_K2::PC_Int64 || Category == UEdGraphSchema_K2::PC_Byte) Result = TEXT("number");
		else if (Category == UEdGraphSchema_K2::PC_Real) Result = TEXT("number");
		else if (Category == UEdGraphSchema_K2::PC_String || Category == UEdGraphSchema_K2::PC_Name || Category == UEdGraphSchema_K2::PC_Text) Result = TEXT("string");
		else if (Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_SoftClass) Result = TEXT("UClass");
		else
		{
			const UObject* SubObject = Type.PinSubCategoryObject.Get();
			Result = SubObject != nullptr ? CppTypeName(SubObject) : TEXT("unknown");
		}
		return Result;
	}

	TArray<TSharedPtr<FJsonValue>> ToJsonStrings(const TArray<FString>& Values)
	{
		TArray<TSharedPtr<FJsonValue>> Result;
		for (const FString& Value : Values) Result.Add(MakeShared<FJsonValueString>(Value));
		return Result;
	}

	void AddPins(const UEdGraphNode* Node, TArray<TSharedPtr<FJsonValue>>& OutPins)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr) continue;
			TSharedPtr<FJsonObject> PinObj = MakeShared<FJsonObject>();
			PinObj->SetStringField(TEXT("pinId"), Pin->PinId.ToString());
			PinObj->SetStringField(TEXT("name"), Pin->PinName.ToString());
			PinObj->SetStringField(TEXT("direction"), Pin->Direction == EGPD_Input ? TEXT("input") : TEXT("output"));
			PinObj->SetStringField(TEXT("category"), Pin->PinType.PinCategory.ToString());
			PinObj->SetStringField(TEXT("cppType"), PinTypeCppName(Pin->PinType));
			PinObj->SetNumberField(TEXT("containerType"), static_cast<int32>(Pin->PinType.ContainerType));
			PinObj->SetStringField(TEXT("typeName"),
				Pin->PinType.PinSubCategoryObject != nullptr
					? Pin->PinType.PinSubCategoryObject->GetPathName()
					: Pin->PinType.PinSubCategory.ToString());
			if (const UEnum* Enum = Cast<UEnum>(Pin->PinType.PinSubCategoryObject.Get()))
			{
				PinObj->SetBoolField(TEXT("enum"), true);
				PinObj->SetStringField(TEXT("enumName"), Enum->GetName());
			}
			else
			{
				PinObj->SetBoolField(TEXT("enum"), false);
			}
			PinObj->SetStringField(TEXT("defaultValue"), Pin->DefaultValue);
			PinObj->SetStringField(TEXT("defaultObjectPath"), Pin->DefaultObject != nullptr ? Pin->DefaultObject->GetPathName() : FString());
			PinObj->SetBoolField(TEXT("linked"), Pin->LinkedTo.Num() > 0);
			PinObj->SetBoolField(TEXT("reference"), Pin->PinType.bIsReference);
			TArray<FString> Connections;
			TArray<FString> LinkedPinIds;
			for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
			{
				if (LinkedPin == nullptr) continue;
				LinkedPinIds.Add(LinkedPin->PinId.ToString());
				if (LinkedPin->GetOwningNode() != nullptr)
				{
					Connections.Add(FString::Printf(TEXT("%s::%s"),
						*LinkedPin->GetOwningNode()->NodeGuid.ToString(EGuidFormats::Digits),
						*LinkedPin->PinName.ToString()));
				}
			}
			PinObj->SetArrayField(TEXT("connections"), ToJsonStrings(Connections));
			PinObj->SetArrayField(TEXT("linkedPinIds"), ToJsonStrings(LinkedPinIds));
			OutPins.Add(MakeShared<FJsonValueObject>(PinObj));
		}
	}

	void AddFunctionMetadata(const UK2Node_CallFunction* Call, TSharedPtr<FJsonObject> NodeObj)
	{
		UFunction* Function = Call->GetTargetFunction();
		if (Function == nullptr) return;
		TSharedPtr<FJsonObject> FunctionObj = MakeShared<FJsonObject>();
		FunctionObj->SetStringField(TEXT("name"), Function->GetName());
		const UClass* Owner = Function->GetOuterUClass();
		FunctionObj->SetStringField(TEXT("ownerClassPath"), Owner != nullptr ? Owner->GetPathName() : FString());
		FunctionObj->SetStringField(TEXT("ownerCppName"), Owner != nullptr ? CppTypeName(Owner) : TEXT("Global"));
		FunctionObj->SetBoolField(TEXT("static"), Function->HasAnyFunctionFlags(FUNC_Static));
		FunctionObj->SetBoolField(TEXT("latent"), Function->HasMetaData(TEXT("Latent")));
		TArray<TSharedPtr<FJsonValue>> Parameters;
		for (TFieldIterator<FProperty> It(Function); It; ++It)
		{
			FProperty* Property = *It;
			TSharedPtr<FJsonObject> Parameter = MakeShared<FJsonObject>();
			Parameter->SetStringField(TEXT("name"), Property->GetName());
			Parameter->SetStringField(TEXT("cppType"), Property->GetCPPType());
			Parameter->SetBoolField(TEXT("out"), Property->HasAnyPropertyFlags(CPF_OutParm));
			Parameter->SetBoolField(TEXT("return"), Property->HasAnyPropertyFlags(CPF_ReturnParm));
			const FString DefaultKey = FString::Printf(TEXT("CPP_Default_%s"), *Property->GetName());
			const FString DeclaredDefault = Function->GetMetaData(FName(*DefaultKey));
			Parameter->SetStringField(TEXT("declaredDefault"), DeclaredDefault);
			Parameters.Add(MakeShared<FJsonValueObject>(Parameter));
		}
		FunctionObj->SetArrayField(TEXT("parameters"), Parameters);
		NodeObj->SetObjectField(TEXT("function"), FunctionObj);
	}

	void AddNode(const UEdGraphNode* Node, const UEdGraph* Graph, TArray<TSharedPtr<FJsonValue>>& OutNodes, int32 Depth = 0)
	{
		TSharedPtr<FJsonObject> NodeObj = MakeShared<FJsonObject>();
		NodeObj->SetStringField(TEXT("guid"), Node->NodeGuid.ToString(EGuidFormats::Digits));
		NodeObj->SetStringField(TEXT("objectPath"), Node->GetPathName());
		NodeObj->SetStringField(TEXT("classPath"), Node->GetClass()->GetPathName());
		NodeObj->SetStringField(TEXT("className"), Node->GetClass()->GetName());
		NodeObj->SetStringField(TEXT("title"), Node->GetNodeTitle(ENodeTitleType::ListView).ToString());
		NodeObj->SetStringField(TEXT("comment"), Node->NodeComment);
		NodeObj->SetNumberField(TEXT("posX"), Node->NodePosX);
		NodeObj->SetNumberField(TEXT("posY"), Node->NodePosY);
		NodeObj->SetStringField(TEXT("graphObjectPath"), Graph->GetPathName());
		NodeObj->SetBoolField(TEXT("enabled"), Node->IsNodeEnabled());
		TArray<FString> ClassHierarchy;
		for (const UClass* Class = Node->GetClass(); Class != nullptr; Class = Class->GetSuperClass())
		{
			ClassHierarchy.Add(Class->GetName());
		}
		NodeObj->SetArrayField(TEXT("classHierarchy"), ToJsonStrings(ClassHierarchy));

		if (const UK2Node_Event* Event = Cast<UK2Node_Event>(Node))
		{
			NodeObj->SetStringField(TEXT("memberName"), Event->GetFunctionName().ToString());
		}
		if (const UK2Node_ComponentBoundEvent* BoundEvent = Cast<UK2Node_ComponentBoundEvent>(Node))
		{
			NodeObj->SetStringField(TEXT("componentName"), BoundEvent->ComponentPropertyName.ToString());
			NodeObj->SetStringField(TEXT("delegateName"), BoundEvent->DelegatePropertyName.ToString());
		}
		if (const UK2Node_CustomEvent* CustomEvent = Cast<UK2Node_CustomEvent>(Node))
		{
			NodeObj->SetStringField(TEXT("memberName"), CustomEvent->GetFunctionName().ToString());
		}
		if (const UK2Node_Variable* Variable = Cast<UK2Node_Variable>(Node))
		{
			NodeObj->SetStringField(TEXT("variableName"), Variable->GetVarName().ToString());
			NodeObj->SetBoolField(TEXT("localScope"), Variable->VariableReference.IsLocalScope());
		}
		if (const UK2Node_BaseMCDelegate* DelegateNode = Cast<UK2Node_BaseMCDelegate>(Node))
		{
			NodeObj->SetStringField(TEXT("delegatePropertyName"), DelegateNode->GetPropertyName().ToString());
		}
		if (const UK2Node_CreateDelegate* CreateDelegate = Cast<UK2Node_CreateDelegate>(Node))
		{
			NodeObj->SetStringField(TEXT("delegateFunctionName"), CreateDelegate->GetFunctionName().ToString());
		}
		if (const UK2Node_MacroInstance* Macro = Cast<UK2Node_MacroInstance>(Node))
		{
			const UEdGraph* MacroGraph = Macro->GetMacroGraph();
			NodeObj->SetStringField(TEXT("macroGraphName"), MacroGraph != nullptr ? MacroGraph->GetName() : FString());
			NodeObj->SetStringField(TEXT("macroGraphPath"), MacroGraph != nullptr ? MacroGraph->GetPathName() : FString());
		}
		if (const UK2Node_Composite* Composite = Cast<UK2Node_Composite>(Node))
		{
			NodeObj->SetStringField(TEXT("subGraphObjectPath"), Composite->BoundGraph != nullptr ? Composite->BoundGraph->GetPathName() : FString());
			if (Composite->BoundGraph != nullptr && Depth < 8)
			{
				TSharedPtr<FJsonObject> SubGraphObj = MakeShared<FJsonObject>();
				SubGraphObj->SetStringField(TEXT("name"), Composite->BoundGraph->GetName());
				SubGraphObj->SetStringField(TEXT("objectPath"), Composite->BoundGraph->GetPathName());
				TArray<TSharedPtr<FJsonValue>> SubNodes;
				for (UEdGraphNode* SubNode : Composite->BoundGraph->Nodes)
				{
					if (SubNode != nullptr) AddNode(SubNode, Composite->BoundGraph, SubNodes, Depth + 1);
				}
				SubGraphObj->SetArrayField(TEXT("nodes"), SubNodes);
				NodeObj->SetObjectField(TEXT("subGraph"), SubGraphObj);
			}
		}
		if (const UK2Node_Timeline* Timeline = Cast<UK2Node_Timeline>(Node))
		{
			NodeObj->SetStringField(TEXT("timelineName"), Timeline->TimelineName.ToString());
		}
		if (const UK2Node_MathExpression* MathExpression = Cast<UK2Node_MathExpression>(Node))
		{
			NodeObj->SetStringField(TEXT("mathExpression"), MathExpression->Expression);
		}
		if (const UK2Node_DynamicCast* CastNode = Cast<UK2Node_DynamicCast>(Node))
		{
			NodeObj->SetStringField(TEXT("castTargetPath"), CastNode->TargetType != nullptr ? CastNode->TargetType->GetPathName() : FString());
			NodeObj->SetStringField(TEXT("castTargetCppName"), CastNode->TargetType != nullptr ? CppTypeName(CastNode->TargetType) : TEXT("UObject"));
		}
		if (const UK2Node_StructOperation* StructOperation = Cast<UK2Node_StructOperation>(Node))
		{
			NodeObj->SetStringField(TEXT("structTypePath"), StructOperation->StructType != nullptr ? StructOperation->StructType->GetPathName() : FString());
			NodeObj->SetStringField(TEXT("structTypeName"), StructOperation->StructType != nullptr ? CppTypeName(StructOperation->StructType) : FString());
		}
		if (const UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(Node))
		{
			AddFunctionMetadata(Call, NodeObj);
		}

		TArray<TSharedPtr<FJsonValue>> Pins;
		AddPins(Node, Pins);
		NodeObj->SetArrayField(TEXT("pins"), Pins);
		OutNodes.Add(MakeShared<FJsonValueObject>(NodeObj));
	}
}

FEditorAutomationResult UEditorAutomationGraphLibrary::GetBlueprintGraphStructure(UBlueprint* Blueprint, FString& OutStructureJson)
{
	OutStructureJson.Reset();
	if (Blueprint == nullptr)
	{
		return StructureFailure(TEXT("Blueprint is null."));
	}

	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("blueprintPath"), Blueprint->GetPathName());
	Root->SetStringField(TEXT("blueprintName"), Blueprint->GetName());
	Root->SetStringField(TEXT("className"),
		Blueprint->GeneratedClass != nullptr ? CppTypeName(Blueprint->GeneratedClass) : FString::Printf(TEXT("%s_C"), *Blueprint->GetName()));
	Root->SetStringField(TEXT("parentClassName"),
		Blueprint->GeneratedClass != nullptr && Blueprint->GeneratedClass->GetSuperClass() != nullptr
			? CppTypeName(Blueprint->GeneratedClass->GetSuperClass())
			: TEXT("UObject"));

	TArray<TSharedPtr<FJsonValue>> Variables;
	for (const FBPVariableDescription& Variable : Blueprint->NewVariables)
	{
		TSharedPtr<FJsonObject> VariableObj = MakeShared<FJsonObject>();
		VariableObj->SetStringField(TEXT("name"), Variable.VarName.ToString());
		VariableObj->SetStringField(TEXT("category"), Variable.VarType.PinCategory.ToString());
		VariableObj->SetStringField(TEXT("cppType"), PinTypeCppName(Variable.VarType));
		VariableObj->SetNumberField(TEXT("containerType"), static_cast<int32>(Variable.VarType.ContainerType));
		VariableObj->SetStringField(TEXT("typeName"),
			Variable.VarType.PinSubCategoryObject != nullptr
				? Variable.VarType.PinSubCategoryObject->GetPathName()
				: Variable.VarType.PinSubCategory.ToString());
		Variables.Add(MakeShared<FJsonValueObject>(VariableObj));
	}
	Root->SetArrayField(TEXT("variables"), Variables);

	TArray<UEdGraph*> AllGraphs;
	Blueprint->GetAllGraphs(AllGraphs);
	TSet<UEdGraph*> SeenGraphs;
	TArray<TSharedPtr<FJsonValue>> GraphValues;
	TArray<TSharedPtr<FJsonValue>> SkippedGraphs;
	for (UEdGraph* Graph : AllGraphs)
	{
		if (Graph == nullptr || SeenGraphs.Contains(Graph)) continue;
		SeenGraphs.Add(Graph);
		const bool bUbergraph = Blueprint->UbergraphPages.Contains(Graph);
		const bool bFunction = Blueprint->FunctionGraphs.Contains(Graph);
		if (!bUbergraph && !bFunction) continue;
		const UEdGraphSchema* Schema = Graph->GetSchema();
		if (Schema == nullptr || !Schema->GetClass()->IsChildOf(UEdGraphSchema_K2::StaticClass()))
		{
			SkippedGraphs.Add(MakeShared<FJsonValueString>(Graph->GetName()));
			continue;
		}

		TSharedPtr<FJsonObject> GraphObj = MakeShared<FJsonObject>();
		GraphObj->SetStringField(TEXT("name"), Graph->GetName());
		GraphObj->SetStringField(TEXT("objectPath"), Graph->GetPathName());
		GraphObj->SetStringField(TEXT("kind"), bUbergraph ? TEXT("ubergraph") : TEXT("function"));
		TArray<TSharedPtr<FJsonValue>> Nodes;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Node != nullptr) AddNode(Node, Graph, Nodes);
		}
		GraphObj->SetArrayField(TEXT("nodes"), Nodes);
		GraphValues.Add(MakeShared<FJsonValueObject>(GraphObj));
	}
	Root->SetArrayField(TEXT("graphs"), GraphValues);
	Root->SetArrayField(TEXT("skippedGraphs"), SkippedGraphs);

	FString Output;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Output);
	if (!FJsonSerializer::Serialize(Root.ToSharedRef(), Writer))
	{
		return FEditorAutomationResult::Failure(EEditorAutomationResultCode::SerializationFailed, TEXT("Failed to serialize the Blueprint graph structure."));
	}
	OutStructureJson = MoveTemp(Output);
	return FEditorAutomationResult::Success();
}
