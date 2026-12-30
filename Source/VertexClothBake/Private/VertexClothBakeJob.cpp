// VertexClothBake - the one background job of this editor session, and the temporary preview actor.
#include "VertexClothBakeJob.h"
#include "VertexClothBakeAsset.h"
#include "VertexClothBakeCloth.h"
#include "VertexClothBakeExport.h"

#include "Animation/AnimSequence.h"
#include "Components/SceneComponent.h"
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
#include "Misc/App.h"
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

bool FVertexClothBakeJob::StartTrial(UVertexClothBakeAsset& Asset, FString& OutError)
{
	VertexClothBake::FTrial Trial; Trial.Clip = Asset.TrialClip; Trial.First = FMath::Max(Asset.TrialStart, 0); Trial.Last = Asset.TrialEnd; Trial.bFast = Asset.TrialQuality == EVertexClothTrial::Fast;
	return Launch(Asset, &Trial, OutError);
}

/** While a trial is calculated the level viewports only draw when something changes, or they take half of the graphics card. Not saved, and gone when the trial ends. */
void FVertexClothBakeJob::HoldViewports(bool bHold)
{
	if (!GEditor || IsRunningCommandlet()) { return; }
	const FText Name = LOCTEXT("TrialHold", "布料试算");
	for (FLevelEditorViewportClient* View : GEditor->GetLevelViewportClients())
	{
		if (!View) { continue; }
		if (bHold && !View->HasRealtimeOverride(Name)) { View->AddRealtimeOverride(false, Name); }
		else if (!bHold && View->HasRealtimeOverride(Name)) { View->RemoveRealtimeOverride(Name); }
	}
}

bool FVertexClothBakeJob::Launch(UVertexClothBakeAsset& Asset, const VertexClothBake::FTrial* Trial, FString& OutError)
{
	if (IsRunning()) { OutError = TEXT("还有一个烘焙或试算在运行，请等它结束或先取消。"); return false; }
	const UVertexClothBakeSettings* Settings = GetDefault<UVertexClothBakeSettings>(); const FString Python = FPaths::ConvertRelativePathToFull(Settings->Python.FilePath);
	if (!FPaths::FileExists(Python)) { OutError = TEXT("找不到 Python：") + Python + TEXT("。请在 编辑器偏好设置 > 插件 > 布料顶点烘焙 里填写。"); return false; }
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("VertexClothBake")); const FString Script = Plugin.IsValid() ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Tools") / (Trial ? TEXT("trial_job.py") : TEXT("bake_job.py"))) : FString();
	if (!FPaths::FileExists(Script)) { OutError = TEXT("插件里缺少计算脚本：") + Script; return false; }
	const FString Dir = FPaths::ConvertRelativePathToFull(Settings->Jobs.Path) / (FString(Trial ? TEXT("Trials/") : TEXT("")) + FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S_")) + FGuid::NewGuid().ToString().Left(6));
	if (!VertexClothBake::WriteJob(Asset, Dir, OutError, Trial)) { return false; }
	const FString Args = FString::Printf(TEXT("-X utf8 -u \"%s\" --job \"%s\""), *Script, *Dir);
	Process = FPlatformProcess::CreateProc(*Python, *Args, true, true, true, nullptr, -1, *Dir, nullptr);
	if (!Process.IsValid()) { OutError = TEXT("无法启动计算程序：") + Python; return false; }
	JobDir = Dir; Owner = &Asset; CancelTime = 0.; LastPoll = 0.; bTrialRuns = Trial != nullptr;
	if (bTrialRuns) { HoldViewports(true); } else { Asset.LastJob = Dir; Asset.MarkPackageDirty(); }
	if (!IsRunningCommandlet() && FSlateApplication::IsInitialized())
	{
		FNotificationInfo Info(bTrialRuns ? LOCTEXT("StartTrial", "布料试算：正在启动") : LOCTEXT("Start", "布料烘焙：正在启动")); Info.bFireAndForget = false; Info.WidthOverride = 460.f; Info.FadeOutDuration = 1.f; Info.ExpireDuration = 3.f;
		Info.ButtonDetails.Add(FNotificationButtonInfo(LOCTEXT("Cancel", "取消"), FText::GetEmpty(), FSimpleDelegate::CreateLambda([]() { FVertexClothBakeJob::Get().Cancel(); }), SNotificationItem::CS_Pending));
		Toast = FSlateNotificationManager::Get().AddNotification(Info); if (Toast.IsValid()) { Toast->SetCompletionState(SNotificationItem::CS_Pending); }
	}
	SetText(bTrialRuns ? TEXT("布料试算：正在启动。算完之前视口暂停刷新。") : TEXT("布料烘焙：正在启动"));
	return true;
}

void FVertexClothBakeJob::Cancel()
{
	if (!IsRunning() || CancelTime > 0.) { return; }
	FFileHelper::SaveStringToFile(TEXT("{}"), *(JobDir / TEXT("cancel.json"))); CancelTime = FPlatformTime::Seconds(); SetText(TEXT("正在取消……"));
}

void FVertexClothBakeJob::Finish(const FString& Text, bool bSuccess)
{
	if (bTrialRuns) { HoldViewports(false); bTrialRuns = false; }
	SetText(Text);
	if (Toast.IsValid()) { if (bSuccess) { Toast->SetText(FText::FromString(Short(Text))); } Toast->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail); Toast->SetExpireDuration(bSuccess ? 8.f : 14.f); Toast->ExpireAndFadeout(); Toast.Reset(); }
	Owner.Reset();
}

void FVertexClothBakeJob::Tick()
{
	if (HasPreview())
	{
		for (USkeletalMeshComponent* Comp : Players()) { if (Comp != PreviewBody.Get()) { Comp->SetPosition(PreviewBody->GetPosition(), false); } }
		if (IsTrial() && !bPaused && (PreviewBody->GetPosition() + FApp::GetDeltaTime() * Speed > TimeOf(TrialLast) || PreviewBody->GetPosition() < TimeOf(TrialFirst) - KINDA_SMALL_NUMBER)) { SetFrameTime(TimeOf(TrialFirst)); }      // only these frames, over and over
		if (IsComparing()) { Distance = IsTrial() ? CompareCloth->DistanceTo(*TrialCloth) : CompareCloth->DistanceTo(PreviewGarment.Get()); }
		PlaceLabels(); HoldMiddle();
	}
	const double Now = FPlatformTime::Seconds();
	if (!IsRunning() || Now - LastPoll < .5) { return; }
	LastPoll = Now;
	const bool bAlive = FPlatformProcess::IsProcRunning(Process); TSharedPtr<FJsonObject> Status; const bool bRead = VertexClothBake::LoadJson(JobDir / TEXT("status.json"), Status);
	if (bAlive)
	{
		if (CancelTime > 0. && Now - CancelTime > 10.) { FPlatformProcess::TerminateProc(Process, true); FPlatformProcess::CloseProc(Process); Process.Reset(); Finish(TEXT("已取消，没有生成动画。"), false); }
		else if (CancelTime <= 0. && bRead) { SetText(FString::Printf(TEXT("%s %d%%\n%s"), bTrialRuns ? TEXT("布料试算") : TEXT("布料烘焙"), FMath::RoundToInt(100. * Status->GetNumberField(TEXT("progress"))), *Status->GetStringField(TEXT("stage")))); }
		return;
	}
	FPlatformProcess::CloseProc(Process); Process.Reset(); const FString State = bRead ? Status->GetStringField(TEXT("state")) : FString();
	if (State == TEXT("cancelled")) { Finish(TEXT("已取消，没有生成动画。"), false); return; }
	if (State != TEXT("done")) { Finish((bTrialRuns ? TEXT("试算失败：") : TEXT("烘焙失败：")) + (State == TEXT("failed") ? Status->GetStringField(TEXT("error")) : TEXT("计算程序意外退出，详细信息见 ") + JobDir / TEXT("log.txt")), false); return; }
	if (bTrialRuns)
	{
		FString Problem; UVertexClothBakeAsset* Asset = Owner.Get(); if (!Asset) { Finish(TEXT("试算完成，但对应的资产已经关闭。"), false); return; }
		HoldViewports(false); Asset->OlderTrial = Asset->LastTrial; Asset->LastTrial = JobDir; double Seconds = 0.; Status->TryGetNumberField(TEXT("seconds"), Seconds);
		if (!ShowTrial(*Asset, Problem)) { Finish(TEXT("试算完成，但显示不出来：") + Problem, false); return; }
		Finish(FString::Printf(TEXT("试算完成，用了 %.0f 秒。\n%s"), Seconds, *TrialText), true); return;
	}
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
	PreviewActor.Reset(); PreviewBody.Reset(); PreviewGarment.Reset(); PreviewAnim.Reset(); CompareBody.Reset(); CompareCloth.Reset(); Labels.Reset(); Distance = -1.f; TrialCloth.Reset(); TrialText.Reset();
}

TArray<USkeletalMeshComponent*> FVertexClothBakeJob::Players() const
{
	TArray<USkeletalMeshComponent*> Out;
	for (USkeletalMeshComponent* Comp : { PreviewBody.Get(), PreviewGarment.Get(), CompareBody.Get() }) { if (Comp) { Out.Add(Comp); } }
	return Out;
}

void FVertexClothBakeJob::ToggleCompare(UVertexClothBakeAsset& Asset)
{
	if (IsTrial()) { bCompare = true; ShowPreview(Asset); return; }                 // from a trial to the finished result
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
	Labels.Reset(); CompareCloth.Reset(); CompareBody.Reset(); Distance = -1.f; Arrange();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}

/** The level viewport in use; before any was clicked, the first one with a perspective camera. */
FLevelEditorViewportClient* FVertexClothBakeJob::ViewClient()
{
	if (GCurrentLevelEditingViewportClient || !GEditor) { return GCurrentLevelEditingViewportClient; }
	for (FLevelEditorViewportClient* View : GEditor->GetLevelViewportClients()) { if (View && View->IsPerspective() && View->Viewport) { return View; } }
	return nullptr;
}

void FVertexClothBakeJob::PlaceLabels()
{
	const USkeletalMeshComponent* Bodies[2] = { CompareBody.Get(), PreviewBody.Get() };
	for (int32 I = 0; I < Labels.Num() && I < 2; ++I)
	{
		UTextRenderComponent* Label = Labels[I].Get(); if (!Label || !Bodies[I]) { continue; }
		const FVector Where = (LabelBone.IsNone() ? Bodies[I]->GetComponentLocation() : Bodies[I]->GetBoneLocation(LabelBone)) + FVector(0.f, 0.f, LabelHeight); FRotator Turn = Label->GetComponentRotation();
		if (ViewClient()) { Turn = FRotator(0.f, (ViewClient()->GetViewLocation() - Where).Rotation().Yaw, 0.f); }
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
	if (bOk) { Arrange(); AddLabels(TEXT("Vertex Cloth"), TEXT("Bones")); }
	else { RemoveCompare(); Notify(Error, false); }
	Package->SetDirtyFlag(bDirty); SetSpeed(Speed); SetPlaying(!bPaused); return bOk;
}

void FVertexClothBakeJob::AddLabels(const FString& Left, const FString& Right)
{
	AActor* Actor = PreviewActor.Get(); USkeletalMeshComponent* Main = PreviewBody.Get();
	{
		// The labels stay above the head in every pose: they follow the head bone, as high above it as the top of the character is in the rest pose. Without such a bone they stand above the character's origin.
		float Top = TopOf(Main->SkeletalMesh); const FReferenceSkeleton& Skeleton = Main->SkeletalMesh->RefSkeleton; LabelBone = NAME_None;
		for (int32 B = 0; B < Skeleton.GetNum() && LabelBone.IsNone(); ++B) { if (Skeleton.GetBoneName(B).ToString().Contains(TEXT("Head"))) { LabelBone = Skeleton.GetBoneName(B); Top -= Main->SkeletalMesh->GetComposedRefPoseMatrix(B).GetOrigin().Z; } }
		LabelHeight = FMath::Max(Top, 0.f) + 6.f;
		for (int32 I = 0; I < 2; ++I)
		{
			if (I == 0 && !CompareBody.IsValid()) { Labels.Add(nullptr); continue; }
			UTextRenderComponent* Label = NewObject<UTextRenderComponent>(Actor, NAME_None, RF_Transient); Label->SetupAttachment(Main); Label->SetText(FText::FromString(I ? Right : Left));
			Label->SetWorldSize(14.f); Label->SetHorizontalAlignment(EHTA_Center); Label->SetTextRenderColor(I ? FColor(255, 140, 0) : FColor(0, 90, 255)); Label->RegisterComponent(); Labels.Add(Label);
		}
		PlaceLabels();
	}
}

/** Height of the mesh in its rest pose. */
float FVertexClothBakeJob::TopOf(const USkeletalMesh* Mesh)
{
	float High = -MAX_FLT; const FSkeletalMeshModel* Model = Mesh->GetImportedModel();
	if (Model && Model->LODModels.Num()) { for (const FSkelMeshSection& Section : Model->LODModels[0].Sections) { for (const FSoftSkinVertex& V : Section.SoftVertices) { High = FMath::Max(High, V.Position.Z); } } }
	const FBoxSphereBounds Box = Mesh->GetBounds(); return High > -MAX_FLT ? High : Box.Origin.Z + Box.BoxExtent.Z;
}

/** Where the action puts the body at this time: the first bone in the hierarchy that moves skin, usually the pelvis. */
static FVector BodyAt(USkeletalMeshComponent* Body, float Time)
{
	int32 First = MAX_int32; const FSkeletalMeshModel* Model = Body->SkeletalMesh->GetImportedModel();
	if (Model && Model->LODModels.Num()) { for (const FSkelMeshSection& Section : Model->LODModels[0].Sections) { for (const FBoneIndexType Bone : Section.BoneMap) { First = FMath::Min(First, int32(Bone)); } } }
	Body->SetPosition(Time, false); Body->TickAnimation(0.f, false); Body->RefreshBoneTransforms(nullptr);
	const TArray<FTransform>& Bones = Body->GetComponentSpaceTransforms(); return Bones.IsValidIndex(First) ? Bones[First].GetLocation() : FVector::ZeroVector;
}

/** The actor stands on the ground in the middle of what is shown, so that it is turned, and looked at, around that middle; an action that starts somewhere else is moved there. */
void FVertexClothBakeJob::Arrange()
{
	if (PreviewBody.IsValid()) { PreviewBody->SetRelativeLocation(FVector((CompareBody.IsValid() ? 75.f : 0.f) - BodyStart.X, -BodyStart.Y, 0.f)); }
}

void FVertexClothBakeJob::LookAtStage(const FTransform& Place, float Side, float Half, float Top)
{
	FLevelEditorViewportClient* View = ViewClient(); if (!View || !View->IsPerspective() || View->IsAnyActorLocked()) { return; }
	const FIntPoint Size = View->Viewport ? View->Viewport->GetSizeXY() : FIntPoint::ZeroValue; const float Aspect = Size.X > 0 && Size.Y > 0 ? float(Size.X) / Size.Y : 16.f / 9.f;
	const FVector Middle = Place.TransformPosition(FVector(Side, 0.f, Top * .5f)); const FRotator Turn(0.f, Place.Rotator().Yaw - 90.f, 0.f);
	const float Away = FMath::Max(Half, (Top * .5f + 40.f) * Aspect) / FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(View->ViewFOV, 10.f, 150.f) * .5f)) + 50.f;       // 50: half as deep as a character with a wide skirt
	View->ToggleOrbitCamera(false); View->SetViewRotation(Turn); View->SetViewLocation(Middle - Turn.Vector() * Away); View->SetLookAtLocation(Middle); View->Invalidate();
}

/** After flying around, the editor turns the view around a point somewhere in front of the camera. While a preview is open that point is kept on the line of sight where it passes the characters; the picture itself does not change. */
void FVertexClothBakeJob::HoldMiddle()
{
	FLevelEditorViewportClient* View = ViewClient(); if (!View || !View->IsPerspective() || View->IsTracking() || View->IsAltPressed() || View->IsAnyActorLocked()) { return; }
	const FVector Middle = PreviewActor->GetActorLocation() + FVector(0.f, 0.f, StageTop * .5f), To = Middle - View->GetViewLocation(), Sight = View->GetViewRotation().Vector(); const float Deep = To | Sight;
	if (Deep > 30.f && (To - Sight * Deep).Size() < 250.f) { View->SetLookAtLocation(View->GetViewLocation() + Sight * Deep); }
}

FTransform FVertexClothBakeJob::Beside() const { return FTransform(FVector(225.f, 0.f, 0.f)) * (HasPreview() ? PreviewActor->GetActorTransform() : Stage()); }

/** A temporary actor that only has its place yet: where the open preview stands, or the fixed one. */
AActor* FVertexClothBakeJob::OpenActor(bool& bOutNew)
{
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr; if (!World) { return nullptr; }
	bOutNew = !HasPreview(); const FTransform Place = bOutNew ? Stage() : PreviewActor->GetActorTransform(); ClosePreview();
	FActorSpawnParameters Params; Params.ObjectFlags = RF_Transient; Params.bTemporaryEditorActor = true; Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params); if (!Actor) { return nullptr; }
	USceneComponent* Middle = NewObject<USceneComponent>(Actor, NAME_None, RF_Transient); Actor->SetRootComponent(Middle); Middle->RegisterComponent(); Middle->SetWorldTransform(Place); return Actor;
}

void FVertexClothBakeJob::ToggleTrial(UVertexClothBakeAsset& Asset)
{
	if (IsTrial()) { ClosePreview(); return; }
	FString Error; bPaused = false; if (!ShowTrial(Asset, Error)) { Notify(Error, false); }
}

bool FVertexClothBakeJob::ShowTrial(UVertexClothBakeAsset& Asset, FString& OutError)
{
	struct FShow { FString Dir, Anim; int32 First = 0, Keys = 0, All = 0; };
	auto Read = [](const FString& Dir, FShow& Out)
	{
		TSharedPtr<FJsonObject> Request; if (Dir.IsEmpty() || !FPaths::FileExists(Dir / TEXT("cloth_00.bin")) || !VertexClothBake::LoadJson(Dir / TEXT("request.json"), Request)) { return false; }
		const TSharedPtr<FJsonObject> Clip = Request->GetArrayField(TEXT("clips"))[0]->AsObject(); Out.Dir = Dir; Out.Anim = Clip->GetStringField(TEXT("asset")); Out.First = int32(Clip->GetNumberField(TEXT("first"))); Out.Keys = int32(Clip->GetNumberField(TEXT("keys"))); Out.All = int32(Clip->GetNumberField(TEXT("all_keys"))); return true;
	};
	FShow Now, Old; if (!Read(Asset.LastTrial, Now)) { OutError = TEXT("还没有试算过，请先点“试算”。"); return false; }
	if (!Asset.CharacterMesh || !Asset.GarmentMesh) { OutError = TEXT("请先选择角色网格体和衣服网格体。"); return false; }
	UAnimSequence* Anim = LoadObject<UAnimSequence>(nullptr, *Now.Anim); if (!Anim) { OutError = TEXT("找不到试算用的动画：") + Now.Anim; return false; }
	const bool bOld = Read(Asset.OlderTrial, Old), bSame = bOld && Old.Anim == Now.Anim && Old.First == Now.First && Old.Keys == Now.Keys; const bool bKeep = IsTrial() && PreviewAnim.Get() == Anim; const int32 Frame = GetFrame();

	UPackage* Package = GEditor ? GEditor->GetEditorWorldContext().World()->GetOutermost() : nullptr; const bool bDirty = Package && Package->IsDirty(); bool bNew = false; AActor* Actor = OpenActor(bNew); if (!Actor) { OutError = TEXT("当前没有打开的关卡。"); return false; }
	Actor->SetActorLabel(TEXT("VertexClothBake_Trial"), false);
	const float Step = Anim->SequenceLength / FMath::Max(1, Now.All - 1); USkeletalMeshComponent* Main = nullptr;
	auto Add = [&](const FShow& Show, USkeletalMeshComponent*& Body) -> UVertexClothBakeCloth*
	{
		USkeletalMeshComponent* const Right = Main; Body = NewObject<USkeletalMeshComponent>(Actor, NAME_None, RF_Transient); Body->SetSkeletalMesh(Asset.CharacterMesh); Body->SetDisablePostProcessBlueprint(true);      // Body can be Main itself
		if (Right) { Body->SetupAttachment(Right); Body->SetRelativeLocation(FVector(-150.f, 0.f, 0.f)); } else { Body->SetupAttachment(Actor->GetRootComponent()); }
		Body->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones; Body->RegisterComponent(); Body->SetUpdateAnimationInEditor(true); Body->PlayAnimation(Anim, true);
		UVertexClothBakeCloth* Cloth = NewObject<UVertexClothBakeCloth>(Actor, NAME_None, RF_Transient); Cloth->SetupAttachment(Body, Body->GetBoneName(0)); Cloth->RegisterComponent();
		return Cloth->Setup(Asset.GarmentMesh, Show.Dir / TEXT("cloth_00.bin"), Body, Step * (Show.Keys - 1), OutError, Step * Show.First) ? Cloth : nullptr;
	};
	PreviewActor = Actor; PreviewAnim = Anim; TrialFirst = Now.First; TrialLast = Now.First + Now.Keys - 1; UVertexClothBakeCloth* Cloth = Add(Now, Main);
	if (!Cloth) { ClosePreview(); if (Package) { Package->SetDirtyFlag(bDirty); } return false; }
	PreviewBody = Main; TrialCloth = Cloth; FString Label;
	if (bSame) { USkeletalMeshComponent* Left = nullptr; FString Problem; UVertexClothBakeCloth* Before = Add(Old, Left); CompareBody = Left; if (Before) { CompareCloth = Before; } else { Left->DestroyComponent(); CompareBody.Reset(); } }
	if (bOld) { VertexClothBake::CompareTrials(Old.Dir, Now.Dir, Label, TrialText); }
	TrialText = !bOld ? FString(TEXT("这是第一次试算；改了参数再算一次，就会和这次并排。")) : bSame ? TEXT("和上次比：") + TrialText : TEXT("动画或帧范围和上次不同，所以只显示这一次。") + TrialText;
	StageTop = TopOf(Asset.CharacterMesh); BodyStart = BodyAt(Main, TimeOf(TrialFirst)); Arrange(); if (bNew) { LookAtStage(Actor->GetActorTransform(), 0.f, 150.f, StageTop); }
	AddLabels(TEXT("Before"), CompareCloth.IsValid() ? TEXT("Now\n") + Label : FString(TEXT("Now"))); OutError.Reset();
	SetSpeed(Speed); SetPlaying(!bPaused); SetFrameTime(TimeOf(bKeep ? FMath::Clamp(Frame, TrialFirst, TrialLast) : TrialFirst)); if (Package) { Package->SetDirtyFlag(bDirty); }
	return true;
}

bool FVertexClothBakeJob::ShowPreview(UVertexClothBakeAsset& Asset)
{
	if (!Asset.Results.IsValidIndex(Asset.PreviewIndex) || !Asset.Results[Asset.PreviewIndex].Baked || !Asset.Results[Asset.PreviewIndex].Source || !Asset.CharacterMesh || !Asset.GarmentMesh) { Notify(TEXT("没有可以预览的结果，请先烘焙，或检查“预览第几个”。"), false); return false; }
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr; if (!World) { return false; }
	const bool bDirty = World->GetOutermost()->IsDirty(); bool bNew = false; AActor* Actor = OpenActor(bNew); if (!Actor) { return false; }
	Actor->SetActorLabel(TEXT("VertexClothBake_Preview"), false); const FVertexClothBakeResult& R = Asset.Results[Asset.PreviewIndex]; USkeletalMeshComponent* Body = nullptr;
	auto Add = [Actor, &Body](USkeletalMesh* Mesh, UAnimSequence* Anim)
	{
		USkeletalMeshComponent* Comp = NewObject<USkeletalMeshComponent>(Actor, NAME_None, RF_Transient); Comp->SetSkeletalMesh(Mesh); Comp->SetDisablePostProcessBlueprint(true);
		Comp->SetupAttachment(Body ? Body : Actor->GetRootComponent());
		Comp->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones; Comp->RegisterComponent(); Comp->SetUpdateAnimationInEditor(true); Comp->PlayAnimation(Anim, true); return Comp;
	};
	Body = Add(Asset.CharacterMesh, R.Source); PreviewBody = Body; PreviewGarment = Add(R.Garment ? R.Garment : Asset.GarmentMesh, R.Baked); PreviewActor = Actor; PreviewAnim = R.Baked;
	StageTop = TopOf(Asset.CharacterMesh); BodyStart = BodyAt(Body, 0.f); Arrange(); if (bNew) { LookAtStage(Actor->GetActorTransform(), 0.f, 150.f, StageTop); }
	World->GetOutermost()->SetDirtyFlag(bDirty);
	SetSpeed(Speed); SetPlaying(!bPaused);
	if (bCompare) { AddCompare(Asset); }                                    // a result without points only shows the bones; the next one may have them again
	return true;
}

void FVertexClothBakeJob::SetPlaying(bool bPlay)
{
	if (!HasPreview()) { return; }
	bPaused = !bPlay;
	for (USkeletalMeshComponent* Comp : Players()) { if (bPlay) { Comp->Play(true); } else { Comp->Stop(); } }
	SetFrameTime(bPlay || !PreviewAnim.IsValid() ? PreviewBody->GetPosition() : TimeOf(GetFrame()));
}

void FVertexClothBakeJob::SetFrameTime(float Time)
{
	for (USkeletalMeshComponent* Comp : Players()) { Comp->SetPosition(Time, false); }
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}

int32 FVertexClothBakeJob::AllFrames() const { return PreviewAnim.IsValid() ? FMath::Max(PreviewAnim->GetNumberOfFrames() - 1, 1) : 0; }
int32 FVertexClothBakeJob::GetFrame() const { return HasPreview() && PreviewAnim.IsValid() ? FMath::Clamp(FMath::RoundToInt(PreviewBody->GetPosition() / FMath::Max(PreviewAnim->SequenceLength, KINDA_SMALL_NUMBER) * AllFrames()), GetFirstFrame(), GetLastFrame()) : 0; }
float FVertexClothBakeJob::TimeOf(int32 Frame) const { return PreviewAnim.IsValid() ? PreviewAnim->SequenceLength * Frame / FMath::Max(AllFrames(), 1) : 0.f; }
FString FVertexClothBakeJob::GetPreviewName() const { return HasPreview() && PreviewAnim.IsValid() ? PreviewAnim->GetName() : FString(); }

void FVertexClothBakeJob::SetFrame(int32 Frame)
{
	if (!HasPreview() || !PreviewAnim.IsValid()) { return; }
	const int32 First = GetFirstFrame(), Last = GetLastFrame(); Frame = Frame < First ? Last : Frame > Last ? First : Frame;
	if (!bPaused) { SetPlaying(false); }
	SetFrameTime(TimeOf(Frame));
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
