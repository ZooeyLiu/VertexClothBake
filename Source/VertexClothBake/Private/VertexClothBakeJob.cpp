// VertexClothBake - the one background job of this editor session, and the temporary preview actor.
#include "VertexClothBakeJob.h"
#include "VertexClothBakeAsset.h"
#include "VertexClothBakeCloth.h"
#include "VertexClothBakeExport.h"

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "ContentBrowserModule.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "HAL/FileManager.h"
#include "IContentBrowserSingleton.h"
#include "Interfaces/IPluginManager.h"
#include "LevelEditorViewport.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "VertexClothBake"

FVertexClothBakeJob& FVertexClothBakeJob::Get() { static FVertexClothBakeJob Job; return Job; }

/** A finished bake says a lot; the pop-up only shows the first line. */
static FString Short(const FString& Text) { FString Line, Rest; return Text.Split(TEXT("\n"), &Line, &Rest) ? Line + TEXT("\n详细情况见面板里的“状态”和报告。") : Text; }

void FVertexClothBakeJob::Notify(const FString& Text, bool bSuccess)
{
	if (IsRunningCommandlet() || !FSlateApplication::IsInitialized()) { return; }
	FNotificationInfo Info(FText::FromString(bSuccess ? Short(Text) : Text)); Info.ExpireDuration = bSuccess ? 8.f : 14.f; Info.WidthOverride = 460.f;
	if (const TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info)) { Item->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail); }
}

void FVertexClothBakeJob::SetText(const FString& Text)
{
	if (Owner.IsValid()) { Owner->Status = Text; }
	if (Toast.IsValid()) { Toast->SetText(FText::FromString(Text)); }
}

bool FVertexClothBakeJob::Start(UVertexClothBakeAsset& Asset, FString& OutError)
{
	if (IsRunning()) { OutError = TEXT("还有一个烘焙任务在运行，请等它结束或先取消。"); return false; }
	const UVertexClothBakeSettings* Settings = GetDefault<UVertexClothBakeSettings>(); const FString Python = FPaths::ConvertRelativePathToFull(Settings->Python.FilePath);
	if (!FPaths::FileExists(Python)) { OutError = TEXT("找不到 Python：") + Python + TEXT("。请在 编辑器偏好设置 > 插件 > 布料顶点烘焙 里填写。"); return false; }
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("VertexClothBake")); const FString Script = Plugin.IsValid() ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Tools/bake_job.py")) : FString();
	if (!FPaths::FileExists(Script)) { OutError = TEXT("插件里缺少计算脚本 Tools/bake_job.py。"); return false; }
	const FString Dir = FPaths::ConvertRelativePathToFull(Settings->Jobs.Path) / (FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S_")) + FGuid::NewGuid().ToString().Left(6));
	if (!VertexClothBake::WriteJob(Asset, Dir, OutError)) { return false; }
	const FString Args = FString::Printf(TEXT("-X utf8 -u \"%s\" --job \"%s\""), *Script, *Dir);
	Process = FPlatformProcess::CreateProc(*Python, *Args, true, true, true, nullptr, -1, *Dir, nullptr);
	if (!Process.IsValid()) { OutError = TEXT("无法启动计算程序：") + Python; return false; }
	JobDir = Dir; Owner = &Asset; CancelTime = 0.; LastPoll = 0.; Asset.LastJob = Dir; Asset.MarkPackageDirty();
	if (!IsRunningCommandlet() && FSlateApplication::IsInitialized())
	{
		FNotificationInfo Info(LOCTEXT("Start", "布料烘焙：正在启动")); Info.bFireAndForget = false; Info.WidthOverride = 460.f; Info.FadeOutDuration = 1.f; Info.ExpireDuration = 3.f;
		Info.ButtonDetails.Add(FNotificationButtonInfo(LOCTEXT("Cancel", "取消"), FText::GetEmpty(), FSimpleDelegate::CreateLambda([]() { FVertexClothBakeJob::Get().Cancel(); }), SNotificationItem::CS_Pending));
		Toast = FSlateNotificationManager::Get().AddNotification(Info); if (Toast.IsValid()) { Toast->SetCompletionState(SNotificationItem::CS_Pending); }
	}
	SetText(TEXT("布料烘焙：正在启动"));
	return true;
}

void FVertexClothBakeJob::Cancel()
{
	if (!IsRunning() || CancelTime > 0.) { return; }
	FFileHelper::SaveStringToFile(TEXT("{}"), *(JobDir / TEXT("cancel.json"))); CancelTime = FPlatformTime::Seconds(); SetText(TEXT("正在取消……"));
}

void FVertexClothBakeJob::Finish(const FString& Text, bool bSuccess)
{
	SetText(Text);
	if (Toast.IsValid()) { if (bSuccess) { Toast->SetText(FText::FromString(Short(Text))); } Toast->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail); Toast->SetExpireDuration(bSuccess ? 8.f : 14.f); Toast->ExpireAndFadeout(); Toast.Reset(); }
	Owner.Reset();
}

void FVertexClothBakeJob::Tick()
{
	if (HasPreview())
	{
		for (USkeletalMeshComponent* Comp : Players()) { if (Comp != PreviewBody.Get()) { Comp->SetPosition(PreviewBody->GetPosition(), false); } }
		if (IsComparing()) { Distance = CompareCloth->DistanceTo(PreviewGarment.Get()); }
		PlaceLabels();
	}
	const double Now = FPlatformTime::Seconds();
	if (!IsRunning() || Now - LastPoll < .5) { return; }
	LastPoll = Now;
	const bool bAlive = FPlatformProcess::IsProcRunning(Process); TSharedPtr<FJsonObject> Status; const bool bRead = VertexClothBake::LoadJson(JobDir / TEXT("status.json"), Status);
	if (bAlive)
	{
		if (CancelTime > 0. && Now - CancelTime > 10.) { FPlatformProcess::TerminateProc(Process, true); FPlatformProcess::CloseProc(Process); Process.Reset(); Finish(TEXT("已取消，没有生成动画。"), false); }
		else if (CancelTime <= 0. && bRead) { SetText(FString::Printf(TEXT("布料烘焙 %d%%\n%s"), FMath::RoundToInt(100. * Status->GetNumberField(TEXT("progress"))), *Status->GetStringField(TEXT("stage")))); }
		return;
	}
	FPlatformProcess::CloseProc(Process); Process.Reset(); const FString State = bRead ? Status->GetStringField(TEXT("state")) : FString();
	if (State == TEXT("cancelled")) { Finish(TEXT("已取消，没有生成动画。"), false); return; }
	if (State != TEXT("done")) { Finish(TEXT("烘焙失败：") + (State == TEXT("failed") ? Status->GetStringField(TEXT("error")) : TEXT("计算程序意外退出，详细信息见 ") + JobDir / TEXT("log.txt")), false); return; }
	TArray<FVertexClothBakeResult> Results; FString Note, Error;
	if (!VertexClothBake::ReadJob(JobDir, Results, Note, Error)) { Finish(TEXT("计算完成，但写回动画失败：") + Error, false); return; }
	TArray<UObject*> Assets; FString Text = FString::Printf(TEXT("完成：生成了 %d 个动画，还没有保存。\n%s"), Results.Num(), *Note);
	if (Results.Num() && Results[0].Garment && Results[0].Garment != (Owner.IsValid() ? Owner->GarmentMesh : nullptr)) { Assets.Add(Results[0].Garment); }
	for (const FVertexClothBakeResult& R : Results) { Assets.Add(R.Baked); Text += TEXT("\n") + R.Baked->GetPathName(); }
	for (const auto& Row : Status->GetArrayField(TEXT("clips"))) { for (const auto& Remark : Row->AsObject()->GetArrayField(TEXT("remarks"))) { Text += TEXT("\n· ") + Row->AsObject()->GetStringField(TEXT("name")) + TEXT("：") + Remark->AsString(); } }
	if (Owner.IsValid()) { Owner->Results.Insert(Results, 0); Owner->PreviewIndex = 0; Owner->MarkPackageDirty(); }
	if (!IsRunningCommandlet()) { FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").Get().SyncBrowserToAssets(Assets); }
	Finish(Text, true);
}

void FVertexClothBakeJob::TogglePreview(UVertexClothBakeAsset& Asset)
{
	if (PreviewActor.IsValid()) { ClosePreview(); return; }
	bPaused = false; ShowPreview(Asset);
}

void FVertexClothBakeJob::ClosePreview()
{
	if (PreviewActor.IsValid()) { if (UWorld* World = PreviewActor->GetWorld()) { World->DestroyActor(PreviewActor.Get(), false, false); } }
	PreviewActor.Reset(); PreviewBody.Reset(); PreviewGarment.Reset(); PreviewAnim.Reset(); CompareBody.Reset(); CompareCloth.Reset(); Labels.Reset(); Distance = -1.f;
}

TArray<USkeletalMeshComponent*> FVertexClothBakeJob::Players() const
{
	TArray<USkeletalMeshComponent*> Out;
	for (USkeletalMeshComponent* Comp : { PreviewBody.Get(), PreviewGarment.Get(), CompareBody.Get() }) { if (Comp) { Out.Add(Comp); } }
	return Out;
}

void FVertexClothBakeJob::ToggleCompare(UVertexClothBakeAsset& Asset)
{
	if (IsComparing()) { bCompare = false; RemoveCompare(); return; }
	bCompare = true;
	if (!HasPreview()) { bPaused = false; bCompare = ShowPreview(Asset) && IsComparing(); return; }
	bCompare = AddCompare(Asset);
}

void FVertexClothBakeJob::RemoveCompare()
{
	for (const auto& Label : Labels) { if (Label.IsValid()) { Label->DestroyComponent(); } }
	if (CompareCloth.IsValid()) { CompareCloth->DestroyComponent(); }
	if (CompareBody.IsValid()) { CompareBody->DestroyComponent(); }
	Labels.Reset(); CompareCloth.Reset(); CompareBody.Reset(); Distance = -1.f;
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}

void FVertexClothBakeJob::PlaceLabels()
{
	const USkeletalMeshComponent* Bodies[2] = { CompareBody.Get(), PreviewBody.Get() };
	for (int32 I = 0; I < Labels.Num() && I < 2; ++I)
	{
		UTextRenderComponent* Label = Labels[I].Get(); if (!Label || !Bodies[I]) { continue; }
		const FVector Where = (LabelBone.IsNone() ? Bodies[I]->GetComponentLocation() : Bodies[I]->GetBoneLocation(LabelBone)) + FVector(0.f, 0.f, LabelHeight); FRotator Turn = Label->GetComponentRotation();
		if (GCurrentLevelEditingViewportClient) { Turn = FRotator(0.f, (GCurrentLevelEditingViewportClient->GetViewLocation() - Where).Rotation().Yaw, 0.f); }
		Label->SetWorldLocationAndRotation(Where, Turn);
	}
}

bool FVertexClothBakeJob::AddCompare(UVertexClothBakeAsset& Asset)
{
	RemoveCompare(); FString File, Error; const int32 Index = Asset.Results.IndexOfByPredicate([this](const FVertexClothBakeResult& R) { return R.Baked && R.Baked == PreviewAnim.Get(); });
	if (Index == INDEX_NONE) { Notify(TEXT("当前预览的不是这个资产的结果，请先重新打开预览。"), false); return false; }
	const FVertexClothBakeResult& R = Asset.Results[Index]; if (!VertexClothBake::FindCloth(R, Asset.LastJob, File, Error)) { Notify(Error, false); return false; }
	AActor* Actor = PreviewActor.Get(); UPackage* Package = Actor->GetWorld()->GetOutermost(); const bool bDirty = Package->IsDirty(); USkeletalMeshComponent* Main = PreviewBody.Get();
	USkeletalMeshComponent* Body = NewObject<USkeletalMeshComponent>(Actor, NAME_None, RF_Transient); Body->SetSkeletalMesh(Main->SkeletalMesh); Body->SetDisablePostProcessBlueprint(true); Body->SetupAttachment(Main); Body->SetRelativeLocation(FVector(-150.f, 0.f, 0.f));
	Body->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones; Body->RegisterComponent(); Body->SetUpdateAnimationInEditor(true); Body->PlayAnimation(R.Source, true); CompareBody = Body;
	UVertexClothBakeCloth* Cloth = NewObject<UVertexClothBakeCloth>(Actor, NAME_None, RF_Transient); Cloth->SetupAttachment(Body, Body->GetBoneName(0)); Cloth->RegisterComponent(); CompareCloth = Cloth;
	const bool bOk = Cloth->Setup(R.Garment ? R.Garment : Asset.GarmentMesh, File, Body, R.Baked->SequenceLength, Error);
	if (bOk)
	{
		// The labels stay above the head in every pose: they follow the head bone, as high above it as the top of the character is in the rest pose. Without such a bone they stand above the character's origin.
		const FBoxSphereBounds Box = Main->SkeletalMesh->GetBounds(); float Top = Box.Origin.Z + Box.BoxExtent.Z; const FReferenceSkeleton& Skeleton = Main->SkeletalMesh->RefSkeleton; LabelBone = NAME_None;
		if (const FSkeletalMeshModel* Model = Main->SkeletalMesh->GetImportedModel())
		{
			if (Model->LODModels.Num()) { float High = -MAX_FLT; for (const FSkelMeshSection& Section : Model->LODModels[0].Sections) { for (const FSoftSkinVertex& V : Section.SoftVertices) { High = FMath::Max(High, V.Position.Z); } } if (High > -MAX_FLT) { Top = High; } }
		}
		for (int32 B = 0; B < Skeleton.GetNum() && LabelBone.IsNone(); ++B) { if (Skeleton.GetBoneName(B).ToString().Contains(TEXT("Head"))) { LabelBone = Skeleton.GetBoneName(B); Top -= Main->SkeletalMesh->GetComposedRefPoseMatrix(B).GetOrigin().Z; } }
		LabelHeight = FMath::Max(Top, 0.f) + 6.f;
		for (int32 I = 0; I < 2; ++I)
		{
			UTextRenderComponent* Label = NewObject<UTextRenderComponent>(Actor, NAME_None, RF_Transient); Label->SetupAttachment(Main); Label->SetText(FText::FromString(I ? TEXT("Bones") : TEXT("Vertex Cloth")));
			Label->SetWorldSize(14.f); Label->SetHorizontalAlignment(EHTA_Center); Label->SetTextRenderColor(I ? FColor(255, 140, 0) : FColor(0, 90, 255)); Label->RegisterComponent(); Labels.Add(Label);
		}
		PlaceLabels();
	}
	else { RemoveCompare(); Notify(Error, false); }
	Package->SetDirtyFlag(bDirty); SetSpeed(Speed); SetPlaying(!bPaused); return bOk;
}

bool FVertexClothBakeJob::ShowPreview(UVertexClothBakeAsset& Asset)
{
	if (!Asset.Results.IsValidIndex(Asset.PreviewIndex) || !Asset.Results[Asset.PreviewIndex].Baked || !Asset.Results[Asset.PreviewIndex].Source || !Asset.CharacterMesh || !Asset.GarmentMesh) { Notify(TEXT("没有可以预览的结果，请先烘焙，或检查“预览第几个”。"), false); return false; }
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr; if (!World) { return false; }
	const bool bDirty = World->GetOutermost()->IsDirty(); FVector Where = FVector::ZeroVector; FRotator Turn = FRotator::ZeroRotator;
	if (HasPreview()) { Where = PreviewActor->GetActorLocation(); Turn = PreviewActor->GetActorRotation(); }
	else if (GCurrentLevelEditingViewportClient) { const FRotator Look(0.f, GCurrentLevelEditingViewportClient->GetViewRotation().Yaw, 0.f); Where = GCurrentLevelEditingViewportClient->GetViewLocation() + Look.Vector() * 350.f - FVector(0.f, 0.f, 100.f); Turn.Yaw = Look.Yaw + 90.f; }
	ClosePreview();
	FActorSpawnParameters Params; Params.ObjectFlags = RF_Transient; Params.bTemporaryEditorActor = true; Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params); if (!Actor) { return false; }
	Actor->SetActorLabel(TEXT("VertexClothBake_Preview"), false); const FVertexClothBakeResult& R = Asset.Results[Asset.PreviewIndex]; USkeletalMeshComponent* Body = nullptr;
	auto Add = [Actor, &Body](USkeletalMesh* Mesh, UAnimSequence* Anim)
	{
		USkeletalMeshComponent* Comp = NewObject<USkeletalMeshComponent>(Actor, NAME_None, RF_Transient); Comp->SetSkeletalMesh(Mesh); Comp->SetDisablePostProcessBlueprint(true);
		if (Body) { Comp->SetupAttachment(Body); } else { Actor->SetRootComponent(Comp); }
		Comp->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones; Comp->RegisterComponent(); Comp->SetUpdateAnimationInEditor(true); Comp->PlayAnimation(Anim, true); return Comp;
	};
	Body = Add(Asset.CharacterMesh, R.Source); PreviewBody = Body; PreviewGarment = Add(R.Garment ? R.Garment : Asset.GarmentMesh, R.Baked); PreviewActor = Actor; PreviewAnim = R.Baked;
	Actor->SetActorLocationAndRotation(Where, Turn); World->GetOutermost()->SetDirtyFlag(bDirty);
	SetSpeed(Speed); SetPlaying(!bPaused);
	if (bCompare) { AddCompare(Asset); }                                    // a result without points only shows the bones; the next one may have them again
	return true;
}

void FVertexClothBakeJob::SetPlaying(bool bPlay)
{
	if (!HasPreview()) { return; }
	bPaused = !bPlay;
	for (USkeletalMeshComponent* Comp : Players()) { if (bPlay) { Comp->Play(true); } else { Comp->Stop(); } }
	SetFrameTime(bPlay || !PreviewAnim.IsValid() ? PreviewBody->GetPosition() : PreviewAnim->SequenceLength * GetFrame() / FMath::Max(GetLastFrame(), 1));
}

void FVertexClothBakeJob::SetFrameTime(float Time)
{
	for (USkeletalMeshComponent* Comp : Players()) { Comp->SetPosition(Time, false); }
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}

int32 FVertexClothBakeJob::GetLastFrame() const { return PreviewAnim.IsValid() ? FMath::Max(PreviewAnim->GetNumberOfFrames() - 1, 1) : 0; }
int32 FVertexClothBakeJob::GetFrame() const { return HasPreview() && PreviewAnim.IsValid() ? FMath::Clamp(FMath::RoundToInt(PreviewBody->GetPosition() / FMath::Max(PreviewAnim->SequenceLength, KINDA_SMALL_NUMBER) * GetLastFrame()), 0, GetLastFrame()) : 0; }
FString FVertexClothBakeJob::GetPreviewName() const { return HasPreview() && PreviewAnim.IsValid() ? PreviewAnim->GetName() : FString(); }

void FVertexClothBakeJob::SetFrame(int32 Frame)
{
	if (!HasPreview() || !PreviewAnim.IsValid()) { return; }
	const int32 Last = GetLastFrame(); Frame = Frame < 0 ? Last : Frame > Last ? 0 : Frame;
	if (!bPaused) { SetPlaying(false); }
	SetFrameTime(PreviewAnim->SequenceLength * Frame / Last);
}

void FVertexClothBakeJob::SetSpeed(float NewSpeed)
{
	Speed = FMath::Clamp(NewSpeed, .05f, 2.f);
	if (HasPreview()) { for (USkeletalMeshComponent* Comp : Players()) { Comp->SetPlayRate(Speed); } }
}

void FVertexClothBakeJob::Shutdown()
{
	// The calculation keeps running when the editor closes; the result can be loaded later with the button on the asset.
	if (Process.IsValid()) { FPlatformProcess::CloseProc(Process); Process.Reset(); }
	Toast.Reset();
}

#undef LOCTEXT_NAMESPACE
