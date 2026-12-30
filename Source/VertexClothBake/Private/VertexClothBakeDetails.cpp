// VertexClothBake - the preview controls in the panel of the asset.
#include "VertexClothBakeDetails.h"
#include "VertexClothBakeAsset.h"
#include "VertexClothBakeJob.h"
#include "VertexClothBakeRegions.h"

#include "Animation/AnimSequence.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailGroup.h"
#include "IPropertyUtilities.h"
#include "ScopedTransaction.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VertexClothBake"

void FVertexClothBakeDetails::CustomizeDetails(IDetailLayoutBuilder& Layout)
{
	TArray<TWeakObjectPtr<UObject>> Objects; Layout.GetObjectsBeingCustomized(Objects);
	Layout.EditCategory(TEXT("0 状态"), FText::GetEmpty(), ECategoryPriority::Important);
	IDetailCategoryBuilder& Cat = Layout.EditCategory(TEXT("0 预览"), FText::GetEmpty(), ECategoryPriority::Important);
	if (Objects.Num() != 1 || !Cast<UVertexClothBakeAsset>(Objects[0].Get())) { return; }
	const TWeakObjectPtr<UVertexClothBakeAsset> Asset = Cast<UVertexClothBakeAsset>(Objects[0].Get());
	auto Job = []() -> FVertexClothBakeJob& { return FVertexClothBakeJob::Get(); };
	const TAttribute<bool> Open = TAttribute<bool>::Create([Job]() { return Job().HasPreview(); });
	TSharedRef<SWrapBox> Row = SNew(SWrapBox).UseAllottedWidth(true);
	auto Button = [&Row, Asset](const TAttribute<FText>& Text, const FText& Tip, const TAttribute<bool>& Enabled, TFunction<void(UVertexClothBakeAsset&)> Do)
	{
		Row->AddSlot().Padding(0.f, 2.f, 6.f, 2.f)[SNew(SBox).MinDesiredWidth(76.f)[SNew(SButton).HAlign(HAlign_Center).Text(Text).ToolTipText(Tip).IsEnabled(Enabled).OnClicked_Lambda([Asset, Do]() { if (Asset.IsValid()) { Do(*Asset); } return FReply::Handled(); })]];
	};
	Button(TAttribute<FText>::Create([Job]() { return Job().HasPreview() ? LOCTEXT("Close", "关闭预览") : LOCTEXT("Open", "打开预览"); }), LOCTEXT("OpenTip", "在关卡原点放一个临时的角色和衣服，镜头会自动转到正面。镜头转乱了，关掉再打开就会回到正面。不会保存进关卡。"), true, [](UVertexClothBakeAsset& A) { A.TogglePreview(); });
	Button(TAttribute<FText>::Create([Job]() { return Job().HasPreview() && !Job().IsPlaying() ? LOCTEXT("Play", "播放") : LOCTEXT("Pause", "暂停"); }), LOCTEXT("PauseTip", "停在当前这一帧，再点继续播放。"), Open, [](UVertexClothBakeAsset& A) { A.PreviewPlayPause(); });
	Button(LOCTEXT("Prev", "上一帧"), LOCTEXT("StepTip", "暂停并移动一帧。"), Open, [](UVertexClothBakeAsset& A) { A.PreviewStep(-1); });
	Button(LOCTEXT("Next", "下一帧"), LOCTEXT("StepTip", "暂停并移动一帧。"), Open, [](UVertexClothBakeAsset& A) { A.PreviewStep(1); });
	Button(LOCTEXT("PrevClip", "上一个动作"), LOCTEXT("ClipTip", "换成“烘焙结果”里的另一个，位置和速度不变。"), Open, [](UVertexClothBakeAsset& A) { A.PreviewSwitch(-1); });
	Button(LOCTEXT("NextClip", "下一个动作"), LOCTEXT("ClipTip", "换成“烘焙结果”里的另一个，位置和速度不变。"), Open, [](UVertexClothBakeAsset& A) { A.PreviewSwitch(1); });
	Button(TAttribute<FText>::Create([Job]() { return Job().IsComparing() && !Job().IsTrial() ? LOCTEXT("CompareOff", "关闭对比") : LOCTEXT("Compare", "对比顶点"); }), LOCTEXT("CompareTip", "在旁边再放一个角色，穿原始的顶点布料（Vertex Cloth），和骨骼版（Bones）同步播放。"), true, [](UVertexClothBakeAsset& A) { A.PreviewCompare(); });
	Cat.AddCustomRow(LOCTEXT("PreviewRow", "预览 暂停 播放"))
	.WholeRowContent()[Row];
	Cat.AddCustomRow(LOCTEXT("FrameRow", "预览 帧 进度"))
	.WholeRowContent()
	[
		SNew(SHorizontalBox).IsEnabled(Open)
		+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 2.f, 10.f, 2.f)
		[
			SNew(SSlider).ToolTipText(LOCTEXT("SliderTip", "拖动查看任意一帧。"))
			.Value_Lambda([Job]() { return Job().GetLastFrame() > Job().GetFirstFrame() ? float(Job().GetFrame() - Job().GetFirstFrame()) / (Job().GetLastFrame() - Job().GetFirstFrame()) : 0.f; })
			.OnValueChanged_Lambda([Job](float V) { Job().SetFrame(Job().GetFirstFrame() + FMath::RoundToInt(FMath::Clamp(V, 0.f, 1.f) * (Job().GetLastFrame() - Job().GetFirstFrame()))); })
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
		[
			SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text_Lambda([Job]() { return Job().HasPreview() ? FText::FromString(FString::Printf(TEXT("第 %d / %d 帧　%s"), Job().GetFrame(), Job().GetLastFrame(), *Job().GetPreviewName()) + (Job().GetDistance() >= 0.f ? FString::Printf(TEXT("　平均差 %.1f cm"), Job().GetDistance()) : FString())) : LOCTEXT("NoPreview", "没有打开预览"); })
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text(LOCTEXT("Speed", "速度"))]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
		[
			SNew(SBox).WidthOverride(70.f)[SNew(SSpinBox<float>).MinValue(.05f).MaxValue(2.f).Delta(.05f).ToolTipText(LOCTEXT("SpeedTip", "1 是正常速度，0.25 是四分之一慢放。")).Value_Lambda([Job]() { return Job().GetSpeed(); }).OnValueChanged_Lambda([Job](float V) { Job().SetSpeed(V); })]
		]
	];
	Cat.AddProperty(GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, PreviewIndex));

	IDetailCategoryBuilder& Try = Layout.EditCategory(TEXT("0 试算"), FText::GetEmpty(), ECategoryPriority::Important); TSharedRef<SWrapBox> Keep = Row; Row = SNew(SWrapBox).UseAllottedWidth(true);
	Button(LOCTEXT("Trial", "试算"), LOCTEXT("TrialTip", "只算下面这一段的布料，不算骨骼，不生成资产。算完在关卡里循环播放：左边是上一次试算（Before），右边是这一次（Now），头顶写着改了哪些参数。取消用上面的 Cancel。"), TAttribute<bool>::Create([Job]() { return !Job().IsRunning(); }), [](UVertexClothBakeAsset& A) { FString Error; if (!A.StartTrial(Error)) { FVertexClothBakeJob::Notify(Error, false); } });
	Button(TAttribute<FText>::Create([Job]() { return Job().IsTrial() ? LOCTEXT("TrialOff", "关闭试算") : LOCTEXT("TrialOn", "显示试算"); }), LOCTEXT("TrialShowTip", "重新显示最近两次试算。暂停、逐帧、进度条和速度用“0 预览”里的。"), true, [](UVertexClothBakeAsset& A) { A.ToggleTrial(); });
	Try.AddCustomRow(LOCTEXT("TrialRow", "试算")).WholeRowContent()[Row]; Row = Keep;
	Try.AddCustomRow(LOCTEXT("TrialTextRow", "试算 改了什么")).WholeRowContent()
	[
		SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).AutoWrapText(true).Text_Lambda([Job, Asset]()
		{
			const UAnimSequence* Anim = Asset.IsValid() && Asset->Clips.IsValidIndex(Asset->TrialClip) ? Asset->Clips[Asset->TrialClip].Animation : nullptr;
			return FText::FromString((Anim ? FString::Printf(TEXT("%s，共 0～%d 帧"), *Anim->GetName(), Anim->GetRawNumberOfFrames() - 1) : FString(TEXT("“试算第几个动画”不在动画列表里"))) + (Job().IsTrial() ? TEXT("\n") + Job().GetTrialText() : FString()));
		})
	];
	for (const FName& Name : { GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, TrialClip), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, TrialStart), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, TrialEnd), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, TrialQuality) }) { Try.AddProperty(Name); }

	Layout.EditCategory(TEXT("1 输入")); IDetailCategoryBuilder& Out = Layout.EditCategory(TEXT("2 输出")); Layout.EditCategory(TEXT("3 布料"));        // keeps the areas in their place in the order
	for (const FName& Name : { GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, OutputFolder), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, NamePrefix), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, bNameFromAnimation), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, NameSuffix) }) { Out.AddProperty(Name); }
	Out.AddCustomRow(LOCTEXT("NamesRow", "输出 名字 前缀 后缀")).WholeRowContent()
	[
		SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).AutoWrapText(true).Text_Lambda([Asset]()
		{
			if (!Asset.IsValid() || !Asset->Clips.Num()) { return LOCTEXT("NoNames", "动画列表是空的"); }
			TArray<FString> Names = Asset->GetOutputNames(); const FString Garment = Asset->bOptimiseWeights ? Names.Pop() : FString(); const int32 Num = Names.Num(); if (Num > 4) { Names.SetNum(4); }
			for (FString& N : Names) { if (N.IsEmpty()) { N = TEXT("（没有名字）"); } }
			return FText::FromString(TEXT("会生成动画：") + FString::Join(Names, TEXT("、")) + (Num > 4 ? FString::Printf(TEXT(" 等 %d 个"), Num) : FString()) + (Garment.IsEmpty() ? FString() : TEXT("\n配套的衣服：") + Garment));
		})
	];
	AddRegions(Layout.EditCategory(TEXT("3 布料分区")), Layout, *Asset);
	for (const TCHAR* Name : { TEXT("4 骨骼反算"), TEXT("5 结果") }) { Layout.EditCategory(Name); }
}

void FVertexClothBakeDetails::AddRegions(IDetailCategoryBuilder& Cat, IDetailLayoutBuilder& Layout, UVertexClothBakeAsset& InAsset)
{
	const TWeakObjectPtr<UVertexClothBakeAsset> Asset = &InAsset; const TWeakPtr<IPropertyUtilities> Panel = Layout.GetPropertyUtilities();
	auto Again = [Panel]() { if (const TSharedPtr<IPropertyUtilities> P = Panel.Pin()) { P->RequestRefresh(); } };
	for (const FName& Name : { GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, GarmentMesh), GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, CharacterMesh) }) { Layout.GetProperty(Name)->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda(Again)); }
	TSharedRef<SWrapBox> Row = SNew(SWrapBox).UseAllottedWidth(true);
	auto Button = [&Row, Asset](const TAttribute<FText>& Text, const FText& Tip, TFunction<void(UVertexClothBakeAsset&)> Do)
	{
		Row->AddSlot().Padding(0.f, 2.f, 6.f, 2.f)[SNew(SBox).MinDesiredWidth(76.f)[SNew(SButton).HAlign(HAlign_Center).Text(Text).ToolTipText(Tip).OnClicked_Lambda([Asset, Do]() { if (Asset.IsValid()) { Do(*Asset); } return FReply::Handled(); })]];
	};
	Button(LOCTEXT("Auto", "自动分区"), LOCTEXT("AutoTip", "按骨骼链挂在身体哪里，分成裙子、袖子、飘带等。已有的同名区域会保留参数。可以撤销。"), [Again](UVertexClothBakeAsset& A)
	{
		const FScopedTransaction Undo(LOCTEXT("Auto", "自动分区")); FString Error; if (!A.AutoRegions(Error)) { FVertexClothBakeJob::Notify(Error, false); }
		Again();
	});
	Button(TAttribute<FText>::Create([Asset]() { return FVertexClothBakeRegionView::Get().IsOpen(Asset.Get()) ? LOCTEXT("ViewOff", "关闭分区显示") : LOCTEXT("View", "显示分区"); }), LOCTEXT("ViewTip", "在预览位置的右边放一个静止的角色（镜头自动转到正面），衣服按区域上色。黑色的部分只跟着身体走，不参与模拟。不需要先烘焙，也不会保存进关卡。"), [](UVertexClothBakeAsset& A) { A.ToggleRegionView(); });
	Button(LOCTEXT("Clear", "不分区"), LOCTEXT("ClearTip", "删掉所有区域，整件衣服用同一套参数。可以撤销。"), [Again](UVertexClothBakeAsset& A)
	{
		const FScopedTransaction Undo(LOCTEXT("Clear", "不分区")); A.Modify(); A.Regions.Reset(); A.PostEditChange(); Again();
	});
	Cat.AddCustomRow(LOCTEXT("RegionRow", "分区 区域")).WholeRowContent()[Row];
	Cat.AddProperty(GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, Regions));

	TArray<VertexClothBake::FChain> Chains; TArray<int32> Vertex; FString Error;
	if (!VertexClothBake::FindChains(InAsset, Chains, Vertex, Error)) { Cat.AddCustomRow(LOCTEXT("ChainRow", "骨骼链")).WholeRowContent()[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text(FText::FromString(Error))]; return; }
	IDetailGroup& Group = Cat.AddGroup(TEXT("Chains"), FText::FromString(FString::Printf(TEXT("骨骼链（%d 条）：点右边的按钮换区域"), Chains.Num())), false, true);
	for (const VertexClothBake::FChain& C : Chains)
	{
		const FName Chain = C.Name; auto Name = [Asset](int32 I) { return !Asset.IsValid() || !Asset->Regions.IsValidIndex(I) ? LOCTEXT("NoRegion", "不分区") : Asset->Regions[I].Name.IsEmpty() ? FText::FromString(FString::Printf(TEXT("区域 %d"), I + 1)) : FText::FromString(Asset->Regions[I].Name); };
		auto Choose = [Asset, Chain, Name]() -> TSharedRef<SWidget>
		{
			FMenuBuilder Menu(true, nullptr);
			for (int32 I = INDEX_NONE; Asset.IsValid() && I < Asset->Regions.Num(); ++I) { Menu.AddMenuEntry(Name(I), FText::GetEmpty(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Asset, Chain, I]() { if (Asset.IsValid()) { const FScopedTransaction Undo(LOCTEXT("Move", "换区域")); Asset->SetChainRegion(Chain, I); Asset->MarkPackageDirty(); } }))); }
			return Menu.MakeWidget();
		};
		Group.AddWidgetRow()
		.NameContent()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)[SNew(SColorBlock).Size(FVector2D(12.f, 12.f)).Color_Lambda([Asset, Chain]() { const int32 I = Asset.IsValid() ? Asset->GetChainRegion(Chain) : INDEX_NONE; return I == INDEX_NONE ? FLinearColor(.6f, .6f, .6f) : Asset->Regions[I].Color; })]
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text(FText::FromName(Chain)).ToolTipText(FText::FromString(FString::Printf(TEXT("%s\n挂在 %s 上，%d 根骨骼，主要带动 %d 个顶点%s"), *Chain.ToString(), *C.Hang.ToString(), C.Bones, C.Vertices, C.bSeparate ? TEXT("，和衣服不相连") : TEXT(""))))]
		]
		.ValueContent().MinDesiredWidth(200.f).MaxDesiredWidth(400.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)[SNew(SComboButton).OnGetMenuContent_Lambda(Choose).ButtonContent()[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text_Lambda([Asset, Chain, Name]() { return Name(Asset.IsValid() ? Asset->GetChainRegion(Chain) : INDEX_NONE); })]]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)[SNew(SButton).Text_Lambda([Chain]() { return FVertexClothBakeRegionView::Get().GetMarked() == Chain ? LOCTEXT("Unmark", "取消") : LOCTEXT("Mark", "看位置"); }).ToolTipText(LOCTEXT("MarkTip", "在关卡里把这条骨骼链带动的布料标成黄色。")).OnClicked_Lambda([Asset, Chain]() { if (Asset.IsValid()) { Asset->HighlightChain(Chain); } return FReply::Handled(); })]
		];
	}
}

#undef LOCTEXT_NAMESPACE
