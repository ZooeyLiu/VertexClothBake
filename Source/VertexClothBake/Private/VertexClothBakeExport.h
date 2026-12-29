// VertexClothBake - assets -> job files, job files -> animation.
#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UVertexClothBakeAsset;
class UAnimSequence;
class USkeletalMesh;
struct FVertexClothBakeResult;

namespace VertexClothBake
{
	/** What every platform of the project can skin in one draw (GetFeatureLevelMaxNumberOfBones for ES3.1). A mesh with more in one section is not drawn at all there. */
	constexpr int32 MaxSectionBones = 75;

	/** Checks the input and writes request.json, the two meshes and the poses into JobDir. Only reads assets. */
	bool WriteJob(const UVertexClothBakeAsset& Asset, const FString& JobDir, FString& OutError);

	/** Creates one new animation per finished clip. Never overwrites an asset. OutNote tells how exactly the created animations play back. */
	bool ReadJob(const FString& JobDir, TArray<FVertexClothBakeResult>& OutResults, FString& OutNote, FString& OutError);

	/** Copy of the garment with the weights in File on LOD 0 (lower LODs follow the nearest vertex). Returns null and creates nothing when they do not fit. */
	USkeletalMesh* MakeWeightedCopy(USkeletalMesh* Source, const FString& File, const FString& PackageName, const FString& AssetName, FString& OutError);

	/** The file with the simulated points that belongs to a result. Results from before this was recorded are looked up in LastJob; the bone keys have to match. */
	bool FindCloth(const FVertexClothBakeResult& Result, const FString& LastJob, FString& OutFile, FString& OutError);

	bool LoadJson(const FString& File, TSharedPtr<FJsonObject>& Out);
}
