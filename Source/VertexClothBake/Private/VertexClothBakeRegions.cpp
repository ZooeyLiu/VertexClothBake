// VertexClothBake - bone chains of a garment, the areas made of them, and the coloured view of the areas.
#include "VertexClothBakeRegions.h"
#include "VertexClothBakeAsset.h"
#include "VertexClothBakeJob.h"

#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "LevelEditorViewport.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"

bool VertexClothBake::FindChains(const UVertexClothBakeAsset& Asset, TArray<FChain>& Out, TArray<int32>& OutOwner, FString& OutError)
{
	Out.Reset(); OutOwner.Reset();
	if (!Asset.CharacterMesh || !Asset.GarmentMesh) { OutError = TEXT("请先选择角色网格体和衣服网格体。"); return false; }
	const FSkeletalMeshModel* Model = Asset.GarmentMesh->GetImportedModel(); if (!Model || !Model->LODModels.Num()) { OutError = TEXT("衣服没有可读取的 LOD0 网格数据。"); return false; }
	const FReferenceSkeleton& Ref = Asset.GarmentMesh->RefSkeleton; const FReferenceSkeleton& Body = Asset.CharacterMesh->RefSkeleton; const int32 Num = Ref.GetNum();
	TSet<FName> Known; for (int32 I = 0; I < Body.GetNum(); ++I) { Known.Add(Body.GetBoneName(I)); }
	TArray<int32> Root; Root.Init(INDEX_NONE, Num);
	for (int32 I = 0; I < Num; ++I)
	{
		const FName Name = Ref.GetBoneName(I); const int32 Parent = Ref.GetParentIndex(I);
		if ((!Known.Contains(Name) || Asset.FreeBones.Contains(Name)) && !Asset.FixedBones.Contains(Name)) { Root[I] = Parent != INDEX_NONE && Root[Parent] != INDEX_NONE ? Root[Parent] : I; }
	}

	// Vertices in the order of the export: position, share of the garment's own bones, strongest chain.
	const FSkeletalMeshLODModel& LOD = Model->LODModels[0]; TArray<float> Own; TArray<bool> Used; Used.Init(false, Num); TMap<int32, int32> Strong; TMap<FIntVector, int32> At; TArray<int32> Same, Remap; Remap.Init(INDEX_NONE, LOD.NumVertices);
	for (const FSkelMeshSection& S : LOD.Sections)
	{
		if (S.bDisabled) { continue; }
		for (int32 I = 0; I < S.SoftVertices.Num(); ++I)
		{
			const FSoftSkinVertex& V = S.SoftVertices[I]; TMap<int32, float> Share; float Sum = 0.f, All = 0.f;
			for (int32 K = 0; K < MAX_TOTAL_INFLUENCES; ++K)
			{
				const float W = V.InfluenceWeights[K] / 255.f; if (W <= 0.f || !S.BoneMap.IsValidIndex(V.InfluenceBones[K])) { continue; }
				const int32 Bone = S.BoneMap[V.InfluenceBones[K]]; Used[Bone] = true; All += W; if (Root[Bone] != INDEX_NONE) { Share.FindOrAdd(Root[Bone]) += W; Sum += W; }
			}
			int32 Best = INDEX_NONE; float Most = 0.f; for (const auto& P : Share) { if (P.Value > Most) { Most = P.Value; Best = P.Key; } }
			const int32 Index = Own.Add(All > 0.f ? Sum / All : 0.f); OutOwner.Add(Best); if (Most > .5f * All) { ++Strong.FindOrAdd(Best); }
			Remap[S.BaseVertexIndex + I] = Index; Same.Add(At.FindOrAdd(FIntVector(FMath::RoundToInt(V.Position.X * 100.f), FMath::RoundToInt(V.Position.Y * 100.f), FMath::RoundToInt(V.Position.Z * 100.f)), Index));
		}
	}

	// Connected pieces of cloth. A piece in which every point hangs on garment bones is held by nothing: a ribbon.
	TArray<int32> Group = Same; auto Find = [&Group](int32 I) { while (Group[I] != I) { Group[I] = Group[Group[I]]; I = Group[I]; } return I; };
	for (const FSkelMeshSection& S : LOD.Sections)
	{
		if (S.bDisabled) { continue; }
		for (uint32 I = 0; I < S.NumTriangles * 3; I += 3)
		{
			int32 T[3]; bool bValid = true; for (int32 K = 0; K < 3; ++K) { const uint32 V = LOD.IndexBuffer[S.BaseIndex + I + K]; T[K] = Remap.IsValidIndex(V) ? Remap[V] : INDEX_NONE; bValid &= T[K] != INDEX_NONE; }
			if (bValid) { Group[Find(T[0])] = Find(T[1]); Group[Find(T[2])] = Find(T[1]); }
		}
	}
	TSet<int32> Held; for (int32 I = 0; I < Own.Num(); ++I) { if (Own[I] < Asset.FixedBelowPercent / 100.f) { Held.Add(Find(I)); } }
	TMap<int32, int32> Loose, Total; for (int32 I = 0; I < Own.Num(); ++I) { if (OutOwner[I] != INDEX_NONE) { ++Total.FindOrAdd(OutOwner[I]); if (!Held.Contains(Find(I))) { ++Loose.FindOrAdd(OutOwner[I]); } } }

	TMap<int32, int32> Row; TArray<bool> Carries = Used; for (int32 I = Num - 1; I >= 0; --I) { const int32 Parent = Ref.GetParentIndex(I); if (Carries[I] && Parent != INDEX_NONE) { Carries[Parent] = true; } }
	for (int32 I = 0; I < Num; ++I)
	{
		if (Root[I] == INDEX_NONE || !Carries[I]) { continue; }
		if (Root[I] == I) { FChain C; C.Name = Ref.GetBoneName(I); C.Hang = Ref.GetParentIndex(I) != INDEX_NONE ? Ref.GetBoneName(Ref.GetParentIndex(I)) : NAME_None; C.Vertices = Strong.FindRef(I); C.bSeparate = Loose.FindRef(I) * 2 > Total.FindRef(I); Row.Add(I, Out.Add(C)); }
		if (const int32* R = Row.Find(Root[I])) { ++Out[*R].Bones; }
	}
	for (int32& O : OutOwner) { const int32* R = Row.Find(O); O = R ? *R : INDEX_NONE; }
	if (!Out.Num()) { OutError = TEXT("这件衣服没有自己的骨骼链。"); return false; }
	return true;
}

FString VertexClothBake::AutoName(const FChain& Chain)
{
	if (Chain.bSeparate) { return TEXT("飘带"); }
	const FString Hang = Chain.Hang.ToString(); auto Has = [&Hang](std::initializer_list<const TCHAR*> Words) { for (const TCHAR* W : Words) { if (Hang.Contains(W)) { return true; } } return false; };
	if (Has({ TEXT("arm"), TEXT("hand"), TEXT("clavicle") })) { return TEXT("袖子"); }
	if (Has({ TEXT("pelvis"), TEXT("thigh"), TEXT("calf"), TEXT("foot") })) { return TEXT("裙子"); }
	return TEXT("上身");
}

FVertexClothBakeRegionView& FVertexClothBakeRegionView::Get() { static FVertexClothBakeRegionView View; return View; }

void FVertexClothBakeRegionView::Close()
{
	if (Actor.IsValid()) { if (UWorld* World = Actor->GetWorld()) { const bool bDirty = World->GetOutermost()->IsDirty(); World->DestroyActor(Actor.Get(), false, false); World->GetOutermost()->SetDirtyFlag(bDirty); } }
	Actor.Reset(); Owner.Reset(); Marked = NAME_None;
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}

void FVertexClothBakeRegionView::Toggle(const UVertexClothBakeAsset& Asset)
{
	const bool bOther = !IsOpen(&Asset); Close();
	if (bOther) { Build(Asset); }
}

void FVertexClothBakeRegionView::Mark(const UVertexClothBakeAsset& Asset, FName Chain)
{
	const FName Next = IsOpen(&Asset) && Marked == Chain ? NAME_None : Chain;
	if (!IsOpen(&Asset)) { Close(); }
	Marked = Next; Build(Asset);
}

void FVertexClothBakeRegionView::Refresh() { if (Actor.IsValid() && Owner.IsValid()) { Build(*Owner); } }

bool FVertexClothBakeRegionView::Build(const UVertexClothBakeAsset& Asset)
{
	TArray<VertexClothBake::FChain> Chains; TArray<int32> Chain; FString Error; const FName Keep = Marked;
	if (!VertexClothBake::FindChains(Asset, Chains, Chain, Error)) { Close(); FVertexClothBakeJob::Notify(Error, false); return false; }
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr; if (!World) { return false; }
	const bool bDirty = World->GetOutermost()->IsDirty(); FVector Where = FVector::ZeroVector; FRotator Turn = FRotator::ZeroRotator;
	if (IsOpen(&Asset)) { Where = Actor->GetActorLocation(); Turn = Actor->GetActorRotation(); }
	else if (GCurrentLevelEditingViewportClient)
	{
		const FRotator Look(0.f, GCurrentLevelEditingViewportClient->GetViewRotation().Yaw, 0.f); Turn.Yaw = Look.Yaw + 90.f;
		Where = GCurrentLevelEditingViewportClient->GetViewLocation() + Look.Vector() * 350.f - FVector(0.f, 0.f, 100.f); if (FVertexClothBakeJob::Get().HasPreview()) { Where += FRotationMatrix(Look).GetUnitAxis(EAxis::Y) * 150.f; }
	}
	Close(); Marked = Keep;
	FActorSpawnParameters Params; Params.ObjectFlags = RF_Transient; Params.bTemporaryEditorActor = true; Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* New = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params); if (!New) { return false; }
	New->SetActorLabel(TEXT("VertexClothBake_Regions"), false);
	USkeletalMeshComponent* Body = NewObject<USkeletalMeshComponent>(New, NAME_None, RF_Transient); Body->SetSkeletalMesh(Asset.CharacterMesh); Body->SetDisablePostProcessBlueprint(true); New->SetRootComponent(Body); Body->RegisterComponent();
	UProceduralMeshComponent* Cloth = NewObject<UProceduralMeshComponent>(New, NAME_None, RF_Transient); Cloth->SetupAttachment(Body); Cloth->RegisterComponent();

	// One flat colour per area: 0 follows the body, 1 has no area, 2.. the areas, last the marked chain.
	struct FPart { TArray<FVector> P, N; TArray<int32> T; }; const int32 Last = Asset.Regions.Num() + 2; TArray<FPart> Parts; Parts.SetNum(Last + 1); const FSkeletalMeshLODModel& LOD = Asset.GarmentMesh->GetImportedModel()->LODModels[0]; int32 First = 0;
	TArray<int32> Part; for (const VertexClothBake::FChain& C : Chains) { Part.Add(!Marked.IsNone() && C.Name == Marked ? Last : Asset.GetChainRegion(C.Name) + 2); }
	for (const FSkelMeshSection& S : LOD.Sections)
	{
		if (S.bDisabled) { continue; }
		for (uint32 I = 0; I < S.NumTriangles * 3; I += 3)
		{
			int32 V[3]; bool bValid = true; for (int32 K = 0; K < 3; ++K) { V[K] = int32(LOD.IndexBuffer[S.BaseIndex + I + K]) - int32(S.BaseVertexIndex); bValid &= S.SoftVertices.IsValidIndex(V[K]); }
			if (!bValid) { continue; }
			const int32 A = Chain[First + V[0]], B = Chain[First + V[1]], C = Chain[First + V[2]], Pick = A == B || A == C ? A : B == C ? B : FMath::Max3(A, B, C); FPart& To = Parts[Pick == INDEX_NONE ? 0 : Part[Pick]];
			for (int32 K = 0; K < 3; ++K) { To.T.Add(To.P.Num()); To.P.Add(S.SoftVertices[V[K]].Position); To.N.Add(FVector(S.SoftVertices[V[K]].TangentZ)); }
		}
		First += S.SoftVertices.Num();
	}
	UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	for (int32 K = 0; K < Parts.Num(); ++K)
	{
		if (!Parts[K].T.Num()) { continue; }
		const TArray<FVector2D> UV; const TArray<FColor> Colors; const TArray<FProcMeshTangent> Tangents; Cloth->CreateMeshSection(K, Parts[K].P, Parts[K].T, Parts[K].N, UV, Colors, Tangents, false);
		FLinearColor Color = K == Last ? FLinearColor(1.f, .75f, 0.f) : K == 0 ? FLinearColor(.05f, .05f, .06f) : K == 1 ? FLinearColor(.6f, .6f, .6f) : Asset.Regions[K - 2].Color; if (!Marked.IsNone() && K != Last) { Color = FMath::Lerp(FLinearColor(.12f, .12f, .12f), Color, .15f); }
		UMaterialInstanceDynamic* Paint = UMaterialInstanceDynamic::Create(Base, Cloth); Paint->SetVectorParameterValue(TEXT("Color"), Color); Cloth->SetMaterial(K, Paint);
	}
	New->SetActorLocationAndRotation(Where, Turn); World->GetOutermost()->SetDirtyFlag(bDirty); Actor = New; Owner = &Asset; GEditor->RedrawLevelEditingViewports();
	return true;
}
