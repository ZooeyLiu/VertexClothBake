// VertexClothBake - shows the simulated points themselves next to the bone version.
#include "VertexClothBakeCloth.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/FileHelper.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"

bool UVertexClothBakeCloth::Setup(USkeletalMesh* Garment, const FString& File, USkeletalMeshComponent* InBody, float InLength, FString& OutError, float InStart)
{
	const FSkeletalMeshModel* Model = Garment->GetImportedModel(); TArray<uint8> Bytes; int32 Head[4] = { 0, 0, 0, 0 };
	if (!Model || !Model->LODModels.Num() || !FFileHelper::LoadFileToArray(Bytes, *File) || Bytes.Num() < int32(sizeof(Head))) { OutError = TEXT("读不到顶点布料文件：") + File; return false; }
	FMemory::Memcpy(Head, Bytes.GetData(), sizeof(Head)); Keys = Head[1]; Verts = Head[2];
	if (Head[0] != 0x31424356 || Keys < 2 || Verts < 3 || int64(Bytes.Num()) != int64(sizeof(Head)) + int64(Verts) * 4 + int64(Keys) * Verts * 12) { OutError = TEXT("顶点布料文件不完整：") + File; return false; }
	const float* Data = reinterpret_cast<const float*>(Bytes.GetData() + sizeof(Head)); Moving.Append(Data, Verts); Data += Verts; Points.SetNumUninitialized(Keys * Verts);
	for (int32 I = 0; I < Points.Num(); ++I) { Points[I] = FVector(Data[3 * I], Data[3 * I + 1], Data[3 * I + 2]); if (Points[I].ContainsNaN()) { OutError = TEXT("顶点布料文件里有无效数字。"); return false; } }

	// The same walk over LOD 0 as in the export, so vertex i here is vertex i in the file.
	const FSkeletalMeshLODModel& LOD = Model->LODModels[0]; const FQuat Turn = Garment->RefSkeleton.GetRefBonePose()[0].GetRotation().Inverse(); TArray<FVector> Rest; TArray<int32> Remap; Remap.Init(INDEX_NONE, LOD.NumVertices); TArray<int32> Material;
	for (const FSkelMeshSection& S : LOD.Sections)
	{
		if (S.bDisabled || S.SoftVertices.Num() == 0) { continue; }
		FPart& Part = Parts.AddDefaulted_GetRef(); Part.First = Rest.Num(); Material.Add(S.MaterialIndex);
		for (int32 I = 0; I < S.SoftVertices.Num(); ++I)
		{
			const FSoftSkinVertex& V = S.SoftVertices[I]; Remap[S.BaseVertexIndex + I] = Rest.Add(V.Position); const FVector N(V.TangentZ);
			RestNormal.Add(Turn.RotateVector(N)); RestTangent.Add(Turn.RotateVector(V.TangentX)); Flip.Add(((N ^ V.TangentX) | V.TangentY) < 0.f); Part.Colors.Add(V.Color);
			for (int32 K = 0; K < 4; ++K) { Part.UV[K].Add(V.UVs[K]); }
		}
		for (uint32 I = 0; I < S.NumTriangles * 3; ++I) { Part.Triangles.Add(int32(LOD.IndexBuffer[S.BaseIndex + I])); }
	}
	if (Rest.Num() != Verts) { OutError = TEXT("衣服的顶点数和烘焙时不一样，不能对比，请重新烘焙。"); return false; }
	for (FPart& Part : Parts) { for (int32& I : Part.Triangles) { I = Remap.IsValidIndex(I) ? Remap[I] - Part.First : 0; I = FMath::Clamp(I, 0, Part.Colors.Num() - 1); } }

	TMap<FIntVector, int32> At; Same.SetNum(Verts);
	for (int32 I = 0; I < Verts; ++I) { const FVector& P = Rest[I]; Same[I] = At.FindOrAdd(FIntVector(FMath::RoundToInt(P.X * 1000.f), FMath::RoundToInt(P.Y * 1000.f), FMath::RoundToInt(P.Z * 1000.f)), I); }
	for (FVector& P : Rest) { P = Turn.RotateVector(P); }
	Smooth(Rest, RestSmooth);
	const TArray<FVector> None; const TArray<FProcMeshTangent> NoTangents;
	for (int32 K = 0; K < Parts.Num(); ++K)
	{
		const FPart& Part = Parts[K]; const TArray<FVector> P(Points.GetData() + Part.First, Part.Colors.Num());
		CreateMeshSection(K, P, Part.Triangles, None, Part.UV[0], Part.UV[1], Part.UV[2], Part.UV[3], Part.Colors, NoTangents, false);
		if (Garment->Materials.IsValidIndex(Material[K])) { SetMaterial(K, Garment->Materials[Material[K]].MaterialInterface); }
	}
	Body = InBody; Start = InStart; Length = InLength; Body->OnBoneTransformsFinalized.AddDynamic(this, &UVertexClothBakeCloth::FollowBody); FollowBody();
	return true;
}

void UVertexClothBakeCloth::Smooth(const TArray<FVector>& P, TArray<FVector>& Out) const
{
	Out.Init(FVector::ZeroVector, Verts);
	for (const FPart& Part : Parts)
	{
		for (int32 I = 0; I + 2 < Part.Triangles.Num(); I += 3)
		{
			const int32 A = Part.First + Part.Triangles[I], B = Part.First + Part.Triangles[I + 1], C = Part.First + Part.Triangles[I + 2]; const FVector N = (P[C] - P[A]) ^ (P[B] - P[A]);
			Out[Same[A]] += N; Out[Same[B]] += N; Out[Same[C]] += N;
		}
	}
	for (int32 I = 0; I < Verts; ++I) { if (Same[I] == I) { Out[I] = Out[I].GetSafeNormal(); } }
	for (int32 I = 0; I < Verts; ++I) { Out[I] = Out[Same[I]]; }
}

void UVertexClothBakeCloth::FollowBody()
{
	if (!Body.IsValid() || Points.Num() == 0) { return; }
	const float At = FMath::Clamp((Body->GetPosition() - Start) / FMath::Max(Length, KINDA_SMALL_NUMBER), 0.f, 1.f) * (Keys - 1);
	if (FMath::IsNearlyEqual(At, Shown, 1.e-5f)) { return; }
	Shown = At; const int32 K = FMath::Min(FMath::FloorToInt(At), Keys - 2); const float T = At - K; Now.SetNumUninitialized(Verts);
	for (int32 I = 0; I < Verts; ++I) { Now[I] = FMath::Lerp(Points[K * Verts + I], Points[(K + 1) * Verts + I], T); }
	TArray<FVector> Normal; Smooth(Now, Normal);
	for (int32 S = 0; S < Parts.Num(); ++S)
	{
		const FPart& Part = Parts[S]; const int32 Num = Part.Colors.Num(); const TArray<FVector> P(Now.GetData() + Part.First, Num); TArray<FVector> N; TArray<FProcMeshTangent> X;
		for (int32 I = Part.First; I < Part.First + Num; ++I) { const FQuat Q = FQuat::FindBetweenNormals(RestSmooth[I], Normal[I]); N.Add(Q.RotateVector(RestNormal[I])); X.Add(FProcMeshTangent(Q.RotateVector(RestTangent[I]), Flip[I])); }
		UpdateMeshSection(S, P, N, Part.UV[0], Part.UV[1], Part.UV[2], Part.UV[3], Part.Colors, X);
	}
}

float UVertexClothBakeCloth::DistanceTo(const UVertexClothBakeCloth& Other) const
{
	if (Now.Num() != Verts || Other.Now.Num() != Verts) { return -1.f; }
	double Sum = 0.; int32 Num = 0; for (int32 I = 0; I < Verts; ++I) { if (Moving[I] > .5f || Other.Moving[I] > .5f) { Sum += FVector::Dist(Now[I], Other.Now[I]); ++Num; } }
	return Num ? float(Sum / Num) : -1.f;
}

float UVertexClothBakeCloth::DistanceTo(USkeletalMeshComponent* Garment) const
{
	const FSkeletalMeshRenderData* Render = Garment && Garment->SkeletalMesh ? Garment->SkeletalMesh->GetResourceForRendering() : nullptr;
	if (!Render || !Render->LODRenderData.Num() || !Body.IsValid() || Now.Num() != Verts) { return -1.f; }
	const FSkeletalMeshLODRenderData& LOD = Render->LODRenderData[0]; TArray<FMatrix> Bones; TArray<FVector> P; Garment->CacheRefToLocalMatrices(Bones);
	USkinnedMeshComponent::ComputeSkinnedPositions(Garment, P, Bones, LOD, *Garment->GetSkinWeightBuffer(0)); if (P.Num() != Verts) { return -1.f; }
	const FTransform Root = Garment->GetSocketTransform(Garment->GetBoneName(0), RTS_Component); double Sum = 0.; int32 Num = 0;
	for (int32 I = 0; I < Verts; ++I) { if (Moving[I] > .5f) { Sum += FVector::Dist(P[I], Root.TransformPosition(Now[I])); ++Num; } }
	return Num ? float(Sum / Num) : -1.f;
}
