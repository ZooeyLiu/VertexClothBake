// VertexClothBake - a copy of the garment that carries the new weights. The original mesh is only read.
#include "VertexClothBakeExport.h"

#include "Algo/BinarySearch.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/FileHelper.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"

namespace
{
	/** One line of weights.bin: vertex number in export order, four bones of the mesh, four 8 bit weights that add up to 255. */
	struct FNewWeight { int32 Vertex; int32 Bone[4]; int32 Weight[4]; };
	using VertexClothBake::MaxSectionBones;

	bool Apply(FSkelMeshSection& Section, FSoftSkinVertex& V, const FNewWeight& New)
	{
		FMemory::Memzero(V.InfluenceBones); FMemory::Memzero(V.InfluenceWeights); int32 Slot = 0;
		for (int32 K = 0; K < 4; ++K)
		{
			if (New.Weight[K] <= 0) { continue; }
			int32 Index = Section.BoneMap.Find(FBoneIndexType(New.Bone[K]));
			if (Index == INDEX_NONE) { if (Section.BoneMap.Num() >= MaxSectionBones) { return false; } Index = Section.BoneMap.Add(FBoneIndexType(New.Bone[K])); }
			V.InfluenceBones[Slot] = FBoneIndexType(Index); V.InfluenceWeights[Slot++] = uint8(New.Weight[K]);
		}
		return Slot > 0;
	}

	void NeedBones(FSkeletalMeshLODModel& LOD, const FReferenceSkeleton& Ref)
	{
		for (const FSkelMeshSection& Section : LOD.Sections)
		{
			for (const FBoneIndexType Used : Section.BoneMap)
			{
				for (int32 Bone = Used; Bone != INDEX_NONE; Bone = Ref.GetParentIndex(Bone)) { LOD.ActiveBoneIndices.AddUnique(FBoneIndexType(Bone)); LOD.RequiredBones.AddUnique(FBoneIndexType(Bone)); }
			}
		}
		LOD.ActiveBoneIndices.Sort(); LOD.RequiredBones.Sort();
	}

	/** What the graphics card gets has to be what was asked for. */
	bool SameWeights(const USkeletalMesh* Mesh)
	{
		const FSkeletalMeshRenderData* Render = Mesh->GetResourceForRendering(); if (!Render || Render->LODRenderData.Num() == 0) { return false; }
		const FSkeletalMeshLODRenderData& Data = Render->LODRenderData[0]; const FSkeletalMeshLODModel& LOD = Mesh->GetImportedModel()->LODModels[0]; TArray<FSkinWeightInfo> Got; Data.SkinWeightVertexBuffer.GetSkinWeights(Got); int32 At = 0;
		for (const FSkelMeshSection& Section : LOD.Sections)
		{
			for (const FSoftSkinVertex& V : Section.SoftVertices)
			{
				if (!Got.IsValidIndex(At)) { return false; }
				const FSkinWeightInfo& G = Got[At++]; TMap<int32, int32> Sum;
				for (int32 K = 0; K < MAX_TOTAL_INFLUENCES; ++K) { if (V.InfluenceWeights[K]) { Sum.FindOrAdd(V.InfluenceBones[K]) += V.InfluenceWeights[K]; } if (G.InfluenceWeights[K]) { Sum.FindOrAdd(G.InfluenceBones[K]) -= G.InfluenceWeights[K]; } }
				for (const auto& Pair : Sum) { if (FMath::Abs(Pair.Value) > 1) { return false; } }
			}
		}
		return At == Got.Num();
	}
}

USkeletalMesh* VertexClothBake::MakeWeightedCopy(USkeletalMesh* Source, const FString& File, const FString& PackageName, const FString& AssetName, FString& OutError)
{
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *File) || Bytes.Num() == 0 || Bytes.Num() % sizeof(FNewWeight) != 0) { OutError = TEXT("新权重文件不完整。"); return nullptr; }
	const FNewWeight* Rows = reinterpret_cast<const FNewWeight*>(Bytes.GetData()); const int32 Num = Bytes.Num() / sizeof(FNewWeight); TMap<int32, const FNewWeight*> New; const int32 Bones = Source->RefSkeleton.GetNum();
	for (int32 I = 0; I < Num; ++I)
	{
		int32 Sum = 0; bool bValid = true;
		for (int32 K = 0; K < 4; ++K) { Sum += Rows[I].Weight[K]; bValid &= Rows[I].Weight[K] >= 0 && Rows[I].Bone[K] >= 0 && Rows[I].Bone[K] < Bones; }
		if (!bValid || Sum != 255) { OutError = TEXT("新权重里有无效数据。"); return nullptr; }
		New.Add(Rows[I].Vertex, &Rows[I]);
	}

	// Work on a temporary mesh first: nothing appears in the content browser when something is wrong.
	USkeletalMesh* Copy = DuplicateObject<USkeletalMesh>(Source, GetTransientPackage()); FSkeletalMeshModel* Model = Copy->GetImportedModel();
	Copy->PreEditChange(nullptr);
	Copy->EmptyAllImportData();                                                                                  // otherwise the engine rebuilds the mesh from the imported file, with the old weights
	struct FMoved { FVector Position; const FNewWeight* Weight; }; TArray<FMoved> All; int32 Number = 0, Applied = 0;
	for (FSkelMeshSection& Section : Model->LODModels[0].Sections)
	{
		if (Section.bDisabled || Section.SoftVertices.Num() == 0) { continue; }                                 // same order as the export
		for (FSoftSkinVertex& V : Section.SoftVertices)
		{
			const FNewWeight* const* Row = New.Find(Number++); All.Add({ V.Position, Row ? *Row : nullptr });
			if (Row) { if (!Apply(Section, V, **Row)) { OutError = TEXT("这件衣服有一个材质分段用到的骨骼太多，放不下新权重。请取消“优化权重”后重新烘焙。"); return nullptr; } ++Applied; }
		}
	}
	if (Applied != New.Num()) { OutError = TEXT("衣服网格体在烘焙之后被改过，新权重对不上了，请重新烘焙。"); return nullptr; }

	// Lower levels of detail take the weights of the nearest vertex of LOD 0.
	All.Sort([](const FMoved& A, const FMoved& B) { return A.Position.X < B.Position.X; });
	for (int32 L = 1; L < Model->LODModels.Num(); ++L)
	{
		for (FSkelMeshSection& Section : Model->LODModels[L].Sections)
		{
			for (FSoftSkinVertex& V : Section.SoftVertices)
			{
				const int32 From = Algo::LowerBoundBy(All, V.Position.X, [](const FMoved& M) { return M.Position.X; }); float Best = BIG_NUMBER; const FNewWeight* Row = nullptr;
				auto Look = [&](int32 I) { const float D = FVector::DistSquared(All[I].Position, V.Position); if (D < Best) { Best = D; Row = All[I].Weight; } return FMath::Square(All[I].Position.X - V.Position.X) < Best; };
				for (int32 I = From; I < All.Num() && Look(I); ++I) {}
				for (int32 I = From - 1; I >= 0 && Look(I); --I) {}
				if (Row && !Apply(Section, V, *Row)) { OutError = TEXT("这件衣服的低细节模型用到的骨骼太多，放不下新权重。请取消“优化权重”后重新烘焙。"); return nullptr; }
			}
		}
	}
	for (FSkeletalMeshLODModel& LOD : Model->LODModels)
	{
		for (FSkelMeshSection& Section : LOD.Sections) { Section.CalcMaxBoneInfluences(); Section.CalcUse16BitBoneIndex(); }
		NeedBones(LOD, Copy->RefSkeleton);
	}
	Copy->InvalidateDeriveDataCacheGUID(); Copy->PostEditChange();
	if (!SameWeights(Copy)) { OutError = TEXT("生成的衣服副本里权重和计算结果不一致，没有写入。"); return nullptr; }
	UPackage* Package = CreatePackage(*PackageName);
	if (!Copy->Rename(*AssetName, Package, REN_DontCreateRedirectors | REN_NonTransactional)) { OutError = TEXT("无法创建衣服副本：") + PackageName; return nullptr; }
	Copy->ClearFlags(RF_Transient); Copy->SetFlags(RF_Public | RF_Standalone | RF_Transactional); Copy->MarkPackageDirty();
	return Copy;
}
