// Copyright (c) 2026 Wu Zhiwei. All Rights Reserved.

#include "EditorAutomationGraphLibrary.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ComponentBoundEvent.h"
#include "K2Node_Composite.h"
#include "K2Node_ConstructObjectFromClass.h"
#include "K2Node_BreakStruct.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_GetArrayItem.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Knot.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_MakeStruct.h"
#include "K2Node_Select.h"
#include "K2Node_SpawnActorFromClass.h"
#include "K2Node_Switch.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	constexpr int32 MaxExprDepth = 40;

	FEditorAutomationResult TsFailure(
		const EEditorAutomationResultCode Code,
		const FString& Message,
		const FString& Hint = FString())
	{
		return FEditorAutomationResult::Failure(Code, Message, Hint);
	}

	FString EscapeText(const FString& Text)
	{
		FString Result = Text;
		Result.ReplaceInline(TEXT("\\"), TEXT("\\\\"));
		Result.ReplaceInline(TEXT("\""), TEXT("\\\""));
		Result.ReplaceInline(TEXT("\n"), TEXT("\\n"));
		Result.ReplaceInline(TEXT("\r"), TEXT("\\r"));
		Result.ReplaceInline(TEXT("\t"), TEXT("\\t"));
		return Result;
	}

	FString Quotes(const FString& Text)
	{
		return FString::Printf(TEXT("\"%s\""), *EscapeText(Text));
	}

	FString ShortPathName(const FString& Path)
	{
		int32 Cut = INDEX_NONE;
		Path.FindLastChar(TEXT('/'), Cut);
		FString Tail = Cut == INDEX_NONE ? Path : Path.Mid(Cut + 1);
		int32 Dot = INDEX_NONE;
		Tail.FindLastChar(TEXT('.'), Dot);
		return Dot == INDEX_NONE ? Tail : Tail.Mid(Dot + 1);
	}

	/** The C++ spelling of a reflected class or struct, including its U/A/F prefix. */
	FString CppTypeName(const UObject* TypeObject)
	{
		if (TypeObject == nullptr) return TEXT("UObject");
		if (const UClass* Class = Cast<UClass>(TypeObject))
		{
			// Blueprint-generated classes already use their blueprint name plus _C; adding
			// the native U/A prefix here would invent a name that no C++ declaration has.
			if (Cast<UBlueprintGeneratedClass>(Class) != nullptr)
			{
				return Class->GetName();
			}
			return FString::Printf(TEXT("%s%s"), Class->GetPrefixCPP(), *Class->GetName());
		}
		if (const UScriptStruct* Struct = Cast<UScriptStruct>(TypeObject))
		{
			return FString::Printf(TEXT("%s%s"), Struct->GetPrefixCPP(), *Struct->GetName());
		}
		return TypeObject->GetName();
	}

	/** Render an enum pin as `ERoundingMode.HalfToEven`. */
	FString EnumValueName(UEnum* Enum, const FString& DefaultValue)
	{
		if (Enum == nullptr) return DefaultValue;
		FString Entry = DefaultValue;
		if (FCString::IsNumeric(*DefaultValue))
		{
			Entry = Enum->GetNameStringByValue(FCString::Atoi64(*DefaultValue));
		}
		int32 Separator = INDEX_NONE;
		if (Entry.FindLastChar(TEXT(':'), Separator))
		{
			Entry = Entry.Mid(Separator + 1);
		}
		return Entry.IsEmpty() ? DefaultValue : FString::Printf(TEXT("%s.%s"), *Enum->GetName(), *Entry);
	}

	FString TsTypeOf(const FEdGraphPinType& Type);

	FString TsContainerType(const FEdGraphPinType& Type)
	{
		const FString Inner = TsTypeOf(Type);
		if (Type.ContainerType == EPinContainerType::Array) return FString::Printf(TEXT("%s[]"), *Inner);
		if (Type.ContainerType == EPinContainerType::Set) return FString::Printf(TEXT("Set<%s>"), *Inner);
		if (Type.ContainerType == EPinContainerType::Map) return FString::Printf(TEXT("Map<%s>"), *Inner);
		return Inner;
	}

	FString TsTypeOf(const FEdGraphPinType& Type)
	{
		const FName Category = Type.PinCategory;
		if (Category == UEdGraphSchema_K2::PC_Boolean) return TEXT("boolean");
		if (Category == UEdGraphSchema_K2::PC_Int || Category == UEdGraphSchema_K2::PC_Int64 || Category == UEdGraphSchema_K2::PC_Byte)
		{
			return TEXT("number");
		}
		if (Category == UEdGraphSchema_K2::PC_Real)
		{
			return TEXT("number");
		}
		if (Category == UEdGraphSchema_K2::PC_String || Category == UEdGraphSchema_K2::PC_Name || Category == UEdGraphSchema_K2::PC_Text)
		{
			return TEXT("string");
		}
		if (Category == UEdGraphSchema_K2::PC_Object || Category == UEdGraphSchema_K2::PC_Interface || Category == UEdGraphSchema_K2::PC_SoftObject)
		{
			const UObject* SubObject = Type.PinSubCategoryObject.Get();
			return SubObject == nullptr ? TEXT("UObject") : CppTypeName(SubObject);
		}
		if (Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_SoftClass)
		{
			return TEXT("UClass");
		}
		if (Category == UEdGraphSchema_K2::PC_Struct || Category == UEdGraphSchema_K2::PC_Byte)
		{
			const UObject* SubObject = Type.PinSubCategoryObject.Get();
			return SubObject == nullptr ? TEXT("unknown") : CppTypeName(SubObject);
		}
		return TEXT("unknown");
	}

	bool IsExecPin(const UEdGraphPin* Pin)
	{
		return Pin != nullptr && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
	}

	bool IsDelegatePin(const UEdGraphPin* Pin)
	{
		return Pin != nullptr && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Delegate;
	}

	bool IsExecInput(const UEdGraphPin* Pin)
	{
		return IsExecPin(Pin) && Pin->Direction == EGPD_Input;
	}

	bool IsExecOutput(const UEdGraphPin* Pin)
	{
		return IsExecPin(Pin) && Pin->Direction == EGPD_Output;
	}

	UEdGraphPin* FindPin(UEdGraphNode* Node, const TCHAR* Name, EEdGraphPinDirection Direction)
	{
		if (Node == nullptr) return nullptr;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin != nullptr && Pin->Direction == Direction && Pin->PinName.ToString().Equals(Name, ESearchCase::IgnoreCase))
			{
				return Pin;
			}
		}
		return nullptr;
	}

	TArray<UEdGraphPin*> OutputPins(UEdGraphNode* Node, bool bExecOnly)
	{
		TArray<UEdGraphPin*> Result;
		if (Node == nullptr) return Result;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) continue;
			if (bExecOnly != IsExecPin(Pin)) continue;
			Result.Add(Pin);
		}
		return Result;
	}

	TArray<UEdGraphPin*> InputPins(UEdGraphNode* Node, bool bExecOnly)
	{
		TArray<UEdGraphPin*> Result;
		if (Node == nullptr) return Result;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Input) continue;
			if (bExecOnly != IsExecPin(Pin)) continue;
			Result.Add(Pin);
		}
		return Result;
	}

	bool HasExecPins(UEdGraphNode* Node)
	{
		return Node != nullptr && (InputPins(Node, true).Num() > 0 || OutputPins(Node, true).Num() > 0);
	}

	/** The infix operator a KismetMathLibrary arithmetic function maps to, when scalar. */
	FString BinaryOperatorFor(UFunction* Function)
	{
		if (Function == nullptr) return FString();
		const UClass* Owner = Function->GetOuterUClass();
		if (Owner == nullptr || Owner->GetName() != TEXT("KismetMathLibrary")) return FString();
		const FString Name = Function->GetName();
		FString Operator;
		if (Name.StartsWith(TEXT("Add_"))) Operator = TEXT("+");
		else if (Name.StartsWith(TEXT("Subtract_"))) Operator = TEXT("-");
		else if (Name.StartsWith(TEXT("Multiply_"))) Operator = TEXT("*");
		else if (Name.StartsWith(TEXT("Divide_"))) Operator = TEXT("/");
		else if (Name.StartsWith(TEXT("Percent_"))) Operator = TEXT("%");
		if (Operator.IsEmpty()) return FString();

		TArray<FProperty*> Parameters;
		for (TFieldIterator<FProperty> It(Function); It; ++It)
		{
			FProperty* Property = *It;
			if (Property->HasAnyPropertyFlags(CPF_ReturnParm | CPF_OutParm)) continue;
			Parameters.Add(Property);
		}
		if (Parameters.Num() != 2) return FString();
		return CastField<FNumericProperty>(Parameters[0]) != nullptr && CastField<FNumericProperty>(Parameters[1]) != nullptr
			? Operator
			: FString();
	}

	/** Whether an unlinked pin still carries the function's declared default value. */
	bool PinMatchesDeclaredDefault(UFunction* Function, FProperty* Property, UEdGraphPin* Pin)
	{
		if (Function == nullptr || Property == nullptr || Pin == nullptr) return false;
		if (Pin->LinkedTo.Num() > 0) return false;
		const FString Key = FString::Printf(TEXT("CPP_Default_%s"), *Property->GetName());
		const FString Declared = Function->GetMetaData(FName(*Key));
		if (Declared.IsEmpty()) return false;
		if (CastField<FBoolProperty>(Property) != nullptr)
		{
			return Declared.Equals(Pin->DefaultValue, ESearchCase::IgnoreCase);
		}
		if (CastField<FNumericProperty>(Property) != nullptr)
		{
			return FMath::IsNearlyEqual(FCString::Atof(*Declared), FCString::Atof(*Pin->DefaultValue), 0.000001f);
		}
		return Declared.Equals(Pin->DefaultValue, ESearchCase::IgnoreCase);
	}

	/** A conservative fallback for parameters whose function exposes no default metadata. */
	bool PinIsZeroLikeDefault(UEdGraphPin* Pin)
	{
		if (Pin == nullptr || Pin->LinkedTo.Num() > 0) return false;
		const FString Value = Pin->DefaultValue.TrimStartAndEnd();
		return Value.IsEmpty()
			|| Value.Equals(TEXT("false"), ESearchCase::IgnoreCase)
			|| Value.Equals(TEXT("None"), ESearchCase::IgnoreCase)
			|| (FCString::IsNumeric(*Value) && FMath::IsNearlyZero(FCString::Atof(*Value), 0.000001));
	}

	FString EventFunctionName(UEdGraphNode* Node)
	{
		if (UK2Node_Event* Event = Cast<UK2Node_Event>(Node))
		{
			return Event->GetFunctionName().ToString();
		}
		return FString();
	}

	FString MethodNameOfEvent(UEdGraphNode* Node)
	{
		if (UK2Node_ComponentBoundEvent* Bound = Cast<UK2Node_ComponentBoundEvent>(Node))
		{
			const FString Component = Bound->ComponentPropertyName.ToString();
			const FString Delegate = Bound->DelegatePropertyName.ToString();
			return Component.IsEmpty() ? Delegate : FString::Printf(TEXT("%s_%s"), *Component, *Delegate);
		}
		if (UK2Node_CustomEvent* Custom = Cast<UK2Node_CustomEvent>(Node))
		{
			return Custom->GetFunctionName().ToString();
		}
		FString Name = EventFunctionName(Node);
		if (Name.StartsWith(TEXT("Receive")))
		{
			Name = Name.Mid(7);
		}
		return Name;
	}

	bool IsEventEntry(UEdGraphNode* Node)
	{
		return Cast<UK2Node_Event>(Node) != nullptr
			|| Cast<UK2Node_ComponentBoundEvent>(Node) != nullptr;
	}

	int32 CountGraphNodesRecursive(UEdGraph* Graph, TSet<UEdGraph*>& Visited)
	{
		if (Graph == nullptr || Visited.Contains(Graph)) return 0;
		Visited.Add(Graph);
		int32 Count = Graph->Nodes.Num();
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
			if (SubGraph != nullptr)
			{
				Count += CountGraphNodesRecursive(SubGraph, Visited);
			}
		}
		return Count;
	}

	class FGraphTsRenderer
	{
	public:
		explicit FGraphTsRenderer(UEdGraph* InGraph)
			: Graph(InGraph)
		{
			OuterBlueprint = Graph != nullptr ? Graph->GetTypedOuter<UBlueprint>() : nullptr;
		}

		FString Render()
		{
			if (Graph == nullptr) return FString();

			const FString ClassName = OuterBlueprint != nullptr && OuterBlueprint->GeneratedClass != nullptr
				? CppTypeName(OuterBlueprint->GeneratedClass)
				: FString::Printf(TEXT("%s_C"), *Graph->GetName());
			const UClass* SuperClass = OuterBlueprint != nullptr && OuterBlueprint->GeneratedClass != nullptr
				? OuterBlueprint->GeneratedClass->GetSuperClass()
				: nullptr;
			const FString ParentName = SuperClass != nullptr ? CppTypeName(SuperClass) : TEXT("UObject");

			FString Code;
			Code += FString::Printf(TEXT("// Graph: %s\n"), *Graph->GetPathName());
			Code += FString::Printf(TEXT("// Blueprint: %s\n"), OuterBlueprint != nullptr ? *OuterBlueprint->GetPathName() : TEXT("unknown"));
			Code += FString::Printf(TEXT("class %s extends %s {\n"), *ClassName, *ParentName);
			AppendVariables(Code);
			AppendMethods(Code);
			Code += TEXT("}\n");
			return Code;
		}

	private:
		UEdGraph* Graph = nullptr;
		UBlueprint* OuterBlueprint = nullptr;

		TMap<UEdGraphNode*, FString> NodeResultVars;
		TSet<UEdGraphNode*> VisitedExecNodes;
		TMap<UEdGraphPin*, FString> ExprCache;
		TSet<UEdGraphPin*> ExprBusy;
		int32 TempIndex = 0;
		int32 EmittedLines = 0;
		bool bTruncated = false;
		FString* ActiveCode = nullptr;
		int32 ActiveIndent = 0;

		void Line(const FString& Text, int32 Indent = -1)
		{
			if (ActiveCode == nullptr) return;
			if (EmittedLines >= 4000)
			{
				if (!bTruncated)
				{
					bTruncated = true;
					const int32 UseIndent = Indent < 0 ? ActiveIndent : Indent;
					ActiveCode->Append(FString::ChrN(UseIndent * 2, TEXT(' ')));
					ActiveCode->Append(TEXT("// ... graph rendering truncated at 4000 lines\n"));
				}
				return;
			}
			++EmittedLines;
			const int32 UseIndent = Indent < 0 ? ActiveIndent : Indent;
			ActiveCode->Append(FString::ChrN(UseIndent * 2, TEXT(' ')));
			ActiveCode->Append(Text);
			ActiveCode->Append(TEXT("\n"));
		}

		void AppendVariables(FString& Code)
		{
			if (OuterBlueprint == nullptr || OuterBlueprint->NewVariables.Num() == 0) return;
			Code += TEXT("  // #region properties\n");
			for (const FBPVariableDescription& Variable : OuterBlueprint->NewVariables)
			{
				Code += FString::Printf(TEXT("  %s: %s\n"), *Variable.VarName.ToString(), *TsContainerType(Variable.VarType));
			}
			Code += TEXT("  // #endregion\n\n");
		}

		void AppendMethods(FString& Code)
		{
			bool bAnyMethod = false;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (Node == nullptr) continue;
				if (IsEventEntry(Node))
				{
					const FString Name = MethodNameOfEvent(Node);
					if (Name.IsEmpty()) continue;
					if (!bAnyMethod)
					{
						Code += TEXT("  // #region methods\n");
						bAnyMethod = true;
					}
					Code += RenderMethod(Node, Name);
				}
			}
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (UK2Node_FunctionEntry* Entry = Cast<UK2Node_FunctionEntry>(Node))
				{
					if (!bAnyMethod)
					{
						Code += TEXT("  // #region methods\n");
						bAnyMethod = true;
					}
					Code += RenderMethod(Entry, Graph->GetName());
				}
			}
			if (bAnyMethod)
			{
				Code += TEXT("  // #endregion\n");
			}
			else
			{
				Code += TEXT("  // no event or function entry nodes in this graph\n");
			}
		}

		FString MethodParameters(UEdGraphNode* EntryNode)
		{
			TArray<FString> Parameters;
			for (UEdGraphPin* Pin : EntryNode->Pins)
			{
				if (Pin == nullptr || Pin->Direction != EGPD_Output || IsExecPin(Pin) || IsDelegatePin(Pin)) continue;
				Parameters.Add(Pin->PinName.ToString());
			}
			return FString::Join(Parameters, TEXT(", "));
		}

		FString RenderMethod(UEdGraphNode* EntryNode, const FString& MethodName)
		{
			FString Code;
			ActiveCode = &Code;
			ActiveIndent = 1;
			NodeResultVars.Reset();
			VisitedExecNodes.Reset();
			ExprCache.Reset();
			ExprBusy.Reset();
			TempIndex = 0;
			EmittedLines = 0;
			bTruncated = false;

			const FString Parameters = MethodParameters(EntryNode);
			Line(FString::Printf(TEXT("%s(%s) {"), *MethodName, *Parameters), 1);
			for (UEdGraphPin* ExecPin : OutputPins(EntryNode, true))
			{
				RenderExecOutput(ExecPin, 2);
			}
			Line(TEXT("}"), 1);
			Code += TEXT("\n");
			ActiveCode = nullptr;
			return Code;
		}

		void RenderExecOutput(UEdGraphPin* OutputPin, int32 Indent)
		{
			if (OutputPin == nullptr) return;
			for (UEdGraphPin* Linked : OutputPin->LinkedTo)
			{
				if (Linked == nullptr) continue;
				RenderExecNode(Linked->GetOwningNode(), Indent);
			}
		}

		void RenderExecNode(UEdGraphNode* Node, int32 Indent)
		{
			if (Node == nullptr || VisitedExecNodes.Contains(Node)) return;
			VisitedExecNodes.Add(Node);
			ActiveIndent = Indent;
			const FString Comment = Node->NodeComment.TrimStartAndEnd();
			if (!Comment.IsEmpty())
			{
				Line(FString::Printf(TEXT("// %s"), *Comment.Replace(TEXT("\n"), TEXT(" "))), Indent);
			}

			if (UK2Node_ExecutionSequence* Sequence = Cast<UK2Node_ExecutionSequence>(Node))
			{
				for (UEdGraphPin* ExecPin : OutputPins(Sequence, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			if (UK2Node_IfThenElse* Branch = Cast<UK2Node_IfThenElse>(Node))
			{
				const FString Condition = ExprFromPin(FindPin(Branch, TEXT("Condition"), EGPD_Input), 0);
				Line(FString::Printf(TEXT("if (%s) {"), *Condition), Indent);
				RenderExecOutput(FindPin(Branch, TEXT("then"), EGPD_Output), Indent + 1);
				Line(TEXT("} else {"), Indent);
				RenderExecOutput(FindPin(Branch, TEXT("else"), EGPD_Output), Indent + 1);
				Line(TEXT("}"), Indent);
				return;
			}

			if (UK2Node_DynamicCast* CastNode = Cast<UK2Node_DynamicCast>(Node))
			{
				const FString ObjectExpr = ExprFromPin(FindPin(CastNode, TEXT("Object"), EGPD_Input), 0);
				const FString ClassName = CppTypeName(CastNode->TargetType);
				const FString VarName = FString::Printf(TEXT("Cast%d"), ++TempIndex);
				Line(FString::Printf(TEXT("const %s = Cast(%s, %s);"), *VarName, *ObjectExpr, *ClassName), Indent);
				NodeResultVars.Add(CastNode, VarName);
				Line(FString::Printf(TEXT("if (%s != null) {"), *VarName), Indent);
				RenderExecOutput(FindPin(CastNode, TEXT("then"), EGPD_Output), Indent + 1);
				Line(TEXT("} else {"), Indent);
				RenderExecOutput(FindPin(CastNode, TEXT("else"), EGPD_Output), Indent + 1);
				Line(TEXT("}"), Indent);
				return;
			}

			if (UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(Node))
			{
				const FString CallExpr = CallExpression(Call);
				UEdGraphPin* ReturnPin = Call->GetReturnValuePin();
				const bool bNeedsValue = ReturnPin != nullptr && ReturnPin->LinkedTo.Num() > 0;
				if (bNeedsValue)
				{
					const FString VarName = FString::Printf(TEXT("T%d"), ++TempIndex);
					Line(FString::Printf(TEXT("const %s = %s;"), *VarName, *CallExpr), Indent);
					NodeResultVars.Add(Call, VarName);
				}
				else
				{
					Line(FString::Printf(TEXT("%s;"), *CallExpr), Indent);
				}
				for (UEdGraphPin* ExecPin : OutputPins(Call, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			UK2Node_ConstructObjectFromClass* Construct = Cast<UK2Node_ConstructObjectFromClass>(Node);
			if (Construct != nullptr
				&& (Construct->GetClass()->GetName().Contains(TEXT("CreateWidget"))
					|| Construct->GetClass()->GetName().Contains(TEXT("SpawnActor"))))
			{
				const FString ConstructExpr = ConstructExpression(Construct);
				UEdGraphPin* ResultPin = Construct->GetResultPin();
				if (ResultPin != nullptr && ResultPin->LinkedTo.Num() > 0)
				{
					const FString VarName = FString::Printf(TEXT("T%d"), ++TempIndex);
					Line(FString::Printf(TEXT("const %s = %s;"), *VarName, *ConstructExpr), Indent);
					NodeResultVars.Add(Construct, VarName);
				}
				else
				{
					Line(FString::Printf(TEXT("%s;"), *ConstructExpr), Indent);
				}
				for (UEdGraphPin* ExecPin : OutputPins(Construct, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			if (UK2Node_VariableSet* Set = Cast<UK2Node_VariableSet>(Node))
			{
				const FString Name = Set->GetVarName().ToString();
				const FString Value = ExprFromPin(FindPin(Set, *Name, EGPD_Input), 0);
				const TCHAR* Prefix = Set->VariableReference.IsLocalScope() ? TEXT("") : TEXT("this.");
				Line(FString::Printf(TEXT("%s%s = %s;"), Prefix, *Name, *Value), Indent);
				for (UEdGraphPin* ExecPin : OutputPins(Set, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			if (UK2Node_FunctionResult* Result = Cast<UK2Node_FunctionResult>(Node))
			{
				UEdGraphPin* ReturnPin = nullptr;
				for (UEdGraphPin* Pin : InputPins(Result, false))
				{
					if (Pin->LinkedTo.Num() > 0) { ReturnPin = Pin; break; }
				}
				if (ReturnPin != nullptr)
				{
					Line(FString::Printf(TEXT("return %s;"), *ExprFromPin(ReturnPin, 0)), Indent);
				}
				return;
			}

			if (Cast<UK2Node_Knot>(Node) != nullptr)
			{
				for (UEdGraphPin* ExecPin : OutputPins(Node, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			if (UK2Node_MacroInstance* Macro = Cast<UK2Node_MacroInstance>(Node))
			{
				const UEdGraph* MacroGraph = Macro->GetMacroGraph();
				Line(FString::Printf(TEXT("// macro: %s"), MacroGraph != nullptr ? *MacroGraph->GetName() : *Node->GetNodeTitle(ENodeTitleType::ListView).ToString()), Indent);
				for (UEdGraphPin* ExecPin : OutputPins(Node, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			if (UK2Node_Composite* Composite = Cast<UK2Node_Composite>(Node))
			{
				Line(FString::Printf(TEXT("// collapsed: %s"), Composite->BoundGraph != nullptr ? *Composite->BoundGraph->GetName() : *Node->GetNodeTitle(ENodeTitleType::ListView).ToString()), Indent);
				for (UEdGraphPin* ExecPin : OutputPins(Node, true))
				{
					RenderExecOutput(ExecPin, Indent);
				}
				return;
			}

			if (UK2Node_Switch* Switch = Cast<UK2Node_Switch>(Node))
			{
				UEdGraphPin* Selection = FindPin(Switch, TEXT("Selection"), EGPD_Input);
				if (Selection == nullptr)
				{
					for (UEdGraphPin* Pin : InputPins(Switch, false))
					{
						Selection = Pin;
						break;
					}
				}
				Line(FString::Printf(TEXT("switch (%s) {"), *ExprFromPin(Selection, 0)), Indent);
				UEdGraphPin* DefaultPin = nullptr;
				for (UEdGraphPin* ExecPin : OutputPins(Switch, true))
				{
					const FString Label = ExecPin->PinName.ToString();
					if (Label.Equals(TEXT("Default"), ESearchCase::IgnoreCase)
						|| Label.Equals(TEXT("DefaultPin"), ESearchCase::IgnoreCase))
					{
						DefaultPin = ExecPin;
						continue;
					}
					const FName Category = ExecPin->PinType.PinCategory;
					const FString CaseValue = (Category == UEdGraphSchema_K2::PC_String
						|| Category == UEdGraphSchema_K2::PC_Name
						|| Category == UEdGraphSchema_K2::PC_Text)
						? Quotes(Label)
						: Label;
					Line(FString::Printf(TEXT("case %s: {"), *CaseValue), Indent + 1);
					RenderExecOutput(ExecPin, Indent + 2);
					Line(TEXT("break;"), Indent + 2);
					Line(TEXT("}"), Indent + 1);
				}
				if (DefaultPin != nullptr)
				{
					Line(TEXT("default: {"), Indent + 1);
					RenderExecOutput(DefaultPin, Indent + 2);
					Line(TEXT("}"), Indent + 1);
				}
				Line(TEXT("}"), Indent);
				return;
			}

			Line(FString::Printf(TEXT("// TODO: %s (%s)"), *Node->GetNodeTitle(ENodeTitleType::ListView).ToString(), *Node->GetClass()->GetName()), Indent);
			for (UEdGraphPin* ExecPin : OutputPins(Node, true))
			{
				RenderExecOutput(ExecPin, Indent);
			}
		}

		FString PinLiteral(UEdGraphPin* Pin)
		{
			if (Pin == nullptr) return TEXT("null");
			const FName Category = Pin->PinType.PinCategory;
			if (Category == UEdGraphSchema_K2::PC_Exec) return FString();
			if (Category == UEdGraphSchema_K2::PC_Boolean)
			{
				return Pin->DefaultValue.Equals(TEXT("true"), ESearchCase::IgnoreCase) ? TEXT("true") : TEXT("false");
			}
			if (Category == UEdGraphSchema_K2::PC_Byte)
			{
				if (UEnum* Enum = Cast<UEnum>(Pin->PinType.PinSubCategoryObject.Get()))
				{
					return EnumValueName(Enum, Pin->DefaultValue);
				}
			}
			if (Category == UEdGraphSchema_K2::PC_Int || Category == UEdGraphSchema_K2::PC_Int64
				|| Category == UEdGraphSchema_K2::PC_Byte || Category == UEdGraphSchema_K2::PC_Real)
			{
				return Pin->DefaultValue.IsEmpty() ? TEXT("0") : Pin->DefaultValue;
			}
			if (Category == UEdGraphSchema_K2::PC_String || Category == UEdGraphSchema_K2::PC_Name || Category == UEdGraphSchema_K2::PC_Text)
			{
				return Quotes(Pin->DefaultValue);
			}
			if (Category == UEdGraphSchema_K2::PC_Object || Category == UEdGraphSchema_K2::PC_Interface)
			{
				return Pin->DefaultObject != nullptr
					? FString::Printf(TEXT("Object(%s)"), *Quotes(Pin->DefaultObject->GetPathName()))
					: TEXT("null");
			}
			if (Category == UEdGraphSchema_K2::PC_Class)
			{
				return Pin->DefaultObject != nullptr
					? FString::Printf(TEXT("Class(%s)"), *Quotes(Pin->DefaultObject->GetPathName()))
					: TEXT("null");
			}
			if (Category == UEdGraphSchema_K2::PC_Struct || Category == UEdGraphSchema_K2::PC_Byte)
			{
				return Pin->DefaultValue.IsEmpty() ? TEXT("null") : Quotes(Pin->DefaultValue);
			}
			return Pin->DefaultValue.IsEmpty() ? TEXT("null") : Quotes(Pin->DefaultValue);
		}

		FString ExprFromPin(UEdGraphPin* Pin, int32 Depth)
		{
			if (Pin == nullptr || Depth > MaxExprDepth) return TEXT("null");
			if (Pin->LinkedTo.Num() == 0)
			{
				return PinLiteral(Pin);
			}
			TArray<FString> Parts;
			for (UEdGraphPin* Linked : Pin->LinkedTo)
			{
				if (Linked == nullptr) continue;
				Parts.Add(NodeExpr(Linked, Depth + 1));
			}
			if (Parts.Num() == 0) return TEXT("null");
			if (Parts.Num() == 1) return Parts[0];
			return FString::Printf(TEXT("(%s)"), *FString::Join(Parts, TEXT(" ?? ")));
		}

		FString NodeExpr(UEdGraphPin* OutputPin, int32 Depth)
		{
			if (OutputPin == nullptr || Depth > MaxExprDepth) return TEXT("null");
			if (const FString* Cached = ExprCache.Find(OutputPin)) return *Cached;
			if (ExprBusy.Contains(OutputPin)) return TEXT("/* cycle */ null");
			ExprBusy.Add(OutputPin);
			const FString Result = ComputeNodeExpr(OutputPin, Depth);
			ExprBusy.Remove(OutputPin);
			ExprCache.Add(OutputPin, Result);
			return Result;
		}

		FString ComputeNodeExpr(UEdGraphPin* OutputPin, int32 Depth)
		{
			UEdGraphNode* Node = OutputPin->GetOwningNode();
			if (Node == nullptr) return TEXT("null");

			if (NodeResultVars.Contains(Node))
			{
				return NodeResultVars[Node];
			}

			if (UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node))
			{
				UEdGraphPin* Input = FindPin(Knot, TEXT("InputPin"), EGPD_Input);
				return ExprFromPin(Input, Depth + 1);
			}

			if (UK2Node_VariableGet* Get = Cast<UK2Node_VariableGet>(Node))
			{
				const FString Name = Get->GetVarName().ToString();
				return Get->VariableReference.IsLocalScope() ? Name : FString::Printf(TEXT("this.%s"), *Name);
			}

			if (UK2Node_VariableSet* Set = Cast<UK2Node_VariableSet>(Node))
			{
				// A Set node also exposes Output_Get: the variable's value after the assignment.
				// Reading the variable at the consumer's evaluation point has the same meaning,
				// and avoids rendering a bogus TODO for a perfectly valid data link.
				const FString Name = Set->GetVarName().ToString();
				return Set->VariableReference.IsLocalScope() ? Name : FString::Printf(TEXT("this.%s"), *Name);
			}

			if (UK2Node_GetArrayItem* ArrayItem = Cast<UK2Node_GetArrayItem>(Node))
			{
				const FString ArrayExpr = ExprFromPin(FindPin(ArrayItem, TEXT("Array"), EGPD_Input), Depth + 1);
				const FString IndexExpr = ExprFromPin(FindPin(ArrayItem, TEXT("Dimension 1"), EGPD_Input), Depth + 1);
				return FString::Printf(TEXT("(%s)[%s]"), *ArrayExpr, *IndexExpr);
			}

			if (UK2Node_MakeStruct* MakeStruct = Cast<UK2Node_MakeStruct>(Node))
			{
				TArray<FString> Fields;
				for (UEdGraphPin* Pin : InputPins(MakeStruct, false))
				{
					if (Pin == nullptr || IsDelegatePin(Pin)) continue;
					const FString FieldName = Pin->PinName.ToString();
					if (FieldName.Equals(TEXT("self"), ESearchCase::IgnoreCase)) continue;
					Fields.Add(FString::Printf(TEXT("%s: %s"), *FieldName, *ExprFromPin(Pin, Depth + 1)));
				}
				return FString::Printf(TEXT("%s { %s }"), *CppTypeName(MakeStruct->StructType.Get()), *FString::Join(Fields, TEXT(", ")));
			}

			if (UK2Node_BreakStruct* BreakStruct = Cast<UK2Node_BreakStruct>(Node))
			{
				UEdGraphPin* StructPin = nullptr;
				for (UEdGraphPin* Pin : InputPins(BreakStruct, false))
				{
					if (Pin != nullptr && Pin->LinkedTo.Num() > 0) { StructPin = Pin; break; }
				}
				if (StructPin == nullptr)
				{
					for (UEdGraphPin* Pin : InputPins(BreakStruct, false))
					{
						if (Pin != nullptr) { StructPin = Pin; break; }
					}
				}
				const FString StructExpr = ExprFromPin(StructPin, Depth + 1);
				return FString::Printf(TEXT("(%s).%s"), *StructExpr, *OutputPin->PinName.ToString());
			}


			if (UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(Node))
			{
				return CallExpression(Call);
			}

			if (UK2Node_Select* Select = Cast<UK2Node_Select>(Node))
			{
				const FString Condition = ExprFromPin(FindPin(Select, TEXT("Index"), EGPD_Input), Depth + 1);
				const FString TrueExpr = ExprFromPin(FindPin(Select, TEXT("Option 0"), EGPD_Input), Depth + 1);
				const FString FalseExpr = ExprFromPin(FindPin(Select, TEXT("Option 1"), EGPD_Input), Depth + 1);
				return FString::Printf(TEXT("(%s ? %s : %s)"), *Condition, *TrueExpr, *FalseExpr);
			}

			if (UK2Node_DynamicCast* CastNode = Cast<UK2Node_DynamicCast>(Node))
			{
				const FString ObjectExpr = ExprFromPin(FindPin(CastNode, TEXT("Object"), EGPD_Input), Depth + 1);
				const FString ClassName = CppTypeName(CastNode->TargetType);
				return FString::Printf(TEXT("Cast(%s, %s)"), *ObjectExpr, *ClassName);
			}

			if (IsEventEntry(Node) || Cast<UK2Node_FunctionEntry>(Node) != nullptr)
			{
				return OutputPin->PinName.ToString();
			}

			return FString::Printf(TEXT("/* TODO: %s */ null"), *Node->GetNodeTitle(ENodeTitleType::ListView).ToString());
		}

		FString ConstructExpression(UK2Node_ConstructObjectFromClass* Construct)
		{
			const FString NodeClassName = Construct->GetClass()->GetName();
			const bool bSpawnActor = NodeClassName.Contains(TEXT("SpawnActor"));
			UEdGraphPin* ClassPin = Construct->GetClassPin();
			FString ClassExpr = bSpawnActor ? TEXT("AActor") : TEXT("UUserWidget");
			if (ClassPin != nullptr && ClassPin->LinkedTo.Num() > 0)
			{
				ClassExpr = ExprFromPin(ClassPin, 0);
			}
			else if (ClassPin != nullptr && Cast<UClass>(ClassPin->DefaultObject) != nullptr)
			{
				ClassExpr = CppTypeName(Cast<UClass>(ClassPin->DefaultObject));
			}
			if (bSpawnActor)
			{
				TArray<FString> Arguments;
				Arguments.Add(ClassExpr);
				if (UEdGraphPin* TransformPin = FindPin(Construct, TEXT("Transform"), EGPD_Input))
				{
					if (TransformPin->LinkedTo.Num() > 0) Arguments.Add(ExprFromPin(TransformPin, 0));
				}
				return FString::Printf(TEXT("SpawnActor(%s)"), *FString::Join(Arguments, TEXT(", ")));
			}
			UEdGraphPin* OuterPin = Construct->GetOuterPin();
			const FString OuterExpr = OuterPin != nullptr && OuterPin->LinkedTo.Num() > 0
				? ExprFromPin(OuterPin, 0)
				: TEXT("this");
			return FString::Printf(TEXT("CreateWidget(%s, %s)"), *ClassExpr, *OuterExpr);
		}

		FString CallExpression(UK2Node_CallFunction* Call)
		{
			const FString FunctionName = Call->GetFunctionName().ToString();
			UFunction* TargetFunction = Call->GetTargetFunction();
			const bool bStatic = TargetFunction != nullptr && TargetFunction->HasAnyFunctionFlags(FUNC_Static);
			const FString Operator = BinaryOperatorFor(TargetFunction);

			struct FArgument
			{
				UEdGraphPin* Pin = nullptr;
				FProperty* Property = nullptr;
				bool bDeclaredDefault = false;
				bool bOmittable = false;
			};
			TArray<FArgument> ArgumentSpecs;
			if (TargetFunction != nullptr)
			{
				for (TFieldIterator<FProperty> It(TargetFunction); It; ++It)
				{
					FProperty* Property = *It;
					if (Property->HasAnyPropertyFlags(CPF_ReturnParm)) continue;
					UEdGraphPin* Pin = FindPin(Call, *Property->GetName(), EGPD_Input);
					if (Pin == nullptr || IsDelegatePin(Pin)) continue;
					const bool bDeclaredDefault = PinMatchesDeclaredDefault(TargetFunction, Property, Pin);
					ArgumentSpecs.Add({
						Pin,
						Property,
						bDeclaredDefault,
						bDeclaredDefault || PinIsZeroLikeDefault(Pin),
					});
				}
			}
			else
			{
				for (UEdGraphPin* Pin : InputPins(Call, false))
				{
					if (Pin == nullptr || IsDelegatePin(Pin)) continue;
					const FString PinName = Pin->PinName.ToString();
					if (PinName.Equals(TEXT("self"), ESearchCase::IgnoreCase)) continue;
					if (PinName.Equals(TEXT("Target"), ESearchCase::IgnoreCase)) continue;
					ArgumentSpecs.Add({ Pin, nullptr, false, false });
				}
			}

			// Drop only a trailing run of unlinked parameters whose pins still hold the
			// function's declared default. A changed default (e.g. Multiply(Entry, 10))
			// or any linked pin stops the trim, so positional argument semantics survive.
			int32 LastIncluded = ArgumentSpecs.Num() - 1;
			if (Operator.IsEmpty())
			{
				while (LastIncluded >= 0 && ArgumentSpecs[LastIncluded].bOmittable) --LastIncluded;
			}
			TArray<FString> Arguments;
			for (int32 Index = 0; Index <= LastIncluded; ++Index)
			{
				Arguments.Add(ExprFromPin(ArgumentSpecs[Index].Pin, 0));
			}

			if (!Operator.IsEmpty() && Arguments.Num() == 2)
			{
				// Parenthesize the whole infix expression so its precedence survives when
				// it becomes an operand of a surrounding call or operator.
				return FString::Printf(TEXT("(%s %s %s)"), *Arguments[0], *Operator, *Arguments[1]);
			}

			// Unlinked parameters left in the positional list stay readable when marked as
			// defaults. Only parameters that still carry a declared/default value get the
			// comment: an edited literal such as Multiply(A, 10) must not claim "default".
			for (int32 Index = 0; Index < Arguments.Num(); ++Index)
			{
				if (ArgumentSpecs[Index].bDeclaredDefault)
				{
					Arguments[Index] += TEXT(" /* default */");
				}
			}

			FString Receiver;
			UEdGraphPin* TargetPin = FindPin(Call, TEXT("self"), EGPD_Input);
			if (TargetPin == nullptr) TargetPin = FindPin(Call, TEXT("Target"), EGPD_Input);
			if (bStatic)
			{
				const UClass* OwnerClass = TargetFunction->GetOuterUClass();
				Receiver = OwnerClass != nullptr ? CppTypeName(OwnerClass) : TEXT("Global");
			}
			else if (TargetPin != nullptr && TargetPin->LinkedTo.Num() > 0)
			{
				Receiver = ExprFromPin(TargetPin, 0);
			}
			else
			{
				Receiver = TEXT("this");
			}

			return FString::Printf(TEXT("%s.%s(%s)"), *Receiver, *FunctionName, *FString::Join(Arguments, TEXT(", ")));
		}
	};
}

FEditorAutomationResult UEditorAutomationGraphLibrary::ConvertGraphToTypeScript(
	UEdGraph* Graph,
	bool bRecursive,
	int32& OutNodeCount,
	int32& OutLineCount,
	FString& OutTypescript)
{
	OutNodeCount = 0;
	OutLineCount = 0;
	OutTypescript.Reset();

	if (Graph == nullptr)
	{
		return TsFailure(EEditorAutomationResultCode::InvalidArgument, TEXT("Graph is null."), TEXT("Pass a UEdGraph object path from GetBlueprintGraphs."));
	}

	const UEdGraphSchema* Schema = Graph->GetSchema();
	if (Schema == nullptr || !Schema->GetClass()->IsChildOf(UEdGraphSchema_K2::StaticClass()))
	{
		const FString SchemaName = Schema != nullptr ? Schema->GetClass()->GetName() : TEXT("unknown");
		return TsFailure(
			EEditorAutomationResultCode::WrongType,
			FString::Printf(TEXT("Graph schema '%s' is not a regular Blueprint (K2) graph."), *SchemaName),
			TEXT("Animation/Material graphs use different execution models; render only UEdGraphSchema_K2 graphs."));
	}

	FGraphTsRenderer Renderer(Graph);
	OutTypescript = Renderer.Render();

	TSet<UEdGraph*> Visited;
	OutNodeCount = CountGraphNodesRecursive(Graph, Visited);
	OutLineCount = 0;
	for (const TCHAR Character : OutTypescript)
	{
		if (Character == TEXT('\n')) ++OutLineCount;
	}
	if (!OutTypescript.IsEmpty() && !OutTypescript.EndsWith(TEXT("\n"))) ++OutLineCount;
	return FEditorAutomationResult::Success();
}
