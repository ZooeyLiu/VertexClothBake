// VertexClothBake - buttons of the asset, the factory and the module.
#include "VertexClothBakeAsset.h"
#include "VertexClothBakeDetails.h"
#include "VertexClothBakeExport.h"
#include "VertexClothBakeJob.h"
#include "VertexClothBakeRegions.h"

#include "Animation/AnimSequence.h"
#include "AssetTypeCategories.h"
#include "Containers/Ticker.h"
#include "HAL/PlatformProcess.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"

#define LOCTEXT_NAMESPACE "VertexClothBake"

UVertexClothBakeAsset::UVertexClothBakeAsset()
{
	OutputFolder.Path = TEXT("/Game/Developers/") + FPaths::GameUserDeveloperFolderName() + TEXT("/VertexBake");
}

bool UVertexClothBakeAsset::StartBake(FString& OutError)
{
	const bool bStarted = FVertexClothBakeJob::Get().Start(*this, OutError);
	if (!bStarted && !FVertexClothBakeJob::Get().IsRunning()) { Status = TEXT("没有开始：") + OutError; }
	return bStarted;
}

void UVertexClothBakeAsset::Bake() { FString Error; if (!StartBake(Error)) { FVertexClothBakeJob::Notify(Error, false); } }
void UVertexClothBakeAsset::Cancel() { FVertexClothBakeJob::Get().Cancel(); }
bool UVertexClothBakeAsset::IsBaking() { return FVertexClothBakeJob::Get().IsRunning(); }
void UVertexClothBakeAsset::Pump() { FVertexClothBakeJob::Get().Tick(); }
bool UVertexClothBakeAsset::StartTrial(FString& OutError) { return FVertexClothBakeJob::Get().StartTrial(*this, OutError); }
void UVertexClothBakeAsset::ToggleTrial() { FVertexClothBakeJob::Get().ToggleTrial(*this); }
FString UVertexClothBakeAsset::GetTrialText() { return FVertexClothBakeJob::Get().GetTrialText(); }

TArray<FString> UVertexClothBakeAsset::GetOutputNames() const
{
	TArray<FString> Out; for (int32 I = 0; I < Clips.Num(); ++I) { Out.Add(VertexClothBake::MakeOutputName(*this, I)); }
	if (Clips.Num() && bOptimiseWeights) { Out.Add(VertexClothBake::MakeOutputName(*this, INDEX_NONE)); }
	return Out;
}

void UVertexClothBakeAsset::TogglePreview() { FVertexClothBakeJob::Get().TogglePreview(*this); }
void UVertexClothBakeAsset::PreviewPlayPause() { FVertexClothBakeJob& Job = FVertexClothBakeJob::Get(); Job.SetPlaying(!Job.IsPlaying()); }
void UVertexClothBakeAsset::PreviewStep(int32 Frames) { FVertexClothBakeJob& Job = FVertexClothBakeJob::Get(); Job.SetFrame(Job.GetFrame() + Frames); }
void UVertexClothBakeAsset::PreviewCompare() { FVertexClothBakeJob::Get().ToggleCompare(*this); }
float UVertexClothBakeAsset::GetCompareDistance() { return FVertexClothBakeJob::Get().GetDistance(); }
void UVertexClothBakeAsset::PreviewSetSpeed(float Speed) { FVertexClothBakeJob::Get().SetSpeed(Speed); }

void UVertexClothBakeAsset::PreviewSwitch(int32 Direction)
{
	if (!Results.Num()) { return; }
	PreviewIndex = ((PreviewIndex + Direction) % Results.Num() + Results.Num()) % Results.Num();
	if (FVertexClothBakeJob::Get().HasPreview()) { FVertexClothBakeJob::Get().ShowPreview(*this); }
}

FString UVertexClothBakeAsset::GetPreviewState()
{
	const FVertexClothBakeJob& Job = FVertexClothBakeJob::Get();
	return Job.HasPreview() ? FString::Printf(TEXT("%s|%d|%d|%d|%.2f"), *Job.GetPreviewName(), Job.GetFrame(), Job.GetLastFrame(), Job.IsPlaying() ? 1 : 0, Job.GetSpeed()) : FString();
}

void UVertexClothBakeAsset::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	Super::PostEditChangeProperty(Event);
	if (FVertexClothBakeRegionView::Get().IsOpen(this)) { FVertexClothBakeRegionView::Get().Refresh(); }
	if (Event.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UVertexClothBakeAsset, PreviewIndex) && FVertexClothBakeJob::Get().HasPreview()) { FVertexClothBakeJob::Get().ShowPreview(*this); }
}

void UVertexClothBakeAsset::PostEditUndo() { Super::PostEditUndo(); if (FVertexClothBakeRegionView::Get().IsOpen(this)) { FVertexClothBakeRegionView::Get().Refresh(); } }
void UVertexClothBakeAsset::ToggleRegionView() { FVertexClothBakeRegionView::Get().Toggle(*this); }
void UVertexClothBakeAsset::HighlightChain(FName Chain) { FVertexClothBakeRegionView::Get().Mark(*this, Chain); }
int32 UVertexClothBakeAsset::GetChainRegion(FName Chain) const { return Regions.IndexOfByPredicate([Chain](const FVertexClothBakeRegion& R) { return R.Chains.Contains(Chain); }); }

void UVertexClothBakeAsset::SetChainRegion(FName Chain, int32 Region)
{
	Modify();
	for (FVertexClothBakeRegion& R : Regions) { R.Chains.Remove(Chain); }
	if (Regions.IsValidIndex(Region)) { Regions[Region].Chains.Add(Chain); }
	if (FVertexClothBakeRegionView::Get().IsOpen(this)) { FVertexClothBakeRegionView::Get().Refresh(); }
}

TArray<FString> UVertexClothBakeAsset::GetChains() const
{
	TArray<VertexClothBake::FChain> Chains; TArray<int32> Vertex; FString Error; TArray<FString> Out; VertexClothBake::FindChains(*this, Chains, Vertex, Error);
	for (const VertexClothBake::FChain& C : Chains) { Out.Add(FString::Printf(TEXT("%s|%s|%d|%d|%d"), *C.Name.ToString(), *C.Hang.ToString(), C.Bones, C.Vertices, C.bSeparate ? 1 : 0)); }
	return Out;
}

bool UVertexClothBakeAsset::AutoRegions(FString& OutError)
{
	TArray<VertexClothBake::FChain> Chains; TArray<int32> Vertex; if (!VertexClothBake::FindChains(*this, Chains, Vertex, OutError)) { return false; }
	const FLinearColor Palette[] = { FLinearColor(.05f, .25f, .8f), FLinearColor(.05f, .5f, .2f), FLinearColor(.8f, .08f, .06f), FLinearColor(.45f, .12f, .6f) }; const TCHAR* Order[] = { TEXT("裙子"), TEXT("袖子"), TEXT("飘带"), TEXT("上身") };
	TArray<FVertexClothBakeRegion> New;
	for (int32 K = 0; K < UE_ARRAY_COUNT(Order); ++K)
	{
		TArray<FName> Names; for (const VertexClothBake::FChain& C : Chains) { if (VertexClothBake::AutoName(C) == Order[K]) { Names.Add(C.Name); } }
		if (!Names.Num()) { continue; }
		FVertexClothBakeRegion R; const FVertexClothBakeRegion* Old = Regions.FindByPredicate([&](const FVertexClothBakeRegion& X) { return X.Name == Order[K]; });
		if (Old) { R = *Old; }
		else
		{
			// A new area starts with the values of the garment, so that it changes nothing until somebody turns a number.
			R.Name = Order[K]; R.Color = Palette[K]; R.Density = Density; R.Stretch = Stretch; R.Bend = Bend; R.Damping = Damping; R.Drag = Drag; R.Hold = Hold; R.Slack = Slack; R.FixedBelowPercent = FixedBelowPercent; R.BoneSmooth = BoneSmooth;
			if (K == 2) { R.Drag = Drag * 3.f; R.bDrag = R.bFirstLoose = R.bSecondLoose = true; }
		}
		R.Chains = Names; New.Add(R);
	}
	Modify(); Regions = New; MarkPackageDirty();
	if (FVertexClothBakeRegionView::Get().IsOpen(this)) { FVertexClothBakeRegionView::Get().Refresh(); }
	return true;
}

void UVertexClothBakeAsset::OpenReport()
{
	const FString File = LastJob / TEXT("report.html");
	if (LastJob.IsEmpty() || !FPaths::FileExists(File)) { FVertexClothBakeJob::Notify(TEXT("还没有报告，烘焙完成后才会生成。"), false); return; }
	FPlatformProcess::LaunchFileInDefaultExternalApplication(*File);
}

void UVertexClothBakeAsset::ImportLast()
{
	if (IsBaking()) { FVertexClothBakeJob::Notify(TEXT("烘焙还在进行，完成后会自动载入。"), false); return; }
	if (LastJob.IsEmpty()) { FVertexClothBakeJob::Notify(TEXT("这个资产还没有烘焙过。"), false); return; }
	FString Error; const bool bLoaded = ImportJob(LastJob, Error); FVertexClothBakeJob::Notify(bLoaded ? Status : Error, bLoaded);
}

bool UVertexClothBakeAsset::ImportJob(const FString& JobFolder, FString& OutError)
{
	TArray<FVertexClothBakeResult> New; FString Note;
	if (!VertexClothBake::ReadJob(JobFolder, New, Note, OutError)) { Status = OutError; return false; }
	Results.Insert(New, 0); PreviewIndex = 0; MarkPackageDirty(); Status = FString::Printf(TEXT("载入了 %d 个动画，还没有保存。\n%s"), New.Num(), *Note);
	return true;
}

UVertexClothBakeSettings::UVertexClothBakeSettings()
{
	Python.FilePath = TEXT("G:/VertexBake/7_Plugin_Env/Python/python.exe");
	Jobs.Path = TEXT("G:/VertexBake/7_Plugin_Env/Jobs");
}

UVertexClothBakeFactory::UVertexClothBakeFactory() { SupportedClass = UVertexClothBakeAsset::StaticClass(); bCreateNew = true; bEditAfterNew = true; }
UObject* UVertexClothBakeFactory::FactoryCreateNew(UClass* Class, UObject* InParent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) { return NewObject<UVertexClothBakeAsset>(InParent, Class, Name, Flags | RF_Transactional); }
uint32 UVertexClothBakeFactory::GetMenuCategories() const { return EAssetTypeCategories::Animation; }
FText UVertexClothBakeFactory::GetDisplayName() const { return LOCTEXT("FactoryName", "布料顶点烘焙"); }

class FVertexClothBakeModule : public IModuleInterface
{
	virtual void StartupModule() override
	{
		Handle = FTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float) { FVertexClothBakeJob::Get().Tick(); return true; }));
		FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor").RegisterCustomClassLayout("VertexClothBakeAsset", FOnGetDetailCustomizationInstance::CreateStatic(&FVertexClothBakeDetails::MakeInstance));
	}
	virtual void ShutdownModule() override
	{
		FTicker::GetCoreTicker().RemoveTicker(Handle); FVertexClothBakeJob::Get().Shutdown();
		if (FPropertyEditorModule* Editor = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor")) { Editor->UnregisterCustomClassLayout("VertexClothBakeAsset"); }
	}
	FDelegateHandle Handle;
};
IMPLEMENT_MODULE(FVertexClothBakeModule, VertexClothBake)

#undef LOCTEXT_NAMESPACE
